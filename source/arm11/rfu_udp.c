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

#include <string.h>
#include "arm11/rfu_udp.h"

unsigned rfuUdpEncode(const uint16_t src, const uint16_t dst, const void *const payload,
                      const unsigned len, uint8_t *const out, const unsigned outCap)
{
	if(payload == NULL || out == NULL || len == 0 || len > LINK_RFU_MAX_PKT ||
	   outCap < RFU_UDP_HEADER_SIZE + len)
		return 0;

	out[0] = RFU_UDP_MAGIC0;
	out[1] = RFU_UDP_MAGIC1;
	out[2] = RFU_UDP_VERSION;
	out[3] = (uint8_t)len;
	out[4] = (uint8_t)(src & 0xFFu);
	out[5] = (uint8_t)(src >> 8);
	out[6] = (uint8_t)(dst & 0xFFu);
	out[7] = (uint8_t)(dst >> 8);
	memcpy(out + RFU_UDP_HEADER_SIZE, payload, len);
	return RFU_UDP_HEADER_SIZE + len;
}

unsigned rfuUdpDecode(const uint8_t *const buf, const unsigned len, uint16_t *const src,
                      uint16_t *const dst, const uint8_t **const payload)
{
	if(buf == NULL || len < RFU_UDP_HEADER_SIZE || len > RFU_UDP_MAX_DATAGRAM)
		return 0;
	if(buf[0] != RFU_UDP_MAGIC0 || buf[1] != RFU_UDP_MAGIC1 || buf[2] != RFU_UDP_VERSION)
		return 0;
	const unsigned plen = buf[3];
	if(plen == 0 || plen > LINK_RFU_MAX_PKT || len != RFU_UDP_HEADER_SIZE + plen)
		return 0;

	if(src != NULL) *src = (uint16_t)(buf[4] | ((uint16_t)buf[5] << 8));
	if(dst != NULL) *dst = (uint16_t)(buf[6] | ((uint16_t)buf[7] << 8));
	if(payload != NULL) *payload = buf + RFU_UDP_HEADER_SIZE;
	return plen;
}

static bool peerFresh(const RfuUdpPeer *const p, const uint32_t nowMs)
{
	if(!p->used) return false;
	// Wrap-safe age comparison.
	return (int32_t)(nowMs - p->lastSeenMs) <= (int32_t)RFU_UDP_PEER_TTL_MS;
}

static void peerLearn(RfuUdp *const u, const uint16_t node, const RfuUdpAddr *const addr,
                      const uint32_t nowMs)
{
	if(node == 0 || node == RFU_UDP_ID_BROADCAST || node == u->localId) return;

	RfuUdpPeer *freeSlot = NULL;
	RfuUdpPeer *oldest = &u->peers[0];
	for(unsigned i = 0; i < RFU_UDP_MAX_PEERS; i++)
	{
		RfuUdpPeer *const p = &u->peers[i];
		if(p->used && p->node == node)
		{
			p->addr = *addr;
			p->lastSeenMs = nowMs;
			return;
		}
		if(!p->used && freeSlot == NULL) freeSlot = p;
		if(p->used && (int32_t)(p->lastSeenMs - oldest->lastSeenMs) < 0) oldest = p;
	}

	RfuUdpPeer *const slot = freeSlot != NULL ? freeSlot : oldest;
	slot->used = true;
	slot->node = node;
	slot->addr = *addr;
	slot->lastSeenMs = nowMs;
}

bool rfuUdpLookupPeer(const RfuUdp *const u, const uint16_t node, RfuUdpAddr *const out,
                      const uint32_t nowMs)
{
	if(u == NULL || node == 0 || node == RFU_UDP_ID_BROADCAST) return false;
	for(unsigned i = 0; i < RFU_UDP_MAX_PEERS; i++)
	{
		const RfuUdpPeer *const p = &u->peers[i];
		if(p->used && p->node == node)
		{
			if(!peerFresh(p, nowMs)) return false;
			if(out != NULL) *out = p->addr;
			return true;
		}
	}
	return false;
}

bool rfuUdpInit(RfuUdp *const u, const RfuUdpHwOps *const hw, void *const hwCtx,
                const uint16_t localId, const RfuUdpDeliverFn deliver, void *const deliverCtx)
{
	if(u == NULL || hw == NULL || localId == 0 || localId == RFU_UDP_ID_BROADCAST)
		return false;
	memset(u, 0, sizeof(*u));
	u->hw = hw;
	u->hwCtx = hwCtx;
	u->localId = localId;
	u->deliver = deliver;
	u->deliverCtx = deliverCtx;

	if(hw->init != NULL && !hw->init(hwCtx, RFU_UDP_PORT))
		return false;
	u->ready = true;
	return true;
}

