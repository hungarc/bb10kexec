	.arm
	.global _start
	.section .text.start
_start:
	ldr sp, =0x00300000
	bl main_c
	.section .rodata
	.global kern_start, kern_end
	.balign 4
kern_start: .incbin "kernel.bin"
kern_end:
