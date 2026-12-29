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

// Host test for the RFU relay over the link channel protocol (pure C):
// LinkChannel + LinkRfu + a software "GBA master" driving KEYCNT/KEYINPUT like
// link7.c. No hardware, no libmgba.

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "link_proto.h"
#include "link_rfu.h"
#include "shim_diag.h"
#include "arm11/link_channel.h"

#define MAX_NODES 4

typedef struct Node
{
	LinkRfu rfu;
	LinkChannel ch;
} Node;

static Node g_nodes[MAX_NODES];
static unsigned g_nodeCount;

static Node *findNode(uint16_t id)
{
	for(unsigned i = 0; i < g_nodeCount; i++)
		if(g_nodes[i].rfu.id == id) return &g_nodes[i];
	return NULL;
}

static bool mediumSend(void *const ctx, const uint16_t from, const uint16_t to,
                       const void *const data, const unsigned len)
{
	(void)ctx;
	if(to == LINK_RFU_ID_BROADCAST)
	{
		bool any = false;
		for(unsigned i = 0; i < g_nodeCount; i++)
			if(g_nodes[i].rfu.id != from)
				any |= linkRfuPush(&g_nodes[i].rfu, from, data, len);
		return any;
	}
	Node *const dst = findNode(to);
	return dst != NULL && linkRfuPush(&dst->rfu, from, data, len);
}

static void addNode(const uint16_t id)
{
	Node *const n = &g_nodes[g_nodeCount++];
	linkRfuInit(&n->rfu, id, mediumSend, NULL);
	linkChannelInit(&n->ch, 1000000, &n->rfu);
}

// ---------------------------------------------------------------------------
// Software GBA master (frame-level equivalent of link7.c).
// ---------------------------------------------------------------------------
typedef struct
{
	Node *node;
	uint32_t now;
	uint32_t clk;
} Master;

static uint16_t step(Master *const m, const uint16_t in)
{
	m->now += 17;
	linkChannelStep(&m->node->ch, in, m->now);
	return m->node->ch.out & LINK_WIRE_MASK;
}

static int masterTransfer(Master *const m, uint8_t cmd, uint8_t seq, const uint8_t *data, uint8_t len,
                          uint8_t *out, uint8_t *outLen, uint8_t *status)
{
	// Hello / ack.
	uint16_t w = step(m, LINK_HELLO);
	if(w != LINK_HELLO_ACK) return -1;
	if(!m->node->ch.active) return -2;

	m->clk = 0;
	uint16_t in = LINK_ACTIVE;
	const uint8_t header[3] = {cmd, seq, len};
	unsigned crc = LINK_CRC_INIT;
	uint8_t req[3 + LINK_MAX_PAYLOAD + 2];
	unsigned rlen = 0;
	for(unsigned i = 0; i < 3; i++)
	{
		req[rlen++] = header[i];
		crc = linkCrc16(crc, header[i]);
	}
	for(unsigned i = 0; i < len; i++)
	{
		req[rlen++] = data[i];
		crc = linkCrc16(crc, data[i]);
	}
	req[rlen++] = crc & 0xFF;
	req[rlen++] = crc >> 8;

	for(unsigned i = 0; i < rlen; i++)
	{
		m->clk ^= LINK_CLK;
		in = LINK_ACTIVE | m->clk | req[i];
		w = step(m, in);
	}

	// Response stream: status, size, payload..., crc lo, crc hi.
	uint8_t resp[2 + LINK_MAX_PAYLOAD + 2];
	unsigned pos = 0;
	const uint8_t st = (m->clk ^= LINK_CLK, in = LINK_ACTIVE | m->clk, step(m, in)) & 0xFF;
	const uint8_t sz = (m->clk ^= LINK_CLK, in = LINK_ACTIVE | m->clk, step(m, in)) & 0xFF;
	resp[pos++] = st;
	resp[pos++] = sz;
	for(unsigned i = 0; i < sz; i++)
	{
		m->clk ^= LINK_CLK;
		in = LINK_ACTIVE | m->clk;
		resp[pos++] = step(m, in) & 0xFF;
	}
	for(unsigned i = 0; i < 2; i++)
	{
		m->clk ^= LINK_CLK;
		in = LINK_ACTIVE | m->clk;
		resp[pos++] = step(m, in) & 0xFF;
	}
	// End frame.
	step(m, 0);

	*status = resp[0];
	*outLen = resp[1];
	for(unsigned i = 0; i < resp[1]; i++) out[i] = resp[2 + i];
	unsigned rcrc = LINK_CRC_INIT;
	for(unsigned i = 0; i < 2u + resp[1]; i++) rcrc = linkCrc16(rcrc, resp[i]);
	const unsigned got = resp[2 + resp[1]] | (unsigned)resp[3 + resp[1]] << 8;
	if(rcrc != got) return -4;
	return 0;
}

