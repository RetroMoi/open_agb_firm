/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   ARM7 shim C entry point. All mutable state lives at SHIM_STATE_BASE
 *   (EWRAM); the blob itself is read-only code in the FCRAM cave.
 */

#include <stdint.h>
#include "shim_config.h"
#include "sio_model.h"
#include "link_cable.h"

// frame[0..12] = caller r0..r12, frame[13] = caller LR (user bank data
// register r14), frame[14] = SWI return address (LR_svc at trap entry).
// The SWI opcode itself gives the 8-bit trap number: 0x60..0x6F are link
// cable hooks (link_cable.c), 0x80..0xFF are SIO site classes (sio_model.c).
// Returns 0 for a normal return or a nonzero Thumb tail-call target.
u32 shimTrapC(u32 *frame, u32 spsr)
{
	u32 imm;
	const u32 lr = frame[14];
	if(spsr & 0x20u) // Thumb: SWI at (LR & ~1) - 2, imm8 in bits 0-7.
		imm = *((const volatile u16*)(uintptr_t)((lr & ~1u) - 2u)) & 0xFFu;
	else             // ARM: SWI at LR - 4, number in bits 16-23.
		imm = (*((const volatile u32*)(uintptr_t)(lr - 4u)) >> 16) & 0xFFu;

	if(imm >= SHIM_SWI_CABLE_BASE && imm < SHIM_SWI_BASE)
		return cable_trap(imm, frame, spsr);

	shim_sio_site(imm, frame, spsr);
	return 0u;
}

// Called from the IRQ entry (IRQ mode): 0 = forward to BIOS IRQ dispatcher,
// 1 = IRQ was consumed internally (tick) and the handler should return.
u32 shimIrqC(void)
{
	return shim_sio_irq_handler();
}
