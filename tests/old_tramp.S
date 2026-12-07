/* trampoline.S - ARMv7-A QNX -> Linux hand-off.
 *
 * Fully position independent: bb10_kexec.c memcpy()s [tramp_start, tramp_end)
 * to physical TRAMPOLINE_ADDR through a 1MB-aligned virtual mapping (VA_t) and
 * calls it in privileged mode (from a kernel idle hook) as:
 *     tramp_start(r0 = physical address of identity L1 table,
 *                 r1 = kernel entry (ZIMAGE_ADDR),
 *                 r2 = DTB physical address)
 *
 * The identity table maps BOTH VA_t and TRAMPOLINE_ADDR to the same physical
 * 1MB section, so after TTBR0 is switched we can keep executing at VA_t, then
 * branch to the physical alias, switch the MMU off and enter Linux.
 */
#include "config.h"

	.syntax unified
	.arch	armv7-a
	.arm
	.text
	.global	tramp_start
	.global	tramp_end

tramp_start:
	cpsid	if			@ mask IRQ/FIQ (async aborts too)
	mov	r6, r1			@ kernel entry
	mov	r8, r2			@ DTB
	mov	r12, r0			@ TTB phys (16KB aligned identity table)

	bl	flush_dcache		@ clean+invalidate D-cache (set/way) while still in QNX map

	mcr	p15, 0, r12, c2, c0, 0	@ TTBR0 = identity table
	dsb
	isb
	@ Relocate zImage from STAGING_ADDR (0x28000000) to ZIMAGE_ADDR (0x00008000) after MMU is off
	ldr	r4, =STAGING_ADDR
	ldr	r5, =ZIMAGE_ADDR
	ldr	r6, =0x00800000	@ 8MB safe copy size
reloc_loop:
	ldmia	r4!, {r7-r10}
	stmia	r5!, {r7-r10}
	subs	r6, r6, #16
	bgt	reloc_loop
	dsb
	isb
	mov	r0, #0

	mcr	p15, 0, r0, c2, c0, 2	@ TTBCR = 0 (TTBR0 only, 16KB table)
	dsb
	isb
	mvn	r0, #0
	mcr	p15, 0, r0, c3, c0, 0	@ DACR = all manager
	dsb
	isb
	mov	r0, #0
	mcr	p15, 0, r0, c8, c7, 0	@ TLBIALL
	mcr	p15, 0, r0, c7, c5, 6	@ BPIALL
	dsb
	isb

	@ jump to the physical (identity) alias of stage2
	adr	r0, stage2
	ldr	r1, =0x000FFFFF
	and	r0, r0, r1
	ldr	r1, =TRAMPOLINE_ADDR
	add	r0, r0, r1
	bx	r0

	.align	5
stage2:
	@ now executing at VA == PA (identity section)
	@ 1) D-cache off first (C bit), then flush what the disable left behind
	mrc	p15, 0, r0, c1, c0, 0	@ SCTLR
	bic	r0, r0, #0x4		@ C
	mcr	p15, 0, r0, c1, c0, 0
	dsb
	isb
	bl	flush_dcache		@ set/way ops still work with C=0
	@ 2) MMU off (M)
	mrc	p15, 0, r0, c1, c0, 0
	bic	r0, r0, #0x1		@ M
	mcr	p15, 0, r0, c1, c0, 0
	dsb
	isb
	@ 3) I-cache + branch predictor off (I, Z)
	mrc	p15, 0, r0, c1, c0, 0
	bic	r0, r0, #0x1800
	mcr	p15, 0, r0, c1, c0, 0
	dsb
	isb
	mov	r0, #0
	mcr	p15, 0, r0, c8, c7, 0	@ TLBIALL
	mcr	p15, 0, r0, c7, c5, 0	@ ICIALLU
	mcr	p15, 0, r0, c7, c5, 6	@ BPIALL
	dsb
	isb

	mov	r4, r6			@ kernel entry
	mov	r0, #0			@ r0 = 0
	mvn	r1, #0			@ r1 = 0xFFFFFFFF
	mov	r2, r8			@ r2 = DTB
	mov	r3, #0
	mov	pc, r4			@ -> ZIMAGE_ADDR

/* Standard ARMv7 clean+invalidate D-cache by set/way, all levels up to LoC.
 * Uses r0-r5, r7, r9-r11 only (r6, r8, r12 hold our arguments). */
flush_dcache:
	dmb
	mrc	p15, 1, r0, c0, c0, 1	@ CLIDR
	ands	r3, r0, #0x7000000
	mov	r3, r3, lsr #23		@ LoC * 2
	beq	fd_done
	mov	r10, #0			@ cache level * 2
fd_loop1:
	add	r2, r10, r10, lsr #1
	mov	r1, r0, lsr r2
	and	r1, r1, #7
	cmp	r1, #2
	blt	fd_skip			@ no data cache at this level
	mcr	p15, 2, r10, c0, c0, 0	@ CSSELR
	isb
	mrc	p15, 1, r1, c0, c0, 0	@ CCSIDR
	and	r2, r1, #7
	add	r2, r2, #4		@ log2(line bytes)
	movw	r4, #0x3ff
	ands	r4, r4, r1, lsr #3	@ max way
	clz	r5, r4			@ way field shift
	movw	r7, #0x7fff
	ands	r7, r7, r1, lsr #13	@ max set
fd_loop2:
	mov	r9, r4
fd_loop3:
	orr	r11, r10, r9, lsl r5
	orr	r11, r11, r7, lsl r2
	mcr	p15, 0, r11, c7, c14, 2	@ DCCISW
	subs	r9, r9, #1
	bge	fd_loop3
	subs	r7, r7, #1
	bge	fd_loop2
fd_skip:
	add	r10, r10, #2
	cmp	r3, r10
	bgt	fd_loop1
fd_done:
	mov	r10, #0
	mcr	p15, 2, r10, c0, c0, 0
	dsb
	isb
	bx	lr

	.ltorg
tramp_end:
