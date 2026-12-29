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
#include "arm11/wifi_rfu.h"

static uint32_t wifiRfuNow(WifiRfu *const w)
{
	return (w->nowMsFn != NULL) ? w->nowMsFn(w->nowMsCtx) : 0u;
}

// Called by the station's IPv4 layer while wifiStationService() pumps RX
// frames. A HTC frame may carry at most one UDP datagram for our port.
static void wifiRfuUdpRx(void *const ctx, const uint32_t srcIp, const uint16_t srcPort,
                         const uint8_t *const data, const uint32_t len)
{
	WifiRfu *const w = (WifiRfu*)ctx;
	if(w == NULL || data == NULL || len > RFU_UDP_MAX_DATAGRAM || len > 0xFFFFu)
	{
		if(w != NULL) w->rxDropped++;
		return;
	}
	if(w->rxCount >= WIFI_RFU_RX_QUEUE)
	{
		w->rxDropped++;
		return;
	}
	WifiRfuDatagram *const d = &w->rxq[(w->rxHead + w->rxCount) % WIFI_RFU_RX_QUEUE];
	d->srcIp = srcIp;
	d->srcPort = srcPort;
	d->len = (uint16_t)len;
	if(len != 0) memcpy(d->data, data, len);
	w->rxCount++;
	w->rxQueued++;
}

static bool wifiRfuHwSendUnicast(void *const ctx, const RfuUdpAddr *const dst,
                                 const void *const data, const unsigned len)
{
	WifiRfu *const w = (WifiRfu*)ctx;
	if(w == NULL || w->station == NULL || dst == NULL) return false;
	return wifiStationUdpSend(w->station, dst->ip, dst->port, data, len, wifiRfuNow(w));
}

static bool wifiRfuHwSendBroadcast(void *const ctx, const void *const data, const unsigned len)
{
	WifiRfu *const w = (WifiRfu*)ctx;
	if(w == NULL || w->station == NULL) return false;
	return wifiStationUdpBroadcast(w->station, w->localPort, data, len);
}

static int wifiRfuHwRecv(void *const ctx, RfuUdpAddr *const src, void *const buf,
                         const unsigned cap)
{
	WifiRfu *const w = (WifiRfu*)ctx;
	if(w == NULL || buf == NULL) return -1;
	if(w->rxCount == 0) return 0;
	const WifiRfuDatagram *const d = &w->rxq[w->rxHead];
	if(src != NULL)
	{
		src->ip = d->srcIp;
		src->port = d->srcPort;
		src->pad = 0;
	}
	const unsigned n = d->len;
	w->rxHead = (uint8_t)((w->rxHead + 1u) % WIFI_RFU_RX_QUEUE);
	w->rxCount--;
	if(n > cap) return -1;
	if(n != 0) memcpy(buf, d->data, n);
	return (int)n;
}

static uint32_t wifiRfuHwNowMs(void *const ctx)
{
	return wifiRfuNow((WifiRfu*)ctx);
}

static const RfuUdpHwOps g_wifiRfuHwOps =
{
	.init           = NULL, // The station is already bound to the UDP port.
	.shutdown       = NULL,
	.send_unicast   = wifiRfuHwSendUnicast,
	.send_broadcast = wifiRfuHwSendBroadcast,
	.recv           = wifiRfuHwRecv,
	.nowMs          = wifiRfuHwNowMs,
};

bool wifiRfuInit(WifiRfu *const w, WifiStation *const station, const uint16_t localPort,
                 uint32_t (*const nowMsFn)(void *ctx), void *const nowMsCtx,
                 const uint16_t localId, const RfuUdpDeliverFn deliver, void *const deliverCtx)
{
	if(w == NULL || station == NULL || !wifiStationReady(station)) return false;
	memset(w, 0, sizeof(*w));
	w->station = station;
	w->localPort = localPort;
	w->nowMsFn = nowMsFn;
	w->nowMsCtx = nowMsCtx;
	if(!rfuUdpInit(&w->udp, &g_wifiRfuHwOps, w, localId, deliver, deliverCtx))
		return false;
	station->udpRx = wifiRfuUdpRx;
	station->udpRxCtx = w;
	w->ready = true;
	return true;
}

void wifiRfuShutdown(WifiRfu *const w)
{
	if(w == NULL) return;
	if(w->ready)
	{
		rfuUdpShutdown(&w->udp);
		if(w->station != NULL && w->station->udpRx == wifiRfuUdpRx &&
		   w->station->udpRxCtx == w)
		{
			w->station->udpRx = NULL;
			w->station->udpRxCtx = NULL;
		}
	}
	w->ready = false;
}

bool wifiRfuSend(WifiRfu *const w, const uint16_t from, const uint16_t to,
                 const void *const data, const unsigned len)
{
	if(w == NULL || !w->ready) return false;
	return rfuUdpSend(&w->udp, from, to, data, len);
}

void wifiRfuPoll(WifiRfu *const w)
{
	if(w == NULL || !w->ready || w->station == NULL) return;
	w->polls++;
	wifiStationService(w->station, wifiRfuNow(w));
	rfuUdpPoll(&w->udp);
}
