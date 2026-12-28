/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   ARM7 SWI trap + IRQ entry for the RFU shim.
 *
 *   SWI imm8 < 0x80: BIOS call, forward directly to the BIOS SWI dispatcher
 *   (0x140) without touching caller registers, LR, SPSR or CPSR.
 *   SWI imm8 >= 0x80: trap site (imm & 0x7F); save the caller register frame
 *   on the dedicated shim stack and emulate the original instruction from the
 *   site table via shimTrapC().
 *
 *   IRQ (slot 0x18 points here): call shimIrqC() with the caller registers
 *   saved on the dedicated shim stack; return 0 = forward to the BIOS IRQ
 *   dispatcher (0x128, IF intact); return 1 = swallow the tick.
 *
 *   Stacks: GBA BIOS stacks are tiny and adjacent:
 *     sp_sys = 0x03007F00 (grows down), sp_irq = 0x03007FA0 (160 B, grows
 *     down), sp_svc = 0x03007FE0 (64 B, grows down to 0x03007FA0).
 *   The real BIOS SWI dispatcher (0x140) stays in SYSTEM mode while the SWI
 *   handler runs and keeps a 16-byte frame on sp_svc (0x03007FD0..0x03007FDF
 *   for IntrWait/VBlankIntrWait, which can wait there for many frames). The
 *   BIOS IRQ dispatcher (0x128) pushes 6 words (24 B) on sp_irq
 *   (0x03007F88..0x03007F9F) around the user IRQ handler. An IRQ can happen
 *   while a BIOS SWI is active, and its user handler executes trapped SIO
 *   instructions (SWI traps): the trap frame must NOT be placed on sp_svc
 *   (56 B below 0x03007FD0 would reach 0x03007F98 and overwrite the BIOS IRQ
 *   frame's saved r12/lr, corrupting the IRQ return). The IRQ entry must not
 *   eat into the 160-byte IRQ stack either (games may nest IRQs). Therefore:
 *     - the first instruction of both paths only pushes 8 bytes (r0, r1) on
 *       the current exception stack; 8 B always fit in sp_svc above the BIOS
 *       SWI frame (64 - 16 - 8 = 40 B free) and in sp_irq;
 *     - all remaining caller registers (r2-r12, lr) and the full trap frame
 *       are saved on the dedicated shim stack in EWRAM
 *       (SHIM_STACK_BASE..SHIM_STACK_TOP, see shim_config.h), where the C
 *       code also runs;
 *     - sp_svc and sp_irq are restored to their exact entry values before
 *       returning or forwarding to the BIOS.
 *   Only one shim frame can be active at a time: SWI entry runs in SVC mode
 *   and IRQ entry in IRQ mode, both with IRQs masked (CPSR.I=1) until the
 *   handler returns, and the shim C code never calls SWI.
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
	push {r0, r1}             @ 8 B scratch pair on sp_svc or sp_irq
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
	pop  {r0, r1}             @ BIOS call: restore scratch pair
	ldr  pc, .Lbios_swi       @ forward to BIOS SWI dispatcher (0x140)

@ Trap (SWI imm8 >= 0x80): build the caller frame on the shim stack, leaving
@ sp_svc (and any BIOS SWI frame above it) untouched.
.Ltrap:
	mov  r0, sp               @ r0 = old sp_svc (points to saved r0, r1)
	ldr  sp, .Lshim_stack_top @ switch to dedicated EWRAM shim stack
	sub  sp, sp, #60          @ 15 words: frame[0..13] + saved old sp_svc
	str  r0, [sp, #56]        @ [sp+56] = old sp_svc
	ldr  r1, [r0, #0]         @ caller r0
	str  r1, [sp, #0]
	ldr  r1, [r0, #4]         @ caller r1
	str  r1, [sp, #4]
	str  r2, [sp, #8]
	str  r3, [sp, #12]
	str  r4, [sp, #16]
	str  r5, [sp, #20]
	str  r6, [sp, #24]
	str  r7, [sp, #28]
	str  r8, [sp, #32]
	str  r9, [sp, #36]
	str  r10, [sp, #40]
	str  r11, [sp, #44]
	str  r12, [sp, #48]
	str  lr, [sp, #52]
	mov  r0, sp               @ arg0 = &frame (frame[0..12]=r0..r12, [13]=lr)
	mrs  r1, spsr             @ arg1 = caller CPSR
	bl   shimTrapC            @ C extracts the site index from LR/SPSR
	ldr  lr, [sp, #52]        @ restore caller LR
	ldr  r0, [sp, #56]        @ r0 = old sp_svc (points to scratch pair)
	ldr  r1, [sp, #0]         @ emulated instruction result: r0
	str  r1, [r0, #0]         @ update scratch pair with final r0
	ldr  r1, [sp, #4]         @ emulated instruction result: r1
	str  r1, [r0, #4]         @ update scratch pair with final r1
	ldmib sp, {r1-r12}        @ restore final r1..r12 from frame[1..12]
	mov  sp, r0               @ back to the scratch pair on sp_svc
	pop  {r0, r1}             @ final r0, r1; sp_svc = entry value
	movs pc, lr               @ return restoring caller CPSR/flags

@ ---------------------------------------------------------------------------
@ Entrada de IRQ (modo IRQ): chama shimIrqC() com os registradores do
@ chamador salvos na pilha dedicada do shim (sp_irq fica intacta).
@ Retorno 0 = encaminhar para o dispatcher de IRQ da BIOS (0x128, IF intacto);
@ 1 = engolir o tick.
@ ---------------------------------------------------------------------------
.Lirq:
	mov  r1, sp               @ r1 = old sp_irq (points to saved r0, r1)
	ldr  sp, .Lshim_stack_top @ switch to dedicated EWRAM shim stack
	push {r1}                 @ save old sp_irq
	push {r2-r12, lr}         @ 48 B: caller r2..r12, lr
	bl   shimIrqC
	cmp  r0, #0
	pop  {r2-r12, lr}         @ restore caller r2..r12, lr (flags preserved)
	pop  {r1}                 @ r1 = old sp_irq
	mov  sp, r1               @ back to the scratch pair on sp_irq
	pop  {r0, r1}             @ restore caller r0, r1; sp_irq = entry value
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
