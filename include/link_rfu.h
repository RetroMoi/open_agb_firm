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

// RFU packet relay between the GBA side (wireless adapter model in the ARM7
// shim) and a network transport. Pure C99 + libc, usable on the ARM11
// firmware and on host tests.
//
// Every node has a unique 16 bit id (non-zero, != 0xFFFF, which is the RFU
// broadcast address). Packets are opaque RFU1 frames produced by the adapter
// model (rfu_model.c) and carry their own header/type; the transport only
// routes them by destination id. Incoming packets are queued here by the
// transport (linkRfuPush) and drained by the link channel when the GBA polls
// (LINK_CMD_RFU_POLL -> linkRfuPop). Single producer (transport RX) and single
// consumer (link channel, ARM11 core 1) with monotonically increasing ring
// indexes.

#include <stdbool.h>
#include <stdint.h>
#include "link_proto.h"


#ifdef __cplusplus
extern "C" {
#endif

#define LINK_RFU_ID_BROADCAST (0xFFFFu)
#define LINK_RFU_QUEUE_LEN    (16u) // Must be a power of two.

typedef struct
{
	uint16_t src;               // Sender node id.
	uint8_t  len;               // Payload length (<= LINK_RFU_MAX_PKT).
	uint8_t  data[LINK_RFU_MAX_PKT];
} LinkRfuPkt;

typedef struct
{
	uint32_t sent;
	uint32_t sendErrors;
	uint32_t received;
	uint32_t dropped;           // RX queue full.
} LinkRfuStats;

// Transport transmit callback. `from` is the local node id, `to` the target
// node id or LINK_RFU_ID_BROADCAST. Returns false if the transport could not
// accept the packet (dropped / no route); the RFU protocol handles losses.
typedef bool (*LinkRfuSendFn)(void *ctx, uint16_t from, uint16_t to, const void *data, unsigned len);

typedef struct LinkRfu
{
	uint16_t id;
	LinkRfuSendFn send;
	void *sendCtx;
	LinkRfuPkt queue[LINK_RFU_QUEUE_LEN];
	volatile uint32_t head;     // Producer (transport RX) writes here.
	volatile uint32_t tail;     // Consumer (channel) reads here.
	LinkRfuStats stats;
} LinkRfu;

void linkRfuInit(LinkRfu *r, uint16_t id, LinkRfuSendFn send, void *sendCtx);

// Transport RX: queue an incoming packet. Returns false if full/invalid.
bool linkRfuPush(LinkRfu *r, uint16_t src, const void *data, unsigned len);

// Channel side: pop the oldest queued packet into out (capacity LINK_RFU_MAX_PKT).
bool linkRfuPop(LinkRfu *r, uint16_t *src, void *out, unsigned *len);

// Channel side: queue a packet for transmission through the transport.
bool linkRfuSendTo(LinkRfu *r, uint16_t dst, const void *data, unsigned len);

static inline uint32_t linkRfuQueued(const LinkRfu *r)
{
	return r->head - r->tail;
}

#ifdef __cplusplus
}
#endif
