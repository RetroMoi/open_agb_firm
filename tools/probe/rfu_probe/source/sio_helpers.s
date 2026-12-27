/*
 *   Thumb-mode SIO register access helpers (one trap site per helper).
 *   Keeping each literal load + load/store in straight-line code makes the
 *   static scanner find every access deterministically.
 */
.syntax unified
.cpu arm7tdmi
.fpu softvfp

.section .text.sio_helpers, "ax", %progbits
.thumb
.align 1

.thumb_func
.global rdSiocnt
.type rdSiocnt, %function
rdSiocnt:
	ldr  r0, =0x04000128
	ldrh r0, [r0, #0]
	bx   lr
	.align 1

.thumb_func
.global wrSiocnt
.type wrSiocnt, %function
wrSiocnt:
	ldr  r1, =0x04000128
	strh r0, [r1, #0]
	bx   lr
	.align 1

.thumb_func
.global rdSiodata32
.type rdSiodata32, %function
rdSiodata32:
	ldr  r0, =0x04000120
	ldr  r0, [r0, #0]
	bx   lr
	.align 1

.thumb_func
.global wrSiodata32
.type wrSiodata32, %function
wrSiodata32:
	ldr  r1, =0x04000120
	str  r0, [r1, #0]
	bx   lr
	.align 1

.thumb_func
.global rdRcnt
.type rdRcnt, %function
rdRcnt:
	ldr  r0, =0x04000134
	ldrh r0, [r0, #0]
	bx   lr
	.align 1

.thumb_func
.global wrRcnt
.type wrRcnt, %function
wrRcnt:
	ldr  r1, =0x04000134
	strh r0, [r1, #0]
	bx   lr

.section .rodata
.align 2
.pool
