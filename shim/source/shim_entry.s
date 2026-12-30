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
 *   IRQ (slot 0x18 points here): common game IRQs (no serial IF pending, no
 *   one-shot/tick in flight and RFU model not in WAITEVENT/WAITRESP) take a
 *   minimal assembly fast path straight to the BIOS IRQ dispatcher (0x128),
 *   without touching shim C state or stacking a large frame on EWRAM. This
 *   keeps VBlank/Timer IRQ latency far below one scanline so games that poll
 *   VCOUNT == 160 (LinkWireless waitVBlanks) never miss VBlank. Otherwise
 *   call shimIrqC() with the caller registers saved on sp_irq (r2-r12, lr)
 *   and C on the EWRAM shim stack; return 0 = forward to the BIOS IRQ
 *   dispatcher (IF intact); return 1 = swallow the tick.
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
 *     - the trap path uses 12 B on sp_svc (saved r0, r1 + one word for the
 *       caller LR read with STM^), still fitting above the BIOS SWI frame
 *       (64 - 16 - 12 = 36 B free);
 *     - all remaining caller registers (r2-r12, lr) and the full trap frame
 *       are saved on the dedicated shim stack in EWRAM
 *       (SHIM_STACK_BASE..SHIM_STACK_TOP, see shim_config.h), where the C
 *       code also runs;
 *     - sp_svc and sp_irq are restored to their exact entry values before
 *       returning or forwarding to the BIOS.
 *   Trap frame: frame[0..12] = r0..r12, frame[13] = caller LR (from the
 *   caller's mode bank). LR_svc (the SWI return address) is kept separately
 *   in the shim frame because trapped ARM instructions can use r14 as a data
 *   register (e.g. `ldr lr, [r4]` with r4 = SIO base, as in some commercial
 *   games). For SYSTEM/USER callers STM^/LDM^ access the user-bank LR from
 *   SVC mode; for IRQ-mode callers (trapped SIO access inside a game IRQ
 *   handler) the trap briefly switches to IRQ mode to save/restore LR_irq,
 *   leaving LR_usr and LR_svc untouched. The return goes through LR_svc via
 *   `movs pc, lr`.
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
	cmp  r0, #0x60
	bcs  .Ltrap               @ 0x60..0x6F cable hooks, 0x80..0xFF SIO sites
	pop  {r0, r1}             @ BIOS call: restore scratch pair
	ldr  pc, .Lbios_swi       @ forward to BIOS SWI dispatcher (0x140)

@ Trap (SWI imm8 >= 0x80): build the caller frame on the shim stack, leaving
@ sp_svc (and any BIOS SWI frame above it) untouched.
.Ltrap:
	@ sp_svc = X-8, pointing at the saved caller r0, r1; r0, r1 are scratch.
	@ Save the caller LR (from its own mode bank) at [X-12].
	mrs  r0, spsr
	and  r0, r0, #0x1F
	cmp  r0, #0x12
	beq  .Ltrap_lr_irq
	@ SYSTEM/USER caller: read the user-bank LR with STM^ *without* writeback
	@ (ARM7TDMI forbids base writeback with S=1; it would be unpredictable).
	@ STMDB without writeback stores at sp-4 = X-12; then update sp_svc.
	@ NOP after the banked transfer: never read/write a banked register (sp!)
	@ in the cycle immediately after an S-bit LDM/STM on ARM7TDMI.
	stmdb sp, {lr}^           @ [X-12] = caller LR (user bank); sp untouched
	nop
	b    .Ltrap_lr_saved
.Ltrap_lr_irq:
	@ IRQ caller: LR_irq is only visible in IRQ mode. CPSR.I is already 1
	@ (SWI exception), so switch briefly without risking nested IRQs.
	mov  r1, sp               @ r1 = SVC stack slot (shared r1)
	mrs  r0, cpsr
	bic  r0, r0, #0x1F
	orr  r0, r0, #0x12
	msr  cpsr_c, r0           @ -> IRQ mode
	str  lr, [r1, #-4]        @ [X-12] = LR_irq (LR_svc untouched)
	mrs  r0, cpsr
	bic  r0, r0, #0x1F
	orr  r0, r0, #0x13
	msr  cpsr_c, r0           @ -> SVC mode
.Ltrap_lr_saved:
	sub  sp, sp, #4           @ sp_svc = X-12
	mov  r0, sp               @ r0 = X-12 (SVC scratch base)
	mov  r1, lr               @ r1 = LR_svc = SWI return address
	ldr  sp, .Lshim_stack_top @ switch to dedicated EWRAM shim stack
	sub  sp, sp, #64          @ 16 words: r0..r12, LR, return addr, old sp_svc
	str  r1, [sp, #56]        @ [sp+56] = SWI return address (LR_svc)
	add  r1, r0, #12          @ r1 = X (entry sp_svc)
	str  r1, [sp, #60]        @ [sp+60] = entry sp_svc
	ldr  r1, [r0, #0]         @ caller LR (user bank)
	str  r1, [sp, #52]        @ frame[13] = caller LR
	ldr  r1, [r0, #4]         @ caller r0
	str  r1, [sp, #0]
	ldr  r1, [r0, #8]         @ caller r1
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
	mov  r0, sp               @ arg0 = &frame (frame[0..12]=r0..r12, [13]=LR)
	mrs  r1, spsr             @ arg1 = caller CPSR
	bl   shimTrapC            @ C extracts the trap number from LR/SPSR
	@ Tail call support (GetMultiplayerId -> game RFU function): a nonzero
	@ return is a Thumb target that replaces the caller's return address.
	@ The caller's LR is restored from frame[13], so the target's BX LR
	@ returns directly to the code that called the patched function.
	cmp  r0, #0
	beq  .Ltrap_no_tail
	str  r0, [sp, #56]        @ LR_svc slot = tail target
	mrs  r1, spsr
	tst  r0, #1
	orrne r1, r1, #0x20       @ target is Thumb
	biceq r1, r1, #0x20
	msr  spsr_cxsf, r1
.Ltrap_no_tail:
	@ Restore caller r0..r12 and its LR bank, then return through LR_svc,
	@ restoring sp_svc to its entry value.
	mrs  r2, spsr
	and  r2, r2, #0x1F
	cmp  r2, #0x12
	beq  .Ltrap_ret_irq
	ldmia sp, {r0-r12, lr}^   @ caller r0..r12 + LR_usr; sp unchanged
	nop                       @ ARM7TDMI: banked-register read hazard after LDM^
	b    .Ltrap_ret_done
.Ltrap_ret_irq:
	@ r0-r12 are shared between SVC and IRQ modes on ARM7TDMI; only LR_irq
	@ must be restored in IRQ mode.
	mov  r1, sp
	add  r1, r1, #52          @ r1 = &frame[13] (caller LR)
	mrs  r2, cpsr
	bic  r2, r2, #0x1F
	orr  r2, r2, #0x12
	msr  cpsr_c, r2           @ -> IRQ mode
	ldr  lr, [r1]             @ LR_irq = frame[13]
	mrs  r2, cpsr
	bic  r2, r2, #0x1F
	orr  r2, r2, #0x13
	msr  cpsr_c, r2           @ -> SVC mode
	ldmia sp, {r0-r12}        @ caller r0..r12 (r8-r12 shared with IRQ)
.Ltrap_ret_done:
	add  sp, sp, #56          @ SVC sp -> &return address on shim stack
	ldr  lr, [sp], #4         @ LR_svc = SWI return address; sp += 4
	ldr  sp, [sp]             @ sp_svc = entry sp_svc
	movs pc, lr               @ return restoring caller CPSR/flags

@ ---------------------------------------------------------------------------
@ Entrada de IRQ (modo IRQ): chama shimIrqC() com os registradores do
@ chamador salvos na pilha dedicada do shim (sp_irq fica intacta).
@ Retorno 0 = encaminhar para o dispatcher de IRQ da BIOS (0x128, IF intacto);
@ 1 = engolir o tick.
@ ---------------------------------------------------------------------------
.Lirq:
	@ Fast path for common game IRQs (VBlank, Timer, DMA, ...): forward
	@ straight to the BIOS dispatcher without touching the shim C state when
	@ there is no serial IF pending, no one-shot/tick in flight and the RFU
	@ model is not waiting (WAITEVENT=8 / WAITRESP=9). LinkWireless'
	@ waitVBlanks() samples VCOUNT == 160 exactly; the old path through
	@ shimIrqC() plus a 56-byte frame on the slow EWRAM bus could take longer
	@ than scanline 160 (1232 cycles), missing VBlank every frame after R.
	@ r0/r1 are already saved on sp_irq; they are scratch here.
	ldr  r0, .Lshim_state
	ldr  r1, [r0, #36]        @ [vcountValid, irqMode, forwardOnTick, pad]
	tst  r1, #0x0000FF00      @ irqMode != 0?
	bne  .Lirq_slow
	tst  r1, #0x00010000      @ forwardOnTick != 0?
	bne  .Lirq_slow
	ldr  r1, [r0, #260]       @ RfuState.comstate (SHIM_RFU_STATE_OFFSET+4)
	cmp  r1, #8               @ RFU_COMSTATE_WAITEVENT
	beq  .Lirq_slow
	cmp  r1, #9               @ RFU_COMSTATE_WAITRESP
	beq  .Lirq_slow
	ldr  r0, .Lreg_if
	ldrh r1, [r0]
	tst  r1, #0x0080          @ serial IRQ pending?
	bne  .Lirq_slow
	pop  {r0, r1}             @ restore caller r0, r1; sp_irq = entry value
	ldr  pc, .Lbios_irq

.Lirq_slow:
	push {r2-r12, lr}         @ 48 B on sp_irq (IWRAM, fast): caller regs
	mov  r4, sp               @ old sp_irq frame (r4 is callee-saved by C)
	ldr  sp, .Lshim_stack_top @ C runs on the dedicated EWRAM shim stack
	bl   shimIrqC
	mov  sp, r4
	cmp  r0, #0
	pop  {r2-r12, lr}         @ restore caller r2..r12, lr (flags preserved)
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
.Lshim_state:
	.word 0x0203E000          @ SHIM_STATE_BASE (SioState + RfuState)
.Lreg_if:
	.word 0x04000202          @ REG_IF (u16)
