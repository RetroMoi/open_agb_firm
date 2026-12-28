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

typedef struct
{
	Link7 link;
	u32   retry_after;    // Tick time (u32 cycles) before probing again.
	u32   next_poll;      // Tick time of the next poll.
	u32   sent;
	u32   received;
	u32   send_errors;
	u32   poll_errors;
	u8    ready;          // INFO handshake done.
	u8    pad[3];
	u8    tx[LINK_RFU_MAX_PKT + 4u];
	u8    rx[LINK_MAX_PAYLOAD];
} RfuNetState;

#define NET ((RfuNetState*)(SHIM_STATE_BASE + SHIM_NET_STATE_OFFSET))

// Must fit between the state and the shim stack (see shim_config.h).
typedef char rfu_net_state_fits[(SHIM_NET_STATE_OFFSET + sizeof(RfuNetState) <= SHIM_STATE_SIZE) ? 1 : -1];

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
			net->retry_after = now + RFU_NET_RETRY_INTERVAL;
			return false;
		}
		net->ready = 1;
	}
	return true;
}

void rfu_net_send(u16 client_id, const void *buf, unsigned len)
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

	net->tx[0] = (u8)(client_id & 0xFFu);
	net->tx[1] = (u8)(client_id >> 8);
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
		rfu_net_receive(&net->rx[3], plen, (u16)src);
	}
}

void rfu_net_poll(void)
{
	RfuNetState *const net = NET;
	const u32 now = shim_get_ticks();
	if((s32)(now - net->next_poll) < 0) return;
	net->next_poll = now + RFU_NET_POLL_INTERVAL;
	pollNetwork(net, now, RFU_NET_MAX_PER_POLL);
}

void rfu_net_poll_cmd(void)
{
	RfuNetState *const net = NET;
	const u32 now = shim_get_ticks();
	net->next_poll = now + RFU_NET_POLL_INTERVAL;
	pollNetwork(net, now, RFU_NET_MAX_PER_CMD);
}
