/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   Host test for the IR RFU transport (source/arm11/rfu_ir.c) with a
 *   simulated SC16IS750 + shared IR medium between two virtual consoles.
 *   Validates register setup, SLIP framing/CRC/escaping, RX decoder, TX
 *   queue, IRQ-driven TX FIFO feeding and the LinkRfu integration.
 *
 *   Build: see tools/link_test/Makefile (test-ir).
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "link_proto.h"
#include "link_rfu.h"
#include "arm11/rfu_ir.h"

#define NODES 2

typedef struct World World;

typedef struct MockChip
{
	World *world;
	int index;
	RfuIrIrqFn irqFn;
	void *irqArg;
	uint8_t lcr, mcr, efcr, ier, fcr, tlr, iodir, iostate, ioctl, efr;
	uint8_t dll, dlh;
	uint8_t rxFifo[64];
	unsigned rxCount;
	uint8_t txFifo[64];
	unsigned txCount;
	uint32_t txByteClockUs;
	uint32_t nowUs;
	// Diagnostics
	uint32_t writes, reads, resetCount;
} MockChip;

struct World
{
	MockChip chip[NODES];
	int corruptCountdown; // bytes to pass before corrupting one (<=0 = disarmed)
	uint8_t corruptXor;
};

typedef struct TestNode
{
	int index;
	RfuIr ir;
	LinkRfu rfu;
} TestNode;

static World g_world;
static TestNode g_nodes[NODES];
static int g_failures;

#define CHECK(cond) do { \
	if(!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } \
} while(0)

static void mockDeliverByte(World *const w, const int from, const uint8_t b)
{
	for(int j = 0; j < NODES; j++)
	{
		if(j == from) continue; // no self-delivery
		MockChip *const peer = &w->chip[j];
		if(peer->efcr & 0x02u) continue; // receiver disabled while peer transmits
		if(peer->rxCount < sizeof(peer->rxFifo))
			peer->rxFifo[peer->rxCount++] = b;
	}
}

// Simulates 115200 bps serialization (87 us/byte) for the TX FIFOs.
static void mockAdvanceTime(World *const w, const uint32_t us)
{
	for(int i = 0; i < NODES; i++)
	{
		MockChip *const c = &w->chip[i];
		c->nowUs += us;
		c->txByteClockUs += us;
		while(c->txByteClockUs >= 87u)
		{
			c->txByteClockUs -= 87u;
			if(c->txCount != 0u)
			{
				const uint8_t b = c->txFifo[0];
				memmove(&c->txFifo[0], &c->txFifo[1], --c->txCount);
				uint8_t out = b;
				if(w->corruptCountdown > 0)
				{
					if(--w->corruptCountdown == 0)
					{
						out ^= w->corruptXor;
						w->corruptCountdown = -1;
					}
				}
				mockDeliverByte(w, i, out);
			}
		}
	}
}

static bool mockWrite(void *const ctx, const uint8_t reg, const uint8_t *const data, const uint32_t len)
{
	MockChip *const c = (MockChip*)ctx;
	World *const w = c->world;
	c->writes++;

	if(reg == IR_REG_FIFO && (c->lcr & 0x80u) == 0u) // THR (or DLL when DLAB)
	{
		mockAdvanceTime(w, 30u); // I2C burst overhead
		for(uint32_t i = 0; i < len; i++)
		{
			if(c->txCount >= sizeof(c->txFifo)) return false; // FIFO overrun
			c->txFifo[c->txCount++] = data[i];
		}
		return true;
	}

	if(reg == IR_REG_FIFO) // DLL (LCR DLAB)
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
			if(data[0] & 0x04u) c->txCount = 0;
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
				c->resetCount++;
				c->lcr = 0x1Du; c->mcr = 0; c->efcr = 0; c->ier = 0;
				c->fcr = 0; c->tlr = 0; c->iodir = 0; c->iostate = 0;
				c->ioctl = 0; c->efr = 0;
				c->rxCount = 0; c->txCount = 0; c->txByteClockUs = 0;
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
	MockChip *const c = (MockChip*)ctx;
	c->reads++;
	mockAdvanceTime(c->world, 60u); // I2C transaction time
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
				// Interrupts modeled: THR (enabled and TX FIFO effectively
				// empty) has priority, then RHR if data is waiting.
				uint8_t iir = 0x01u; // no interrupt pending
				const unsigned txTrig = (c->tlr & 0x0Fu) ? (unsigned)(c->tlr & 0x0Fu) * 4u : 8u;
				if((c->ier & 0x02u) && (64u - c->txCount) >= txTrig) iir = 0x02u;
				else if((c->ier & 0x01u) && c->rxCount != 0u) iir = 0x04u;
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
	MockChip *const c = (MockChip*)ctx;
	c->irqFn = irqFn;
	c->irqArg = irqArg;
	c->lcr = 0x1Du;
	c->mcr = 0; c->efcr = 0; c->ier = 0; c->fcr = 0; c->tlr = 0;
	c->iodir = 0; c->iostate = 0; c->ioctl = 0; c->efr = 0;
	c->dll = 0; c->dlh = 0; c->rxCount = 0; c->txCount = 0;
	c->txByteClockUs = 0;
	c->resetCount = 0;
	return true;
}

