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

// Diagnostic snapshot sent by the ARM7 shim to the ARM11 over the link channel
// (LINK_CMD_SHIM_DIAG) when the ARM11 advertises LINK_INFO_FLAG_SHIM_DIAG.
// The shim state lives in GBA EWRAM, which the ARM11 cannot read directly, so
// the shim pushes periodic snapshots for ir_debug.txt. Plain C99, shared by
// the ARM7 shim and the ARM11 firmware.

#include <stdint.h>

#define SHIM_DIAG_MAGIC 0x47414944u // "DIAG" (little endian)

// sioFlags bits.
#define SHIM_DIAG_SIO_VCOUNT_VALID (1u << 0)
#define SHIM_DIAG_SIO_SHIFT_IRQ    (8u)  // bits 8..15: irqMode
#define SHIM_DIAG_SIO_FORWARD_TICK (1u << 16)
#define SHIM_DIAG_SIO_SHIFT_VCOUNT (24u) // bits 24..31: lastVCount

// netFlags bits.
#define SHIM_DIAG_NET_READY        (1u << 0)
#define SHIM_DIAG_NET_DIAG_ENABLED (1u << 1)

typedef struct
{
	uint32_t magic;       // SHIM_DIAG_MAGIC once filled
	uint32_t seq;         // Increments for every snapshot sent.

	// SioState (shim/source/sio_model.c).
	uint32_t trapCount;
	uint32_t ticks;
	uint32_t lastTrapLr;   // LR_svc at the last trap (instruction addr + 2/4)
	uint32_t lastTrapSpsr; // Caller CPSR at the last trap (bits 0-4 mode, bit 5 Thumb)
	uint32_t lastTrapImm;  // SWI imm8 of the last trap
	uint32_t siocnt;
	uint32_t rcnt;
	uint32_t siodata32;
	uint32_t sioFlags;

	// RfuState (shim/source/rfu_model.c).
	uint32_t rfuComstate;
	uint32_t rfuState;
	uint32_t rfuCmd;
	uint32_t rfuPlen;
	uint32_t rfuCnt;
	uint32_t rfuTimeoutCycles;
	uint32_t rfuRespTimeout;
	uint32_t rfuPollCycles;
	uint32_t rfuHostDevid;
	uint32_t rfuClientDevid;
	uint32_t rfuClientClnum;
	uint32_t rfuClientHostId;
	uint32_t rfuClientQcount;
	uint32_t rfuPeerValid;

	// RfuNetState / Link7 (shim/source/rfu_net.c).
	uint32_t netFlags;
	uint32_t netSent;
	uint32_t netReceived;
	uint32_t netSendErrors;
	uint32_t netPollErrors;
	uint32_t netLinkSeq;
	uint32_t netLinkRetries;
	uint32_t netLinkReReads;
	uint32_t netNowTicks;
	uint32_t netRetryAfter;
	uint32_t netNextPoll;
	uint32_t diagSent;
} ShimDiag;
