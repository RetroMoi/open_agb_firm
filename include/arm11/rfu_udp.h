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

// RFU1 packet transport over an unreliable datagram network (UDP over IPv4).
// Portable C99 without OS dependencies so the whole layer can run on the
// ARM11 (with the minimal IPv4/UDP stack or an emulator HAL) and on the host
// (POSIX UDP sockets in tests).
//
// Datagram envelope (little endian):
//   u8  magic0 'O'
//   u8  magic1 'W'
//   u8  version (1)
//   u8  payload length (1..LINK_RFU_MAX_PKT)
//   u16 src node id
//   u16 dst node id (0xFFFF = broadcast)
//   u8  payload[len] (RFU1 packet from the wireless adapter model)
//
// Hardware/OS access is abstracted through RfuUdpHwOps:
//   - init binds the local UDP port; shutdown releases it;
//   - send_unicast sends to one peer address; send_broadcast sends to every
//     reachable peer on the local network (the HAL knows the broadcast
//     address / interface);
//   - recv pops one datagram without blocking (0 = none pending);
//   - nowMs is a free-running millisecond clock (peer mapping TTL).
//
// Peer mapping: the transport learns "node id -> address" from every valid
// received envelope (including broadcast and overheard traffic). Unicast
// packets to an unknown/stale peer fall back to broadcast; the envelope still
// carries the real destination node id so only the target delivers it. This
// makes discovery independent of any extra hello protocol and keeps working
// with multiple consoles on the same LAN (and a PC peer).

#include <stdbool.h>
#include <stdint.h>
#include "link_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RFU_UDP_MAGIC0       0x4Fu // 'O'
#define RFU_UDP_MAGIC1       0x57u // 'W'
#define RFU_UDP_VERSION      1u
#define RFU_UDP_HEADER_SIZE  8u
#define RFU_UDP_MAX_DATAGRAM (RFU_UDP_HEADER_SIZE + LINK_RFU_MAX_PKT)
#define RFU_UDP_PORT         47800u
#define RFU_UDP_MAX_PEERS    8u
#define RFU_UDP_PEER_TTL_MS  30000u
#define RFU_UDP_POLL_MAX     8u
#define RFU_UDP_ID_BROADCAST 0xFFFFu

// IPv4 address in host byte order (192.168.1.5 = 0xC0A80105); port host order.
typedef struct RfuUdpAddr
{
	uint32_t ip;
	uint16_t port;
	uint16_t pad;
} RfuUdpAddr;

typedef void (*RfuUdpDeliverFn)(void *ctx, uint16_t srcNode, const uint8_t *data, unsigned len);

typedef struct RfuUdpHwOps
{
	bool (*init)(void *ctx, uint16_t port);
	void (*shutdown)(void *ctx);
	bool (*send_unicast)(void *ctx, const RfuUdpAddr *dst, const void *data, unsigned len);
	bool (*send_broadcast)(void *ctx, const void *data, unsigned len);
	// Returns datagram length (>0), 0 when none pending, or <0 on error.
	int  (*recv)(void *ctx, RfuUdpAddr *src, void *buf, unsigned cap);
	uint32_t (*nowMs)(void *ctx);
} RfuUdpHwOps;

typedef struct RfuUdpPeer
{
	bool used;
	uint16_t node;
	RfuUdpAddr addr;
	uint32_t lastSeenMs;
} RfuUdpPeer;

typedef struct RfuUdp
{
	const RfuUdpHwOps *hw;
	void *hwCtx;
	uint16_t localId;
	RfuUdpDeliverFn deliver;
	void *deliverCtx;
	bool ready;

	RfuUdpPeer peers[RFU_UDP_MAX_PEERS];

	// Statistics (diagnostics / tests).
	uint32_t txPackets;
	uint32_t txUnicast;
	uint32_t txBroadcast;
	uint32_t txFallback;     // Unicast sent via broadcast (unknown/failed peer).
	uint32_t txErrors;
	uint32_t txBytes;
	uint32_t rxPackets;
	uint32_t rxDelivered;
	uint32_t rxIgnored;      // Valid envelope for another node.
	uint32_t rxOwn;          // Own packet looped back by the network.
	uint32_t rxBadMagic;
	uint32_t rxBadVersion;
	uint32_t rxBadLength;
	uint32_t rxErrors;       // HAL recv error.
	uint32_t rxBytes;
} RfuUdp;

// Encode an RFU1 packet into an envelope. Returns total length or 0 on error.
unsigned rfuUdpEncode(uint16_t src, uint16_t dst, const void *payload, unsigned len,
                      uint8_t *out, unsigned outCap);

// Decode/validate an envelope. Returns payload length (0 on invalid envelope).
unsigned rfuUdpDecode(const uint8_t *buf, unsigned len, uint16_t *src, uint16_t *dst,
                      const uint8_t **payload);

bool rfuUdpInit(RfuUdp *u, const RfuUdpHwOps *hw, void *hwCtx, uint16_t localId,
                RfuUdpDeliverFn deliver, void *deliverCtx);
void rfuUdpShutdown(RfuUdp *u);

// Send an RFU1 packet (non-blocking). Returns false when the HAL could not
// accept any copy of the datagram.
bool rfuUdpSend(RfuUdp *u, uint16_t from, uint16_t to, const void *data, unsigned len);

// Drain pending datagrams (bounded by RFU_UDP_POLL_MAX per call).
void rfuUdpPoll(RfuUdp *u);

// Looks up a fresh peer address (for diagnostics / tests).
bool rfuUdpLookupPeer(const RfuUdp *u, uint16_t node, RfuUdpAddr *out, uint32_t nowMs);

#ifdef __cplusplus
}
#endif