static int g_failures;

#define CHECK(cond) do { \
	if(!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } \
} while(0)

static void makeRfuPacket(uint8_t *const p, unsigned *const len, const uint8_t seed)
{
	// Minimal RFU1 packet: "RFU1" header (big endian), type, header word, data.
	p[0] = 'R'; p[1] = 'F'; p[2] = 'U'; p[3] = '1';
	for(unsigned i = 4; i < *len; i++) p[i] = (uint8_t)(seed + i);
	(void)len;
}

int main(void)
{
	addNode(1);
	addNode(2);
	addNode(3);

	uint8_t out[LINK_MAX_PAYLOAD], outLen, status;

	// 1. Unicast send from node 1 to node 2, then poll on node 2.
	uint8_t pkt[LINK_RFU_MAX_PKT];
	memset(pkt, 0, sizeof(pkt));
	makeRfuPacket(pkt, &(unsigned){16}, 0x10);
	uint8_t req[4 + LINK_RFU_MAX_PKT];
	req[0] = 2; req[1] = 0; req[2] = 16;
	memcpy(&req[3], pkt, 16);

	Master ma = {&g_nodes[0], 0, 0};
	Master mb = {&g_nodes[1], 0, 0};
	Master mc = {&g_nodes[2], 0, 0};

	CHECK(masterTransfer(&ma, LINK_CMD_RFU_SEND, 1, req, 3 + 16, out, &outLen, &status) == 0);
	CHECK(status == LINK_STATUS_OK && outLen == 0);
	CHECK(g_nodes[0].rfu.stats.sent == 1 && g_nodes[0].rfu.stats.sendErrors == 0);
	CHECK(linkRfuQueued(&g_nodes[1].rfu) == 1 && linkRfuQueued(&g_nodes[2].rfu) == 0);

	// Poll node 2: gets packet from node 1.
	CHECK(masterTransfer(&mb, LINK_CMD_RFU_POLL, 1, NULL, 0, out, &outLen, &status) == 0);
	CHECK(status == LINK_STATUS_OK && outLen == 3 + 16);
	CHECK(outLen == 3 + 16 && out[0] == 1 && out[1] == 0 && out[2] == 16 &&
	      memcmp(&out[3], pkt, 16) == 0);
	CHECK(linkRfuQueued(&g_nodes[1].rfu) == 0);

	// Poll again: empty response.
	CHECK(masterTransfer(&mb, LINK_CMD_RFU_POLL, 2, NULL, 0, out, &outLen, &status) == 0);
	CHECK(status == LINK_STATUS_OK && outLen == 0);

	// 2. Broadcast from node 1: both 2 and 3 receive it.
	req[0] = 0xFF; req[1] = 0xFF; req[2] = 8;
	CHECK(masterTransfer(&ma, LINK_CMD_RFU_SEND, 2, req, 3 + 8, out, &outLen, &status) == 0);
	CHECK(status == LINK_STATUS_OK);
	CHECK(linkRfuQueued(&g_nodes[1].rfu) == 1 && linkRfuQueued(&g_nodes[2].rfu) == 1);
	CHECK(g_nodes[0].rfu.stats.sent == 2);

	// Node 3 polls and gets node 1's broadcast.
	CHECK(masterTransfer(&mc, LINK_CMD_RFU_POLL, 1, NULL, 0, out, &outLen, &status) == 0);
	CHECK(outLen == 3 + 8 && out[0] == 1 && out[2] == 8 && memcmp(&out[3], pkt, 8) == 0);

	// 3. Send to unknown node: RFU_FAIL status.
	req[0] = 9; req[1] = 0; req[2] = 8;
	CHECK(masterTransfer(&ma, LINK_CMD_RFU_SEND, 3, req, 3 + 8, out, &outLen, &status) == 0);
	CHECK(status == LINK_STATUS_RFU_FAIL);
	CHECK(g_nodes[0].rfu.stats.sendErrors == 1);

	// 4. Retry cache: push two packets into node 2; poll seq=5 twice returns
	// the same packet; next seq=6 returns the second packet.
	uint8_t p1[12], p2[12];
	memcpy(p1, pkt, 12); p1[4] = 0xAA;
	memcpy(p2, pkt, 12); p2[4] = 0xBB;
	CHECK(linkRfuPush(&g_nodes[1].rfu, 3, p1, sizeof(p1)));
	CHECK(linkRfuPush(&g_nodes[1].rfu, 3, p2, sizeof(p2)));
	CHECK(linkRfuQueued(&g_nodes[1].rfu) == 3); // broadcast from test 2 + p1 + p2.
	uint8_t o1[LINK_MAX_PAYLOAD], o2[LINK_MAX_PAYLOAD], o3[LINK_MAX_PAYLOAD];
	uint8_t l1, l2, l3, st;
	// First drain node 2's leftover broadcast from test 2 (seq 3).
	CHECK(masterTransfer(&mb, LINK_CMD_RFU_POLL, 3, NULL, 0, o1, &l1, &st) == 0);
	CHECK(st == LINK_STATUS_OK && l1 == 3 + 8 && o1[2] == 8);
	CHECK(masterTransfer(&mb, LINK_CMD_RFU_POLL, 5, NULL, 0, o1, &l1, &st) == 0);
	CHECK(st == LINK_STATUS_OK && l1 == 3 + 12 && o1[3 + 4] == 0xAA);
	CHECK(masterTransfer(&mb, LINK_CMD_RFU_POLL, 5, NULL, 0, o2, &l2, &st) == 0); // retry
	CHECK(st == LINK_STATUS_OK && l2 == l1 && memcmp(o1, o2, l1) == 0);
	CHECK(linkRfuQueued(&g_nodes[1].rfu) == 1);
	CHECK(masterTransfer(&mb, LINK_CMD_RFU_POLL, 6, NULL, 0, o3, &l3, &st) == 0);
	CHECK(st == LINK_STATUS_OK && l3 == 3 + 12 && o3[3 + 4] == 0xBB);

	// 5. Malformed RFU_SEND (length mismatch): BAD_CMD.
	uint8_t bad[6] = {2, 0, 16, 1, 2, 3};
	CHECK(masterTransfer(&ma, LINK_CMD_RFU_SEND, 7, bad, 6, out, &outLen, &status) == 0);
	CHECK(status == LINK_STATUS_BAD_CMD);

	// 5b. Diagnostic snapshots: INFO advertises the flag, SHIM_DIAG stores the
	// payload on the ARM11 side and rejects a bad magic.
	linkChannelSetInfoFlags(&g_nodes[0].ch, LINK_INFO_FLAG_SHIM_DIAG);
	CHECK(masterTransfer(&ma, LINK_CMD_INFO, 1, NULL, 0, out, &outLen, &status) == 0);
	CHECK(status == LINK_STATUS_OK && outLen == 8 && out[5] == LINK_INFO_FLAG_SHIM_DIAG);
	ShimDiag sd;
	memset(&sd, 0, sizeof(sd));
	sd.magic = SHIM_DIAG_MAGIC;
	sd.seq = 7;
	sd.trapCount = 123;
	sd.lastTrapLr = 0x08001234u;
	CHECK(masterTransfer(&ma, LINK_CMD_SHIM_DIAG, 1, (const uint8_t*)&sd,
	                     (uint8_t)sizeof(sd), out, &outLen, &status) == 0);
	CHECK(status == LINK_STATUS_OK && outLen == 0);
	CHECK(g_nodes[0].ch.diagValid == 1 && g_nodes[0].ch.diag.seq == 7 &&
	      g_nodes[0].ch.diag.trapCount == 123 &&
	      g_nodes[0].ch.diag.lastTrapLr == 0x08001234u);
	sd.magic = 0;
	CHECK(masterTransfer(&ma, LINK_CMD_SHIM_DIAG, 2, (const uint8_t*)&sd,
	                     (uint8_t)sizeof(sd), out, &outLen, &status) == 0);
	CHECK(status == LINK_STATUS_BAD_CMD && g_nodes[0].ch.diagValid == 0);
	CHECK(masterTransfer(&ma, LINK_CMD_SHIM_DIAG, 3, (const uint8_t*)&sd, 4,
	                     out, &outLen, &status) == 0);
	CHECK(status == LINK_STATUS_BAD_CMD);

	// 6. Queue overflow: 16 entries fit, 17th is dropped.
	LinkRfu tmp;
	linkRfuInit(&tmp, 4, mediumSend, NULL);
	unsigned pushed = 0;
	for(unsigned i = 0; i < LINK_RFU_QUEUE_LEN + 3; i++)
		if(linkRfuPush(&tmp, 1, p1, sizeof(p1))) pushed++;
	CHECK(pushed == LINK_RFU_QUEUE_LEN);
	CHECK(tmp.stats.dropped == 3);
	// Drain order preserved.
	for(unsigned i = 0; i < LINK_RFU_QUEUE_LEN; i++)
	{
		uint16_t src; unsigned len;
		CHECK(linkRfuPop(&tmp, &src, out, &len) && src == 1 && len == sizeof(p1));
	}
	uint16_t src0 = 0; unsigned len0 = 0;
	CHECK(!linkRfuPop(&tmp, &src0, out, &len0));

	if(g_failures)
	{
		printf("%d FAILURE(S)\n", g_failures);
		return 1;
	}
	printf("all rfu link host tests passed\n");
	return 0;
}
