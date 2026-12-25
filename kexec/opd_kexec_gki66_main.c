// SPDX-License-Identifier: GPL-2.0-only
/*
 * E347 zero-flash-write GKI 6.6.118 mainline Linux kexec loader for OPD2409.
 *
 * Uses ONLY verified unprotected Android 15 GKI 6.6.118 KMI symbols and reuses
 * the live-proven E346c register_restart_handler(INT_MAX) + 3-level 39-bit TTBR0
 * identity map + EL1 MMU=OFF hand-off chain.
 *
 * Zero bytes written to UFS/flash at any point.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/gfp.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/notifier.h>
#include <linux/reboot.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/mutex.h>
#include <linux/list.h>
#include <asm/sysreg.h>

#include "opd_kexec_gki66_uapi.h"

struct opd_page_node {
	struct list_head link;
	struct page *pg;
	phys_addr_t pa;
};

static DEFINE_MUTEX(g_lock);

static struct page *g_l1_pg;
static struct page *g_l2_pg;
static struct page *g_l3_pg;
static struct page *g_tramp_pg;
static phys_addr_t g_l1_pa;
static phys_addr_t g_tramp_pa;

static LIST_HEAD(g_payload_pages);
static LIST_HEAD(g_desc_pages);
static LIST_HEAD(g_held_pages);

static struct page *g_img_blocks[OPD_KEXEC_MAX_IMG_BLOCKS];
static u32 g_img_block_count;
static unsigned long g_contig_img_pfn;
static unsigned int g_contig_img_pages;
static struct page *g_dtb_pg;
static u32 g_dtb_order;

#define OPD_KEXEC_MAX_HARVEST_REJ 2048U

struct opd_harvest_ent {
	struct page *pg;
	phys_addr_t pa;
	u8 from_contig;
	u8 order;
};

static inline u64 opd_ent_bytes(const struct opd_harvest_ent *e)
{
	return (u64)PAGE_SIZE << e->order;
}

static inline void opd_free_harvest_ent(struct opd_harvest_ent *e)
{
	if (e->from_contig) {
#ifdef CONFIG_CONTIG_ALLOC
		free_contig_range((unsigned long)(e->pa >> PAGE_SHIFT), 1U << e->order);
#endif
	} else if (e->pg) {
		__free_pages(e->pg, e->order);
	}
	e->pg = NULL;
	e->pa = 0;
	e->from_contig = 0;
	e->order = 0;
}

struct opd_harvest_ext {
	u32 start;
	u32 count;
	u64 base;
	u64 size;
	u8 keep;
};

static struct opd_harvest_ent g_harvest_pool[OPD_KEXEC_MAX_HARVEST_BLOCKS];
static struct page *g_harvest_rej[OPD_KEXEC_MAX_HARVEST_REJ];
static struct opd_harvest_ext g_harvest_ext[OPD_KEXEC_MAX_HARVEST_BLOCKS];
static u32 g_harvest_count;
static u64 g_harvest_img_pa;
static u32 g_harvest_img_blocks;
static u64 g_harvest_dtb_pa;
static u32 g_harvest_dtb_order;

static void __iomem *g_rw_iomem;
static void __iomem *g_its_iomem;
static u32 g_apid;
static u8 g_nonce;
static bool g_vm_mode;
static bool g_armed;
static bool g_staged;
static struct opd_kexec_gicr_lpi_info g_lpi_info;

static void opd_lpi_add_unique(struct opd_kexec_gicr_lpi_info *info, u64 base, u64 size)
{
	u32 i;

	if (!base || !size)
		return;
	for (i = 0; i < info->count; i++) {
		if (info->ranges[i].base == base && info->ranges[i].size == size)
			return;
	}
	if (info->count < OPD_KEXEC_MAX_LPI_RANGES) {
		info->ranges[info->count].base = base;
		info->ranges[info->count].size = size;
		info->count++;
	}
}

static int opd_read_sm8750_gicr_lpi(struct opd_kexec_gicr_lpi_info *info)
{
	void __iomem *gicr;
	u32 cpu;

	memset(info, 0, sizeof(*info));
	gicr = ioremap(OPD_SM8750_GICR_BASE_PA, OPD_SM8750_GICR_SIZE);
	if (!gicr)
		return -ENOMEM;

	for (cpu = 0; cpu < OPD_SM8750_GICR_MAX_CPUS; cpu++) {
		void __iomem *rd = gicr + (u64)cpu * OPD_SM8750_GICR_STRIDE;
		u32 ctlr = readl_relaxed(rd + 0x00);
		u32 typer_lo = readl_relaxed(rd + 0x08);

		if (ctlr & 1U) { /* GICR_CTLR.EnableLPIs */
			u64 prop = readq_relaxed(rd + 0x70);
			u64 pend = readq_relaxed(rd + 0x78);
			u32 id_bits = (u32)((prop & 0x1fULL) + 1ULL);
			u64 prop_pa, pend_pa, prop_sz, pend_sz;

			if (id_bits < 1 || id_bits > 24)
				id_bits = 16;
			if (!info->lpi_id_bits)
				info->lpi_id_bits = id_bits;

			prop_pa = prop & 0x000ffffffffff000ULL; /* GENMASK_ULL(51, 12) */
			pend_pa = pend & 0x000fffffffff0000ULL; /* GENMASK_ULL(51, 16) */
			prop_sz = ALIGN(1ULL << id_bits, 0x10000ULL);
			pend_sz = ALIGN((1ULL << id_bits) >> 3, 0x10000ULL);

			info->lpis_enabled_mask |= (1U << cpu);
			opd_lpi_add_unique(info, prop_pa, prop_sz);
			opd_lpi_add_unique(info, pend_pa, pend_sz);
		}
		if (typer_lo & (1U << 4)) /* GICR_TYPER.Last */
			break;
	}

	iounmap(gicr);
	return 0;
}

static bool opd_ranges_overlap(u64 a_base, u64 a_size, u64 b_base, u64 b_size)
{
	if (!a_size || !b_size)
		return false;
	return (a_base < b_base + b_size) && (b_base < a_base + a_size);
}

static void opd_clean_inval_page_poc(void *va)
{
	unsigned long addr = (unsigned long)va;
	unsigned long end = addr + PAGE_SIZE;

	for (; addr < end; addr += 16)
		asm volatile("dc civac, %0" : : "r"(addr) : "memory");
	asm volatile("dsb sy" : : : "memory");
}

static bool opd_spmi_poll_done(void __iomem *port)
{
	int i;

	for (i = 0; i < 200; i++) {
		u32 st = readl_relaxed(port + 0x08);

		if (st & 1U)
			return (st & 0x0eU) == 0;
		udelay(1);
	}
	return false;
}

static bool opd_spmi_read_byte(void __iomem *obs_port, u8 reg_off, u8 *out_val)
{
	u32 cmd = (1U << 27) | ((u32)reg_off << 4);

	writel_relaxed(cmd, obs_port + 0x00);
	dsb(sy);
	if (!opd_spmi_poll_done(obs_port))
		return false;
	*out_val = (u8)(readl_relaxed(obs_port + 0x18) & 0xffU);
	return true;
}

static bool opd_write_sdam2_stage(u8 stage, u8 el_mmu, u8 *out_expected)
{
	u8 buf[6];
	u8 crc = 0x5a;
	int i, j;

	if (!g_rw_iomem)
		return false;

	buf[0] = 0xa9;
	buf[1] = stage;
	buf[2] = OPD_SM8750_SDAM2_HDR_VAL;
	buf[3] = el_mmu;
	buf[4] = g_nonce;
	for (i = 0; i < 5; i++)
		crc ^= buf[i];
	buf[5] = crc;
	if (out_expected)
		memcpy(out_expected, buf, sizeof(buf));

	for (i = 0; i < 6; i++) {
		u32 cmd = ((u32)(0x70 + i)) << 4;
		bool done = false;

		writel_relaxed(buf[i], g_rw_iomem + 0x10);
		dsb(sy);
		writel_relaxed(cmd, g_rw_iomem + 0x00);
		dsb(sy);
		for (j = 0; j < 200000; j++) {
			u32 st = readl_relaxed(g_rw_iomem + 0x08);

			if (st & 1U) {
				if (st & 0x0eU)
					return false;
				done = true;
				break;
			}
		}
		if (!done)
			return false;
	}
	dsb(sy);
	return true;
}