static void mockShutdown(void *const ctx)
{
	MockChip *const c = (MockChip*)ctx;
	c->irqFn = NULL;
	c->irqArg = NULL;
}

static uint32_t mockCriticalEnter(void *const ctx) { (void)ctx; return 0; }
static void mockCriticalLeave(void *const ctx, const uint32_t s) { (void)ctx; (void)s; }
static uint32_t mockNowUs(void *const ctx) { return ((MockChip*)ctx)->nowUs; }

static void mockDelayUs(void *const ctx, const uint32_t us)
{
	MockChip *const c = (MockChip*)ctx;
	World *const w = c->world;
	for(int i = 0; i < NODES; i++) w->chip[i].nowUs += us;
}

static const RfuIrHwOps g_mockOps =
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

static bool mockHasIrq(const MockChip *const c)
{
	const unsigned txTrig = (c->tlr & 0x0Fu) ? (unsigned)(c->tlr & 0x0Fu) * 4u : 8u;
	if((c->ier & 0x02u) && (64u - c->txCount) >= txTrig) return true;
	if((c->ier & 0x01u) && c->rxCount != 0u) return true;
	return false;
}

static void pump(void)
{
	for(int iter = 0; iter < 200; iter++)
	{
		bool did = false;
		for(int i = 0; i < NODES; i++)
		{
			MockChip *const c = &g_world.chip[i];
			if(c->irqFn != NULL && mockHasIrq(c))
			{
				c->irqFn(c->irqArg);
				did = true;
			}
		}
		if(!did) break;
	}
}

static bool linkSendCb(void *const ctx, const uint16_t from, const uint16_t to,
                       const void *const data, const unsigned len)
{
	TestNode *const n = (TestNode*)ctx;
	(void)from;
	return rfuIrSend(&n->ir, to, data, len);
}

static void deliverCb(void *const ctx, const uint16_t src, const uint8_t *const data, const unsigned len)
{
	TestNode *const n = (TestNode*)ctx;
	linkRfuPush(&n->rfu, src, data, len);
}

static void setupNodes(void)
{
	memset(&g_world, 0, sizeof(g_world));
	memset(g_nodes, 0, sizeof(g_nodes));
	for(int i = 0; i < NODES; i++)
	{
		g_nodes[i].index = i;
		g_world.chip[i].world = &g_world;
		g_world.chip[i].index = i;
		linkRfuInit(&g_nodes[i].rfu, (uint16_t)(i + 1), linkSendCb, &g_nodes[i]);
		CHECK(rfuIrInit(&g_nodes[i].ir, &g_mockOps, &g_world.chip[i], (uint16_t)(i + 1),
		                deliverCb, &g_nodes[i]));
	}
}

// Advances both nodes' clocks in stepUs slices, polling and pumping IRQs.
static void runFor(const uint32_t totalUs, const uint32_t stepUs)
{
	for(uint32_t t = 0; t < totalUs; t += stepUs)
	{
		mockAdvanceTime(&g_world, stepUs);
		for(int i = 0; i < NODES; i++) rfuIrPoll(&g_nodes[i].ir);
		pump();
	}
}

static void popAndCheck(TestNode *const node, const uint16_t src, const uint8_t *const expect,
                        const unsigned len)
{
	uint16_t gotSrc = 0;
	unsigned gotLen = 0;
	uint8_t buf[LINK_RFU_MAX_PKT];
	CHECK(linkRfuPop(&node->rfu, &gotSrc, buf, &gotLen));
	CHECK(gotSrc == src);
	CHECK(gotLen == len);
	if(gotLen == len) CHECK(memcmp(buf, expect, len) == 0);
}

