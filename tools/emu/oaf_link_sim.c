/*
 * Host wrapper around the real ARM11 link channel state machine
 * (source/arm11/link_channel.c) + RFU relay (source/arm11/link_rfu.c) for
 * the virtual GBA harness (tools/emu/virtual_link.py, ctypes).
 */

#include <stdint.h>
#include <stdbool.h>
#include "link_rfu.h"
#include "arm11/link_channel.h"

typedef struct
{
	LinkChannel ch;
	LinkRfu rfu;
} SimLink;

void simInit(SimLink *const s, const uint32_t timeout, const uint16_t id,
             const LinkRfuSendFn send, void *const ctx)
{
	linkRfuInit(&s->rfu, id, send, ctx);
	linkChannelInit(&s->ch, timeout, &s->rfu);
}

int simStep(SimLink *const s, const uint32_t in, const uint32_t now)
{
	linkChannelStep(&s->ch, (uint16_t)(in & LINK_WIRE_MASK), now);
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

uint32_t simSent(const SimLink *const s)   { return s->rfu.stats.sent; }
uint32_t simRecv(const SimLink *const s)   { return s->rfu.stats.received; }
uint32_t simDropped(const SimLink *const s) { return s->rfu.stats.dropped; }
uint32_t simSendErr(const SimLink *const s) { return s->rfu.stats.sendErrors; }