static int opd_write_and_verify_c1(u32 apid)
{
	void __iomem *obs;
	void __iomem *port;
	u8 expected[6];
	u8 got[6];
	int i;

	if (!opd_write_sdam2_stage(0xc1, 0x11, expected)) {
		pr_err("OPD-KEXEC-I9: SDAM2 stage 0xc1 write failed (nonce=0x%02x)\n",
		       g_nonce);
		return -EIO;
	}

	obs = ioremap(OPD_SM8750_SPMI_OBSRVR_PA, 0x80000);
	if (!obs)
		return -ENOMEM;
	port = obs + 0x20 * apid;
	for (i = 0; i < 6; i++) {
		if (!opd_spmi_read_byte(port, (u8)(0x70 + i), &got[i])) {
			iounmap(obs);
			pr_err("OPD-KEXEC-I9: SDAM2 stage 0xc1 readback failed at byte %d\n", i);
			return -EIO;
		}
	}
	iounmap(obs);

	if (memcmp(expected, got, sizeof(expected)) != 0) {
		pr_err("OPD-KEXEC-I9: SDAM2 0xc1 mismatch exp=%02x%02x%02x%02x%02x%02x got=%02x%02x%02x%02x%02x%02x\n",
		       expected[0], expected[1], expected[2], expected[3], expected[4], expected[5],
		       got[0], got[1], got[2], got[3], got[4], got[5]);
		return -EIO;
	}
	return 0;
}

static int opd_sm8750_precheck(u32 *out_apid)
{
	void __iomem *core = NULL;
	void __iomem *cnfg = NULL;
	void __iomem *obs = NULL;
	void __iomem *port;
	u32 ver, count, i, apid = 1024;
	u8 hdr = 0;
	int rc = -ENODEV;

	core = ioremap(OPD_SM8750_SPMI_CORE_PA, 0x3000);
	if (!core)
		return -ENOMEM;

	ver = readl_relaxed(core) >> 28;
	if (ver != 7)
		goto out;

	count = readl_relaxed(core + 0x04) & 0x7ffU;
	if (!count || count > 1024)
		goto out;

	cnfg = ioremap(OPD_SM8750_SPMI_CNFG_PA, 0x4000);
	if (!cnfg) {
		rc = -ENOMEM;
		goto out;
	}

	for (i = 0; i < count; i++) {
		u32 ppid = (readl_relaxed(core + 0x2000 + 4 * i) >> 8) & 0xfffU;
		u32 owner = readl_relaxed(cnfg + 4 * i) & 0x7U;

		if (ppid != OPD_SM8750_SDAM2_PPID || owner != 0)
			continue;
		if (apid != 1024)
			goto out;
		apid = i;
	}
	if (apid == 1024)
		goto out;

	obs = ioremap(OPD_SM8750_SPMI_OBSRVR_PA, 0x80000);
	if (!obs) {
		rc = -ENOMEM;
		goto out;
	}
	port = obs + 0x20 * apid;
	{
		int tries;

		for (tries = 0; tries < 5; tries++) {
			if (opd_spmi_read_byte(port, OPD_SM8750_SDAM2_HDR_OFF, &hdr) &&
			    hdr == OPD_SM8750_SDAM2_HDR_VAL) {
				*out_apid = apid;
				rc = 0;
				break;
			}
			udelay(50);
		}
	}

out:
	if (obs)
		iounmap(obs);
	if (cnfg)
		iounmap(cnfg);
	if (core)
		iounmap(core);
	return rc;
}

static bool opd_overlaps_dest(phys_addr_t pa, const struct opd_kexec_stage_req *req,
			      u64 dtb_span)
{
	u32 i;

	if (pa >= req->dest_img_pa && pa < req->dest_img_pa + req->img_footprint)
		return true;
	if (pa >= req->dest_dtb_pa && pa < req->dest_dtb_pa + dtb_span)
		return true;
	for (i = 0; i < g_lpi_info.count; i++) {
		if (pa >= g_lpi_info.ranges[i].base &&
		    pa < g_lpi_info.ranges[i].base + g_lpi_info.ranges[i].size)
			return true;
	}
	return false;
}

static void opd_free_page_list(struct list_head *head)
{
	struct opd_page_node *node, *tmp;

	list_for_each_entry_safe(node, tmp, head, link) {
		list_del(&node->link);
		if (node->pg)
			__free_pages(node->pg, 0);
		kfree(node);
	}
}

static struct page *opd_alloc_safe_page(const struct opd_kexec_stage_req *req,
					u64 dtb_span, bool need_39bit,
					phys_addr_t *out_pa)
{
	int tries;

	for (tries = 0; tries < 4096; tries++) {
		struct page *pg = alloc_pages(GFP_KERNEL | __GFP_ZERO, 0);
		phys_addr_t pa;

		if (!pg)
			return NULL;
		pa = PFN_PHYS(page_to_pfn(pg));
		if ((!need_39bit || pa < (1ULL << 39)) &&
		    !opd_overlaps_dest(pa, req, dtb_span)) {
			*out_pa = pa;
			return pg;
		}
		{
			struct opd_page_node *held = kmalloc(sizeof(*held), GFP_KERNEL);

			if (!held) {
				__free_pages(pg, 0);
				return NULL;
			}
			held->pg = pg;
			held->pa = pa;
			list_add_tail(&held->link, &g_held_pages);
		}
	}
	return NULL;
}

static struct notifier_block g_restart_nb;

static void opd_free_harvest_locked(void)
{
	u32 i;

	for (i = 0; i < g_harvest_count; i++)
		opd_free_harvest_ent(&g_harvest_pool[i]);
	g_harvest_count = 0;
	g_harvest_img_pa = 0;
	g_harvest_img_blocks = 0;
	g_harvest_dtb_pa = 0;
	g_harvest_dtb_order = 0;
}

static void opd_reset_stage_only_locked(void)
{
	u32 i;

	if (g_armed) {
		unregister_restart_handler(&g_restart_nb);
		g_armed = false;
	}
	if (g_rw_iomem) {
		iounmap(g_rw_iomem);
		g_rw_iomem = NULL;
	}
	if (g_its_iomem) {
		iounmap(g_its_iomem);
		g_its_iomem = NULL;
	}
	opd_free_page_list(&g_payload_pages);
	opd_free_page_list(&g_desc_pages);
	opd_free_page_list(&g_held_pages);
	for (i = 0; i < g_img_block_count; i++) {
		if (g_img_blocks[i]) {
			__free_pages(g_img_blocks[i], 10);
			g_img_blocks[i] = NULL;
		}
	}
	g_img_block_count = 0;
#ifdef CONFIG_CONTIG_ALLOC
	if (g_contig_img_pages) {
		free_contig_range(g_contig_img_pfn, g_contig_img_pages);
		g_contig_img_pfn = 0;
		g_contig_img_pages = 0;
	}
#endif
	if (g_dtb_pg) {
		__free_pages(g_dtb_pg, g_dtb_order);
		g_dtb_pg = NULL;
		g_dtb_order = 0;
	}
	g_harvest_img_pa = 0;
	g_harvest_img_blocks = 0;
	g_harvest_dtb_pa = 0;
	g_harvest_dtb_order = 0;
	if (g_tramp_pg) {
		__free_pages(g_tramp_pg, 0);
		g_tramp_pg = NULL;
	}
	if (g_l3_pg) {
		__free_pages(g_l3_pg, 0);
		g_l3_pg = NULL;
	}
	if (g_l2_pg) {
		__free_pages(g_l2_pg, 0);
		g_l2_pg = NULL;
	}
	if (g_l1_pg) {
		__free_pages(g_l1_pg, 0);
		g_l1_pg = NULL;
	}
	g_l1_pa = 0;
	g_tramp_pa = 0;
	g_nonce = 0;
	g_staged = false;
	memset(&g_lpi_info, 0, sizeof(g_lpi_info));
}

static void opd_reset_locked(void)
{
	opd_reset_stage_only_locked();
	opd_free_harvest_locked();
}

static int opd_build_idmap_39bit(const struct opd_kexec_stage_req *req,
				 u64 dtb_span, phys_addr_t target_pa)
{
	u64 *l1, *l2, *l3;
	phys_addr_t l1_pa, l2_pa, l3_pa;
	u64 l1_idx, l2_idx, l3_idx;

	g_l1_pg = opd_alloc_safe_page(req, dtb_span, true, &l1_pa);
	g_l2_pg = opd_alloc_safe_page(req, dtb_span, true, &l2_pa);
	g_l3_pg = opd_alloc_safe_page(req, dtb_span, true, &l3_pa);
	if (!g_l1_pg || !g_l2_pg || !g_l3_pg)
		return -ENOMEM;

	l1 = page_address(g_l1_pg);
	l2 = page_address(g_l2_pg);
	l3 = page_address(g_l3_pg);

	l1_idx = (target_pa >> 30) & 0x1ffULL;
	l2_idx = (target_pa >> 21) & 0x1ffULL;
	l3_idx = (target_pa >> 12) & 0x1ffULL;

	l1[l1_idx] = (l2_pa & ~0xfffULL) | 0x3ULL;
	l2[l2_idx] = (l3_pa & ~0xfffULL) | 0x3ULL;
	l3[l3_idx] = (target_pa & ~0xfffULL) |
		     (1ULL << 54) |
		     (1ULL << 10) |
		     (3ULL << 8) |
		     0x3ULL;

	g_l1_pa = l1_pa;
	return 0;
}

