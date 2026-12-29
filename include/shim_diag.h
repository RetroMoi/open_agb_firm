#pragma once

/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 */

// Diagnostic snapshot sent by the ARM7 shim to the ARM11 over the link channel
// (LINK_CMD_SHIM_DIAG) when the ARM11 advertises LINK_INFO_FLAG_SHIM_DIAG.
// The shim state lives in GBA EWRAM, which the ARM11 cannot read directly, so
// the shim pushes periodic snapshots for ir_debug.txt. Plain C99, shared by
// the ARM7 shim and the ARM11 firmware.
//
// Size budget: LINK_MAX_PAYLOAD (255 bytes) => at most 63 u32 words.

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

// Compact handshake event codes (16-bit: type in bits 15..12, data bits 11..0).
#define SHIM_DIAG_EVT_CONNECT_CMD    0x0000u
#define SHIM_DIAG_EVT_CONNECT_REQ_TX 0x1000u
#define SHIM_DIAG_EVT_CONNECT_REQ_RX 0x2000u
#define SHIM_DIAG_EVT_CONNECT_ACK_TX 0x3000u
#define SHIM_DIAG_EVT_CONNECT_ACK_RX 0x4000u
#define SHIM_DIAG_EVT_CONNECT_NACK_TX 0x5000u
#define SHIM_DIAG_EVT_CONNECT_NACK_RX 0x6000u
#define SHIM_DIAG_EVT_CONNECT_RETRY  0x7000u
#define SHIM_DIAG_EVT_ISCONN_DONE    0x8000u
#define SHIM_DIAG_EVT_CONCOMPL       0x9000u
#define SHIM_DIAG_EVT_LINKPWR        0xA000u
#define SHIM_DIAG_EVT_BCAST_RX_NEW   0xB000u
#define SHIM_DIAG_EVT_CLIENT_SEND_RX 0xC000u
#define SHIM_DIAG_EVT_CLIENT_SEND_TX 0xD000u
#define SHIM_DIAG_EVT_HOST_SEND_TX   0xE000u
#define SHIM_DIAG_EVT_HOST_SEND_RX   0xF000u
#define SHIM_DIAG_EVT_TYPE(ev)       ((uint32_t)(ev) >> 12)
#define SHIM_DIAG_EVT_DATA(ev)       ((uint32_t)(ev) & 0x0FFFu)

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
	uint32_t rfuHostDevid;
	uint32_t rfuClientDevid;
	uint32_t rfuClientClnum;
	uint32_t rfuClientHostId;
	uint32_t rfuClientQcount;
	uint32_t rfuPeerValid;

	// Handshake state (not cleared by rfu_reset).
	uint32_t rfuHostClient0NetDevid; // (client_id << 16) | devid
	uint32_t rfuHostClient0Ttl;      // client slot TTL in frames
	uint32_t rfuClientReqidHostId;   // (reqid << 16) | host_id
	uint32_t rfuLinkPwrLast;         // last LINKPWR result (levels)
	uint32_t rfuIsConnLast;          // last non-INPROGRESS ISCONNECTED result
	uint32_t rfuCompLast;            // last CONCOMPL result

	// Saturated 16-bit counters packed two per word (high | low).
	uint32_t rfuCntA; // connectReqTx   | connectReqRx
	uint32_t rfuCntB; // connectAckTx   | connectAckRx
	uint32_t rfuCntC; // connectNackTx  | connectNackRx
	uint32_t rfuCntD; // hostSendTx     | hostSendRx
	uint32_t rfuCntE; // clientSendTx   | clientSendRx
	uint32_t rfuCntF; // clientAckTx    | clientAckRx
	uint32_t rfuCntG; // linkPwrCnt     | connectCmdCnt
	uint32_t rfuCntH; // connectCmdFound| connectRetryCnt
	uint32_t rfuCntI; // discTx         | discRx
	uint32_t rfuCntJ; // bcastRx        | hostStartCnt

	// Event ring: 16 x 16-bit events, oldest first (rfuEvPack[0] = events 0,1).
	uint32_t rfuEvSeq;
	uint32_t rfuEvPack[8];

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
