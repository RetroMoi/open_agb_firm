/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   RFU network transport for the ARM7 shim: moves RFU1 packets between the
 *   adapter model (rfu_model.c) and the ARM11 over the KEYCNT link channel
 *   protocol (include/link_proto.h, commands LINK_CMD_RFU_SEND/POLL).
 *
 *   The GBA side is the channel master (see source/gba/link7.c). Network
 *   operations are throttled and time-bounded with the shim's VCOUNT-based
 *   tick clock so that games without a link channel only pay a tiny periodic
 *   HELLO probe and never block on a missing ARM11.
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "shim_config.h"
#include "sio_model.h"
#include "rfu_model.h"
#include "link7.h"
#include "link_proto.h"

// Poll the ARM11 queue at most every ~1/8 frame (2 ms at 16.78 MHz). The
// link7 frame itself costs a few hundred microseconds; games poll the RFU
// once per frame so this keeps event latency well below one frame.
#define RFU_NET_POLL_INTERVAL   32768u
// Backoff after the channel does not answer (e.g. linkChannel=false or no
// transport): half a second. Keeps the HELLO probe overhead negligible.
#define RFU_NET_RETRY_INTERVAL  8388608u
// Bound the packets drained per poll call to keep the trap latency small.
#define RFU_NET_MAX_PER_POLL    4u
// Command-boundary polls drain the whole (16-entry) LinkRfu queue so a search
// period without SIO accesses still sees every queued broadcast.
#define RFU_NET_MAX_PER_CMD     16u
// A trapped SIO access executed inside a game IRQ handler (LinkSPI async/SERIAL
// ISR) must stay short: one link frame per trap at most. Further queued packets
// are drained by subsequent traps (hosts trap continuously while serving).
extern uint8_t shim_sio_trap_from_irq(void);
// Diagnostic snapshot cadence when enabled by the ARM11 via LINK_CMD_INFO.
// Ticks advance in traps (and slow IRQs only while WAITEVENT/WAITRESP), so
// keep the cadence short enough to get snapshots during trap-heavy code.
#define RFU_NET_DIAG_INTERVAL   2097152u // 0.125 s at 16.78 MHz

typedef struct
{
	Link7 link;
	u32   retry_after;    // Tick time (u32 cycles) before probing again.
	u32   next_poll;      // Tick time of the next poll.
	u32   next_diag;      // Tick time of the next diagnostic snapshot.
	u32   diag_sent;      // Diagnostic snapshots acknowledged by the ARM11.
	u32   sent;
	u32   received;
	u32   send_errors;
	u32   poll_errors;
	u16   local_id;       // ARM11 link node id advertised in LINK_CMD_INFO.
	u8    ready;          // INFO handshake done.
	u8    diag_enabled;   // ARM11 advertised LINK_INFO_FLAG_SHIM_DIAG.
	u8    tx[LINK_RFU_MAX_PKT + 4u];
	u8    rx[LINK_MAX_PAYLOAD];
} RfuNetState;

// Provided by link_cable.c (not linked into host tests that only test RFU).
__attribute__((weak)) void cable_net_receive(const void *buf, unsigned len, u16 src)
{
	(void)buf; (void)len; (void)src;
}
__attribute__((weak)) void cable_frame_update(void)
{
}

#define NET ((RfuNetState*)(SHIM_STATE_BASE + SHIM_NET_STATE_OFFSET))

// Must fit between the RFU state and the diagnostics state (see shim_config.h).
typedef char rfu_net_state_fits[(SHIM_NET_STATE_OFFSET + sizeof(RfuNetState) <= SHIM_DIAG_STATE_OFFSET) ? 1 : -1];
typedef char shim_diag_fits[(sizeof(ShimDiag) <= LINK_MAX_PAYLOAD) ? 1 : -1];

// Lazy handshake with the ARM11 side. Returns false when the channel is
// unavailable or in backoff.
static bool netReady(RfuNetState *const net, const u32 now)
{
	if((s32)(now - net->retry_after) < 0) return false;

	if(!net->ready)
	{
		u8 outLen = 0;
		const Link7Result res = link7Transfer(&net->link, LINK_CMD_INFO, NULL, 0, net->rx, &outLen);
		if(res != LINK7_OK || outLen < 8u ||
		   memcmp(net->rx, LINK_INFO_MAGIC, 4) != 0 || net->rx[4] != LINK_PROTO_VERSION)
		{
			net->ready = 0;
			net->diag_enabled = 0;
			net->retry_after = now + RFU_NET_RETRY_INTERVAL;
			return false;
		}
		net->ready = 1;
		net->diag_enabled = (net->rx[5] & LINK_INFO_FLAG_SHIM_DIAG) ? 1u : 0u;
		net->local_id = (net->rx[5] & LINK_INFO_FLAG_LOCAL_ID) ?
			(u16)((u16)net->rx[6] | ((u16)net->rx[7] << 8)) : 0u;
	}
	return true;
}

u16 shim_net_local_id(void)
{
	return NET->local_id;
}

void shim_net_send(u16 dst_node, const void *buf, unsigned len)
{
	RfuNetState *const net = NET;
	if(len == 0u || len > LINK_RFU_MAX_PKT)
	{
		net->send_errors++;
		return;
	}

	const u32 now = shim_get_ticks();
	if(!netReady(net, now))
	{
		net->send_errors++;
		return;
	}

	net->tx[0] = (u8)(dst_node & 0xFFu);
	net->tx[1] = (u8)(dst_node >> 8);
	net->tx[2] = (u8)len;
	memcpy(&net->tx[3], buf, len);

	u8 outLen = 0;
	const Link7Result res = link7Transfer(&net->link, LINK_CMD_RFU_SEND, net->tx,
	                                      (u8)(3u + len), net->rx, &outLen);
	if(res == LINK7_OK)
	{
		net->sent++;
	}
	else
	{
		net->send_errors++;
		if(res == LINK7_NO_ANSWER)
		{
			net->ready = 0;
			net->diag_enabled = 0;
			net->retry_after = now + RFU_NET_RETRY_INTERVAL;
		}
	}
}

static void pollNetwork(RfuNetState *const net, const u32 now, const unsigned maxPackets)
{
	if(!netReady(net, now)) return;

	for(unsigned i = 0; i < maxPackets; i++)
	{
		u8 outLen = 0;
		const Link7Result res = link7Transfer(&net->link, LINK_CMD_RFU_POLL, NULL, 0,
		                                      net->rx, &outLen);
		if(res == LINK7_NO_ANSWER)
		{
			net->ready = 0;
			net->diag_enabled = 0;
			net->retry_after = now + RFU_NET_RETRY_INTERVAL;
			net->poll_errors++;
			return;
		}
		if(res != LINK7_OK)
		{
			net->poll_errors++;
			return;
		}
		if(outLen == 0u) return; // Queue empty.

		// Response: [src_lo, src_hi, len, data[len]].
		if(outLen < 3u)
		{
			net->poll_errors++;
			return;
		}
		const unsigned src  = net->rx[0] | ((unsigned)net->rx[1] << 8);
		const unsigned plen = net->rx[2];
		if(plen == 0u || plen > LINK_RFU_MAX_PKT || outLen != 3u + plen)
		{
			net->poll_errors++;
			return;
		}
		net->received++;
		cable_net_receive(&net->rx[3], plen, (u16)src);
		rfu_net_receive(&net->rx[3], plen, (u16)src);
	}
}

void shim_net_poll_cmd(void)
{
	RfuNetState *const net = NET;
	const u32 now = shim_get_ticks();
	net->next_poll = now + RFU_NET_POLL_INTERVAL;
	pollNetwork(net, now, shim_sio_trap_from_irq() ? 1u : RFU_NET_MAX_PER_CMD);
}

void rfu_net_send(u16 client_id, const void *buf, unsigned len)
{
	shim_net_send(client_id, buf, len);
}

void rfu_net_poll(void)
{
	RfuNetState *const net = NET;
	const u32 now = shim_get_ticks();
	if((s32)(now - net->next_poll) < 0) return;
	net->next_poll = now + RFU_NET_POLL_INTERVAL;
	pollNetwork(net, now, shim_sio_trap_from_irq() ? 1u : RFU_NET_MAX_PER_POLL);
}

void rfu_net_poll_cmd(void)
{
	shim_net_poll_cmd();
}

// Sends a ShimDiag snapshot to the ARM11 when diagnostics are enabled
// (irDebugLog=true -> LINK_INFO_FLAG_SHIM_DIAG). Called from trap context only
// so the extra link frame never runs in an IRQ and is disabled by default.
void rfu_net_diag_tick(void)
{
	RfuNetState *const net = NET;
	if(!net->ready || !net->diag_enabled) return;

	const u32 now = shim_get_ticks();
	if((s32)(now - net->next_diag) < 0) return;
	net->next_diag = now + RFU_NET_DIAG_INTERVAL;

	ShimDiag d;
	memset(&d, 0, sizeof(d));
	d.magic = SHIM_DIAG_MAGIC;
	d.seq = net->diag_sent + 1u;
	shim_sio_get_diag(&d);
	rfu_get_diag(&d);
	d.netFlags = SHIM_DIAG_NET_READY |
	             (net->diag_enabled ? SHIM_DIAG_NET_DIAG_ENABLED : 0u);
	d.netSent = net->sent;
	d.netReceived = net->received;
	d.netSendErrors = net->send_errors;
	d.netPollErrors = net->poll_errors;
	d.netLinkSeq = net->link.seq;
	d.netLinkRetries = net->link.retries;
	d.netLinkReReads = net->link.reReads;
	d.netNowTicks = now;
	d.netRetryAfter = net->retry_after;
	d.netNextPoll = net->next_poll;
	d.diagSent = net->diag_sent + 1u;

	u8 outLen = 0;
	const Link7Result res = link7Transfer(&net->link, LINK_CMD_SHIM_DIAG,
	                                      (const u8*)&d, (u8)sizeof(d),
	                                      net->rx, &outLen);
	if(res == LINK7_OK)
	{
		net->diag_sent++;
	}
	else if(res == LINK7_NO_ANSWER)
	{
		net->ready = 0;
		net->diag_enabled = 0;
		net->retry_after = now + RFU_NET_RETRY_INTERVAL;
	}
}
