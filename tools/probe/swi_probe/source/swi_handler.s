/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/*
 * SWI trap handler for probe 3 (installed at fixed GBA address 0x0800F000 by
 * the linker; the firmware writes this address into a7_vector[7] and puts
 * "ldr pc, [pc, #0x0C]" into a7_vector[2] via PXI).
 *
 * Entry: SVC mode, ARM state.
 *   - SWI imm < 0x80: BIOS SWI. Restore scratch registers and jump to the BIOS
 *     SWI handler at 0x140 without touching LR/SPSR.
 *   - SWI imm >= 0x80: our trap:
 *       imm 0x80 -> r0 += 0x100
 *       imm 0x81 -> r0 += 0x200
 *       other    -> r0 += 0x1000
 *     All other registers and the caller flags (SPSR) are preserved.
 */

.syntax unified
.cpu arm7tdmi
.fpu softvfp

.section .text.swi_trap, "ax", %progbits

.arm
.align 2
.global swiTrapHandler
.type swiTrapHandler, %function
swiTrapHandler:
	push {r1, r2, r3, r12}
	mrs  r12, spsr
	tst  r12, #0x20            @ CPSR.T (chamador Thumb)?
	beq  .Lswi_arm

	@ Thumb: SWI fica em (LR & ~1) - 2; imediato = low 8 bits.
	bic  r1, lr, #1
	ldrh r2, [r1, #-2]
	and  r2, r2, #0xFF
	b    .Lswi_check

.Lswi_arm:
	@ ARM: SWI fica em LR - 4; imediato = low 24 bits.
	ldr  r2, [lr, #-4]
	bic  r2, r2, #0xFF000000

.Lswi_check:
	cmp  r2, #0x80
	blo  .Lswi_bios

	cmp  r2, #0x80
	addeq r0, r0, #0x100
	beq  .Lswi_ret
	cmp  r2, #0x81
	addeq r0, r0, #0x200
	beq  .Lswi_ret
	add  r0, r0, #0x1000

.Lswi_ret:
	pop  {r1, r2, r3, r12}
	movs pc, lr                @ retorna restaurando CPSR/flags do chamador

.Lswi_bios:
	pop  {r1, r2, r3, r12}
	ldr  pc, .Lbios_swi_addr   @ encaminha para o handler real da BIOS (0x140)

.align 2
.Lbios_swi_addr:
	.word 0x00000140

.ltorg

@ ---------------------------------------------------------------------------
@ Funcoes auxiliares para chamar SWIs a partir do C (Thumb e ARM).
@ ---------------------------------------------------------------------------
.section .text.swi_helpers, "ax", %progbits

.thumb
.align 1
.thumb_func
.global thumbSwi80
.type thumbSwi80, %function
thumbSwi80:
	swi #0x80
	bx  lr

.align 1
.thumb_func
.global thumbSwi81
.type thumbSwi81, %function
thumbSwi81:
	swi #0x81
	bx  lr

.arm
.align 2
.global armSwi80
.type armSwi80, %function
armSwi80:
	swi 0x80
	bx  lr

.align 2
.global armSwi81
.type armSwi81, %function
armSwi81:
	swi 0x81
	bx  lr

.align 2
.global armCpuSet
.type armCpuSet, %function
armCpuSet:
	swi 0x0B                   @ CpuSet real da BIOS chamado do ARM
	bx  lr
