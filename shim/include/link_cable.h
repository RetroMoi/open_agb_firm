#pragma once

/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   Virtual GBA link cable for the Pokémon Gen-3 link functions
 *   (LinkMain1/LinkMain2, EnableSerial/DisableSerial, GetMultiplayerId,
 *   GetSioMultiSi). Derived from the protocol and hook logic in GBARunner3's
 *   Rfu.cpp (GPL-3.0); runs natively in the ARM7 shim instead of an emulator.
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 */

#include <stdint.h>

// SWI trap dispatcher for imm 0x60..0x6F. Returns a nonzero tail-call target
// (Thumb address, bit0 set) or 0 for a normal return to the caller.
uint32_t cable_trap(uint32_t imm, uint32_t *frame, uint32_t spsr);

// Network RX entry called by rfu_net.c for every received link packet.
void cable_net_receive(const void *buf, unsigned len, uint16_t src);

// Called once per detected GBA frame wrap (shim_sio_update_time); defers the
// actual vblank work to cable_trap(LINK) so no link7 transfer runs in IRQ.
void cable_frame_update(void);