void rfuUdpShutdown(RfuUdp *const u)
{
	if(u == NULL) return;
	if(u->ready && u->hw != NULL && u->hw->shutdown != NULL)
		u->hw->shutdown(u->hwCtx);
	u->ready = false;
}

bool rfuUdpSend(RfuUdp *const u, const uint16_t from, const uint16_t to,
                const void *const data, const unsigned len)
{
	if(u == NULL || !u->ready || u->hw == NULL || data == NULL)
		return false;
	if(len == 0 || len > LINK_RFU_MAX_PKT || from != u->localId || to == 0)
	{
		if(u != NULL) u->txErrors++;
		return false;
	}

	uint8_t buf[RFU_UDP_MAX_DATAGRAM];
	const unsigned total = rfuUdpEncode(u->localId, to, data, len, buf, sizeof(buf));
	if(total == 0)
	{
		u->txErrors++;
		return false;
	}

	const uint32_t nowMs = u->hw->nowMs != NULL ? u->hw->nowMs(u->hwCtx) : 0u;
	bool ok;
	if(to == RFU_UDP_ID_BROADCAST)
	{
		ok = u->hw->send_broadcast(u->hwCtx, buf, total);
		if(ok) u->txBroadcast++;
	}
	else
	{
		RfuUdpAddr addr;
		if(rfuUdpLookupPeer(u, to, &addr, nowMs))
		{
			ok = u->hw->send_unicast(u->hwCtx, &addr, buf, total);
			if(ok)
				u->txUnicast++;
			else
			{
				// Peer address stale or unreachable: forget it and fall back
				// to broadcast so the packet can still reach the target.
				for(unsigned i = 0; i < RFU_UDP_MAX_PEERS; i++)
					if(u->peers[i].used && u->peers[i].node == to)
						u->peers[i].used = false;
				ok = u->hw->send_broadcast(u->hwCtx, buf, total);
				if(ok) u->txFallback++;
			}
		}
		else
		{
			// Unknown peer: broadcast; the envelope's destination node id
			// makes only the target node deliver it.
			ok = u->hw->send_broadcast(u->hwCtx, buf, total);
			if(ok) u->txFallback++;
		}
	}

	if(ok)
	{
		u->txPackets++;
		u->txBytes += len;
	}
	else
		u->txErrors++;
	return ok;
}

void rfuUdpPoll(RfuUdp *const u)
{
	if(u == NULL || !u->ready || u->hw == NULL || u->hw->recv == NULL)
		return;

	uint8_t buf[RFU_UDP_MAX_DATAGRAM];
	for(unsigned i = 0; i < RFU_UDP_POLL_MAX; i++)
	{
		RfuUdpAddr srcAddr = {0, 0, 0};
		const int n = u->hw->recv(u->hwCtx, &srcAddr, buf, sizeof(buf));
		if(n == 0) break;
		if(n < 0)
		{
			u->rxErrors++;
			break;
		}
		u->rxPackets++;
		u->rxBytes += (unsigned)n;

		uint16_t src = 0, dst = 0;
		const uint8_t *payload = NULL;
		const unsigned plen = rfuUdpDecode(buf, (unsigned)n, &src, &dst, &payload);
		if(plen == 0)
		{
			if((unsigned)n < RFU_UDP_HEADER_SIZE) u->rxBadLength++;
			else if(buf[0] != RFU_UDP_MAGIC0 || buf[1] != RFU_UDP_MAGIC1) u->rxBadMagic++;
			else if(buf[2] != RFU_UDP_VERSION) u->rxBadVersion++;
			else u->rxBadLength++;
			continue;
		}
		if(src == u->localId)
		{
			u->rxOwn++;
			continue;
		}

		const uint32_t nowMs = u->hw->nowMs != NULL ? u->hw->nowMs(u->hwCtx) : 0u;
		peerLearn(u, src, &srcAddr, nowMs);

		if(dst != u->localId && dst != RFU_UDP_ID_BROADCAST)
		{
			u->rxIgnored++;
			continue;
		}
		u->rxDelivered++;
		if(u->deliver != NULL)
			u->deliver(u->deliverCtx, src, payload, plen);
	}
}
