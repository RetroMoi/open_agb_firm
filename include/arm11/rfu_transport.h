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

// Minimal transport interface between the ARM11 RFU packet relay (LinkRfu)
// and a concrete per-console link (IR transceiver, Wi-Fi/UDP, emulator...).
// The RFU protocol itself (RFU1 packets routed by 16-bit node id) is transport
// agnostic; backends only move opaque packets and deliver them with the
// sender's node id.

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*RfuTransportDeliverFn)(void *ctx, uint16_t src, const uint8_t *data, unsigned len);

typedef struct RfuTransportOps
{
	// Starts the backend. `localId` is the RFU node id (non-zero, != 0xFFFF).
	bool (*init)(void *ctx, uint16_t localId, RfuTransportDeliverFn deliver, void *deliverCtx);
	void (*shutdown)(void *ctx);
	// Queues/sends one RFU1 packet (non-blocking). `to` 0xFFFF = broadcast.
	bool (*send)(void *ctx, uint16_t from, uint16_t to, const void *data, unsigned len);
	// Services RX/TX; called regularly from core 1's main loop (may be NULL).
	void (*poll)(void *ctx);
} RfuTransportOps;

typedef struct RfuTransport
{
	const RfuTransportOps *ops;
	void *ctx;
	uint16_t localId;
	RfuTransportDeliverFn deliver;
	void *deliverCtx;
	bool ready;
} RfuTransport;

bool rfuTransportInit(RfuTransport *t, const RfuTransportOps *ops, void *ctx, uint16_t localId,
                      RfuTransportDeliverFn deliver, void *deliverCtx);
void rfuTransportShutdown(RfuTransport *t);
bool rfuTransportSend(RfuTransport *t, uint16_t from, uint16_t to, const void *data, unsigned len);
void rfuTransportPoll(RfuTransport *t);

#ifdef __cplusplus
}
#endif
