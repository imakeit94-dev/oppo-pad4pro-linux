/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _OPD_KEXEC_GKI66_UAPI_H
#define _OPD_KEXEC_GKI66_UAPI_H

#ifndef __ASSEMBLY__
#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/ioctl.h>
#else
#include <stdint.h>
#include <sys/ioctl.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#endif
#endif

#define OPD_KEXEC_GKI66_DEV       "/dev/opd_kexec_i9"
#define OPD_KEXEC_GKI66_MAGIC     0x4f5044314b583636ULL /* "OPD1KX66" */
#define OPD_KEXEC_TRAMP_ARGS_OFF  0x800U
#define OPD_KEXEC_TRAMP_MAX_CODE  0x700U

#define OPD_KEXEC_MAX_IMG_BYTES   (48ULL << 20) /* 48 MiB: covers I9, U12, U13 & future initrd */
#define OPD_KEXEC_MAX_DTB_BYTES   (2ULL << 20)  /* 2 MiB */
#define OPD_KEXEC_DESC_PER_PAGE   255U          /* 16 + 255*16 = 4096 bytes exactly */

/* SM8750P spmi-0 (c42d000.qcom,spmi) verified on live OPD2409 DT */
#define OPD_SM8750_SPMI_CORE_PA   0x0c400000ULL
#define OPD_SM8750_SPMI_CNFG_PA   0x0c42d000ULL
#define OPD_SM8750_SPMI_OBSRVR_PA 0x0c440000ULL
#define OPD_SM8750_SPMI_CHNLS_PA  0x0c500000ULL
#define OPD_SM8750_SDAM2_PPID     0x071U
#define OPD_SM8750_SDAM2_HDR_OFF  0x44U
#define OPD_SM8750_SDAM2_HDR_VAL  0x04U

/* SM8750P GICv3 redistributor bank (verified on live OPD2409 DT: 0x16080000, size 0x200000, stride 0x40000) */
#define OPD_SM8750_GICR_BASE_PA   0x16080000ULL
#define OPD_SM8750_GICR_SIZE      0x00200000ULL
#define OPD_SM8750_GICR_STRIDE    0x00040000ULL
#define OPD_SM8750_GICR_MAX_CPUS  8U
#define OPD_KEXEC_MAX_LPI_RANGES      16U
#define OPD_KEXEC_MAX_MEM_BANKS       16U
#define OPD_KEXEC_MAX_IMG_BLOCKS      24U   /* 24 * 4 MiB = 96 MiB max contiguous footprint */
#define OPD_KEXEC_MAX_HARVEST_EXTENTS 112U  /* <= 112 merged /memory extents (< INIT_MEMBLOCK_REGIONS=128) */
#define OPD_KEXEC_MAX_HARVEST_BLOCKS  6144U /* up to 6144 blocks (4 MiB + 2 MiB pass, >= 12 GiB cap) */

#ifndef __ASSEMBLY__
struct opd_kexec_mem_range {
	u64 base;
	u64 size;
};

struct opd_kexec_gicr_lpi_info {
	u32 count;             /* unique (base, size) LPI prop/pend tables to /memreserve/ */
	u32 lpis_enabled_mask; /* bitmask of CPUs 0..7 with GICR_CTLR.EnableLPIs == 1 */
	u32 lpi_id_bits;       /* (GICR_PROPBASER & 0x1f) + 1 */
	u32 reserved;
	struct opd_kexec_mem_range ranges[OPD_KEXEC_MAX_LPI_RANGES];
};

struct opd_kexec_harvest_req {
	u32 max_blocks;            /* IN: max 4 MiB blocks to harvest (0 = default 2048) */
	u32 min_low4g_blocks;      /* IN: target < 4 GiB 4 MiB blocks via alloc_contig_range */
	u32 allowed_bank_count;    /* IN: clean /proc/iomem banks from input DTB */
	u32 vm_mode;               /* IN: 1=VM mode (skip SM8750 GICR LPI probe) */
	struct opd_kexec_mem_range allowed_banks[OPD_KEXEC_MAX_MEM_BANKS];
	u32 out_extent_count;      /* OUT: merged contiguous (base, size) extents <= 64 */
	u32 out_low4g_blocks;      /* OUT: kept 4 MiB blocks < 4 GiB */
	u32 out_high_blocks;       /* OUT: kept 4 MiB blocks >= 4 GiB */
	u32 out_dropped_blocks;    /* OUT: blocks freed (excess extents) */
	u64 out_read_proof;        /* OUT: XOR checksum across every 4 KiB page read at EL1 */
	struct opd_kexec_mem_range out_extents[OPD_KEXEC_MAX_HARVEST_EXTENTS];
};

/* V2 extends only the trailing array. V1 keeps its original wire size. */
#define OPD_KEXEC_MAX_HARVEST_EXTENTS_V2 192U
struct opd_kexec_harvest_req_v2 {
	u32 max_blocks;            /* IN: max 4 MiB blocks to harvest (0 = default 2048) */
	u32 min_low4g_blocks;      /* IN: target < 4 GiB 4 MiB blocks via alloc_contig_range */
	u32 allowed_bank_count;    /* IN: clean /proc/iomem banks from input DTB */
	u32 vm_mode;               /* IN: 1=VM mode (skip SM8750 GICR LPI probe) */
	struct opd_kexec_mem_range allowed_banks[OPD_KEXEC_MAX_MEM_BANKS];
	u32 out_extent_count;      /* OUT: merged contiguous (base, size) extents */
	u32 out_low4g_blocks;      /* OUT: kept 4 MiB blocks < 4 GiB */
	u32 out_high_blocks;       /* OUT: kept 4 MiB blocks >= 4 GiB */
	u32 out_dropped_blocks;    /* OUT: blocks freed (excess extents) */
	u64 out_read_proof;        /* OUT: XOR checksum across every 4 KiB page read at EL1 */
	struct opd_kexec_mem_range out_extents[OPD_KEXEC_MAX_HARVEST_EXTENTS_V2];
};

/* V3 shares the input prefix. Addresses, lengths and totals use 2 MiB units. */
#ifndef __KERNEL__
typedef uint16_t u16;
#endif
#define OPD_KEXEC_MAX_HARVEST_EXTENTS_V3 512U
struct opd_kexec_mem_range_2m {
	u16 start_2m;
	u16 len_2m;
};

struct opd_kexec_harvest_req_v3 {
	u32 max_blocks;          /* IN: 4 MiB, unchanged */
	u32 min_low4g_blocks;    /* IN: 4 MiB, unchanged */
	u32 allowed_bank_count;
	u32 vm_mode;
	struct opd_kexec_mem_range allowed_banks[OPD_KEXEC_MAX_MEM_BANKS];
	u32 out_extent_count;
	u32 out_low4g_2m;
	u32 out_high_2m;
	u32 out_dropped_2m;
	u64 out_read_proof;
	struct opd_kexec_mem_range_2m out_extents[OPD_KEXEC_MAX_HARVEST_EXTENTS_V3];
};

struct opd_kexec_stage_req {
	u64 img_uaddr;
	u64 img_size;
	u64 dtb_uaddr;
	u64 dtb_size;
	u64 dest_img_pa;   /* 0 = auto-allocate in-place contiguous 4 MiB run (zero-copy!) */
	u64 dest_dtb_pa;   /* 0 = auto-allocate in-place contiguous block (zero-copy!) */
	u64 img_footprint;
	u32 arm_on_reboot;
	u32 vm_mode;
	u32 nonce;
	u32 mem_bank_count;
	struct opd_kexec_mem_range mem_banks[OPD_KEXEC_MAX_MEM_BANKS];
	u64 out_dest_img_pa;
	u64 out_dest_dtb_pa;
};

struct opd_kexec_desc_entry {
	u64 src_pa;
	u64 dst_pa;
};

struct opd_kexec_desc_page {
	u64 next_pa;
	u64 count;
	struct opd_kexec_desc_entry entries[OPD_KEXEC_DESC_PER_PAGE];
};

struct opd_kexec_tramp_args {
	u64 magic;         /* +0x00 */
	u64 first_desc_pa; /* +0x08: 0 = in-place zero-copy mode */
	u64 dest_img_pa;   /* +0x10 */
	u64 dest_dtb_pa;   /* +0x18 */
	u64 vm_mode;       /* +0x20: 0=real SM8750P with SDAM2 0xD2/0xE1/0xE2 breadcrumbs, 1=host VM */
	u64 apid;          /* +0x28 */
	u64 core_pa;       /* +0x30 */
	u64 obs_port_pa;   /* +0x38 */
	u64 rw_port_pa;    /* +0x40 */
	u64 expected_hdr;  /* +0x48 */
	u64 img_footprint; /* +0x50 */
	u64 dtb_span;      /* +0x58 */
	u64 nonce;         /* +0x60: per-attempt non-zero breadcrumb nonce */
};

#define OPD_KEXEC_IOC_MAGIC        'K'
#define OPD_KEXEC_IOC_STAGE        _IOWR(OPD_KEXEC_IOC_MAGIC, 1, struct opd_kexec_stage_req)
#define OPD_KEXEC_IOC_UNARM        _IO(OPD_KEXEC_IOC_MAGIC, 2)
#define OPD_KEXEC_IOC_GET_GICR_LPI _IOR(OPD_KEXEC_IOC_MAGIC, 3, struct opd_kexec_gicr_lpi_info)
#define OPD_KEXEC_IOC_HARVEST_RAM  _IOWR(OPD_KEXEC_IOC_MAGIC, 4, struct opd_kexec_harvest_req)
#define OPD_KEXEC_IOC_HARVEST_RAM_V2 _IOWR(OPD_KEXEC_IOC_MAGIC, 5, struct opd_kexec_harvest_req_v2)
#define OPD_KEXEC_IOC_HARVEST_RAM_V3 _IOWR(OPD_KEXEC_IOC_MAGIC, 6, struct opd_kexec_harvest_req_v3)

#ifdef __KERNEL__
extern const u8 opd_kexec_tramp_start[];
extern const u8 opd_kexec_tramp_end[];
#endif
#endif

#endif /* _OPD_KEXEC_GKI66_UAPI_H */