static bool opd_cmd_is_plain_reboot(const char *cmd)
{
	if (!cmd || cmd[0] == '\0')
		return true;
	if (strcmp(cmd, "shell") == 0 || strcmp(cmd, "userrequested") == 0)
		return true;
	return false;
}

static int opd_restart_cb(struct notifier_block *nb, unsigned long action, void *data)
{
	const char *cmd = (const char *)data;
	struct opd_page_node *node;
	u64 args_pa;
	u64 tcr_before, tcr, sctlr, mair;
	u32 its_before = 0, its_after = 0;
	bool c2_ok = false;

	if (!opd_cmd_is_plain_reboot(cmd))
		return NOTIFY_DONE;
	if (!g_staged || !g_l1_pa || !g_tramp_pa || !g_tramp_pg ||
	    !g_l1_pg || !g_l2_pg || !g_l3_pg)
		return NOTIFY_DONE;

	if (!g_vm_mode) {
		/* Quiesce SM8750 GICv3 ITS (0x16040000) before overwriting Android RAM */
		if (g_its_iomem) {
			its_before = readl_relaxed(g_its_iomem);
			its_after = its_before;

			if (its_before & 3U) {
				int q;

				writel_relaxed(its_before & ~3U, g_its_iomem);
				dsb(sy);
				for (q = 0; q < 50000; q++) {
					its_after = readl_relaxed(g_its_iomem);
					if (its_after & (1U << 31))
						break;
					udelay(1);
				}
			}
		}
		c2_ok = opd_write_sdam2_stage(0xc2, 0x11, NULL);
	}

	tcr_before = read_sysreg(tcr_el1);
	sctlr = read_sysreg(sctlr_el1);
	mair = read_sysreg(mair_el1);
	pr_err("OPD-KEXEC-I9: restart_cb nonce=0x%02x c2=%d its=0x%x->0x%x tcr=0x%llx sctlr=0x%llx mair=0x%llx tramp=0x%llx l1=0x%llx\n",
	       g_nonce, c2_ok ? 1 : 0, its_before, its_after,
	       (unsigned long long)tcr_before, (unsigned long long)sctlr,
	       (unsigned long long)mair,
	       (unsigned long long)g_tramp_pa, (unsigned long long)g_l1_pa);

	/* Clean & invalidate every staged payload, in-place block, descriptor, idmap, and tramp page to PoC */
	{
		u32 b, p;

		for (b = 0; b < g_img_block_count; b++) {
			for (p = 0; p < 1024; p++)
				opd_clean_inval_page_poc(page_address(g_img_blocks[b] + p));
		}
		if (g_contig_img_pages) {
			for (p = 0; p < g_contig_img_pages; p++)
				opd_clean_inval_page_poc(page_address(pfn_to_page(g_contig_img_pfn + p)));
		}
		if (g_dtb_pg) {
			u32 dtb_pages = 1U << g_dtb_order;

			for (p = 0; p < dtb_pages; p++)
				opd_clean_inval_page_poc(page_address(g_dtb_pg + p));
		}
		if (g_harvest_img_blocks) {
			unsigned long spfn = (unsigned long)(g_harvest_img_pa >> PAGE_SHIFT);
			u32 total_p = g_harvest_img_blocks * 1024U;

			for (p = 0; p < total_p; p++)
				opd_clean_inval_page_poc(page_address(pfn_to_page(spfn + p)));
		}
		if (g_harvest_dtb_pa) {
			unsigned long dpfn = (unsigned long)(g_harvest_dtb_pa >> PAGE_SHIFT);
			u32 dtb_pages = 1U << g_harvest_dtb_order;

			for (p = 0; p < dtb_pages; p++)
				opd_clean_inval_page_poc(page_address(pfn_to_page(dpfn + p)));
		}
	}
	list_for_each_entry(node, &g_payload_pages, link)
		opd_clean_inval_page_poc(page_address(node->pg));
	list_for_each_entry(node, &g_desc_pages, link)
		opd_clean_inval_page_poc(page_address(node->pg));
	opd_clean_inval_page_poc(page_address(g_l1_pg));
	opd_clean_inval_page_poc(page_address(g_l2_pg));
	opd_clean_inval_page_poc(page_address(g_l3_pg));
	opd_clean_inval_page_poc(page_address(g_tramp_pg));

	args_pa = (u64)g_tramp_pa + OPD_KEXEC_TRAMP_ARGS_OFF;

	asm volatile("msr daifset, #0xf" : : : "memory");
	/* Enforce 39-bit 4 KiB TTBR0 walk (T0SZ=25, TG0=0, EPD0=0) matching opd_build_idmap_39bit */
	tcr = tcr_before;
	tcr &= ~(0x3fULL | (1ULL << 7) | (3ULL << 14));
	tcr |= 25ULL;

	asm volatile(
		"msr ttbr0_el1, %[ttbr0]\n"
		"isb\n"
		"msr tcr_el1, %[tcr]\n"
		"isb\n"
		"tlbi vmalle1\n"
		"dsb nsh\n"
		"isb\n"
		"ic iallu\n"
		"dsb nsh\n"
		"isb\n"
		"mov x0, %[args]\n"
		"br %[entry]\n"
		:
		: [ttbr0] "r"((u64)g_l1_pa),
		  [tcr] "r"(tcr),
		  [args] "r"(args_pa),
		  [entry] "r"((u64)g_tramp_pa)
		: "x0", "memory"
	);

	return NOTIFY_DONE;
}

static struct notifier_block g_restart_nb = {
	.notifier_call = opd_restart_cb,
	.priority = INT_MAX,
};

static int opd_stage_region(const struct opd_kexec_stage_req *req, u64 dtb_span,
			    const void __user *ubuf, u64 bytes, u64 dst_base,
			    struct opd_kexec_desc_page **cur_desc,
			    phys_addr_t *first_desc_pa, u64 *total_pages)
{
	u64 off = 0;

	while (off < bytes) {
		size_t chunk = (size_t)min_t(u64, PAGE_SIZE, bytes - off);
		phys_addr_t pa;
		struct page *pg;
		struct opd_page_node *pnode;

		pg = opd_alloc_safe_page(req, dtb_span, false, &pa);
		if (!pg)
			return -ENOMEM;

		if (copy_from_user(page_address(pg), (const u8 __user *)ubuf + off, chunk)) {
			__free_pages(pg, 0);
			return -EFAULT;
		}

		pnode = kmalloc(sizeof(*pnode), GFP_KERNEL);
		if (!pnode) {
			__free_pages(pg, 0);
			return -ENOMEM;
		}
		pnode->pg = pg;
		pnode->pa = pa;
		list_add_tail(&pnode->link, &g_payload_pages);

		if (!*cur_desc || (*cur_desc)->count >= OPD_KEXEC_DESC_PER_PAGE) {
			phys_addr_t dpa;
			struct page *dpg = opd_alloc_safe_page(req, dtb_span, false, &dpa);
			struct opd_page_node *dnode;
			struct opd_kexec_desc_page *dp;

			if (!dpg)
				return -ENOMEM;
			dnode = kmalloc(sizeof(*dnode), GFP_KERNEL);
			if (!dnode) {
				__free_pages(dpg, 0);
				return -ENOMEM;
			}
			dnode->pg = dpg;
			dnode->pa = dpa;
			list_add_tail(&dnode->link, &g_desc_pages);

			dp = page_address(dpg);
			dp->next_pa = 0;
			dp->count = 0;
			if (*cur_desc)
				(*cur_desc)->next_pa = dpa;
			else
				*first_desc_pa = dpa;
			*cur_desc = dp;
		}

		(*cur_desc)->entries[(*cur_desc)->count].src_pa = pa;
		(*cur_desc)->entries[(*cur_desc)->count].dst_pa = dst_base + off;
		(*cur_desc)->count++;
		(*total_pages)++;
		off += PAGE_SIZE;
	}
	return 0;
}

struct opd_blk_ent {
	struct page *pg;
	phys_addr_t pa;
};

static bool opd_range_in_bank_list(const struct opd_kexec_mem_range *banks,
				   u32 bank_count, u64 base, u64 size)
{
	u32 i;
	bool in_bank = (bank_count == 0);

	for (i = 0; i < bank_count && i < OPD_KEXEC_MAX_MEM_BANKS; i++) {
		u64 mb = banks[i].base;
		u64 ms = banks[i].size;

		if (ms >= size && base >= mb && base + size <= mb + ms) {
			in_bank = true;
			break;
		}
	}
	if (!in_bank)
		return false;

	for (i = 0; i < g_lpi_info.count; i++) {
		if (opd_ranges_overlap(base, size,
				       g_lpi_info.ranges[i].base,
				       g_lpi_info.ranges[i].size))
			return false;
	}
	return true;
}

static bool opd_range_in_allowed_banks(const struct opd_kexec_stage_req *req,
				       u64 base, u64 size)
{
	return opd_range_in_bank_list(req->mem_banks, req->mem_bank_count, base, size);
}

static void opd_harvest_sort_pool(u32 n)
{
	u32 gap, i, j;

	for (gap = n >> 1; gap > 0; gap >>= 1) {
		for (i = gap; i < n; i++) {
			struct opd_harvest_ent tmp = g_harvest_pool[i];

			for (j = i; j >= gap && g_harvest_pool[j - gap].pa > tmp.pa; j -= gap)
				g_harvest_pool[j] = g_harvest_pool[j - gap];
			g_harvest_pool[j] = tmp;
		}
	}
}

static bool opd_pool_contains_pa(u32 sorted_n, u64 pa)
{
	u32 lo = 0, hi = sorted_n;

	while (lo < hi) {
		u32 mid = lo + ((hi - lo) >> 1);
		u64 mpa = g_harvest_pool[mid].pa;

		if (mpa == pa)
			return true;
		if (mpa < pa)
			lo = mid + 1;
		else
			hi = mid;
	}
	return false;
}

/*
 * Dynamically harvest 100% HLOS-owned, Gunyah Stage-2-safe 4 MiB RAM blocks
 * directly from Android's buddy / contig allocator and pin them until kexec jump.
 *
 * Why: ColorOS runtime qcom_dma_heaps secure pools, mem_buf, kgsl secure, and
 * Gunyah VMs dynamically hyp_assign/lend scattered pages away from HLOS Stage-2.
 * Any page handed out by alloc_pages(GFP_NOWAIT, 10) or alloc_contig_range()
 * cannot be held by any secure pool or lent VM, and Pass D physically reads
 * every 4 KiB page at EL1 before exposing it to the kexec'd kernel's /memory.
 */
