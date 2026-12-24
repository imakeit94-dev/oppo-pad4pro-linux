// SPDX-License-Identifier: GPL-2.0-only
/* I9 only. The host harness supplies recording MMIO primitives. */
#ifdef __KERNEL__
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/kobject.h>
#include <linux/libfdt.h>
#include <linux/of_fdt.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include <linux/string.h>
#include <linux/init.h>
#endif
#include "opd-sdam2-trace.h"

static u8 shadow[6] = { 0xa9, 0, 0xff };
static void __iomem *channel;
static bool enabled;

static bool target_tree(const void *tree)
{
	int node;

	if (!tree || fdt_check_header(tree) || fdt_totalsize(tree) > (2U << 20))
		return false;
	node = fdt_path_offset(tree, "/soc@0/spmi@c400000");
	return node >= 0 &&
		(!fdt_node_check_compatible(tree, 0, "qcom,sm8750") ||
		 fdt_stringlist_search(tree, 0, "qcom,mainline-compatible", "qcom,sm8750") >= 0) &&
		!fdt_node_check_compatible(tree, node, "qcom,spmi-pmic-arb");
}

static bool complete_cmd(void __iomem *port, u32 cmd)
{
	int i;

	writel(cmd, port);
	for (i = 0; i < 100; i++) {
		u32 status = readl(port + 8);

		if (status & 1)
			return !(status & 14);
		udelay(1);
	}
	return false;
}

static bool open_sdam(const void *tree)
{
	void __iomem *core, *cfg = NULL, *obs = NULL, *port;
	unsigned int i, count, apid = 1024;

	if (!target_tree(tree))
		return false;
	core = ioremap(0x0c400000, 0x3000);
	if (!core)
		return false;
	if ((readl(core) >> 28) != 7)
		goto out;
	count = readl(core + 4) & 0x7ff;
	if (!count || count > 1024)
		goto out;
	cfg = ioremap(0x0c42d000, 0x4000);
	if (!cfg)
		goto out;
	for (i = 0; i < count; i++) {
		if (((readl(core + 0x2000 + 4*i) >> 8) & 0xfff) != 0x071 ||
		    (readl(cfg + 4*i) & 7))
			continue;
		if (apid != 1024)
			goto out;
		apid = i;
	}
	if (apid == 1024)
		goto out;
	obs = ioremap(0x0c440000, 0x80000);
	if (!obs)
		goto out;
	port = obs + 0x20 * apid; /* EE0 */
	if (!complete_cmd(port, (1U << 27) | (0x44 << 4)) ||
	    (readl(port + 0x18) & 0xff) != 4)
		goto out;
	channel = ioremap(0x0c500000, 0x400000);
	if (channel)
		channel += 0x1000 * apid;
out:
	if (obs)
		iounmap(obs);
	if (cfg)
		iounmap(cfg);
	iounmap(core);
	return channel != NULL;
}

static bool write_byte(unsigned int offset, u8 value)
{
	if (!enabled || offset < 0x70 || offset > 0x75)
		return false;
	writel(value, channel + 0x10);
	return complete_cmd(channel, offset << 4); /* EXT_WRITEL, BC=0 */
}

static void record_stage(u8 stage, u8 flags, u8 diag, bool tick)
{
	int i;
	u8 crc = 0x5a;

	if (stage > shadow[1])
		shadow[1] = stage;
	if (diag != 0xff)
		shadow[2] = diag;
	shadow[3] |= flags;
	if (tick && shadow[4] != 255)
		shadow[4]++;
	for (i = 0; i < 5; i++)
		crc ^= shadow[i];
	shadow[5] = crc;
	for (i = 0; enabled && i < 6; i++)
		if (!write_byte(0x70 + i, shadow[i]))
			enabled = false;
}

static int decode_stage(const char *s, size_t n)
{
	if (n == 1 && s[0] == 'T')
		return 0;
	if (n == 2 && s[0] >= '4' && s[0] <= '7' && s[1] == '0')
		return (s[0] - '0') << 4;
	return -1;
}

#ifdef __KERNEL__
static DEFINE_RAW_SPINLOCK(s9_lock);
static bool candidate;

static int __init s9_entry(void)
{
	candidate = target_tree(initial_boot_params);
	enabled = open_sdam(initial_boot_params);
	record_stage(0x10, 0, 0xff, false);
	return 0;
}
early_initcall(s9_entry);

/* core_initcall runs after the early ABL restore and before postcore. */
static int __init s9_restored(void)
{
	record_stage(0x20, 0, 0xff, false);
	return 0;
}
core_initcall(s9_restored);

void opd_s9_gate(unsigned int profile, bool aligned, u8 diag)
{
	record_stage(0x30, (profile & 7) | (aligned ? 8 : 0), diag, false);
}

void opd_s9_registered(void)
{
	record_stage(0x30, 16, 0xff, false);
}

/* Never delay emergency restart waiting for a writer on another CPU. */
void opd_s9_reset(void)
{
	unsigned long irq;

	if (raw_spin_trylock_irqsave(&s9_lock, irq)) {
		record_stage(0x70, 0, 0xff, false);
		raw_spin_unlock_irqrestore(&s9_lock, irq);
	}
}

static ssize_t stage_store(struct kobject *k, struct kobj_attribute *a,
			   const char *buf, size_t n)
{
	unsigned long irq;
	int stage = decode_stage(buf, n);

	if (stage < 0)
		return -EINVAL;
	raw_spin_lock_irqsave(&s9_lock, irq);
	record_stage(stage, stage == 0x40 ? 32 : 0, 0xff, !stage);
	raw_spin_unlock_irqrestore(&s9_lock, irq);
	return n;
}

static struct kobj_attribute stage_attr =
	__ATTR(opd_sdam2_stage, 0200, NULL, stage_store);

static int __init s9_late(void)
{
	pr_warn("OPD-S9 target=%s stage=%02x diag=%02x flags=%02x ticks=%02x crc=%02x\n",
		enabled ? "sdam" : candidate ? "disabled" : "host",
		shadow[1], shadow[2], shadow[3], shadow[4], shadow[5]);
	return sysfs_create_file(kernel_kobj, &stage_attr.attr);
}
late_initcall_sync(s9_late);
#endif
