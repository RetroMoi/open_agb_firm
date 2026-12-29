/* Host tests for the minimal IPv4 stack (wifi_net.c): DHCP, ARP, UDP. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "arm11/drivers/wifi/wifi_net.h"

static unsigned g_failures = 0;
#define CHECK(cond) do { \
	if(!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } \
} while(0)

#define MAX_CAP 64
static uint8_t g_cap[MAX_CAP][1600];
static uint32_t g_capLen[MAX_CAP];
static unsigned g_capCount;

static bool txCapture(void *const ctx, const uint8_t *const frame, const uint32_t len)
{
	(void)ctx;
	if(g_capCount < MAX_CAP && len <= sizeof(g_cap[0]))
	{
		memcpy(g_cap[g_capCount], frame, len);
		g_capLen[g_capCount] = len;
		g_capCount++;
	}
	return true;
}

static struct
{
	unsigned count;
	uint32_t srcIp;
	uint16_t srcPort;
	uint8_t data[512];
	uint32_t len;
} g_udp;

static void udpRxCapture(void *const ctx, const uint32_t srcIp, const uint16_t srcPort,
                         const uint8_t *const data, const uint32_t len)
{
	(void)ctx;
	g_udp.count++;
	g_udp.srcIp = srcIp;
	g_udp.srcPort = srcPort;
	g_udp.len = len;
	if(len <= sizeof(g_udp.data)) memcpy(g_udp.data, data, len);
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t rd32(const uint8_t *p)
{ return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wr32(uint8_t *p, uint32_t v)
{ p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static uint16_t csum(const uint8_t *p, uint32_t len)
{
	uint32_t s = 0;
	for(uint32_t i = 0; i + 1 < len; i += 2) s += ((uint32_t)p[i] << 8) | p[i + 1];
	if(len & 1) s += (uint32_t)p[len - 1] << 8;
	while(s >> 16) s = (s & 0xFFFF) + (s >> 16);
	return (uint16_t)~s;
}

static uint32_t g_xid;

static bool findDhcpDiscover(void)
{
	for(unsigned i = 0; i < g_capCount; i++)
	{
		const uint8_t *f = g_cap[i];
		if(g_capLen[i] < 14 + 20 + 8 + 240) continue;
		if(rd16(f + 12) != 0x0800) continue;
		const uint8_t *ip = f + 14;
		const uint8_t *udp = ip + 20;
		const uint8_t *dh = udp + 8;
		if(rd16(udp) != 68 || rd16(udp + 2) != 67) continue;
		if(dh[0] != 1 || dh[236] != 63) continue;
		g_xid = rd32(dh + 4);
		return true;
	}
	return false;
}

static uint32_t buildIpUdp(uint8_t *f, const uint8_t *dstMac, const uint8_t *srcMac,
                           uint32_t srcIp, uint32_t dstIp, uint16_t srcPort, uint16_t dstPort,
                           const uint8_t *payload, uint32_t plen, bool badIpCsum)
{
	memcpy(f, dstMac, 6);
	memcpy(f + 6, srcMac, 6);
	wr16(f + 12, 0x0800);
	uint8_t *ip = f + 14;
	ip[0] = 0x45; ip[1] = 0;
	wr16(ip + 2, (uint16_t)(20 + 8 + plen));
	wr16(ip + 4, 0x1234);
	wr16(ip + 6, 0);
	ip[8] = 64; ip[9] = 17;
	wr16(ip + 10, 0);
	wr32(ip + 12, srcIp);
	wr32(ip + 16, dstIp);
	uint16_t c = csum(ip, 20);
	if(badIpCsum) c ^= 0x0101;
	wr16(ip + 10, c);
	uint8_t *udp = ip + 20;
	wr16(udp, srcPort);
	wr16(udp + 2, dstPort);
	wr16(udp + 4, (uint16_t)(8 + plen));
	wr16(udp + 6, 0); // checksum 0 = not computed (valid IPv4)
	memcpy(udp + 8, payload, plen);
	return 14 + 20 + 8 + plen;
}

static uint32_t buildDhcpReplyEx(uint8_t *f, const uint8_t *staMac, const uint8_t *apMac,
                                 uint32_t serverIp, uint32_t yiaddr, uint8_t msgType,
                                 bool unicast)
{
	uint8_t dh[300];
	memset(dh, 0, sizeof(dh));
	dh[0] = 2; dh[1] = 1; dh[2] = 6;
	wr32(dh + 4, g_xid);
	wr16(dh + 10, 0x8000);
	wr32(dh + 16, yiaddr);
	wr32(dh + 20, serverIp);
	memcpy(dh + 28, staMac, 6);
	dh[236] = 63; dh[237] = 82; dh[238] = 83; dh[239] = 99;
	uint32_t o = 240;
	dh[o++] = 53; dh[o++] = 1; dh[o++] = msgType;
	dh[o++] = 54; dh[o++] = 4; wr32(dh + o, serverIp); o += 4;
	dh[o++] = 1; dh[o++] = 4; wr32(dh + o, 0xFFFFFF00u); o += 4;
	dh[o++] = 3; dh[o++] = 4; wr32(dh + o, serverIp); o += 4;
	dh[o++] = 255;
	const uint8_t bcast[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
	return buildIpUdp(f, unicast ? staMac : bcast, apMac, serverIp,
	                  unicast ? yiaddr : 0xFFFFFFFFu, 67, 68, dh, sizeof(dh), false);
}

static uint32_t buildDhcpReply(uint8_t *f, const uint8_t *staMac, const uint8_t *apMac,
                               uint32_t serverIp, uint32_t yiaddr, uint8_t msgType)
{
	return buildDhcpReplyEx(f, staMac, apMac, serverIp, yiaddr, msgType, false);
}

static void testDhcpArpUdp(void)
{
	const uint8_t staMac[6] = {0x02,0x00,0x00,0x00,0x00,0x01};
	const uint8_t apMac[6] = {0x02,0xAA,0xBB,0xCC,0xDD,0xEE};
	const uint8_t peerMac[6] = {0x02,0x11,0x22,0x33,0x44,0x55};
	const uint32_t serverIp = 0xC0A80101u; // 192.168.1.1
	const uint32_t staIp = 0xC0A80132u;    // 192.168.1.50
	const uint32_t peerIp = 0xC0A8014Du;   // 192.168.1.77

	WifiNet net;
	g_capCount = 0;
	memset(&g_udp, 0, sizeof(g_udp));
	wifiNetInit(&net, staMac, 47800, txCapture, NULL, udpRxCapture, NULL);

	CHECK(wifiNetStartDhcp(&net, 100));
	CHECK(g_capCount == 1);
	CHECK(findDhcpDiscover());
	CHECK(memcmp(g_cap[0], (const uint8_t[6]){0xFF,0xFF,0xFF,0xFF,0xFF,0xFF}, 6) == 0);
	CHECK(rd32(g_cap[0] + 14 + 12) == 0); // src IP 0.0.0.0
	CHECK(rd32(g_cap[0] + 14 + 16) == 0xFFFFFFFFu); // broadcast
	CHECK(csum(g_cap[0] + 14, 20) == 0);

	// OFFER -> REQUEST.
	uint8_t f[1600];
	g_capCount = 0;
	uint32_t n = buildDhcpReply(f, staMac, apMac, serverIp, staIp, 2);
	CHECK(wifiNetHandleFrame(&net, f, n, 200));
	CHECK(g_capCount == 1); // REQUEST
	CHECK(rd16(g_cap[0] + 14 + 20) == 68 && rd16(g_cap[0] + 14 + 20 + 2) == 67);
	const uint8_t *req = g_cap[0] + 14 + 20 + 8;
	CHECK(req[240 + 2] == 3); // DHCPREQUEST
	CHECK(findDhcpDiscover()); // same xid; helper just reads xid
	// Check requested IP + server id options in REQUEST.
	{
		bool saw50 = false, saw54 = false;
		for(uint32_t o = 240; o + 2 <= 300 && req[o] != 255; o += 2u + req[o + 1])
			if(req[o] == 50 && req[o + 1] == 4) { saw50 = rd32(req + o + 2) == staIp; }
			else if(req[o] == 54 && req[o + 1] == 4) { saw54 = rd32(req + o + 2) == serverIp; }
		CHECK(saw50 && saw54);
	}

	// ACK -> bound.
	g_capCount = 0;
	n = buildDhcpReply(f, staMac, apMac, serverIp, staIp, 5);
	CHECK(wifiNetHandleFrame(&net, f, n, 300));
	CHECK(wifiNetIsBound(&net));
	CHECK(wifiNetIp(&net) == staIp && wifiNetMask(&net) == 0xFFFFFF00u);
	CHECK(wifiNetGateway(&net) == serverIp);

	// The DHCP ACK source MAC/IP (serverIp) was learned by ARP from the IP
	// frame; an unknown destination triggers an ARP request and returns false.
	g_capCount = 0;
	const uint8_t msg[5] = {'h','e','l','l','o'};
	const uint32_t unknownIp = 0xC0A80114u; // 192.168.1.20
	CHECK(!wifiNetUdpSend(&net, unknownIp, 5000, msg, sizeof(msg), 1000));
	CHECK(g_capCount == 1 && rd16(g_cap[0] + 12) == 0x0806);
	CHECK(rd16(g_cap[0] + 14 + 6) == 1); // ARP request
	CHECK(rd32(g_cap[0] + 14 + 24) == unknownIp);
	// ARP reply for that host.
	uint8_t arp[42];
	memcpy(arp, staMac, 6); memcpy(arp + 6, apMac, 6); wr16(arp + 12, 0x0806);
	uint8_t *a = arp + 14;
	wr16(a, 1); wr16(a + 2, 0x0800); a[4] = 6; a[5] = 4; wr16(a + 6, 2);
	memcpy(a + 8, apMac, 6); wr32(a + 14, unknownIp);
	memcpy(a + 18, staMac, 6); wr32(a + 24, staIp);
	CHECK(wifiNetHandleFrame(&net, arp, sizeof(arp), 1100));
	// Retry unicast: now sent directly.
	g_capCount = 0;
	CHECK(wifiNetUdpSend(&net, serverIp, 5000, msg, sizeof(msg), 1200));
	CHECK(g_capCount == 1);
	const uint8_t *ef = g_cap[0];
	CHECK(memcmp(ef, apMac, 6) == 0 && rd16(ef + 12) == 0x0800);
	CHECK(csum(ef + 14, 20) == 0);
	CHECK(rd32(ef + 14 + 12) == staIp && rd32(ef + 14 + 16) == serverIp);
	CHECK(ef[14 + 9] == 17);
	const uint8_t *udp = ef + 14 + 20;
	CHECK(rd16(udp) == 47800 && rd16(udp + 2) == 5000 && rd16(udp + 4) == 8 + 5);
	CHECK(memcmp(udp + 8, msg, 5) == 0);
	// UDP checksum must be valid.
	CHECK(rd16(udp + 6) != 0);

	// Broadcast UDP: Ethernet broadcast + subnet broadcast IP.
	g_capCount = 0;
	CHECK(wifiNetUdpBroadcast(&net, 5001, msg, sizeof(msg)));
	CHECK(g_capCount == 1 && memcmp(g_cap[0], (const uint8_t[6]){0xFF,0xFF,0xFF,0xFF,0xFF,0xFF}, 6) == 0);
	CHECK(rd32(g_cap[0] + 14 + 16) == 0xC0A801FFu);

	// Incoming UDP from a new peer: callback + ARP learning from IP source.
	uint8_t peerPayload[7] = {1,2,3,4,5,6,7};
	n = buildIpUdp(f, staMac, peerMac, peerIp, staIp, 6000, 47800, peerPayload, sizeof(peerPayload), false);
	const uint32_t saved = n;
	CHECK(wifiNetHandleFrame(&net, f, saved, 2000));
	CHECK(g_udp.count == 1 && g_udp.srcIp == peerIp && g_udp.srcPort == 6000 &&
	      g_udp.len == sizeof(peerPayload) && memcmp(g_udp.data, peerPayload, sizeof(peerPayload)) == 0);
	// Unicast back to peer now works without a new ARP request.
	g_capCount = 0;
	CHECK(wifiNetUdpSend(&net, peerIp, 6001, msg, sizeof(msg), 2100));
	CHECK(g_capCount == 1 && memcmp(g_cap[0], peerMac, 6) == 0);
	CHECK(rd32(g_cap[0] + 14 + 16) == peerIp);

	// ARP request for us -> ARP reply to the peer.
	uint8_t arpq[42];
	memcpy(arpq, (const uint8_t[6]){0xFF,0xFF,0xFF,0xFF,0xFF,0xFF}, 6);
	memcpy(arpq + 6, peerMac, 6); wr16(arpq + 12, 0x0806);
	a = arpq + 14;
	wr16(a, 1); wr16(a + 2, 0x0800); a[4] = 6; a[5] = 4; wr16(a + 6, 1);
	memcpy(a + 8, peerMac, 6); wr32(a + 14, peerIp);
	wr32(a + 24, staIp);
	g_capCount = 0;
	CHECK(wifiNetHandleFrame(&net, arpq, sizeof(arpq), 2200));
	CHECK(g_capCount == 1 && memcmp(g_cap[0], peerMac, 6) == 0);
	CHECK(rd16(g_cap[0] + 14 + 6) == 2);
	CHECK(memcmp(g_cap[0] + 14 + 8, staMac, 6) == 0);

	// Bad IP checksum ignored; wrong destination port not delivered.
	uint8_t before = (uint8_t)g_udp.count;
	n = buildIpUdp(f, staMac, peerMac, peerIp, staIp, 6002, 47800, peerPayload, sizeof(peerPayload), true);
	CHECK(wifiNetHandleFrame(&net, f, n, 2300));
	CHECK(g_udp.count == before);
	n = buildIpUdp(f, staMac, peerMac, peerIp, staIp, 6002, 59999, peerPayload, sizeof(peerPayload), false);
	CHECK(wifiNetHandleFrame(&net, f, n, 2310));
	CHECK(g_udp.count == before);
	CHECK(net.rxBad >= 1);
}

static void testDhcpRetryAndFail(void)
{
	WifiNet net;
	g_capCount = 0;
	wifiNetInit(&net, (const uint8_t[6]){0x02,1,2,3,4,5}, 47800, txCapture, NULL, NULL, NULL);
	CHECK(wifiNetStartDhcp(&net, 0));
	CHECK(g_capCount == 1);
	uint32_t t = 2000;
	for(unsigned i = 0; i < 5; i++)
	{
		wifiNetTick(&net, t);
		t += 2000;
	}
	CHECK(g_capCount == 6);
	wifiNetTick(&net, t);
	CHECK(wifiNetDhcpFailed(&net));
	CHECK(g_capCount == 6);
}

static void testDhcpUnicastReplyBeforeIp(void)
{
	const uint8_t staMac[6] = {0x02,0x00,0x00,0x00,0x00,0x09};
	const uint8_t apMac[6] = {0x02,0xAA,0xBB,0xCC,0xDD,0xEF};
	const uint32_t serverIp = 0xC0A80101u;
	const uint32_t staIp = 0xC0A80140u;
	WifiNet net;
	g_capCount = 0;
	wifiNetInit(&net, staMac, 47800, txCapture, NULL, NULL, NULL);
	CHECK(wifiNetStartDhcp(&net, 0));
	CHECK(findDhcpDiscover());
	// Some DHCP servers ignore the broadcast flag and unicast OFFER/ACK to
	// the offered address while the client still has 0.0.0.0 configured.
	g_capCount = 0;
	uint8_t f[1600];
	uint32_t n = buildDhcpReplyEx(f, staMac, apMac, serverIp, staIp, 2, true);
	CHECK(wifiNetHandleFrame(&net, f, n, 100));
	CHECK(g_capCount == 1); // DHCPREQUEST
	CHECK(rd16(g_cap[0] + 14 + 20 + 2) == 67);
	g_capCount = 0;
	n = buildDhcpReplyEx(f, staMac, apMac, serverIp, staIp, 5, true);
	CHECK(wifiNetHandleFrame(&net, f, n, 200));
	CHECK(wifiNetIsBound(&net) && wifiNetIp(&net) == staIp);
	CHECK(g_capCount == 0); // no ARP or extra frame on plain ACK
}

int main(void)
{
	testDhcpArpUdp();
	testDhcpRetryAndFail();
	testDhcpUnicastReplyBeforeIp();
	if(g_failures)
	{
		printf("%u FAILURE(S)\n", g_failures);
		return 1;
	}
	printf("all Wi-Fi net (DHCP/ARP/UDP) host tests passed\n");
	return 0;
}
