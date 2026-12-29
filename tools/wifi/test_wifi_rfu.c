/*
 * Host tests for the portable Wi-Fi <-> RFU/UDP glue (wifi_rfu.c) against a
 * simulated two-node shared LAN (stubs for wifiStation*): envelope routing,
 * peer learning, unicast, unknown-peer broadcast fallback, own-echo
 * suppression, RX queueing/overflow and polling.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arm11/wifi_rfu.h"

static unsigned g_failures = 0;
#define CHECK(cond) do { \
	if(!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } \
} while(0)

#define NODES 2u
#define NODE_PORT 47800u

typedef struct
{
	unsigned count;
	uint16_t src;
	unsigned len;
	uint8_t data[LINK_RFU_MAX_PKT];
} Sink;

static void sinkDeliver(void *const ctx, const uint16_t src, const uint8_t *const data,
                        const unsigned len)
{
	Sink *const s = (Sink*)ctx;
	s->count++;
	s->src = src;
	s->len = len;
	if(len <= sizeof(s->data)) memcpy(s->data, data, len);
}

typedef struct Net Net;
typedef struct
{
	WifiStation st;
	WifiRfu rfu;
	uint32_t ip;
	uint32_t now;
	uint32_t unicastAttempts;
	uint32_t broadcastAttempts;
} Node;

struct Net
{
	Node *nodes[NODES];
	bool arpKnown[NODES];
	uint32_t broadcastDelivered;
	uint32_t unicastDelivered;
};

static Net g_net;

static int nodeIndex(const Node *const n)
{
	for(unsigned i = 0; i < NODES; i++)
		if(g_net.nodes[i] == n) return (int)i;
	return -1;
}

static int nodeIndexByIp(const uint32_t ip)
{
	for(unsigned i = 0; i < NODES; i++)
		if(g_net.nodes[i] != NULL && g_net.nodes[i]->ip == ip) return (int)i;
	return -1;
}

static void netDeliver(Node *const n, const uint32_t srcIp, const uint16_t srcPort,
                       const uint8_t *const data, const uint32_t len)
{
	if(n->st.udpRx != NULL)
		n->st.udpRx(n->st.udpRxCtx, srcIp, srcPort, data, len);
}

// ---------------------------------------------------------------------------
// Minimal wifiStation* stubs: route UDP datagrams through `g_net`.
// ---------------------------------------------------------------------------
int wifiStationService(WifiStation *const s, const uint32_t nowMs)
{
	(void)s;
	(void)nowMs;
	return 0;
}

bool wifiStationUdpSend(WifiStation *const s, const uint32_t dstIp, const uint16_t dstPort,
                        const void *const data, const uint32_t len, const uint32_t nowMs)
{
	(void)nowMs;
	Node *self = NULL;
	for(unsigned i = 0; i < NODES; i++)
		if(g_net.nodes[i] != NULL && &g_net.nodes[i]->st == s) self = g_net.nodes[i];
	if(self == NULL) return false;
	self->unicastAttempts++;
	const int srcIdx = nodeIndex(self);
	const int dst = nodeIndexByIp(dstIp);
	if(srcIdx < 0 || dst < 0 || !g_net.arpKnown[dst]) return false; // ARP unresolved
	g_net.arpKnown[(unsigned)srcIdx] = true;
	g_net.unicastDelivered++;
	netDeliver(g_net.nodes[dst], self->ip, dstPort, (const uint8_t*)data, len);
	return true;
}

bool wifiStationUdpBroadcast(WifiStation *const s, const uint16_t dstPort, const void *const data,
                             const uint32_t len)
{
	(void)dstPort;
	Node *self = NULL;
	for(unsigned i = 0; i < NODES; i++)
		if(g_net.nodes[i] != NULL && &g_net.nodes[i]->st == s) self = g_net.nodes[i];
	if(self == NULL) return false;
	self->broadcastAttempts++;
	const int srcIdx = nodeIndex(self);
	if(srcIdx >= 0) g_net.arpKnown[(unsigned)srcIdx] = true;
	g_net.broadcastDelivered++;
	for(unsigned i = 0; i < NODES; i++)
	{
		// LAN broadcast loops back to the sender as well.
		if(g_net.nodes[i] != NULL)
			netDeliver(g_net.nodes[i], self->ip, NODE_PORT, (const uint8_t*)data, len);
	}
	return true;
}

bool wifiStationReady(const WifiStation *const s) { return s->stage == WIFI_STAGE_READY; }
uint32_t wifiStationIp(const WifiStation *const s)
{
	return (s != NULL) ? s->net.ip : 0u;
}

static uint32_t nodeNow(void *const ctx)
{
	Node *const n = (Node*)ctx;
	return ++n->now;
}

static void setupNode(Node *const n, const unsigned idx, const uint32_t ip)
{
	memset(n, 0, sizeof(*n));
	n->ip = ip;
	n->st.stage = WIFI_STAGE_READY;
	n->st.net.ip = ip;
	g_net.nodes[idx] = n;
}

static void testRfuOverWifi(void)
{
	Sink sinkA, sinkB;
	static Node nodes[NODES];
	memset(&g_net, 0, sizeof(g_net));
	memset(&sinkA, 0, sizeof(sinkA));
	memset(&sinkB, 0, sizeof(sinkB));
	memset(nodes, 0, sizeof(nodes));
	setupNode(&nodes[0], 0, 0xC0A8010Au);
	setupNode(&nodes[1], 1, 0xC0A8010Bu);
	Node *const na = &nodes[0];
	Node *const nb = &nodes[1];

	CHECK(wifiRfuInit(&na->rfu, &na->st, NODE_PORT, nodeNow, na, 0x1111, sinkDeliver, &sinkA));
	CHECK(wifiRfuInit(&nb->rfu, &nb->st, NODE_PORT, nodeNow, nb, 0x2222, sinkDeliver, &sinkB));
	CHECK(na->st.udpRx != NULL && nb->st.udpRx != NULL);

	// A sends to unknown node 0x2222 -> RfuUdp falls back to broadcast.
	uint8_t msgA[6] = {1,2,3,4,5,6};
	CHECK(wifiRfuSend(&na->rfu, 0x1111, 0x2222, msgA, sizeof(msgA)));
	CHECK(na->rfu.udp.txFallback == 1 && na->rfu.udp.txPackets == 1);
	CHECK(na->broadcastAttempts == 1);
	// Echo delivered to A's queue; B has the packet queued too.
	wifiRfuPoll(&na->rfu);
	CHECK(na->rfu.udp.rxOwn == 1 && sinkA.count == 0 && na->rfu.rxCount == 0);
	wifiRfuPoll(&nb->rfu);
	CHECK(sinkB.count == 1 && sinkB.src == 0x1111 && sinkB.len == sizeof(msgA) &&
	      memcmp(sinkB.data, msgA, sizeof(msgA)) == 0);
	CHECK(nb->rfu.udp.rxDelivered == 1);

	// B broadcasts: A learns B's address, B suppresses its own echo.
	uint8_t msgB[4] = {9,8,7,6};
	CHECK(wifiRfuSend(&nb->rfu, 0x2222, 0xFFFFu, msgB, sizeof(msgB)));
	CHECK(nb->rfu.udp.txBroadcast == 1);
	wifiRfuPoll(&na->rfu);
	CHECK(sinkA.count == 1 && sinkA.src == 0x2222 && sinkA.len == sizeof(msgB) &&
	      memcmp(sinkA.data, msgB, sizeof(msgB)) == 0);
	wifiRfuPoll(&nb->rfu);
	CHECK(nb->rfu.udp.rxOwn == 1 && sinkB.count == 1);

	// Now A->B unicast uses the learned peer address and succeeds.
	uint8_t msgC[5] = {5,4,3,2,1};
	CHECK(wifiRfuSend(&na->rfu, 0x1111, 0x2222, msgC, sizeof(msgC)));
	CHECK(na->rfu.udp.txUnicast == 1 && na->unicastAttempts == 1);
	CHECK(na->rfu.udp.txFallback == 1); // unchanged
	wifiRfuPoll(&nb->rfu);
	CHECK(sinkB.count == 2 && sinkB.src == 0x1111 && sinkB.len == sizeof(msgC) &&
	      memcmp(sinkB.data, msgC, sizeof(msgC)) == 0);

	// B->A unicast: A's address was learned from A's first broadcast.
	CHECK(wifiRfuSend(&nb->rfu, 0x2222, 0x1111, msgA, sizeof(msgA)));
	CHECK(nb->rfu.udp.txUnicast == 1 && nb->unicastAttempts == 1);
	wifiRfuPoll(&na->rfu);
	CHECK(sinkA.count == 2 && sinkA.src == 0x2222 && sinkA.len == sizeof(msgA));

	// Unicast to a third node id (unknown peer): fallback to broadcast, and
	// non-target B ignores it (rxIgnored).
	CHECK(wifiRfuSend(&na->rfu, 0x1111, 0x3333, msgA, sizeof(msgA)));
	CHECK(na->rfu.udp.txFallback == 2);
	const uint32_t bIgnoredBefore = nb->rfu.udp.rxIgnored;
	wifiRfuPoll(&na->rfu);
	wifiRfuPoll(&nb->rfu);
	CHECK(nb->rfu.udp.rxIgnored == bIgnoredBefore + 1);
	CHECK(na->rfu.udp.rxOwn >= 2);
	CHECK(sinkB.count == 2);

	// RX queue overflow: inject 20 datagrams directly, poll twice (8 per poll),
	// the queue holds 16 so 4 must be dropped.
	CHECK(na->rfu.rxCount == 0);
	uint8_t payload[RFU_UDP_HEADER_SIZE + 1];
	payload[0] = 'O'; payload[1] = 'W'; payload[2] = 1; payload[3] = 1;
	payload[4] = 0x99; payload[5] = 0x99; payload[6] = 0x11; payload[7] = 0x11;
	payload[8] = 0x5A;
	for(unsigned i = 0; i < 20; i++)
		na->st.udpRx(na->st.udpRxCtx, 0xC0A801EEu, 47800, payload, sizeof(payload));
	CHECK(na->rfu.rxDropped == 4);
	CHECK(na->rfu.rxCount == WIFI_RFU_RX_QUEUE);
	const unsigned sinkBefore = sinkA.count;
	wifiRfuPoll(&na->rfu);
	CHECK(sinkA.count == sinkBefore + RFU_UDP_POLL_MAX);
	wifiRfuPoll(&na->rfu);
	CHECK(sinkA.count == sinkBefore + WIFI_RFU_RX_QUEUE);
	CHECK(na->rfu.rxCount == 0);

	// Shutdown detaches the station callback.
	wifiRfuShutdown(&na->rfu);
	CHECK(na->st.udpRx == NULL && !na->rfu.ready);
	CHECK(!wifiRfuSend(&na->rfu, 0x1111, 0x2222, msgA, sizeof(msgA)));
}

int main(void)
{
	testRfuOverWifi();
	if(g_failures)
	{
		printf("%u FAILURE(S)\n", g_failures);
		return 1;
	}
	printf("all Wi-Fi RFU/UDP glue host tests passed\n");
	return 0;
}