static int opd_harvest_safe_ram_locked(struct opd_kexec_harvest_req *req)
{
	const u64 blk4m_sz = 4ULL << 20;
	const u64 blk2m_sz = 2ULL << 20;
	const u64 low4g_limit = 0x100000000ULL;
	u32 cap = req->max_blocks ? req->max_blocks : 2048U;
	u64 max_bytes;
	u64 cur_bytes = 0;
	u32 target_low4g = req->min_low4g_blocks ? req->min_low4g_blocks : 96U;
	u32 pool_n = 0, rej_n = 0, rej_total = 0;
	u32 ord10_got = 0, ord9_got = 0, hi_contig_got = 0;
	u32 ext_n = 0, kept_ext = 0, kept_low_ext = 0;
	u64 low4g_bytes = 0, high_bytes = 0, dropped_bytes = 0;
	u32 new_pool_n = 0;
	u64 proof = 0;
	u32 i, e, p;

	if (cap > 3584U)
		cap = 3584U;
	max_bytes = (u64)cap * blk4m_sz;
	if (target_low4g > 160U)
		target_low4g = 160U;

	opd_reset_locked();

	if (!req->vm_mode) {
		int rc = opd_read_sm8750_gicr_lpi(&g_lpi_info);

		if (rc)
			return rc;
	}

#ifdef CONFIG_CONTIG_ALLOC
	/* Pass A: guarantee generous contiguous < 4 GiB DMA/CMA/SWIOTLB/Image RAM */
	if (req->allowed_bank_count > 0) {
		u32 k;
		u32 low4g_got = 0;

		for (k = 0; k < req->allowed_bank_count && k < OPD_KEXEC_MAX_MEM_BANKS; k++) {
			u64 mb = req->allowed_banks[k].base;
			u64 me = mb + req->allowed_banks[k].size;
			u64 cand;

			if (mb >= low4g_limit || low4g_got >= target_low4g ||
			    pool_n >= OPD_KEXEC_MAX_HARVEST_BLOCKS || cur_bytes + blk4m_sz > max_bytes)
				continue;
			if (me > low4g_limit)
				me = low4g_limit;
			cand = ALIGN(mb, blk4m_sz);
			while (cand + blk4m_sz <= me && low4g_got < target_low4g &&
			       pool_n < OPD_KEXEC_MAX_HARVEST_BLOCKS && cur_bytes + blk4m_sz <= max_bytes) {
				if (opd_range_in_bank_list(req->allowed_banks,
							   req->allowed_bank_count,
							   cand, blk4m_sz)) {
					unsigned long spfn = (unsigned long)(cand >> PAGE_SHIFT);

					if (alloc_contig_range(spfn, spfn + 1024,
							       MIGRATE_MOVABLE,
							       GFP_KERNEL | __GFP_NOWARN) == 0) {
						g_harvest_pool[pool_n].pg = pfn_to_page(spfn);
						g_harvest_pool[pool_n].pa = cand;
						g_harvest_pool[pool_n].from_contig = 1;
						g_harvest_pool[pool_n].order = 10;
						pool_n++;
						cur_bytes += blk4m_sz;
						low4g_got++;
					}
				}
				cand += blk4m_sz;
			}
		}
	}
#endif

	/*
	 * Pass B1: harvest free order-10 (4 MiB) blocks via GFP_NOWAIT (no reclaim,
	 * no OOM, no shrinkers, no MIGRATE_CMA because __GFP_MOVABLE is NOT set).
	 */
	while (pool_n < OPD_KEXEC_MAX_HARVEST_BLOCKS &&
	       cur_bytes + blk4m_sz <= max_bytes &&
	       rej_n < OPD_KEXEC_MAX_HARVEST_REJ) {
		struct page *pg = alloc_pages(GFP_NOWAIT | __GFP_NOWARN | __GFP_NORETRY, 10);
		phys_addr_t pa;

		if (!pg)
			break;
		pa = PFN_PHYS(page_to_pfn(pg));
		if (opd_range_in_bank_list(req->allowed_banks, req->allowed_bank_count,
					   pa, blk4m_sz)) {
			g_harvest_pool[pool_n].pg = pg;
			g_harvest_pool[pool_n].pa = pa;
			g_harvest_pool[pool_n].from_contig = 0;
			g_harvest_pool[pool_n].order = 10;
			pool_n++;
			cur_bytes += blk4m_sz;
			ord10_got++;
		} else {
			g_harvest_rej[rej_n++] = pg;
		}
	}

	for (i = 0; i < rej_n; i++) {
		__free_pages(g_harvest_rej[i], 10);
		g_harvest_rej[i] = NULL;
	}
	rej_total += rej_n;
	rej_n = 0;

#ifdef CONFIG_CONTIG_ALLOC
	/*
	 * Pass B0 (RAM Expansion v1.1): actively reclaim fragmented/cached high
	 * (>= 4 GiB) 4 MiB pageblocks via alloc_contig_range(MIGRATE_MOVABLE).
	 * Only touches clean allowed_banks (never reserved-memory / GICR LPI /
	 * unmovable secure heaps), stops immediately on -ENOMEM, and coalesces
	 * cleanly into large contiguous extents before Pass D EL1 read-proof.
	 */
	if (req->allowed_bank_count > 0 &&
	    pool_n < OPD_KEXEC_MAX_HARVEST_BLOCKS &&
	    cur_bytes + blk4m_sz <= max_bytes) {
		u32 sorted_n = pool_n;
		u32 k;
		bool oom_stop = false;

		if (sorted_n > 1)
			opd_harvest_sort_pool(sorted_n);

		for (k = 0; k < req->allowed_bank_count && k < OPD_KEXEC_MAX_MEM_BANKS && !oom_stop; k++) {
			u64 mb = req->allowed_banks[k].base;
			u64 me = mb + req->allowed_banks[k].size;
			u64 cand;

			if (me <= low4g_limit)
				continue;
			if (mb < low4g_limit)
				mb = low4g_limit;
			cand = ALIGN(mb, blk4m_sz);
			while (cand + blk4m_sz <= me &&
			       pool_n < OPD_KEXEC_MAX_HARVEST_BLOCKS &&
			       cur_bytes + blk4m_sz <= max_bytes) {
				if (!opd_pool_contains_pa(sorted_n, cand) &&
				    opd_range_in_bank_list(req->allowed_banks,
							   req->allowed_bank_count,
							   cand, blk4m_sz)) {
					unsigned long spfn = (unsigned long)(cand >> PAGE_SHIFT);
					int crc = alloc_contig_range(spfn, spfn + 1024,
								     MIGRATE_MOVABLE,
								     GFP_KERNEL | __GFP_NOWARN);
					if (crc == 0) {
						g_harvest_pool[pool_n].pg = pfn_to_page(spfn);
						g_harvest_pool[pool_n].pa = cand;
						g_harvest_pool[pool_n].from_contig = 1;
						g_harvest_pool[pool_n].order = 10;
						pool_n++;
						cur_bytes += blk4m_sz;
						hi_contig_got++;
					} else if (crc == -ENOMEM) {
						oom_stop = true;
						break;
					}
				}
				cand += blk4m_sz;
			}
		}
	}
#endif

	/*
	 * Pass B2: harvest remaining free order-9 (2 MiB) buddy blocks to reclaim
	 * fragmented HLOS RAM left behind after order-10 exhaustion.
	 */
	while (pool_n < OPD_KEXEC_MAX_HARVEST_BLOCKS &&
	       cur_bytes + blk2m_sz <= max_bytes &&
	       rej_n < OPD_KEXEC_MAX_HARVEST_REJ) {
		struct page *pg = alloc_pages(GFP_NOWAIT | __GFP_NOWARN | __GFP_NORETRY, 9);
		phys_addr_t pa;

		if (!pg)
			break;
		pa = PFN_PHYS(page_to_pfn(pg));
		if (opd_range_in_bank_list(req->allowed_banks, req->allowed_bank_count,
					   pa, blk2m_sz)) {
			g_harvest_pool[pool_n].pg = pg;
			g_harvest_pool[pool_n].pa = pa;
			g_harvest_pool[pool_n].from_contig = 0;
			g_harvest_pool[pool_n].order = 9;
			pool_n++;
			cur_bytes += blk2m_sz;
			ord9_got++;
		} else {
			g_harvest_rej[rej_n++] = pg;
		}
	}

	for (i = 0; i < rej_n; i++) {
		__free_pages(g_harvest_rej[i], 9);
		g_harvest_rej[i] = NULL;
	}
	rej_total += rej_n;

	if (pool_n == 0) {
		pr_err("OPD-KEXEC-I9: harvest failed (0 blocks, rej=%u)\n", rej_total);
		return -ENOMEM;
	}

	/* Pass C: sort by PA ascending, merge contiguous 4 MiB / 2 MiB runs into extents */
	opd_harvest_sort_pool(pool_n);

	for (i = 0; i < pool_n; ) {
		u32 j = i + 1;
		u64 ext_sz = opd_ent_bytes(&g_harvest_pool[i]);

		while (j < pool_n &&
		       g_harvest_pool[j].pa == g_harvest_pool[j - 1].pa + opd_ent_bytes(&g_harvest_pool[j - 1]) &&
		       ((g_harvest_pool[j].pa < low4g_limit) == (g_harvest_pool[i].pa < low4g_limit))) {
			ext_sz += opd_ent_bytes(&g_harvest_pool[j]);
			j++;
		}
		g_harvest_ext[ext_n].start = i;
		g_harvest_ext[ext_n].count = j - i;
		g_harvest_ext[ext_n].base = g_harvest_pool[i].pa;
		g_harvest_ext[ext_n].size = ext_sz;
		g_harvest_ext[ext_n].keep = 0;
		ext_n++;
		i = j;
	}

	/* Select up to 20 largest < 4 GiB extents first (by byte size), reserving remaining slots for high RAM */
	while (kept_low_ext < 20U && kept_ext < OPD_KEXEC_MAX_HARVEST_EXTENTS) {
		int best = -1;

		for (e = 0; e < ext_n; e++) {
			if (g_harvest_ext[e].keep || g_harvest_ext[e].base >= low4g_limit)
				continue;
			if (best < 0 || g_harvest_ext[e].size > g_harvest_ext[best].size)
				best = (int)e;
		}
		if (best < 0)
			break;
		g_harvest_ext[best].keep = 1;
		kept_low_ext++;
		kept_ext++;
	}

	/* Fill remaining extent slots (up to 96 total) with largest extents overall */
	while (kept_ext < OPD_KEXEC_MAX_HARVEST_EXTENTS) {
		int best = -1;

		for (e = 0; e < ext_n; e++) {
			if (g_harvest_ext[e].keep)
				continue;
			if (best < 0 || g_harvest_ext[e].size > g_harvest_ext[best].size)
				best = (int)e;
		}
		if (best < 0)
			break;
		g_harvest_ext[best].keep = 1;
		kept_ext++;
	}

	/* Free dropped extents immediately and compact kept blocks + emit sorted extents */
	req->out_extent_count = 0;
	for (e = 0; e < ext_n; e++) {
		u32 s = g_harvest_ext[e].start;
		u32 c = g_harvest_ext[e].count;

		if (!g_harvest_ext[e].keep) {
			for (i = 0; i < c; i++) {
				dropped_bytes += opd_ent_bytes(&g_harvest_pool[s + i]);
				opd_free_harvest_ent(&g_harvest_pool[s + i]);
			}
			continue;
		}

		for (i = 0; i < c; i++)
			g_harvest_pool[new_pool_n++] = g_harvest_pool[s + i];

		if (g_harvest_ext[e].base < low4g_limit)
			low4g_bytes += g_harvest_ext[e].size;
		else
			high_bytes += g_harvest_ext[e].size;

		req->out_extents[req->out_extent_count].base = g_harvest_ext[e].base;
		req->out_extents[req->out_extent_count].size = g_harvest_ext[e].size;
		req->out_extent_count++;
	}
	g_harvest_count = new_pool_n;

	/* Pass D: hardware EL1 Stage-2 read-proof across every 4 KiB page of kept extents */
	for (i = 0; i < g_harvest_count; i++) {
		unsigned long spfn = (unsigned long)(g_harvest_pool[i].pa >> PAGE_SHIFT);
		u32 npages = 1U << g_harvest_pool[i].order;

		for (p = 0; p < npages; p++) {
			const volatile u64 *va = (const volatile u64 *)page_address(pfn_to_page(spfn + p));

			proof ^= READ_ONCE(*va);
		}
	}

	req->out_low4g_blocks = (u32)(low4g_bytes >> 22);
	req->out_high_blocks = (u32)(high_bytes >> 22);
	req->out_dropped_blocks = (u32)(dropped_bytes >> 22);
	req->out_read_proof = proof;

	pr_err("OPD-KEXEC-I9: harvested extents=%u blocks=%u(o10=%u hi_contig=%u o9=%u low4g=%lluMiB high=%lluMiB dropped=%lluMiB rej=%u) total=%lluMiB proof=0x%llx\n",
	       req->out_extent_count, g_harvest_count, ord10_got, hi_contig_got, ord9_got,
	       (unsigned long long)(low4g_bytes >> 20), (unsigned long long)(high_bytes >> 20),
	       (unsigned long long)(dropped_bytes >> 20), rej_total,
	       (unsigned long long)((low4g_bytes + high_bytes) >> 20), (unsigned long long)proof);
	return 0;
}

/*
 * Allocate physically contiguous, 4 MiB-aligned HLOS-owned RAM directly from
 * Android's buddy allocator (__alloc_pages order=10, zero new KMI symbols!)
 * and copy Image & DTB in place one 4 KiB page at a time (HARDENED_USERCOPY safe).
 *
 * v4.1 8-core SMP upgrade: Qualcomm SM8750 PSCI CPU_ON requires secondary_entry PA
 * < 4 GiB (returns -22 EINVAL for > 4 GiB entry PAs). Sample order-10 blocks WITHOUT
 * __GFP_ZERO (fast ~3ms scan), prefer a contiguous < 4 GiB run first (falling back
 * to >= 4 GiB only if low-4G lacks a contiguous run), then explicitly zero and copy
 * only the chosen pages (100% Stage-2 RW proven + zero copy in trampoline!).
 */
