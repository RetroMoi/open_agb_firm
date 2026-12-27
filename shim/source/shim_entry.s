/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   ARM7 SWI trap entry for the RFU shim.
 *
 *   SWI imm8 < 0x80: BIOS call, forward directly to the BIOS SWI dispatcher
 *   (0x140) without touching caller registers, LR, SPSR or CPSR.
 *   SWI imm8 >= 0x80: trap site index (imm & 0x7F); save caller r0-r12 and
 *   emulate the original instruction from the site table via shimTrapC().
 */

.syntax unified
.cpu arm7tdmi
.fpu softvfp

.section .shim_header, "a", %progbits
.arm
.align 2
.global g_shimHeader
g_shimHeader:
	.word 0x5346414F    @ magic "OAFS"
	.word 1             @ version
	.word shimSwiTrap   @ handlerAddr
	.word 0x09F08000    @ siteTableAddr
	.word 0x0203E000    @ stateAddr
	.word 0             @ blobSize (filled from __blob_size by the build)
	.word 0, 0

.section .text.shim_entry, "ax", %progbits
.arm
.align 2
.global shimSwiTrap
.type shimSwiTrap, %function
shimSwiTrap:
	push {r0, r1}
	mrs  r1, spsr
	tst  r1, #0x20            @ caller Thumb?
	beq  .Larm
	bic  r0, lr, #1
	ldrh r0, [r0, #-2]
	and  r0, r0, #0xFF
	b    .Lcheck
.Larm:
	ldr  r0, [lr, #-4]
	mov  r0, r0, lsr #16
	and  r0, r0, #0xFF
.Lcheck:
	cmp  r0, #0x80
	bcs  .Ltrap
	pop  {r0, r1}
	ldr  pc, .Lbios_swi
.Ltrap:
	pop  {r0, r1}             @ restaura r0/r1 do chamador
	push {r0-r12, lr}         @ frame: [sp+0]=r0 .. [sp+48]=r12, [sp+52]=lr
	mov  r0, sp               @ arg0 = &frame
	mrs  r1, spsr             @ arg1 = caller CPSR
	bl   shimTrapC            @ C extrai o indice do site de LR/SPSR
	pop  {r0-r12, lr}
	movs pc, lr               @ return restoring caller CPSR/flags

.align 2
.Lbios_swi:
	.word 0x00000140
