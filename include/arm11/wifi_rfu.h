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

// Portable glue between the connected Wi-Fi station (libn3ds) and the RFU1
// datagram transport (rfu_udp): queues received UDP datagrams, pumps the
// station from the core 1 idle loop and exposes the HAL callbacks expected by
// RfuUdp. No hardware access here, so the same code runs on ARM11 and in the
// host tests with a simulated station.

#include <stdbool.h>
#include <stdint.h>
#include "arm11/drivers/wifi/wifi_station.h"
#include "arm11/rfu_udp.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_RFU_RX_QUEUE 16u

typedef struct WifiRfuDatagram
{
	uint32_t srcIp;
	uint16_t srcPort;
	uint16_t len;
	uint8_t data[RFU_UDP_MAX_DATAGRAM];
} WifiRfuDatagram;

typedef struct WifiRfu
{
	WifiStation *station;
	uint32_t (*nowMsFn)(void *ctx);
	void *nowMsCtx;

	RfuUdp udp;
	bool ready;
	uint16_t localPort;

	WifiRfuDatagram rxq[WIFI_RFU_RX_QUEUE];
	uint8_t rxHead;
	uint8_t rxCount;
	uint32_t rxDropped;
	uint32_t rxQueued;
	uint32_t polls;
} WifiRfu;

// Binds the already connected station to the RFU/UDP transport. `localPort`
// must match the port the station was connected with (RFU_UDP_PORT).
bool wifiRfuInit(WifiRfu *w, WifiStation *station, uint16_t localPort,
                 uint32_t (*nowMsFn)(void *ctx), void *nowMsCtx,
                 uint16_t localId, RfuUdpDeliverFn deliver, void *deliverCtx);
void wifiRfuShutdown(WifiRfu *w);

// Sends one RFU1 packet through RfuUdp (envelope + peer map + broadcast
// fallback). Non-blocking, same semantics as rfuUdpSend().
bool wifiRfuSend(WifiRfu *w, uint16_t from, uint16_t to, const void *data, unsigned len);

// Services the station (WMI/HTC RX + IPv4 tick) and drains received UDP
// datagrams through RfuUdp. Call regularly from core 1 outside link frames.
void wifiRfuPoll(WifiRfu *w);

#ifdef __cplusplus
}
#endif