static int opd_stage_inplace_contig(struct opd_kexec_stage_req *req, u64 dtb_span,
				    u64 *total_pages)
{
	const u32 max_pool = 1280;
	const u64 blk_sz = 4ULL << 20;
	const u64 low4g_limit = 0x100000000ULL;
	u32 need_blocks = (u32)((req->img_footprint + blk_sz - 1ULL) >> 22);
	struct opd_blk_ent *pool = NULL;
	u32 pool_n = 0;
	int run_start = -1;
	int fallback_run = -1;
	u32 max_run = 0;
	u32 low4g_blocks = 0;
	u32 low4g_max_run = 0;
	u32 dtb_order = 0;
	u64 dtb_bytes;
	u64 img_pa = 0, dtb_pa = 0;
	u32 i, b, p;
	u64 off;

	if (need_blocks == 0 || need_blocks > OPD_KEXEC_MAX_IMG_BLOCKS)
		return -EINVAL;

	/*
	 * Fast path: if OPD_KEXEC_IOC_HARVEST_RAM already pinned Stage-2-safe
	 * 4 MiB blocks, carve Image (contiguous, prefer < 4 GiB) and DTB (1 block,
	 * prefer < 4 GiB) directly inside the harvested pool so Image & DTB are
	 * guaranteed inside the patched /memory/reg extents!
	 */
	if (g_harvest_count > 0) {
		u64 need_bytes = (u64)need_blocks << 22;
		u64 best_img_pa = 0;
		u64 fb_img_pa = 0;
		u64 run_base = 0;
		u64 run_bytes = 0;
		u64 dtb_span_ord;
		int dtb_idx = -1;

		while ((PAGE_SIZE << dtb_order) < dtb_span && dtb_order < 9)
			dtb_order++;
		if ((PAGE_SIZE << dtb_order) < dtb_span)
			return -EINVAL;
		dtb_span_ord = (u64)PAGE_SIZE << dtb_order;

		for (i = 0; i < g_harvest_count; i++) {
			u64 eb = g_harvest_pool[i].pa;
			u64 es = opd_ent_bytes(&g_harvest_pool[i]);

			if (i > 0 &&
			    eb == g_harvest_pool[i - 1].pa + opd_ent_bytes(&g_harvest_pool[i - 1]) &&
			    ((eb < low4g_limit) == (g_harvest_pool[i - 1].pa < low4g_limit))) {
				run_bytes += es;
			} else {
				run_base = eb;
				run_bytes = es;
			}

			if (run_bytes >= need_bytes) {
				if (run_base + need_bytes <= low4g_limit) {
					best_img_pa = run_base;
					break;
				}
				if (!fb_img_pa)
					fb_img_pa = run_base;
			}
		}
		if (!best_img_pa)
			best_img_pa = fb_img_pa;
		if (!best_img_pa) {
			pr_err("OPD-KEXEC-I9: harvest pool lacks %llu MiB contiguous run (pool=%u)\n",
			       (unsigned long long)(need_bytes >> 20), g_harvest_count);
			return -ENOMEM;
		}

		/* Pick one distinct block for DTB (prefer < 4 GiB, non-overlapping Image) */
		for (i = 0; i < g_harvest_count; i++) {
			u64 eb = g_harvest_pool[i].pa;
			u64 es = opd_ent_bytes(&g_harvest_pool[i]);

			if (es < dtb_span_ord)
				continue;
			if (opd_ranges_overlap(eb, dtb_span_ord, best_img_pa, need_bytes))
				continue;
			if (eb + dtb_span_ord <= low4g_limit) {
				dtb_idx = (int)i;
				break;
			}
			if (dtb_idx < 0)
				dtb_idx = (int)i;
		}
		if (dtb_idx < 0)
			return -ENOMEM;

		img_pa = best_img_pa;
		dtb_pa = g_harvest_pool[dtb_idx].pa;
		g_harvest_img_pa = img_pa;
		g_harvest_img_blocks = need_blocks;
		g_harvest_dtb_pa = dtb_pa;
		g_harvest_dtb_order = dtb_order;

		off = 0;
		for (p = 0; p < need_blocks * 1024U; p++) {
			void *va = page_address(pfn_to_page((unsigned long)(img_pa >> PAGE_SHIFT) + p));

			memset(va, 0, PAGE_SIZE);
			if (off < req->img_size) {
				size_t chunk = (size_t)min_t(u64, PAGE_SIZE, req->img_size - off);

				if (copy_from_user(va,
						   (const u8 __user *)(uintptr_t)req->img_uaddr + off,
						   chunk))
					return -EFAULT;
				(*total_pages)++;
			}
			off += PAGE_SIZE;
		}

		off = 0;
		for (p = 0; p < (1U << dtb_order); p++) {
			void *va = page_address(pfn_to_page((unsigned long)(dtb_pa >> PAGE_SHIFT) + p));

			memset(va, 0, PAGE_SIZE);
			if (off < req->dtb_size) {
				size_t chunk = (size_t)min_t(u64, PAGE_SIZE, req->dtb_size - off);

				if (copy_from_user(va,
						   (const u8 __user *)(uintptr_t)req->dtb_uaddr + off,
						   chunk))
					return -EFAULT;
				(*total_pages)++;
			}
			off += PAGE_SIZE;
		}

		req->dest_img_pa = img_pa;
		req->dest_dtb_pa = dtb_pa;
		req->out_dest_img_pa = img_pa;
		req->out_dest_dtb_pa = dtb_pa;
		pr_err("OPD-KEXEC-I9: inplace zero-copy alloc OK method=harvest_pool blocks=%u*4M(pool=%u) dest_img=0x%llx(%s) dest_dtb=0x%llx(ord=%u)\n",
		       need_blocks, g_harvest_count,
		       (unsigned long long)img_pa, (img_pa + ((u64)need_blocks << 22) <= low4g_limit) ? "low4g" : "high",
		       (unsigned long long)dtb_pa, dtb_order);
		return 0;
	}

#ifdef CONFIG_CONTIG_ALLOC
	/*
	 * Pass 0 (guaranteed < 4 GiB for SM8750 8-core PSCI CPU_ON):
	 * Use GKI alloc_contig_range() across clean < 4 GiB DTB /memory banks in
	 * 4 MiB-aligned (pageblock-aligned) windows so Linux compaction migrates
	 * movable Android pages out and hands us a 100% HLOS-owned < 4 GiB block.
	 */
	if (req->mem_bank_count > 0) {
		u64 span = (u64)need_blocks << 22;
		unsigned int nr_pages = (unsigned int)(span >> PAGE_SHIFT);
		u32 k;

		for (k = 0; k < req->mem_bank_count && k < OPD_KEXEC_MAX_MEM_BANKS && !img_pa; k++) {
			u64 mb = req->mem_banks[k].base;
			u64 me = mb + req->mem_banks[k].size;
			u64 cand;

			if (mb >= low4g_limit)
				continue;
			if (me > low4g_limit)
				me = low4g_limit;
			cand = ALIGN(mb, blk_sz);
			while (cand + span <= me) {
				if (opd_range_in_allowed_banks(req, cand, span)) {
					unsigned long spfn = (unsigned long)(cand >> PAGE_SHIFT);

					if (alloc_contig_range(spfn, spfn + nr_pages,
							       MIGRATE_MOVABLE,
							       GFP_KERNEL | __GFP_NOWARN) == 0) {
						g_contig_img_pfn = spfn;
						g_contig_img_pages = nr_pages;
						img_pa = cand;
						break;
					}
				}
				cand += blk_sz;
			}
		}
	}
#endif

	if (!img_pa) {
		pool = kmalloc(max_pool * sizeof(*pool), GFP_KERNEL);
		if (!pool)
			return -ENOMEM;

		while (pool_n < max_pool) {
			struct page *pg = alloc_pages(GFP_KERNEL | __GFP_NOWARN | __GFP_NORETRY, 10);
			phys_addr_t pa;
			u32 pos;

			if (!pg)
				break;
			pa = PFN_PHYS(page_to_pfn(pg));
			if (pa < low4g_limit)
				low4g_blocks++;

			/* Insertion sort by ascending physical address */
			pos = pool_n;
			while (pos > 0 && pool[pos - 1].pa > pa) {
				pool[pos] = pool[pos - 1];
				pos--;
			}
			pool[pos].pg = pg;
			pool[pos].pa = pa;
			pool_n++;

			if (pa < low4g_limit && low4g_blocks >= need_blocks) {
				u32 cur_run = 1;

				for (i = 0; i < pool_n && pool[i].pa < low4g_limit; i++) {
					if (i > 0 && pool[i].pa == pool[i - 1].pa + blk_sz)
						cur_run++;
					else
						cur_run = 1;
					if (cur_run > low4g_max_run)
						low4g_max_run = cur_run;
					if (cur_run >= need_blocks) {
						u32 s = i + 1 - need_blocks;
						u64 base = pool[s].pa;
						u64 span = (u64)need_blocks << 22;

						if (base + span <= low4g_limit &&
						    opd_range_in_allowed_banks(req, base, span)) {
							run_start = (int)s;
							break;
						}
					}
				}
				if (run_start >= 0)
					break;
			}
		}

		/* If no < 4 GiB contiguous run was found, pick the lowest valid >= 4 GiB run */
		if (run_start < 0 && pool_n >= need_blocks) {
			u32 cur_run = 1;

			for (i = 0; i < pool_n; i++) {
				if (i > 0 && pool[i].pa == pool[i - 1].pa + blk_sz)
					cur_run++;
				else
					cur_run = 1;
				if (cur_run > max_run)
					max_run = cur_run;
				if (cur_run >= need_blocks) {
					u32 s = i + 1 - need_blocks;
					u64 base = pool[s].pa;
					u64 span = (u64)need_blocks << 22;

					if (opd_range_in_allowed_banks(req, base, span)) {
						fallback_run = (int)s;
						break;
					}
				}
			}
			run_start = fallback_run;
		}

		if (run_start < 0) {
			pr_err("OPD-KEXEC-I9: inplace alloc failed (need=%u*4M sampled=%u low4g=%u(max=%u) max_run=%u banks=%u)\n",
			       need_blocks, pool_n, low4g_blocks, low4g_max_run, max_run, req->mem_bank_count);
			for (i = 0; i < pool_n; i++)
				__free_pages(pool[i].pg, 10);
			kfree(pool);
			return -ENOMEM;
		}

		for (i = 0; i < pool_n; i++) {
			if ((int)i >= run_start && (int)i < run_start + (int)need_blocks)
				g_img_blocks[i - (u32)run_start] = pool[i].pg;
			else
				__free_pages(pool[i].pg, 10);
		}
		g_img_block_count = need_blocks;
		img_pa = pool[run_start].pa;
		kfree(pool);
	}

	while ((PAGE_SIZE << dtb_order) < dtb_span && dtb_order < 9)
		dtb_order++;
	if ((PAGE_SIZE << dtb_order) < dtb_span)
		return -EINVAL;
	dtb_bytes = (u64)PAGE_SIZE << dtb_order;

	/* Allocate one contiguous in-place block for DTB (prefer < 4 GiB, fallback to any bank) */
	{
		struct page **held_dtb = kmalloc(512 * sizeof(*held_dtb), GFP_KERNEL);
		u32 held_n = 0;
		struct page *fb_dtb_pg = NULL;
		phys_addr_t fb_dtb_pa = 0;

		if (!held_dtb)
			return -ENOMEM;

		for (i = 0; i < 512; i++) {
			struct page *dpg = alloc_pages(GFP_KERNEL | __GFP_NOWARN | __GFP_NORETRY,
						       dtb_order);
			phys_addr_t dpa;

			if (!dpg)
				break;
			dpa = PFN_PHYS(page_to_pfn(dpg));
			if (opd_range_in_allowed_banks(req, dpa, dtb_bytes) &&
			    !opd_ranges_overlap(dpa, dtb_bytes, img_pa, (u64)need_blocks << 22)) {
				if (dpa + dtb_bytes <= low4g_limit) {
					g_dtb_pg = dpg;
					g_dtb_order = dtb_order;
					dtb_pa = dpa;
					break;
				}
				if (!fb_dtb_pg) {
					fb_dtb_pg = dpg;
					fb_dtb_pa = dpa;
					continue;
				}
			}
			held_dtb[held_n++] = dpg;
		}
		for (i = 0; i < held_n; i++)
			__free_pages(held_dtb[i], dtb_order);
		kfree(held_dtb);
		if (!g_dtb_pg && fb_dtb_pg) {
			g_dtb_pg = fb_dtb_pg;
			g_dtb_order = dtb_order;
			dtb_pa = fb_dtb_pa;
		} else if (fb_dtb_pg) {
			__free_pages(fb_dtb_pg, dtb_order);
		}
		if (!g_dtb_pg) {
			pr_err("OPD-KEXEC-I9: inplace DTB alloc failed (order=%u banks=%u)\n",
			       dtb_order, req->mem_bank_count);
			return -ENOMEM;
		}
	}

	/* Explicitly zero all chosen Image pages (proves Stage-2 RW + clean BSS), then copy 1 page at a time */
	off = 0;
	if (g_contig_img_pages) {
		for (p = 0; p < g_contig_img_pages; p++) {
			void *va = page_address(pfn_to_page(g_contig_img_pfn + p));

			memset(va, 0, PAGE_SIZE);
			if (off < req->img_size) {
				size_t chunk = (size_t)min_t(u64, PAGE_SIZE, req->img_size - off);

				if (copy_from_user(va,
						   (const u8 __user *)(uintptr_t)req->img_uaddr + off,
						   chunk))
					return -EFAULT;
				(*total_pages)++;
			}
			off += PAGE_SIZE;
		}
	} else {
		for (b = 0; b < need_blocks; b++) {
			for (p = 0; p < 1024; p++) {
				void *va = page_address(g_img_blocks[b] + p);

				memset(va, 0, PAGE_SIZE);
				if (off < req->img_size) {
					size_t chunk = (size_t)min_t(u64, PAGE_SIZE, req->img_size - off);

					if (copy_from_user(va,
							   (const u8 __user *)(uintptr_t)req->img_uaddr + off,
							   chunk))
						return -EFAULT;
					(*total_pages)++;
				}
				off += PAGE_SIZE;
			}
		}
	}

	/* Explicitly zero & copy chosen DTB pages 1 page at a time (CONFIG_HARDENED_USERCOPY safe) */
	off = 0;
	for (p = 0; p < (1U << dtb_order); p++) {
		void *va = page_address(g_dtb_pg + p);

		memset(va, 0, PAGE_SIZE);
		if (off < req->dtb_size) {
			size_t chunk = (size_t)min_t(u64, PAGE_SIZE, req->dtb_size - off);

			if (copy_from_user(va,
					   (const u8 __user *)(uintptr_t)req->dtb_uaddr + off,
					   chunk))
				return -EFAULT;
			(*total_pages)++;
		}
		off += PAGE_SIZE;
	}

	req->dest_img_pa = img_pa;
	req->dest_dtb_pa = dtb_pa;
	req->out_dest_img_pa = img_pa;
	req->out_dest_dtb_pa = dtb_pa;
	pr_err("OPD-KEXEC-I9: inplace zero-copy alloc OK method=%s blocks=%u*4M(sampled=%u low4g=%u/%u) dest_img=0x%llx(%s) dest_dtb=0x%llx(ord=%u)\n",
	       g_contig_img_pages ? "contig_range" : "order10_pool",
	       need_blocks, pool_n, low4g_blocks, low4g_max_run,
	       (unsigned long long)img_pa, (img_pa + ((u64)need_blocks << 22) <= low4g_limit) ? "low4g" : "high",
	       (unsigned long long)dtb_pa, dtb_order);
	return 0;
}

