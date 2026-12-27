/*
 *   ARM-mode helpers that access SIO registers (exercises ARM SWI sites).
 */
.syntax unified
.cpu arm7tdmi
.fpu softvfp

.section .text.arm_helpers, "ax", %progbits
.arm
.align 2
.global armReadSiodata
.type armReadSiodata, %function
armReadSiodata:
	ldr  r0, =0x04000120
	ldr  r0, [r0]
	bx   lr

.align 2
.global armWriteSiodata
.type armWriteSiodata, %function
armWriteSiodata:
	ldr  r1, =0x04000120
	str  r0, [r1]
	bx   lr

.align 2
.global armReadSiocnt
.type armReadSiocnt, %function
armReadSiocnt:
	ldr  r0, =0x04000128
	ldrh r0, [r0]
	bx   lr

.section .rodata
.align 2
.pool
