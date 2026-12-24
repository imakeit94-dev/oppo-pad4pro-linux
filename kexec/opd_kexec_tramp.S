/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * E347 standalone 4 KiB bare-metal ARM64 EL1 kexec trampoline.
 *
 * Strictly position-independent, zero relocations, zero stack usage.
 * Entered via 3-level 39-bit TTBR0 identity map at physical tramp_pa
 * with x0 = tramp_pa + OPD_KEXEC_TRAMP_ARGS_OFF.
 *
 * Sequence:
 *   1. BTI jc landing pad + mask DAIF.
 *   2. Disable EL1 MMU (M), C, I, PAC (EnIA/B, EnDA/B), BTI (BT0/1) in SCTLR_EL1;
 *      invalidate TLB & I-cache (exact sequence verified live on SM8750P in E346c).
 *   3. Verify args->magic == "OPD1KX66".
 *   4. Walk linked order-0 descriptor pages (first_desc_pa) and copy every 4 KiB
 *      page from src_pa -> dst_pa directly in physical RAM (MMU=OFF).
 *   5. Flush DSB + IC IALLU + ISB so copied kernel Image & DTB are instruction-coherent.
 *   6. When vm_mode == 0 (SM8750P real hardware): verify SPMI v7 + SDAM2[0x44]==0x04
 *      and write Stage-B breadcrumb 0xA9, 0xE2, 0x04, 0x10, apid&0xff, crc to
 *      PMK8550 SDAM2[0x70..0x75] right before handing off to mainline Linux.
 *   7. Enter mainline ARM64 Linux Image per Documentation/arch/arm64/booting.rst:
 *        x0 = dest_dtb_pa, x1 = 0, x2 = 0, x3 = 0, br dest_img_pa.
 */

#include "opd_kexec_gki66_uapi.h"

	.section .rodata, "a"
	.balign 8
	.globl opd_kexec_tramp_start
	.globl opd_kexec_tramp_end