static int opd_stage_locked(struct opd_kexec_stage_req *req)
{
	size_t code_len = (size_t)(opd_kexec_tramp_end - opd_kexec_tramp_start);
	bool auto_alloc = (req->dest_img_pa == 0 && req->dest_dtb_pa == 0);
	u8 img_hdr[64];
	u8 dtb_hdr[8];
	u64 dtb_span;
	struct opd_kexec_desc_page *cur_desc = NULL;
	phys_addr_t first_desc_pa = 0;
	u64 total_pages = 0;
	u32 apid = 0;
	struct opd_kexec_tramp_args *args;
	u8 *tramp_va;
	int rc;

	if (code_len == 0 || code_len > OPD_KEXEC_TRAMP_MAX_CODE)
		return -EINVAL;
	if (!req->img_size || req->img_size > OPD_KEXEC_MAX_IMG_BYTES)
		return -EINVAL;
	if (!req->dtb_size || req->dtb_size > OPD_KEXEC_MAX_DTB_BYTES)
		return -EINVAL;
	if (req->img_footprint < req->img_size || req->img_footprint > (96ULL << 20))
		return -EINVAL;

	dtb_span = ALIGN(req->dtb_size, PAGE_SIZE);
	if (!auto_alloc) {
		if (!req->dest_img_pa || !req->dest_dtb_pa)
			return -EINVAL;
		if ((req->dest_img_pa & 0x1fffffULL) != 0 || (req->dest_dtb_pa & 0xfffULL) != 0)
			return -EINVAL;
		if (!(req->dest_dtb_pa + dtb_span <= req->dest_img_pa ||
		      req->dest_dtb_pa >= req->dest_img_pa + req->img_footprint))
			return -EINVAL;
	}

	/* Verify ARM64 Linux Image magic ("ARM\x64" at +0x38) and FDT magic (0xd00dfeed) */
	if (copy_from_user(img_hdr, (const void __user *)(uintptr_t)req->img_uaddr, sizeof(img_hdr)))
		return -EFAULT;
	if (memcmp(img_hdr + 0x38, "ARM\x64", 4) != 0)
		return -ENOEXEC;
	if (copy_from_user(dtb_hdr, (const void __user *)(uintptr_t)req->dtb_uaddr, sizeof(dtb_hdr)))
		return -EFAULT;
	if (dtb_hdr[0] != 0xd0 || dtb_hdr[1] != 0x0d || dtb_hdr[2] != 0xfe || dtb_hdr[3] != 0xed)
		return -EINVAL;

	if (auto_alloc && g_harvest_count > 0)
		opd_reset_stage_only_locked();
	else
		opd_reset_locked();

	if (!req->vm_mode) {
		u32 i;

		rc = opd_sm8750_precheck(&apid);
		if (rc) {
			opd_reset_locked();
			return rc;
		}
		rc = opd_read_sm8750_gicr_lpi(&g_lpi_info);
		if (rc) {
			opd_reset_locked();
			return rc;
		}
		if (!auto_alloc) {
			for (i = 0; i < g_lpi_info.count; i++) {
				u64 b = g_lpi_info.ranges[i].base;
				u64 s = g_lpi_info.ranges[i].size;

				if (opd_ranges_overlap(req->dest_img_pa, req->img_footprint, b, s) ||
				    opd_ranges_overlap(req->dest_dtb_pa, dtb_span, b, s)) {
					pr_err("OPD-KEXEC-I9: dest overlaps live GICR LPI table 0x%llx+0x%llx\n",
					       b, s);
					opd_reset_locked();
					return -EADDRINUSE;
				}
			}
		}
	}

	if (auto_alloc) {
		rc = opd_stage_inplace_contig(req, dtb_span, &total_pages);
		if (rc) {
			opd_reset_locked();
			return rc;
		}
		first_desc_pa = 0;
	} else {
		req->out_dest_img_pa = req->dest_img_pa;
		req->out_dest_dtb_pa = req->dest_dtb_pa;
	}

	g_tramp_pg = opd_alloc_safe_page(req, dtb_span, true, &g_tramp_pa);
	if (!g_tramp_pg) {
		opd_reset_locked();
		return -ENOMEM;
	}

	rc = opd_build_idmap_39bit(req, dtb_span, g_tramp_pa);
	if (rc) {
		opd_reset_locked();
		return rc;
	}

	if (!auto_alloc) {
		rc = opd_stage_region(req, dtb_span,
				      (const void __user *)(uintptr_t)req->img_uaddr,
				      req->img_size, req->dest_img_pa,
				      &cur_desc, &first_desc_pa, &total_pages);
		if (rc) {
			opd_reset_locked();
			return rc;
		}

		rc = opd_stage_region(req, dtb_span,
				      (const void __user *)(uintptr_t)req->dtb_uaddr,
				      req->dtb_size, req->dest_dtb_pa,
				      &cur_desc, &first_desc_pa, &total_pages);
		if (rc) {
			opd_reset_locked();
			return rc;
		}
	}

	tramp_va = page_address(g_tramp_pg);
	memcpy(tramp_va, opd_kexec_tramp_start, code_len);
	args = (struct opd_kexec_tramp_args *)(tramp_va + OPD_KEXEC_TRAMP_ARGS_OFF);
	memset(args, 0, sizeof(*args));
	g_nonce = req->nonce ? (u8)(req->nonce & 0xffU) : (u8)(apid & 0xffU);
	args->magic = OPD_KEXEC_GKI66_MAGIC;
	args->first_desc_pa = first_desc_pa;
	args->dest_img_pa = req->dest_img_pa;
	args->dest_dtb_pa = req->dest_dtb_pa;
	args->vm_mode = req->vm_mode ? 1ULL : 0ULL;
	args->apid = apid;
	args->expected_hdr = OPD_SM8750_SDAM2_HDR_VAL;
	args->img_footprint = req->img_footprint;
	args->dtb_span = dtb_span;
	args->nonce = g_nonce;
	if (!req->vm_mode) {
		args->core_pa = OPD_SM8750_SPMI_CORE_PA;
		args->obs_port_pa = OPD_SM8750_SPMI_OBSRVR_PA + 0x20ULL * apid;
		args->rw_port_pa = OPD_SM8750_SPMI_CHNLS_PA + 0x1000ULL * apid;
		g_apid = apid;
		if (req->arm_on_reboot) {
			g_rw_iomem = ioremap(args->rw_port_pa, 0x1000);
			if (!g_rw_iomem) {
				opd_reset_locked();
				return -ENOMEM;
			}
			/* Map SM8750 GICv3 ITS GITS_CTLR (0x16040000) for clean kexec quiesce */
			g_its_iomem = ioremap(0x16040000ULL, 0x1000);
			/* Stamp & readback-verify fresh Stage 0xC1 with per-attempt nonce BEFORE reboot */
			rc = opd_write_and_verify_c1(apid);
			if (rc) {
				opd_reset_locked();
				return rc;
			}
		}
	}

	g_vm_mode = req->vm_mode != 0;
	g_staged = true;

	if (req->arm_on_reboot) {
		rc = register_restart_handler(&g_restart_nb);
		if (rc) {
			opd_reset_locked();
			return rc;
		}
		g_armed = true;
	}

	pr_err("OPD-KEXEC-I9: staged img=%llu dtb=%llu pages=%llu dest_img=0x%llx dest_dtb=0x%llx tramp=0x%llx idmap=0x%llx apid=%u nonce=0x%02x lpi=%u(mask=0x%x) vm=%u armed=%d\n",
	       req->img_size, req->dtb_size, total_pages,
	       req->dest_img_pa, req->dest_dtb_pa,
	       (unsigned long long)g_tramp_pa, (unsigned long long)g_l1_pa,
	       apid, g_nonce, g_lpi_info.count, g_lpi_info.lpis_enabled_mask,
	       req->vm_mode, g_armed ? 1 : 0);

	/* Release held overlapping pages now that allocation is complete */
	opd_free_page_list(&g_held_pages);
	return 0;
}

static long opd_kexec_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	int rc;

	mutex_lock(&g_lock);
	switch (cmd) {
	case OPD_KEXEC_IOC_STAGE: {
		struct opd_kexec_stage_req req;

		if (copy_from_user(&req, (const void __user *)arg, sizeof(req))) {
			rc = -EFAULT;
			break;
		}
		rc = opd_stage_locked(&req);
		if (rc == 0 && copy_to_user((void __user *)arg, &req, sizeof(req)))
			rc = -EFAULT;
		break;
	}
	case OPD_KEXEC_IOC_UNARM:
		opd_reset_locked();
		rc = 0;
		break;
	case OPD_KEXEC_IOC_GET_GICR_LPI: {
		struct opd_kexec_gicr_lpi_info info;
		u32 apid = 0;

		rc = opd_sm8750_precheck(&apid);
		if (rc)
			break;
		rc = opd_read_sm8750_gicr_lpi(&info);
		if (rc)
			break;
		if (copy_to_user((void __user *)arg, &info, sizeof(info)))
			rc = -EFAULT;
		break;
	}
	case OPD_KEXEC_IOC_HARVEST_RAM: {
		struct opd_kexec_harvest_req *hreq;

		hreq = kmalloc(sizeof(*hreq), GFP_KERNEL);
		if (!hreq) {
			rc = -ENOMEM;
			break;
		}
		if (copy_from_user(hreq, (const void __user *)arg, sizeof(*hreq))) {
			kfree(hreq);
			rc = -EFAULT;
			break;
		}
		rc = opd_harvest_safe_ram_locked(hreq);
		if (rc == 0 && copy_to_user((void __user *)arg, hreq, sizeof(*hreq)))
			rc = -EFAULT;
		kfree(hreq);
		break;
	}
	default:
		rc = -ENOTTY;
		break;
	}
	mutex_unlock(&g_lock);
	return rc;
}

static const struct file_operations opd_kexec_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = opd_kexec_ioctl,
};

static struct miscdevice opd_kexec_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "opd_kexec_i9",
	.fops = &opd_kexec_fops,
	.mode = 0600,
};

static int __init opd_kexec_gki66_init(void)
{
	int rc = misc_register(&opd_kexec_misc);

	if (rc)
		return rc;
	pr_warn("OPD-KEXEC-I9: ready (%s, zero-flash-write EL1 loader)\n", OPD_KEXEC_GKI66_DEV);
	return 0;
}

static void __exit opd_kexec_gki66_exit(void)
{
	mutex_lock(&g_lock);
	opd_reset_locked();
	mutex_unlock(&g_lock);
	misc_deregister(&opd_kexec_misc);
	pr_warn("OPD-KEXEC-I9: unloaded cleanly\n");
}

module_init(opd_kexec_gki66_init);
module_exit(opd_kexec_gki66_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("OPD2409 Linux Port Project");
MODULE_DESCRIPTION("E347 zero-flash-write GKI 6.6.118 ARM64 EL1 mainline Linux loader");
