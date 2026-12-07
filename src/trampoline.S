/* trampoline.S - ARMv7-A QNX -> Linux hand-off (v2).
 *
 * bb10_kexec.c memcpy()s [tramp_start, tramp_end) to physical TRAMPOLINE_ADDR
 * through a 1MB-aligned VA (VA_t) and calls it in privileged mode from a QNX
 * idle hook as tramp_start(r0 = phys of identity L1 table, r1 = kernel entry,
 * r2 = DTB phys). The reloc table {src,dst,len}* lives at RELOC_TBL_ADDR.
 *
 * Order matters (v1 bugs fixed):
 *   - the identity L1 table only maps the trampoline's 1MB section, so NOTHING
 *     but the trampoline may be touched while the MMU is on after the TTBR0
 *     switch: STAGING_ADDR is deliberately NOT mapped;
 *   - staging -> final copy is done with MMU, D-cache and I-cache all OFF, so
 *     it is physical, uncached, and cannot be hit by stale QNX cache lines;
 *   - r6 (kernel entry) / r8 (dtb) / r12 (ttb) are never used as scratch;
 *   - cpsid aif + explicit SVC mode before the first `bl` (banked lr).
 */
#include "config.h"

	.syntax unified
	.arch	armv7-a
	.arm
	.text
	.global	tramp_start
	.global	tramp_end

tramp_start:
	msr	cpsr_c, #0xD3		@ SVC mode, IRQ+FIQ+async-abort masked
	mov	r6, r1			@ kernel entry (kept)
	mov	r8, r2			@ DTB          (kept)
	mov	r12, r0			@ TTB phys     (kept)

	bl	flush_dcache		@ clean+inv D-cache while still on QNX's map

	mcr	p15, 0, r12, c2, c0, 0	@ TTBR0 = identity table (2 sections only)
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
	@ executing at VA == PA inside the identity section
	mrc	p15, 0, r0, c1, c0, 0	@ SCTLR
	bic	r0, r0, #0x4		@ C off
	mcr	p15, 0, r0, c1, c0, 0
	dsb
	isb
	bl	flush_dcache		@ set/way ops still work with C=0
	mrc	p15, 0, r0, c1, c0, 0
	bic	r0, r0, #0x1		@ M off
	mcr	p15, 0, r0, c1, c0, 0
	dsb
	isb
	mrc	p15, 0, r0, c1, c0, 0
	bic	r0, r0, #0x1800		@ I, Z off
	mcr	p15, 0, r0, c1, c0, 0
	dsb
	isb
	@ MMU off: clear V/A/EE/TRE/AFE too (only legal with M=0)
	mrc	p15, 0, r0, c1, c0, 0
	ldr	r1, =0x32002002		@ AFE(29) TRE(28) EE(25) V(13) A(1)
	bic	r0, r0, r1
	mcr	p15, 0, r0, c1, c0, 0
	dsb
	isb
	mov	r0, #0
	mcr	p15, 0, r0, c8, c7, 0	@ TLBIALL
	mcr	p15, 0, r0, c7, c5, 0	@ ICIALLU
	mcr	p15, 0, r0, c7, c5, 6	@ BPIALL
	dsb
	isb

	@ ---- quiesce GIC distributor (physical, MMU off) ----
	ldr	r0, =GICD_BASE
	mov	r1, #0
	str	r1, [r0]
	dsb

	@ ---- relocate staging -> final layout (physical, uncached) ----
	ldr	r4, =RELOC_TBL_ADDR
reloc_next:
	ldmia	r4!, {r5, r7, r9}	@ src, dst, len (len multiple of 16)
	cmp	r9, #0
	beq	reloc_done
reloc_loop:				@ 16 bytes / iteration
	ldmia	r5!, {r0-r3}
	stmia	r7!, {r0-r3}
	subs	r9, r9, #16
	bne	reloc_loop
	b	reloc_next
reloc_done:
	dsb
	mov	r0, #0
	mcr	p15, 0, r0, c7, c5, 0	@ ICIALLU (kernel text just written)
	mcr	p15, 0, r0, c7, c5, 6	@ BPIALL
	dsb
	isb

	mov	r4, r6			@ kernel entry
	mov	r0, #0			@ r0 = 0
	mvn	r1, #0			@ r1 = 0xFFFFFFFF (DT boot, no machine id)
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