opd_kexec_tramp_start:
	hint	#38			/* bti jc */
	msr	daifset, #0xf
	mov	x19, x0			/* x19 = args_pa */

	/* Disable EL1 M(0), C(2), I(12), EnDB(13), EnDA(27), EnIB(30), EnIA(31), BT0(35), BT1(36) */
	mrs	x10, sctlr_el1
	movz	x11, #0x3005
	movk	x11, #0xc800, lsl #16
	movk	x11, #0x0018, lsl #32
	bic	x10, x10, x11
	msr	sctlr_el1, x10
	isb
	tlbi	vmalle1
	dsb	nsh
	isb
	ic	iallu
	dsb	nsh
	isb

	/* Live EL & MMU-off check -> x20 = ((EL & 3) << 4) | (M & 1) == 0x10 */
	mrs	x11, CurrentEL
	ubfx	x11, x11, #2, #2
	mrs	x12, sctlr_el1
	and	x12, x12, #1
	orr	x20, x12, x11, lsl #4

	/* Verify args->magic == 0x4f5044314b583636 */
	ldr	x10, [x19, #0x00]
	movz	x11, #0x3636
	movk	x11, #0x4b58, lsl #16
	movk	x11, #0x4431, lsl #32
	movk	x11, #0x4f50, lsl #48
	cmp	x10, x11
	b.ne	.Lfallback_reset

	/* Stage-B1 breadcrumb 0xD2: MMU=OFF inside trampoline, BEFORE dc civac / copy */
	movz	w0, #0xd2
	bl	.Lwrite_sdam2

	/*
	 * If first_desc_pa == 0 (in-place zero-copy mode), Image & DTB are already
	 * contiguous, Stage-2 owned by HLOS, and cleaned to PoC in opd_restart_cb().
	 * Skip touching any unowned RAM and proceed straight to I-cache flush + readback!
	 */
	ldr	x21, [x19, #0x08]	/* first_desc_pa */
	cbz	x21, .Lcopy_done

	/*
	 * Clean & invalidate destination ranges [dest_img_pa, +img_footprint)
	 * and [dest_dtb_pa, +dtb_span) to PoC while M=0, C=0 BEFORE copying.
	 * Eliminates any stale/dirty Android L1/L2/L3 cache lines before
	 * mainline Linux enables SCTLR_EL1.M=1, C=1.
	 */
	mrs	x14, ctr_el0
	ubfm	x14, x14, #16, #19
	mov	x15, #4
	lsl	x14, x15, x14		/* x14 = DminLine bytes */

	ldr	x10, [x19, #0x10]	/* dest_img_pa */
	ldr	x11, [x19, #0x50]	/* img_footprint */
	add	x11, x10, x11
.Lclean_img:
	cmp	x10, x11
	b.hs	.Lclean_img_done
	dc	civac, x10
	add	x10, x10, x14
	b	.Lclean_img
.Lclean_img_done:

	ldr	x10, [x19, #0x18]	/* dest_dtb_pa */
	ldr	x11, [x19, #0x58]	/* dtb_span */
	add	x11, x10, x11
.Lclean_dtb:
	cmp	x10, x11
	b.hs	.Lclean_dtb_done
	dc	civac, x10
	add	x10, x10, x14
	b	.Lclean_dtb
.Lclean_dtb_done:
	dsb	sy

	/* Walk linked order-0 descriptor pages and copy 4096 B per entry */
	ldr	x21, [x19, #0x08]	/* first_desc_pa */
.Ldesc_page_loop:
	cbz	x21, .Lcopy_done
	ldr	x22, [x21, #0x00]	/* next_pa */
	ldr	x23, [x21, #0x08]	/* count */
	add	x24, x21, #0x10		/* entries[] cursor */
.Lentry_loop:
	cbz	x23, .Lnext_desc_page
	ldr	x10, [x24], #8		/* src_pa */
	ldr	x11, [x24], #8		/* dst_pa */
	mov	x12, #512		/* 512 * 8 = 4096 bytes */
.Lword_copy:
	ldr	x13, [x10], #8
	str	x13, [x11], #8
	subs	x12, x12, #1
	b.ne	.Lword_copy
	subs	x23, x23, #1
	b.ne	.Lentry_loop
.Lnext_desc_page:
	mov	x21, x22
	b	.Ldesc_page_loop

.Lcopy_done:
	dsb	sy
	ic	iallu
	dsb	sy
	isb

	/* Post-copy readback check: Image ARM64 magic ("ARMd" @ +0x38) & DTB FDT magic (0xd00dfeed) */
	ldr	x10, [x19, #0x10]	/* dest_img_pa */
	ldr	w11, [x10, #0x38]
	movz	w12, #0x5241
	movk	w12, #0x644d, lsl #16	/* "ARMd" little-endian */
	cmp	w11, w12
	b.ne	.Lreadback_fail

	ldr	x10, [x19, #0x18]	/* dest_dtb_pa */
	ldr	w11, [x10, #0x00]
	movz	w12, #0x0dd0
	movk	w12, #0xedfe, lsl #16	/* 0xd00dfeed big-endian */
	cmp	w11, w12
	b.ne	.Lreadback_fail

	/* Stage-B2 breadcrumb 0xE2: copy + readback verified, jumping to Linux Image! */
	movz	w0, #0xe2
	bl	.Lwrite_sdam2

.Ljump_kernel:
	ldr	x0, [x19, #0x18]	/* x0 = dest_dtb_pa */
	mov	x1, xzr
	mov	x2, xzr
	mov	x3, xzr
	ldr	x4, [x19, #0x10]	/* x4 = dest_img_pa */
	dsb	sy
	isb
	br	x4

.Lreadback_fail:
	movz	w0, #0xe1
	bl	.Lwrite_sdam2

.Lfallback_reset:
	movz	w0, #0x0009
	movk	w0, #0x8400, lsl #16	/* PSCI_0_2_FN_SYSTEM_RESET */
	mov	x1, xzr
	mov	x2, xzr
	mov	x3, xzr
	smc	#0
	wfe
	b	.Lfallback_reset

/*
 * Helper: write 6-byte breadcrumb {0xA9, w0(stage), 0x04, x20(el_mmu), args->nonce, crc}
 * to SM8750P PMK8550 SDAM2[0x70..0x75] when vm_mode == 0.
 * Zero stack usage, zero relocations. Preserves x19 (args_pa), x20 (el_mmu), x30 (LR).
 */
.Lwrite_sdam2:
	ldr	x10, [x19, #0x20]	/* vm_mode */
	cbnz	x10, .Lsdam_ret
	mov	w27, w0

	ldr	x21, [x19, #0x30]	/* core_pa */
	cbz	x21, .Lsdam_ret
	ldr	w13, [x21]
	lsr	w13, w13, #28
	cmp	w13, #7
	b.ne	.Lsdam_ret

	ldr	x22, [x19, #0x38]	/* obs_port_pa */
	cbz	x22, .Lsdam_ret
	movz	w14, #0x0440
	movk	w14, #0x0800, lsl #16	/* EXT_READL 0x44 */
	str	w14, [x22, #0x00]
	dsb	sy
	movz	w15, #0x0d40
	movk	w15, #0x0003, lsl #16
.Lpoll_obs:
	ldr	w13, [x22, #0x08]
	tbnz	w13, #0, .Lobs_done
	subs	w15, w15, #1
	b.ne	.Lpoll_obs
	b	.Lsdam_ret
.Lobs_done:
	tst	w13, #0x0e
	b.ne	.Lsdam_ret
	ldr	w23, [x22, #0x18]
	and	w23, w23, #0xff
	ldr	x10, [x19, #0x48]
	and	w10, w10, #0xff
	cmp	w23, w10
	b.ne	.Lsdam_ret

	/* Pack 6-byte breadcrumb: 0xA9, stage(w27), 0x04(w23), el_mmu(w20), nonce, crc */
	movz	w10, #0xa9
	and	w11, w27, #0xff
	and	w12, w23, #0xff
	and	w13, w20, #0xff
	ldr	x14, [x19, #0x60]	/* args->nonce */
	and	w14, w14, #0xff
	movz	w15, #0x5a
	eor	w15, w15, w10
	eor	w15, w15, w11
	eor	w15, w15, w12
	eor	w15, w15, w13
	eor	w15, w15, w14
	and	w15, w15, #0xff

	mov	x24, x10
	orr	x24, x24, x11, lsl #8
	orr	x24, x24, x12, lsl #16
	orr	x24, x24, x13, lsl #24
	orr	x24, x24, x14, lsl #32
	orr	x24, x24, x15, lsl #40

	ldr	x25, [x19, #0x40]	/* rw_port_pa */
	cbz	x25, .Lsdam_ret
	mov	w26, #0
.Lwrite_loop:
	lsl	w10, w26, #3
	lsr	x11, x24, x10
	and	w11, w11, #0xff
	str	w11, [x25, #0x10]
	dsb	sy
	add	w12, w26, #0x70
	lsl	w12, w12, #4
	str	w12, [x25, #0x00]
	dsb	sy
	movz	w15, #0x0d40
	movk	w15, #0x0003, lsl #16
.Lpoll_rw:
	ldr	w13, [x25, #0x08]
	tbnz	w13, #0, .Lrw_done
	subs	w15, w15, #1
	b.ne	.Lpoll_rw
	b	.Lsdam_ret
.Lrw_done:
	tst	w13, #0x0e
	b.ne	.Lsdam_ret
	add	w26, w26, #1
	cmp	w26, #6
	b.lo	.Lwrite_loop
	dsb	sy
.Lsdam_ret:
	ret

opd_kexec_tramp_end:
