/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   ARM7 SWI trap + IRQ entry for the RFU shim.
 *
 *   SWI imm8 < 0x80: BIOS call, forward directly to the BIOS SWI dispatcher
 *   (0x140) without touching caller registers, LR, SPSR or CPSR.
 *   SWI imm8 >= 0x80: trap site (imm & 0x7F); save caller r0-r12 and LR and
 *   emulate the original instruction from the site table via shimTrapC().
 *
 *   IRQ (slot 0x18 points here): call shimIrqC(); return 0 = forward to the
 *   BIOS IRQ dispatcher (0x128, IF intact); return 1 = swallow the tick.
 *
 *   Stacking: GBA BIOS stacks are very small and adjacent:
 *     sp_sys = 0x03007F00 (grows down), sp_irq = 0x03007FA0 (160 B, grows
 *     down), sp_svc = 0x03007FE0 (64 B, grows down to 0x03007FA0).
 *   Traps may run inside a game IRQ handler, whose saved frames (BIOS
 *   0x03007F88..0x03007F9F + dispatcher 0x03007F7C..0x03007F87) occupy the
 *   IRQ stack. Therefore:
 *     - SWI trap: only the 56-byte caller register frame is pushed on
 *       sp_svc (0x03007FA8..0x03007FDF, safely above 0x03007FA0);
 *     - IRQ entry: only the 52-byte caller frame is pushed on sp_irq
 *       (0x03007F6C..0x03007F9F, safely above 0x03007F00, and no other IRQ
 *       frame is active because this handler is reached straight from the
 *       hardware vector);
 *     - all C code runs on the dedicated shim stack in EWRAM
 *       (SHIM_STACK_BASE..SHIM_STACK_TOP, see shim_config.h).
 *   r4 holds the original stack pointer across the C call (callee-saved by
 *   the AAPCS and already saved in the pushed frame).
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
	mrs  r1, cpsr
	and  r1, r1, #0x1F
	cmp  r1, #0x12            @ IRQ mode? (slot 0x18 aponta para ca tambem)
	beq  .Lirq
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
	mov  r4, sp               @ saved old sp (r4 is callee-saved by C)
	mov  r0, sp               @ arg0 = &frame (lives on the SVC stack)
	ldr  sp, .Lshim_stack_top @ C runs on the dedicated EWRAM shim stack
	mrs  r1, spsr             @ arg1 = caller CPSR
	bl   shimTrapC            @ C extracts the site index from LR/SPSR
	mov  sp, r4               @ back to the frame on sp_svc
	pop  {r0-r12, lr}
	movs pc, lr               @ return restoring caller CPSR/flags

@ ---------------------------------------------------------------------------
@ Entrada de IRQ (modo IRQ): chama shimIrqC(); retorno 0 = encaminhar para o
@ dispatcher de IRQ da BIOS (0x128, IF intacto); 1 = engolir e retornar.
@ ---------------------------------------------------------------------------
.Lirq:
	push {r2-r12, lr}         @ 44 B on sp_irq (0x03007F6C..0x03007F9F)
	mov  r4, sp               @ saved old sp (r4 is callee-saved by C)
	ldr  sp, .Lshim_stack_top @ C runs on the dedicated EWRAM shim stack
	bl   shimIrqC
	mov  sp, r4               @ back to sp_irq
	cmp  r0, #0
	pop  {r2-r12, lr}
	pop  {r0, r1}             @ POP nao altera flags
	beq  .Lirq_forward
	subs pc, lr, #4           @ retorno de IRQ (SPSR_irq -> CPSR)
.Lirq_forward:
	ldr  pc, .Lbios_irq

.align 2
.Lbios_swi:
	.word 0x00000140
.Lbios_irq:
	.word 0x00000128
.Lshim_stack_top:
	.word 0x02040000          @ SHIM_STACK_TOP (must match shim_config.h)