int main(void)
{
	TestNode *const n1 = &g_nodes[0];
	TestNode *const n2 = &g_nodes[1];
	setupNodes();

	// 1. Chip initialization register values.
	for(int i = 0; i < NODES; i++)
	{
		const MockChip *const c = &g_world.chip[i];
		CHECK(c->resetCount == 1); // software reset first (New 3DS boot state)
		CHECK(c->lcr == 0x03);
		CHECK(c->mcr == 0x44); // TCR/TLR + IrDA mode, prescaler /1
		CHECK(c->efr == 0x10);
		CHECK(c->dll == 10 && c->dlh == 0); // 115200 baud @ 18.432 MHz
		CHECK(c->fcr == 0x07);
		CHECK(c->tlr == 0x2E); // RX 8 chars, TX 56 spaces
		CHECK(c->iodir == 0x01 && c->iostate == 0x00 && c->ioctl == 0x01);
		CHECK(c->efcr == 0x00);
		CHECK(c->ier == 0x05); // RX data + line status; awake
		CHECK(c->irqFn != NULL);
		CHECK(g_nodes[i].ir.ready);
		CHECK(g_nodes[i].ir.i2cErrors == 0); // expected reset NACK is ignored
	}

	// 2. Unicast small packet 1 -> 2, with escaped bytes (0x7E/0x7D).
	uint8_t p16[16];
	for(unsigned i = 0; i < sizeof(p16); i++) p16[i] = (uint8_t)(0x10u + i);
	p16[3] = 0x7E; p16[7] = 0x7D;
	CHECK(linkRfuSendTo(&n1->rfu, 2, p16, sizeof(p16)));
	runFor(4000, 50);
	CHECK(n1->rfu.stats.sent == 1);
	CHECK(n1->ir.txFramesSent == 1);
	CHECK(n2->ir.rxDelivered == 1);
	CHECK(n2->rfu.stats.received == 1);
	popAndCheck(n2, 1, p16, sizeof(p16));

	// 3. Maximum payload (104 bytes) full of delimiter/escape bytes:
	//    worst-case escaping, multiple THR-IRQ TX chunks and RX bursts.
	uint8_t big[104];
	for(unsigned i = 0; i < sizeof(big); i++) big[i] = (i & 1u) ? 0x7Eu : 0x7Du;
	CHECK(linkRfuSendTo(&n2->rfu, 1, big, sizeof(big)));
	runFor(30000, 50);
	CHECK(n2->ir.txFramesSent == 1);
	CHECK(n1->ir.rxDelivered == 1);
	popAndCheck(n1, 2, big, sizeof(big));
	CHECK(n1->ir.rxBadCrc == 0 && n1->ir.rxBadFrame == 0);
	CHECK(n2->ir.rxBadCrc == 0 && n2->ir.rxBadFrame == 0);

	// 4. Broadcast reaches the other node; wrong unicast destination filtered.
	uint8_t p8[8] = {1,2,3,4,5,6,7,8};
	CHECK(linkRfuSendTo(&n1->rfu, LINK_RFU_ID_BROADCAST, p8, sizeof(p8)));
	runFor(4000, 50);
	popAndCheck(n2, 1, p8, sizeof(p8));
	{
		uint16_t src; unsigned len; uint8_t tmp[LINK_RFU_MAX_PKT];
		CHECK(!linkRfuPop(&n1->rfu, &src, tmp, &len)); // nothing on sender
	}

	const uint32_t rx1Before = n1->ir.rxDelivered;
	uint8_t p4[4] = {9,8,7,6};
	// Frame from node 2 addressed to node 3 (absent): hits node 1's IR
	// receiver but the destination filter drops it.
	CHECK(linkRfuSendTo(&n2->rfu, 3, p4, sizeof(p4)));
	runFor(4000, 50);
	CHECK(n1->ir.rxDelivered == rx1Before);

	// 5. Corrupted byte -> CRC error, no delivery; next good frame works.
	g_world.corruptCountdown = 8; // 9th byte of the wire frame (first payload byte)
	g_world.corruptXor = 0x5Au;
	CHECK(linkRfuSendTo(&n1->rfu, 2, p8, sizeof(p8)));
	runFor(4000, 50);
	CHECK(n2->ir.rxBadCrc == 1);
	{
		uint16_t src; unsigned len; uint8_t tmp[LINK_RFU_MAX_PKT];
		CHECK(!linkRfuPop(&n2->rfu, &src, tmp, &len));
	}
	CHECK(linkRfuSendTo(&n1->rfu, 2, p8, sizeof(p8)));
	runFor(4000, 50);
	popAndCheck(n2, 1, p8, sizeof(p8));
	CHECK(n2->ir.rxBadCrc == 1);

	// 6. TX queue limit (RFU_IR_TX_QUEUE frames) and overflow counter.
	{
		TestNode extra;
		memset(&extra, 0, sizeof(extra));
		extra.index = 0;
		linkRfuInit(&extra.rfu, 7, linkSendCb, &extra);
		CHECK(rfuIrInit(&extra.ir, &g_mockOps, &g_world.chip[0], 7, deliverCb, &extra));
		uint8_t b = 0;
		for(unsigned i = 0; i < RFU_IR_TX_QUEUE; i++)
		{
			b = (uint8_t)i;
			CHECK(rfuIrSend(&extra.ir, 2, &b, 1));
		}
		CHECK(!rfuIrSend(&extra.ir, 2, &b, 1));
		CHECK(extra.ir.txQueueOverflow == 1);
		rfuIrShutdown(&extra.ir);
		// Chip 0 belongs to `extra` now; re-init node 1's view only for cleanup.
	}

	// Clean shutdown (node 0 chip was re-initialized above; shutdown is idempotent).
	rfuIrShutdown(&g_nodes[1].ir);
	CHECK(g_world.chip[1].irqFn == NULL);

	if(g_failures)
	{
		printf("%d FAILURE(S)\n", g_failures);
		return 1;
	}
	printf("all IR RFU transport host tests passed\n");
	return 0;
}
