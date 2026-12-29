/*
 * Host wrapper around the real ARM11 link channel state machine
 * (source/arm11/link_channel.c) + RFU relay (source/arm11/link_rfu.c)
 * + real IR transport (source/arm11/rfu_ir.c) for the virtual GBA harness
 * (tools/emu/virtual_link.py, ctypes).
 *
 * Two modes:
 *  - direct: RFU packets go through a Python medium callback (existing tests)
 *  - IR:     RFU packets go through the real rfu_ir.c driver, backed by a
 *            simulated SC16IS750 (FIFOs, registers, IRQ line, IrDA timing at
 *            115200 bps) and a shared half-duplex infrared medium between all
 *            attached virtual consoles.
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "link_proto.h"
#include "link_rfu.h"
#include "arm11/rfu_ir.h"
#include "arm11/rfu_udp.h"
#include "arm11/rfu_transport.h"
#include "arm11/wifi_rfu.h"
#include "arm11/link_channel.h"

#define SIM_IR_MAX_LINKS  4u
#define SIM_IR_BYTE_US    87u // 10 bits @ 115200 bps
#define SIM_UDP_MAX_LINKS 8u
#define SIM_UDP_RX_QUEUE  32u
#define SIM_WIFI_MAX_LINKS 8u

typedef struct SimLink SimLink;

typedef struct
{
	RfuIrIrqFn irqFn;
	void *irqArg;
	uint8_t lcr, mcr, efcr, ier, fcr, tlr, iodir, iostate, ioctl, efr;
	uint8_t dll, dlh;
	uint8_t rxFifo[64];
	unsigned rxCount;
	uint8_t txFifo[64];
	unsigned txCount;
	uint32_t txAccUs;
} SimIrChip;

typedef struct
{
	uint16_t len;
	RfuUdpAddr src;
	uint8_t data[RFU_UDP_MAX_DATAGRAM];
} SimUdpDatagram;

struct SimLink
{
	LinkChannel ch;
	LinkRfu rfu;
	RfuIr ir;
	SimIrChip chip;
	bool irMode;
	// Datagram (Wi-Fi/UDP-like) transport mode: portable rfu_udp.c over an
	// in-process shared medium with the same semantics as a LAN broadcast
	// domain (packets queue in the destination endpoint until polled).
	bool udpMode;
	RfuUdp udp;
	RfuUdpAddr udpAddr;
	SimUdpDatagram udpRx[SIM_UDP_RX_QUEUE];
	unsigned udpRxHead;
	unsigned udpRxTail;
	unsigned udpRxCount;
	uint32_t udpRxQueueDrops;
	uint32_t udpNowMs;
	// W4 Wi-Fi transport mode: real RfuTransport + wifi_rfu.c + rfu_udp.c
	// over a stub WifiStation backed by the same in-process virtual LAN.
	bool wifiMode;
	WifiStation wifiStation;
	WifiRfu wifi;
	RfuTransport wifiTransport;
	uint32_t wifiStubTx;
};

static SimLink *g_irLinks[SIM_IR_MAX_LINKS];
static uint32_t g_irTimeUs;
static SimLink *g_udpLinks[SIM_UDP_MAX_LINKS];
static SimLink *g_wifiLinks[SIM_WIFI_MAX_LINKS];

// ---------------------------------------------------------------------------
// Simulated IR world (time, 115200 bps serialization, medium)
// ---------------------------------------------------------------------------
static void irDeliverByte(const int from, const uint8_t b)
{
	for(unsigned j = 0; j < SIM_IR_MAX_LINKS; j++)
	{
		SimLink *const peer = g_irLinks[j];
		if(peer == NULL || j == (unsigned)from) continue;
		SimIrChip *const c = &peer->chip;
		if(c->efcr & 0x02u) continue; // receiver disabled while transmitting
		if(c->rxCount < sizeof(c->rxFifo)) c->rxFifo[c->rxCount++] = b;
	}
}

// Advance global IR time without running callbacks (safe from inside I2C ops).
static void irAdvanceTimeOnly(uint32_t us)
{
	g_irTimeUs += us;
	for(unsigned i = 0; i < SIM_IR_MAX_LINKS; i++)
	{
		SimLink *const s = g_irLinks[i];
		if(s == NULL) continue;
		SimIrChip *const c = &s->chip;
		if(c->txCount == 0u) { c->txAccUs = 0; continue; }
		c->txAccUs += us;
		while(c->txAccUs >= SIM_IR_BYTE_US)
		{
			c->txAccUs -= SIM_IR_BYTE_US;
			if(c->txCount == 0u) { c->txAccUs = 0; break; }
			const uint8_t b = c->txFifo[0];
			memmove(&c->txFifo[0], &c->txFifo[1], --c->txCount);
			irDeliverByte((int)i, b);
			if(c->txCount == 0u) { c->txAccUs = 0; break; }
		}
	}
}

static bool chipHasIrq(const SimIrChip *const c)
{
	const unsigned txTrig = (c->tlr & 0x0Fu) ? (unsigned)(c->tlr & 0x0Fu) * 4u : 8u;
	if((c->ier & 0x02u) && (64u - c->txCount) >= txTrig) return true;
	if((c->ier & 0x01u) && c->rxCount != 0u) return true;
	return false;
}

static void irPumpIrqs(void)
{
	for(unsigned iter = 0; iter < 256u; iter++)
	{
		bool did = false;
		for(unsigned i = 0; i < SIM_IR_MAX_LINKS; i++)
		{
			SimLink *const s = g_irLinks[i];
			if(s == NULL) continue;
			SimIrChip *const c = &s->chip;
			if(c->irqFn != NULL && chipHasIrq(c))
			{
				c->irqFn(c->irqArg);
				did = true;
			}
		}
		if(!did) break;
	}
}

static void irWorldAdvanceTo(const uint32_t targetUs)
{
	while((int32_t)(targetUs - g_irTimeUs) > 0)
	{
		uint32_t step = targetUs - g_irTimeUs;
		if(step > 50u) step = 50u;
		irAdvanceTimeOnly(step);
		for(unsigned i = 0; i < SIM_IR_MAX_LINKS; i++)
		{
			SimLink *const s = g_irLinks[i];
			if(s != NULL) rfuIrPoll(&s->ir);
		}
		irPumpIrqs();
	}
}

// ---------------------------------------------------------------------------
// Simulated SC16IS750 hardware ops (ctx = SimLink*)
// ---------------------------------------------------------------------------
static bool mockWrite(void *const ctx, const uint8_t reg, const uint8_t *const data, const uint32_t len)
{
	SimLink *const s = (SimLink*)ctx;
	SimIrChip *const c = &s->chip;
	irAdvanceTimeOnly(25u); // approximate I2C transaction time

	if(reg == IR_REG_FIFO && (c->lcr & 0x80u) == 0u) // THR
	{
		for(uint32_t i = 0; i < len; i++)
		{
			if(c->txCount >= sizeof(c->txFifo)) return false;
			c->txFifo[c->txCount++] = data[i];
		}
		return true;
	}
	if(reg == IR_REG_FIFO) // DLL
	{
		if(len >= 1) c->dll = data[0];
		return true;
	}
	if(reg == IR_REG_IER)
	{
		if(c->lcr & 0x80u) { if(len >= 1) c->dlh = data[0]; }
		else if(len >= 1) c->ier = data[0];
		return true;
	}
	if(reg == IR_REG_FCR)
	{
		if(c->lcr == 0xBFu) { if(len >= 1) c->efr = data[0]; }
		else if(len >= 1)
		{
			c->fcr = data[0];
			if(data[0] & 0x02u) c->rxCount = 0;
			if(data[0] & 0x04u) { c->txCount = 0; c->txAccUs = 0; }
		}
		return true;
	}
	if(len < 1) return true;
	switch(reg)
	{
		case IR_REG_LCR:    c->lcr = data[0]; break;
		case IR_REG_MCR:    c->mcr = data[0]; break;
		case IR_REG_TLR:    c->tlr = data[0]; break;
		case IR_REG_IODIR:  c->iodir = data[0]; break;
		case IR_REG_IOSTATE:c->iostate = data[0]; break;
		case IR_REG_IOCTL:
			if(data[0] & 0x08u) // SRESET self-clearing, resets the device.
			{
				c->lcr = 0x1Du; c->mcr = 0; c->efcr = 0; c->ier = 0;
				c->fcr = 0; c->tlr = 0; c->iodir = 0; c->iostate = 0;
				c->ioctl = 0; c->efr = 0;
				c->rxCount = 0; c->txCount = 0; c->txAccUs = 0;
				return false; // Datasheet note [8]: reset write is NACKed.
			}
			c->ioctl = data[0];
			break;
		case IR_REG_EFCR:   c->efcr = data[0]; break;
		default: break;
	}
	return true;
}

static bool mockRead(void *const ctx, const uint8_t reg, uint8_t *const data, const uint32_t len)
{
	SimLink *const s = (SimLink*)ctx;
	SimIrChip *const c = &s->chip;
	irAdvanceTimeOnly(40u); // approximate I2C transaction time

	switch(reg)
	{
		case IR_REG_FIFO: // RHR
			for(uint32_t i = 0; i < len; i++)
			{
				if(c->rxCount != 0u)
				{
					data[i] = c->rxFifo[0];
					memmove(&c->rxFifo[0], &c->rxFifo[1], --c->rxCount);
				}
				else data[i] = 0;
			}
			break;
		case IR_REG_IIR:
			if(len >= 1)
			{
				uint8_t iir = 0x01u;
				if(c->ier & 0x02u)
				{
					const unsigned txTrig = (c->tlr & 0x0Fu) ? (unsigned)(c->tlr & 0x0Fu) * 4u : 8u;
					if((64u - c->txCount) >= txTrig) iir = 0x02u;
				}
				if(iir == 0x01u && (c->ier & 0x01u) && c->rxCount != 0u) iir = 0x04u;
				data[0] = iir;
			}
			break;
		case IR_REG_LSR:
			if(len >= 1) data[0] = (uint8_t)((c->txCount == 0u ? 0x60u : 0x00u) |
			                                 (c->rxCount ? 0x01u : 0u));
			break;
		case IR_REG_TXLVL:
			if(len >= 1) data[0] = (uint8_t)(64u - c->txCount);
			break;
		case IR_REG_RXLVL:
			if(len >= 1) data[0] = (uint8_t)c->rxCount;
			break;
		case IR_REG_LCR: if(len >= 1) data[0] = c->lcr; break;
		case IR_REG_MCR: if(len >= 1) data[0] = c->mcr; break;
		default:
			for(uint32_t i = 0; i < len; i++) data[i] = 0;
			break;
	}
	return true;
}

static bool mockInit(void *const ctx, const RfuIrIrqFn irqFn, void *const irqArg)
{
	SimLink *const s = (SimLink*)ctx;
	SimIrChip *const c = &s->chip;
	memset(c, 0, sizeof(*c));
	c->irqFn = irqFn;
	c->irqArg = irqArg;
	c->lcr = 0x1Du;
	return true;
}

static void mockShutdown(void *const ctx)
{
	SimLink *const s = (SimLink*)ctx;
	s->chip.irqFn = NULL;
	s->chip.irqArg = NULL;
}

static uint32_t mockCriticalEnter(void *const ctx) { (void)ctx; return 0; }
static void mockCriticalLeave(void *const ctx, const uint32_t st) { (void)ctx; (void)st; }
static uint32_t mockNowUs(void *const ctx) { (void)ctx; return g_irTimeUs; }

static void mockDelayUs(void *const ctx, const uint32_t us)
{
	(void)ctx;
	irAdvanceTimeOnly(us);
}

static const RfuIrHwOps g_irHwOps =
{
	.init          = mockInit,
	.shutdown      = mockShutdown,
	.write         = mockWrite,
	.read          = mockRead,
	.criticalEnter = mockCriticalEnter,
	.criticalLeave = mockCriticalLeave,
	.nowUs         = mockNowUs,
	.delayUs       = mockDelayUs,
};

static bool irLinkSendCb(void *const ctx, const uint16_t from, const uint16_t to,
                         const void *const data, const unsigned len)
{
	SimLink *const s = (SimLink*)ctx;
	(void)from;
	return rfuIrSend(&s->ir, to, data, len);
}

static void irLinkDeliverCb(void *const ctx, const uint16_t src, const uint8_t *const data,
                            const unsigned len)
{
	SimLink *const s = (SimLink*)ctx;
	linkRfuPush(&s->rfu, src, data, len);
}

// ---------------------------------------------------------------------------
// In-process datagram medium (W0 virtual Wi-Fi/UDP transport)
// ---------------------------------------------------------------------------
static void udpQueuePush(SimLink *const dst, const RfuUdpAddr *const src,
                         const void *const data, const unsigned len)
{
	if(dst == NULL || dst->udpRxCount >= SIM_UDP_RX_QUEUE)
	{
		if(dst != NULL) dst->udpRxQueueDrops++;
		return;
	}
	SimUdpDatagram *const d = &dst->udpRx[dst->udpRxHead];
	d->src = *src;
	d->len = (uint16_t)(len > RFU_UDP_MAX_DATAGRAM ? RFU_UDP_MAX_DATAGRAM : len);
	memcpy(d->data, data, d->len);
	dst->udpRxHead = (dst->udpRxHead + 1u) % SIM_UDP_RX_QUEUE;
	dst->udpRxCount++;
}

static bool udpIndexEqual(const SimLink *const s, const RfuUdpAddr *const addr)
{
	return s->udpAddr.ip == addr->ip && s->udpAddr.port == addr->port;
}

static bool udpHwInit(void *const ctx, const uint16_t port)
{
	SimLink *const s = (SimLink*)ctx;
	if(port != RFU_UDP_PORT) return false;
	s->udpRxHead = s->udpRxTail = s->udpRxCount = 0;
	s->udpRxQueueDrops = 0;
	return true;
}

static void udpHwShutdown(void *const ctx)
{
	(void)ctx;
}

static bool udpHwSendUnicast(void *const ctx, const RfuUdpAddr *const dst,
                             const void *const data, const unsigned len)
{
	SimLink *const self = (SimLink*)ctx;
	for(unsigned i = 0; i < SIM_UDP_MAX_LINKS; i++)
	{
		SimLink *const s = g_udpLinks[i];
		if(s == NULL || s == self) continue;
		if(!udpIndexEqual(s, dst)) continue;
		udpQueuePush(s, &self->udpAddr, data, len);
		return true;
	}
	return false;
}

static bool udpHwSendBroadcast(void *const ctx, const void *const data, const unsigned len)
{
	SimLink *const self = (SimLink*)ctx;
	// A shared LAN broadcast reaches every station, including the sender
	// (own-echo is discarded by rfuUdpPoll, as on real UDP sockets).
	udpQueuePush(self, &self->udpAddr, data, len);
	for(unsigned i = 0; i < SIM_UDP_MAX_LINKS; i++)
	{
		SimLink *const s = g_udpLinks[i];
		if(s == NULL || s == self) continue;
		udpQueuePush(s, &self->udpAddr, data, len);
	}
	return true;
}

static int udpHwRecv(void *const ctx, RfuUdpAddr *const src, void *const buf, const unsigned cap)
{
	SimLink *const s = (SimLink*)ctx;
	if(s->udpRxCount == 0) return 0;
	SimUdpDatagram *const d = &s->udpRx[s->udpRxTail];
	if(src != NULL) *src = d->src;
	unsigned n = d->len;
	if(n > cap) n = cap;
	memcpy(buf, d->data, n);
	s->udpRxTail = (s->udpRxTail + 1u) % SIM_UDP_RX_QUEUE;
	s->udpRxCount--;
	return (int)n;
}

static uint32_t udpHwNowMs(void *const ctx)
{
	return ((SimLink*)ctx)->udpNowMs;
}

static const RfuUdpHwOps g_udpHwOps =
{
	.init           = udpHwInit,
	.shutdown       = udpHwShutdown,
	.send_unicast   = udpHwSendUnicast,
	.send_broadcast = udpHwSendBroadcast,
	.recv           = udpHwRecv,
	.nowMs          = udpHwNowMs,
};

static bool udpLinkSendCb(void *const ctx, const uint16_t from, const uint16_t to,
                          const void *const data, const unsigned len)
{
	SimLink *const s = (SimLink*)ctx;
	return rfuUdpSend(&s->udp, from, to, data, len);
}

static void udpLinkDeliverCb(void *const ctx, const uint16_t src, const uint8_t *const data,
                             const unsigned len)
{
	SimLink *const s = (SimLink*)ctx;
	linkRfuPush(&s->rfu, src, data, len);
}

void simUdpWorldReset(void)
{
	memset(g_udpLinks, 0, sizeof(g_udpLinks));
}

// ---------------------------------------------------------------------------
// W4 Wi-Fi transport mode: stub WifiStation over the same virtual LAN
// (IPs 127.0.0.1..8), real RfuTransport/wifi_rfu.c/rfu_udp.c below.
// ---------------------------------------------------------------------------
static SimLink *wifiSelf(const WifiStation *const st)
{
	for(unsigned i = 0; i < SIM_WIFI_MAX_LINKS; i++)
		if(g_wifiLinks[i] != NULL && &g_wifiLinks[i]->wifiStation == st)
			return g_wifiLinks[i];
	return NULL;
}

static void wifiDeliver(SimLink *const dst, const uint32_t srcIp, const uint8_t *const data,
                        const uint32_t len)
{
	WifiStation *const st = &dst->wifiStation;
	if(st->udpRx != NULL) st->udpRx(st->udpRxCtx, srcIp, RFU_UDP_PORT, data, len);
}

int wifiStationService(WifiStation *const s, const uint32_t nowMs)
{
	(void)s;
	(void)nowMs;
	return 0;
}

bool wifiStationUdpSend(WifiStation *const s, const uint32_t dstIp, const uint16_t dstPort,
                        const void *const data, const uint32_t len, const uint32_t nowMs)
{
	(void)dstPort;
	(void)nowMs;
	SimLink *const self = wifiSelf(s);
	if(self == NULL || data == NULL) return false;
	for(unsigned i = 0; i < SIM_WIFI_MAX_LINKS; i++)
	{
		SimLink *const dst = g_wifiLinks[i];
		if(dst == NULL || dst == self || dst->udpAddr.ip != dstIp) continue;
		self->wifiStubTx++;
		wifiDeliver(dst, self->udpAddr.ip, (const uint8_t*)data, len);
		return true;
	}
	return false;
}

bool wifiStationUdpBroadcast(WifiStation *const s, const uint16_t dstPort, const void *const data,
                             const uint32_t len)
{
	(void)dstPort;
	SimLink *const self = wifiSelf(s);
	if(self == NULL || data == NULL) return false;
	self->wifiStubTx++;
	for(unsigned i = 0; i < SIM_WIFI_MAX_LINKS; i++)
	{
		// Broadcast reaches every station including the sender (own echo is
		// discarded by rfuUdpPoll, as on a real LAN).
		if(g_wifiLinks[i] != NULL)
			wifiDeliver(g_wifiLinks[i], self->udpAddr.ip, (const uint8_t*)data, len);
	}
	return true;
}

bool wifiStationReady(const WifiStation *const s)
{
	return s != NULL && s->stage == WIFI_STAGE_READY;
}

uint32_t wifiStationIp(const WifiStation *const s)
{
	return s != NULL ? s->net.ip : 0u;
}

static uint32_t wifiSimNowMs(void *const ctx)
{
	return ((SimLink*)ctx)->udpNowMs;
}

static bool wifiTransportInit(void *const ctx, const uint16_t localId,
                              const RfuTransportDeliverFn deliver, void *const deliverCtx)
{
	SimLink *const s = (SimLink*)ctx;
	return wifiRfuInit(&s->wifi, &s->wifiStation, RFU_UDP_PORT, wifiSimNowMs, s,
	                   localId, deliver, deliverCtx);
}

static void wifiTransportShutdown(void *const ctx)
{
	wifiRfuShutdown(&((SimLink*)ctx)->wifi);
}

static bool wifiTransportSend(void *const ctx, const uint16_t from, const uint16_t to,
                              const void *const data, const unsigned len)
{
	return wifiRfuSend(&((SimLink*)ctx)->wifi, from, to, data, len);
}

static void wifiTransportPoll(void *const ctx)
{
	wifiRfuPoll(&((SimLink*)ctx)->wifi);
}

static const RfuTransportOps g_wifiTransportOps =
{
	.init     = wifiTransportInit,
	.shutdown = wifiTransportShutdown,
	.send     = wifiTransportSend,
	.poll     = wifiTransportPoll,
};

static bool wifiLinkSendCb(void *const ctx, const uint16_t from, const uint16_t to,
                           const void *const data, const unsigned len)
{
	SimLink *const s = (SimLink*)ctx;
	return rfuTransportSend(&s->wifiTransport, from, to, data, len);
}

static void wifiLinkDeliverCb(void *const ctx, const uint16_t src, const uint8_t *const data,
                              const unsigned len)
{
	SimLink *const s = (SimLink*)ctx;
	linkRfuPush(&s->rfu, src, data, len);
}

void simWifiWorldReset(void)
{
	memset(g_wifiLinks, 0, sizeof(g_wifiLinks));
}

void simInitWifi(SimLink *const s, const uint32_t timeout, const uint16_t id)
{
	memset(s, 0, sizeof(*s));
	s->wifiMode = true;
	unsigned slot = SIM_WIFI_MAX_LINKS;
	for(unsigned i = 0; i < SIM_WIFI_MAX_LINKS; i++)
		if(g_wifiLinks[i] == NULL) { slot = i; break; }
	if(slot == SIM_WIFI_MAX_LINKS) return;
	s->udpAddr.ip = 0x7F000001u + slot; // 127.0.0.1, .2, ...
	s->udpAddr.port = RFU_UDP_PORT;
	s->udpNowMs = 0;
	s->wifiStation.stage = WIFI_STAGE_READY;
	s->wifiStation.net.ip = s->udpAddr.ip;
	g_wifiLinks[slot] = s;
	linkRfuInit(&s->rfu, id, wifiLinkSendCb, s);
	linkChannelInit(&s->ch, timeout, &s->rfu);
	if(!rfuTransportInit(&s->wifiTransport, &g_wifiTransportOps, s, id,
	                     wifiLinkDeliverCb, s))
	{
		g_wifiLinks[slot] = NULL;
		s->wifiMode = false;
	}
}

// out[0..15]: RfuUdp txPackets, txUnicast, txBroadcast, txFallback, txErrors,
//             txBytes, rxPackets, rxDelivered, rxIgnored, rxOwn, rxBad(sum),
//             rxErrors, rxBytes, wifiRfu.rxDropped, wifiRfu.polls, stub tx
void simWifiStats(SimLink *const s, uint32_t *const out)
{
	const RfuUdp *const u = &s->wifi.udp;
	out[0] = u->txPackets;
	out[1] = u->txUnicast;
	out[2] = u->txBroadcast;
	out[3] = u->txFallback;
	out[4] = u->txErrors;
	out[5] = u->txBytes;
	out[6] = u->rxPackets;
	out[7] = u->rxDelivered;
	out[8] = u->rxIgnored;
	out[9] = u->rxOwn;
	out[10] = u->rxBadMagic + u->rxBadVersion + u->rxBadLength;
	out[11] = u->rxErrors;
	out[12] = u->rxBytes;
	out[13] = s->wifi.rxDropped;
	out[14] = s->wifi.polls;
	out[15] = s->wifiStubTx;
}

// ---------------------------------------------------------------------------
// Public C API used by tools/emu/virtual_link.py
// ---------------------------------------------------------------------------
void simIrWorldReset(void)
{
	memset(g_irLinks, 0, sizeof(g_irLinks));
	g_irTimeUs = 0;
}

void simInit(SimLink *const s, const uint32_t timeout, const uint16_t id,
             const LinkRfuSendFn send, void *const ctx)
{
	memset(s, 0, sizeof(*s));
	s->irMode = false;
	s->udpMode = false;
	linkRfuInit(&s->rfu, id, send, ctx);
	linkChannelInit(&s->ch, timeout, &s->rfu);
}

void simInitUdp(SimLink *const s, const uint32_t timeout, const uint16_t id)
{
	memset(s, 0, sizeof(*s));
	s->irMode = false;
	s->udpMode = true;
	unsigned slot = SIM_UDP_MAX_LINKS;
	for(unsigned i = 0; i < SIM_UDP_MAX_LINKS; i++)
		if(g_udpLinks[i] == NULL) { slot = i; break; }
	if(slot == SIM_UDP_MAX_LINKS) return;
	s->udpAddr.ip = 0x7F000001u + slot; // 127.0.0.1, .2, ...
	s->udpAddr.port = RFU_UDP_PORT;
	s->udpNowMs = 0;
	g_udpLinks[slot] = s;
	linkRfuInit(&s->rfu, id, udpLinkSendCb, s);
	linkChannelInit(&s->ch, timeout, &s->rfu);
	if(!rfuUdpInit(&s->udp, &g_udpHwOps, s, id, udpLinkDeliverCb, s))
	{
		g_udpLinks[slot] = NULL;
		s->udpMode = false;
	}
}

void simInitIr(SimLink *const s, const uint32_t timeout, const uint16_t id)
{
	memset(s, 0, sizeof(*s));
	s->irMode = true;
	linkRfuInit(&s->rfu, id, irLinkSendCb, s);
	linkChannelInit(&s->ch, timeout, &s->rfu);
	for(unsigned i = 0; i < SIM_IR_MAX_LINKS; i++)
	{
		if(g_irLinks[i] == NULL)
		{
			g_irLinks[i] = s;
			break;
		}
	}
	(void)rfuIrInit(&s->ir, &g_irHwOps, s, id, irLinkDeliverCb, s);
}

int simStep(SimLink *const s, const uint32_t in, const uint32_t now)
{
	if(s->udpMode || s->wifiMode)
		s->udpNowMs = (uint32_t)(((uint64_t)now * 1000u) / 16777216u);
	linkChannelStep(&s->ch, (uint16_t)(in & LINK_WIRE_MASK), now);
	if(s->irMode)
	{
		// GBA cycles -> microseconds (16.777216 MHz). Global IR time advances
		// monotonically based on the fastest virtual console clock.
		const uint32_t nowUs = (uint32_t)(((uint64_t)now * 1000000u) / 16777216u);
		irWorldAdvanceTo(nowUs);
	}
	else if(s->udpMode)
	{
		rfuUdpPoll(&s->udp);
	}
	else if(s->wifiMode)
	{
		rfuTransportPoll(&s->wifiTransport);
	}
	return s->ch.active ? 1 : 0;
}

uint32_t simOut(const SimLink *const s)
{
	return s->ch.out;
}

void simPush(SimLink *const s, const uint16_t src, const void *const data, const unsigned len)
{
	linkRfuPush(&s->rfu, src, data, len);
}

uint32_t simQueued(const SimLink *const s)
{
	return linkRfuQueued(&s->rfu);
}

uint32_t simSent(const SimLink *const s)     { return s->rfu.stats.sent; }
uint32_t simRecv(const SimLink *const s)     { return s->rfu.stats.received; }
uint32_t simDropped(const SimLink *const s)  { return s->rfu.stats.dropped; }
uint32_t simSendErr(const SimLink *const s)  { return s->rfu.stats.sendErrors; }

void simSetInfoFlags(SimLink *const s, const uint8_t flags)
{
	linkChannelSetInfoFlags(&s->ch, flags);
}

uint32_t simDiagValid(const SimLink *const s)
{
	return s->ch.diagValid ? 1u : 0u;
}

void simDiagCopy(const SimLink *const s, void *const out)
{
	memcpy(out, &s->ch.diag, sizeof(ShimDiag));
}

// out[0..11]: txFramesSent, txFramesDropped, txBytes, txQueueOverflow,
//             rxBytes, rxDelivered, rxBadFrame, rxBadCrc, i2cErrors, irqCount,
//             irTxCount, irRxCount
uint32_t simIrNowUs(void)
{
	return g_irTimeUs;
}

void simIrStats(SimLink *const s, uint32_t *const out)
{
	out[0] = s->ir.txFramesSent;
	out[1] = s->ir.txFramesDropped;
	out[2] = s->ir.txBytes;
	out[3] = s->ir.txQueueOverflow;
	out[4] = s->ir.rxBytes;
	out[5] = s->ir.rxDelivered;
	out[6] = s->ir.rxBadFrame;
	out[7] = s->ir.rxBadCrc;
	out[8] = s->ir.i2cErrors;
	out[9] = s->ir.irqCount;
	out[10] = s->chip.txCount; // pending TX FIFO bytes (debug)
	out[11] = s->chip.rxCount; // pending RX FIFO bytes (debug)
}

// out[0..15]: txPackets, txUnicast, txBroadcast, txFallback, txErrors, txBytes,
//             rxPackets, rxDelivered, rxIgnored, rxOwn, rxBadMagic, rxBadVersion,
//             rxBadLength, rxErrors, rxBytes, udpRxQueueDrops
void simUdpStats(SimLink *const s, uint32_t *const out)
{
	const RfuUdp *const u = &s->udp;
	out[0] = u->txPackets;
	out[1] = u->txUnicast;
	out[2] = u->txBroadcast;
	out[3] = u->txFallback;
	out[4] = u->txErrors;
	out[5] = u->txBytes;
	out[6] = u->rxPackets;
	out[7] = u->rxDelivered;
	out[8] = u->rxIgnored;
	out[9] = u->rxOwn;
	out[10] = u->rxBadMagic;
	out[11] = u->rxBadVersion;
	out[12] = u->rxBadLength;
	out[13] = u->rxErrors;
	out[14] = u->rxBytes;
	out[15] = s->udpRxQueueDrops;
}
