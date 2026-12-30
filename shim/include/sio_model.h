/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   Virtual SIO (serial) register model + SWI trap site instruction emulation.
 */

#pragma once

#include <stdint.h>
#include "shim_diag.h"

// Emulates one trapped original instruction.
//   imm:   SWI 8-bit trap number (0x80..0xFF); index = imm & 0x7F.
//   frame: saved caller registers: frame[0..12] = r0..r12, frame[13] = caller
//          LR (user-bank r14, usable as data operand), frame[14] = SWI return
//          address (LR_svc at trap entry, for site lookup / PC-relative).
//   spsr:  caller CPSR saved by the SWI exception (bit 5 = Thumb).
void shim_sio_site(uint32_t imm, uint32_t *frame, uint32_t spsr);

// Lazy-init the shim state if EWRAM was cleared (RegisterRamReset) and advance
// the VCOUNT clock. Used by cable SWI traps before dispatching.
void shim_sio_ensure_init(void);
void shim_sio_update_time(void);

// Raw shadow accessors used by rfu_model.c (no side effects).
uint16_t shim_sio_hw_get_siocnt(void);
void     shim_sio_hw_set_siocnt(uint16_t val);
void     shim_sio_hw_set_siodata32(uint32_t val);
uint32_t shim_get_ticks(void);
// Non-zero while emulating a trapped SIO instruction executed from IRQ mode
// (e.g. the game's serial ISR inside LinkSPI async transfers). Used by the
// network layer to bound the number of link frames per trap so an IRQ handler
// is never delayed by draining a burst of queued RFU packets.
uint8_t  shim_sio_trap_from_irq(void);

// IRQ hook entry: returns 0 to forward to the BIOS IRQ dispatcher (0x128) or
// 1 when the IRQ was consumed internally (periodic tick).
uint32_t shim_sio_irq_handler(void);

// Fills the SIO part of a diagnostic snapshot (used by rfu_net.c).
void shim_sio_get_diag(ShimDiag *d);
