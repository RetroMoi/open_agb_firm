/*
 * Host tests for the portable RFU-over-UDP transport layer (W0):
 *   - envelope encode/decode validation;
 *   - RFU transport wrapper;
 *   - three nodes over real POSIX UDP sockets (broadcast peers list models a
 *     shared LAN where broadcast reaches every station, including the sender):
 *     broadcast discovery, peer address learning, unicast, unknown-peer
 *     fallback to broadcast, own-echo suppression and malformed datagrams.
 */
#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "arm11/rfu_udp.h"
#include "arm11/rfu_transport.h"

static unsigned g_failures = 0;
#define CHECK(cond) do { \
	if(!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } \
} while(0)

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

typedef struct
{
	int fd;
	uint32_t bindIp;
	uint16_t port;
	RfuUdpAddr peers[8];
	unsigned npeers;
	uint64_t startNs;
} PosixHw;

static uint64_t nowNs(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void fillSockaddr(const RfuUdpAddr *const a, struct sockaddr_in *const sa)
{
	memset(sa, 0, sizeof(*sa));
	sa->sin_family = AF_INET;
	sa->sin_port = htons(a->port);
	sa->sin_addr.s_addr = htonl(a->ip);
}

static bool posixInit(void *const ctx, const uint16_t port)
{
	PosixHw *const hw = (PosixHw*)ctx;
	hw->port = port;
	hw->fd = socket(AF_INET, SOCK_DGRAM, 0);
	if(hw->fd < 0) return false;
	const int flags = fcntl(hw->fd, F_GETFL, 0);
	if(flags >= 0) fcntl(hw->fd, F_SETFL, flags | O_NONBLOCK);

	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(port);
	sa.sin_addr.s_addr = htonl(hw->bindIp);
	if(bind(hw->fd, (struct sockaddr*)&sa, sizeof(sa)) != 0)
	{
		close(hw->fd);
		hw->fd = -1;
		return false;
	}
	hw->startNs = nowNs();
	return true;
}

static void posixShutdown(void *const ctx)
{
	PosixHw *const hw = (PosixHw*)ctx;
	if(hw->fd >= 0) close(hw->fd);
	hw->fd = -1;
}

static bool posixSendUnicast(void *const ctx, const RfuUdpAddr *const dst, const void *const data,
                             const unsigned len)
{
	PosixHw *const hw = (PosixHw*)ctx;
	struct sockaddr_in sa;
	fillSockaddr(dst, &sa);
	const ssize_t n = sendto(hw->fd, data, len, 0, (struct sockaddr*)&sa, sizeof(sa));
	return n == (ssize_t)len;
}

static bool posixSendBroadcast(void *const ctx, const void *const data, const unsigned len)
{
	PosixHw *const hw = (PosixHw*)ctx;
	bool any = false;
	bool all = true;
	for(unsigned i = 0; i < hw->npeers; i++)
	{
		if(posixSendUnicast(ctx, &hw->peers[i], data, len))
			any = true;
		else
			all = false;
	}
	return any && all;
}

static int posixRecv(void *const ctx, RfuUdpAddr *const src, void *const buf, const unsigned cap)
{
	PosixHw *const hw = (PosixHw*)ctx;
	struct sockaddr_in sa;
	socklen_t salen = sizeof(sa);
	const ssize_t n = recvfrom(hw->fd, buf, cap, 0, (struct sockaddr*)&sa, &salen);
	if(n < 0)
		return (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
	if(n > (ssize_t)cap)
		return (int)cap;
	if(src != NULL)
	{
		src->ip = ntohl(sa.sin_addr.s_addr);
		src->port = ntohs(sa.sin_port);
		src->pad = 0;
	}
	return (int)n;
}

static uint32_t posixNowMs(void *const ctx)
{
	PosixHw *const hw = (PosixHw*)ctx;
	return (uint32_t)((nowNs() - hw->startNs) / 1000000ull);
}

static const RfuUdpHwOps g_posixOps =
{
	.init           = posixInit,
	.shutdown       = posixShutdown,
	.send_unicast   = posixSendUnicast,
	.send_broadcast = posixSendBroadcast,
	.recv           = posixRecv,
	.nowMs          = posixNowMs,
};

typedef struct
{
	PosixHw hw;
	Sink sink;
	RfuUdp udp;
	RfuUdpAddr self;
} Node;

static bool nodeInit(Node *const n, const uint32_t ip, const uint16_t id)
{
	memset(n, 0, sizeof(*n));
	n->hw.bindIp = ip;
	n->self.ip = ip;
	n->self.port = RFU_UDP_PORT;
	return rfuUdpInit(&n->udp, &g_posixOps, &n->hw, id, sinkDeliver, &n->sink);
}

static void testEncodeDecode(void)
{
	uint8_t payload[LINK_RFU_MAX_PKT];
	for(unsigned i = 0; i < sizeof(payload); i++) payload[i] = (uint8_t)(i * 7u + 3u);

	uint8_t wire[RFU_UDP_MAX_DATAGRAM + 4];
	unsigned n = rfuUdpEncode(0x1234, 0xFFFF, payload, sizeof(payload), wire, sizeof(wire));
	CHECK(n == RFU_UDP_MAX_DATAGRAM);
	uint16_t src = 0, dst = 0;
	const uint8_t *decPayload = NULL;
	unsigned plen = rfuUdpDecode(wire, n, &src, &dst, &decPayload);
	CHECK(plen == sizeof(payload));
	CHECK(src == 0x1234 && dst == 0xFFFF);
	CHECK(decPayload == wire + RFU_UDP_HEADER_SIZE);
	CHECK(memcmp(decPayload, payload, sizeof(payload)) == 0);

	// Invalid encode arguments.
	CHECK(rfuUdpEncode(1, 2, payload, 0, wire, sizeof(wire)) == 0);
	CHECK(rfuUdpEncode(1, 2, payload, sizeof(payload), wire, RFU_UDP_HEADER_SIZE + 10) == 0);
	CHECK(rfuUdpEncode(1, 2, NULL, 3, wire, sizeof(wire)) == 0);

	// Invalid decode inputs.
	CHECK(rfuUdpDecode(wire, 4, &src, &dst, &decPayload) == 0);
	wire[0] ^= 0xFFu;
	CHECK(rfuUdpDecode(wire, n, &src, &dst, &decPayload) == 0);
	wire[0] ^= 0xFFu;
	wire[2] = 2;
	CHECK(rfuUdpDecode(wire, n, &src, &dst, &decPayload) == 0);
	wire[2] = RFU_UDP_VERSION;
	wire[3] = (uint8_t)(sizeof(payload) - 1);
	CHECK(rfuUdpDecode(wire, n, &src, &dst, &decPayload) == 0);
	wire[3] = 0;
	CHECK(rfuUdpDecode(wire, n, &src, &dst, &decPayload) == 0);
	wire[3] = (uint8_t)sizeof(payload);
	CHECK(rfuUdpDecode(wire, n - 1, &src, &dst, &decPayload) == 0);
}

// Minimal mock ops to validate the RfuTransport wrapper.
static unsigned g_wrapInit, g_wrapSend, g_wrapPoll, g_wrapShutdown;
static bool wrapInit(void *const ctx, const uint16_t id, const RfuTransportDeliverFn d, void *const dc)
{ (void)ctx; (void)d; (void)dc; CHECK(id == 0x4242); g_wrapInit++; return true; }
static void wrapShutdown(void *const ctx) { (void)ctx; g_wrapShutdown++; }
static bool wrapSend(void *const ctx, const uint16_t from, const uint16_t to, const void *const data, const unsigned len)
{ (void)ctx; (void)data; CHECK(from == 0x4242 && to == 0xFFFF && len == 4); g_wrapSend++; return true; }
static void wrapPoll(void *const ctx) { (void)ctx; g_wrapPoll++; }
static const RfuTransportOps g_wrapOps = { wrapInit, wrapShutdown, wrapSend, wrapPoll };

static void testTransportWrapper(void)
{
	RfuTransport t;
	memset(&t, 0, sizeof(t));
	bool ok = rfuTransportInit(&t, &g_wrapOps, NULL, 0x4242, NULL, NULL);
	CHECK(ok && t.ready);
	CHECK(rfuTransportSend(&t, 0x4242, 0xFFFF, "abcd", 4));
	rfuTransportPoll(&t);
	rfuTransportShutdown(&t);
	CHECK(!t.ready);
	CHECK(g_wrapInit == 1 && g_wrapSend == 1 && g_wrapPoll == 1 && g_wrapShutdown == 1);
	// Invalid local id rejected.
	CHECK(!rfuTransportInit(&t, &g_wrapOps, NULL, 0xFFFF, NULL, NULL));
}

static void pollNodes(Node *const *const nodes, const unsigned count)
{
	for(unsigned round = 0; round < 4; round++)
		for(unsigned i = 0; i < count; i++)
			rfuUdpPoll(&nodes[i]->udp);
}

static void testUdpThreeNodes(void)
{
	// Distinct loopback IPs, same UDP port: models stations on one LAN where
	// broadcast (peer list in the HAL) reaches every station including sender.
	Node a, b, c;
	const uint32_t ia = 0x7F00000Au, ib = 0x7F00000Bu, ic = 0x7F00000Cu; // 127.0.0.10..12
	CHECK(nodeInit(&a, ia, 0x2001));
	CHECK(nodeInit(&b, ib, 0x2002));
	CHECK(nodeInit(&c, ic, 0x2003));
	const RfuUdpAddr peers[3] = {
		{ia, RFU_UDP_PORT, 0}, {ib, RFU_UDP_PORT, 0}, {ic, RFU_UDP_PORT, 0},
	};
	for(unsigned i = 0; i < 3; i++)
	{
		a.hw.peers[i] = peers[i];
		b.hw.peers[i] = peers[i];
		c.hw.peers[i] = peers[i];
	}
	a.hw.npeers = b.hw.npeers = c.hw.npeers = 3;
	Node *const nodes[3] = {&a, &b, &c};

	uint8_t msg[LINK_RFU_MAX_PKT];
	for(unsigned i = 0; i < sizeof(msg); i++) msg[i] = (uint8_t)(0xA0u + i);

	// A broadcast: B and C deliver; A ignores its own looped-back copy.
	CHECK(rfuUdpSend(&a.udp, 0x2001, 0xFFFF, msg, 16));
	CHECK(a.udp.txBroadcast == 1 && a.udp.txUnicast == 0 && a.udp.txPackets == 1);
	pollNodes(nodes, 3);
	CHECK(b.sink.count == 1 && b.sink.src == 0x2001 && b.sink.len == 16);
	CHECK(memcmp(b.sink.data, msg, 16) == 0);
	CHECK(c.sink.count == 1 && c.sink.src == 0x2001 && c.sink.len == 16);
	CHECK(a.sink.count == 0 && a.udp.rxOwn >= 1);
	CHECK(b.udp.rxDelivered == 1 && c.udp.rxDelivered == 1);
	RfuUdpAddr got;
	CHECK(rfuUdpLookupPeer(&b.udp, 0x2001, &got, posixNowMs(&b.hw)));
	CHECK(got.ip == ia && got.port == RFU_UDP_PORT);

	// B unicast to C: B has not heard from C yet -> fallback broadcast; only C
	// delivers (A ignores the envelope destination); C learns B's address.
	CHECK(rfuUdpSend(&b.udp, 0x2002, 0x2003, msg, 20));
	CHECK(b.udp.txFallback == 1 && b.udp.txUnicast == 0);
	pollNodes(nodes, 3);
	CHECK(c.sink.count == 2 && c.sink.src == 0x2002 && c.sink.len == 20);
	CHECK(a.sink.count == 0);
	CHECK(rfuUdpLookupPeer(&c.udp, 0x2002, &got, posixNowMs(&c.hw)));
	CHECK(got.ip == ib && got.port == RFU_UDP_PORT);

	// C unicast to B now uses the learned address directly (no broadcast).
	CHECK(rfuUdpSend(&c.udp, 0x2003, 0x2002, msg, 24));
	CHECK(c.udp.txUnicast == 1 && c.udp.txFallback == 0);
	pollNodes(nodes, 3);
	CHECK(b.sink.count == 2 && b.sink.src == 0x2003 && b.sink.len == 24);
	CHECK(a.sink.count == 0);

	// B already learned A's address from the initial broadcast: direct unicast.
	CHECK(rfuUdpSend(&b.udp, 0x2002, 0x2001, msg, 28));
	CHECK(b.udp.txUnicast == 1 && b.udp.txFallback == 1);
	pollNodes(nodes, 3);
	CHECK(a.sink.count == 1 && a.sink.src == 0x2002 && a.sink.len == 28);
	CHECK(c.sink.count == 2);

	// Unknown destination node: fallback broadcast, nobody delivers.
	CHECK(rfuUdpSend(&a.udp, 0x2001, 0x9999, msg, 30));
	CHECK(a.udp.txFallback == 1);
	pollNodes(nodes, 3);
	CHECK(a.sink.count == 1 && b.sink.count == 2 && c.sink.count == 2);
	CHECK(b.udp.rxIgnored >= 1 && c.udp.rxIgnored >= 1);

	// Malformed datagrams injected directly into B's socket.
	struct sockaddr_in dstSa;
	RfuUdpAddr bAddr = {ib, RFU_UDP_PORT, 0};
	fillSockaddr(&bAddr, &dstSa);
	int raw = socket(AF_INET, SOCK_DGRAM, 0);
	CHECK(raw >= 0);
	if(raw >= 0)
	{
		uint8_t junk[16];
		memset(junk, 0, sizeof(junk));
		junk[0] = 'X'; junk[1] = 'X'; junk[2] = RFU_UDP_VERSION; junk[3] = 4;
		(void)sendto(raw, junk, 12, 0, (struct sockaddr*)&dstSa, sizeof(dstSa));
		junk[0] = RFU_UDP_MAGIC0; junk[1] = RFU_UDP_MAGIC1; junk[2] = 9; junk[3] = 4;
		(void)sendto(raw, junk, 12, 0, (struct sockaddr*)&dstSa, sizeof(dstSa));
		junk[2] = RFU_UDP_VERSION; junk[3] = 5; // header says 5, only 4 payload bytes
		(void)sendto(raw, junk, 12, 0, (struct sockaddr*)&dstSa, sizeof(dstSa));
		(void)sendto(raw, junk, 3, 0, (struct sockaddr*)&dstSa, sizeof(dstSa));
		close(raw);
	}
	for(unsigned i = 0; i < 4; i++) rfuUdpPoll(&b.udp);
	CHECK(b.sink.count == 2);
	CHECK(b.udp.rxBadMagic >= 1);
	CHECK(b.udp.rxBadVersion >= 1);
	CHECK(b.udp.rxBadLength >= 2);

	// Sending state validation.
	CHECK(!rfuUdpSend(&a.udp, 0x2002, 0x2003, msg, 4)); // wrong local id
	CHECK(a.udp.txErrors >= 1);
	CHECK(!rfuUdpSend(&a.udp, 0x2001, 0x2003, msg, 0));
	CHECK(!rfuUdpSend(&a.udp, 0x2001, 0x2003, msg, LINK_RFU_MAX_PKT + 1));

	rfuUdpShutdown(&a.udp); rfuUdpShutdown(&b.udp); rfuUdpShutdown(&c.udp);
}

int main(void)
{
	testEncodeDecode();
	testTransportWrapper();
	testUdpThreeNodes();
	if(g_failures)
	{
		printf("%u FAILURE(S)\n", g_failures);
		return 1;
	}
	printf("all wifi UDP transport host tests passed\n");
	return 0;
}
