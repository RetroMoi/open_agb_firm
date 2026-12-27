#pragma once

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

// Mailbox between GBA code (ARM7) and the ARM9 probe service.
// Lives at the top of GBA EWRAM:
//   GBA side:  0x0203F000
//   ARM9 side: 0x080C0000 + 0x3F000 = 0x080FF000 (LGY GBA EWRAM window).
//
// Two 32 byte cache lines:
//   request line  (written by GBA, invalidated by ARM9 before reading)
//   response line (written by ARM9, flushed by ARM9, polled by GBA)
// GBA fills cmd/arg0..2, then increments reqSeq (with magic already set).
// ARM9 sees magic + new reqSeq, executes, fills status/res0..3 and ackSeq = reqSeq.
// GBA waits until ackSeq == reqSeq.

#include <stdint.h>

#define PROBE_MB_GBA_ADDR   (0x0203F000u)
#define PROBE_MB_A9_ADDR    (0x080FF000u)
#define PROBE_MB_MAGIC      (0x3142504Du) // "MBP1" little-endian.

// Heartbeat escrito pelo ARM9 na mesma pagina do mailbox (para diagnostico:
// prova que o loop do ARM9 esta rodando e que a janela ARM9->GBA funciona).
#define PROBE_HB_GBA_ADDR   (0x0203F800u)
#define PROBE_HB_A9_ADDR    (0x080FF800u)

#define PROBE_STATUS_OK     (0u)
#define PROBE_STATUS_BADCMD (1u)

#define PROBE_CMD_PING      (1u) // res0=arg0+1, res1=arg0^0xA5A5A5A5, res2=arg1+arg2, res3=~arg0
#define PROBE_CMD_SET_SWI   (2u) // arg0=handler addr -> instala vetor SWI (ldr pc,[pc,#0x0C]) + slot 7
#define PROBE_CMD_CLR_SWI   (3u) // restaura vetor SWI da BIOS (0xEA00004C) e slot 7 (FIQ 0xE59FD1A0)
#define PROBE_CMD_GET_VECT  (4u) // res0..3 = a7_vector[2], [7], [0], [6]
#define PROBE_CMD_STATS     (5u) // res0 = numero de requests processados

typedef struct
{
	volatile uint32_t magic;   // 0x00 PROBE_MB_MAGIC
	volatile uint32_t reqSeq;  // 0x04 incrementado pelo GBA a cada request
	volatile uint32_t cmd;     // 0x08
	volatile uint32_t arg0;    // 0x0C
	volatile uint32_t arg1;    // 0x10
	volatile uint32_t arg2;    // 0x14
	uint32_t pad0[2];          // 0x18

	volatile uint32_t ackSeq;  // 0x20 == reqSeq quando a resposta esta pronta
	volatile uint32_t status;  // 0x24
	volatile uint32_t res0;    // 0x28
	volatile uint32_t res1;    // 0x2C
	volatile uint32_t res2;    // 0x30
	volatile uint32_t res3;    // 0x34
	uint32_t pad1[2];          // 0x38
} ProbeMailbox;

_Static_assert(sizeof(ProbeMailbox) == 64, "ProbeMailbox must be 64 bytes");
