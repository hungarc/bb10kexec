@ fake "Linux" linked at 0x8000: verifies the hand-off contract and prints PASS/FAIL on PL011
	.arm
	.global _start
_start:
	mov	r4, r0
	mov	r5, r1
	mov	r6, r2
	mrc	p15, 0, r7, c1, c0, 0
	ldr	r8, =0x10009000
	mov	r9, #0			@ fail mask
	cmp	r4, #0
	orrne	r9, r9, #1
	cmn	r5, #1
	orrne	r9, r9, #2
	ldr	r0, =0x01E00000
	cmp	r6, r0
	orrne	r9, r9, #4
	tst	r7, #0x1		@ MMU must be off
	orrne	r9, r9, #8
	tst	r7, #0x4		@ D-cache must be off
	orrne	r9, r9, #16
	ldr	r0, [r6]
	ldr	r1, =0xD00DFEED
	cmp	r0, r1
	orrne	r9, r9, #32
	ldr	r0, =0x02000000
	ldr	r1, [r0]
	ldr	r2, =0x52414D44		@ "RAMD"
	cmp	r1, r2
	orrne	r9, r9, #64
	ldr	r0, =(0x00008000 + IMG - 4)
	ldr	r1, [r0]
	ldr	r2, =0xCAFEF00D
	cmp	r1, r2
	orrne	r9, r9, #128
	ldr	r0, =(0x02000000 + RDSZ - 4)
	ldr	r1, [r0]
	ldr	r2, =0xBADC0DE5
	cmp	r1, r2
	orrne	r9, r9, #256
	cmp	r9, #0
	adreq	r0, pass
	adrne	r0, fail
1:	ldrb	r1, [r0], #1
	cmp	r1, #0
	beq	2f
	str	r1, [r8]
	b	1b
2:	add	r9, r9, #'0'		@ crude: print mask low digit as char
	str	r9, [r8]
	mov	r1, #10
	str	r1, [r8]
3:	wfi
	b	3b
pass:	.asciz "KERNEL-ENTRY PASS mask="
fail:	.asciz "KERNEL-ENTRY FAIL mask="
	.ltorg
	.org IMG - 4
	.word 0xCAFEF00D
