/*
 * End-to-end host test of the Wi-Fi station (wifi_station.c) against a
 * simulated AR6014 + access point: boot, WMI scan, WPA2-PSK association with
 * EAPOL 4-way handshake, key installation, DHCP and link-ready state.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arm11/drivers/wifi/ar6014.h"
#include "arm11/drivers/wifi/wifi_station.h"
#include "arm11/drivers/wifi/wifi_crypto.h"
#include "arm11/drivers/wifi/wifi_local.h"

static unsigned g_failures = 0;
#define CHECK(cond) do { \
	if(!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } \
} while(0)

#define FAKE_MEM_BASE 0x500000u
#define FAKE_MEM_SIZE 0x100000u
#define RXQ 4096

static const uint8_t g_apMac[6] = {0x02,0xAA,0xBB,0xCC,0xDD,0xEE};
static const uint8_t g_staMac[6] = {0x04,0x03,0xD6,0x06,0xAC,0xCF};
static const char g_ssid[] = "TestSSID";
static const char g_pass[] = "password";
static const uint8_t g_kde[24] = {
	0xDD,0x16,0x00,0x0F,0xAC,0x01,0x01,0x00,
	0x40,0x41,0x42,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4A,0x4B,0x4C,0x4D,0x4E,0x4F
};

typedef struct
{
	uint8_t mem[FAKE_MEM_SIZE];
	uint8_t mode; // 0 BMI, 1 HTC
	int protocol; // 0 open, 1 WPA2
	// host->target mailbox accumulation
	uint8_t mbox[0x800];
	uint32_t writeStart;
	bool writeActive;
	// target->host byte FIFO + per-frame lookahead queue
	uint8_t rx[RXQ];
	uint32_t rxHead, rxCount;
	uint32_t lookQ[8];
	uint8_t lookHead, lookCount;
	uint32_t curFrameRemain;
	uint32_t cmdCount[32];
	uint32_t htcFrames;
	uint32_t lzBytes, lzFlush;
	uint32_t addKeyPairwise, addKeyGroup;
	uint8_t keyUsage[4];
	// AP state
	uint8_t pmk[32], ptk[48], anonce[32], snonce[32], replay[8];
	uint8_t m2Seen, m3Sent, m4Seen, m4ReplayOk, dhcpDone;
	uint8_t scanDone, connectDone;
	uint8_t regs[0x500];
	uint32_t nowMs;
	// Last UDP datagram sent by the station (captured from the fake AP side).
	uint32_t udpRxCount;
	uint32_t udpLastSrcIp, udpLastDstIp;
	uint16_t udpLastSport, udpLastDport;
	uint32_t udpLastLen;
	uint8_t udpLastSrcMac[6], udpLastDstMac[6];
	uint8_t udpLastData[128];
	// Local-mode probe (wifi_local.c): bits 0 IBSS, 1 softAP, 2 P2P accepted.
	uint8_t probeAccept;
	uint32_t apCount;
	uint8_t apPayload[52];
} FakeChip;

static uint32_t rd32le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16le(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static void wr32le(uint8_t *p, uint32_t v)
{ p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24); }
static void wr16be(uint8_t *p, uint16_t v) { p[0]=(uint8_t)(v>>8); p[1]=(uint8_t)v; }
static void wr16le(uint8_t *p, uint16_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); }
static void wr32le2(uint8_t *p, uint32_t v)
{ p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24); }
static void wr32be(uint8_t *p, uint32_t v)
{ p[0]=(uint8_t)(v>>24); p[1]=(uint8_t)(v>>16); p[2]=(uint8_t)(v>>8); p[3]=(uint8_t)v; }
static uint32_t rd32be(const uint8_t *p)
{ return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3]; }

static void pushRx(FakeChip *f, const void *data, uint32_t len)
{
	if(f->rxCount + len > RXQ) return;
	const uint8_t *p = (const uint8_t*)data;
	for(uint32_t i = 0; i < len; i++)
		f->rx[(f->rxHead + f->rxCount + i) % RXQ] = p[i];
	f->rxCount += len;
}

static uint8_t popRx(FakeChip *f)
{
	if(f->rxCount == 0) return 0;
	const uint8_t b = f->rx[f->rxHead];
	f->rxHead = (f->rxHead + 1) % RXQ;
	f->rxCount--;
	return b;
}

static void postHtc(FakeChip *f, uint8_t ep, uint8_t flags, const uint8_t *payload, uint32_t len)
{
	uint8_t frame[1800];
	const uint32_t total = (6u + len + 127u) & ~127u;
	if(total > sizeof(frame) || f->lookCount >= 8) return;
	memset(frame, 0, total);
	frame[0] = ep;
	frame[1] = flags;
	frame[2] = (uint8_t)len;
	frame[3] = (uint8_t)(len >> 8);
	if(len) memcpy(frame + 6, payload, len);
	f->lookQ[(f->lookHead + f->lookCount) & 7u] = rd32le(frame);
	f->lookCount++;
	pushRx(f, frame, total);
	f->htcFrames++;
}

static void postBmiWords(FakeChip *f, const uint32_t *words, uint32_t n)
{
	uint8_t b[64];
	for(uint32_t i = 0; i < n; i++) wr32le(b + i * 4, words[i]);
	pushRx(f, b, n * 4);
}

static uint8_t *memAt(FakeChip *f, uint32_t addr)
{
	if(addr < FAKE_MEM_BASE || addr >= FAKE_MEM_BASE + FAKE_MEM_SIZE) return NULL;
	return &f->mem[addr - FAKE_MEM_BASE];
}

// Post an Ethernet II frame as a NWM 802.3 LLC/SNAP frame on the BE endpoint.
static void postDataFrame(FakeChip *f, const uint8_t *eth, uint32_t len)
{
	uint8_t b[1700];
	if(len < 14 || len > 1600) return;
	const uint32_t payLen = len - 14u;
	const uint32_t flen = 22u + payLen;
	b[0] = 0; b[1] = 0; // RSSI, info: 802.3 data
	memcpy(b + 2, eth, 12);
	const uint16_t lenField = (uint16_t)(8u + payLen);
	b[14] = (uint8_t)(lenField >> 8); b[15] = (uint8_t)lenField;
	static const uint8_t llc[6] = {0xAA,0xAA,0x03,0,0,0};
	memcpy(b + 16, llc, 6);
	memcpy(b + 22, eth + 12, 2);
	memcpy(b + 24, eth + 14, payLen);
	postHtc(f, 2, 0, b, 2u + flen);
}

static void apSendEapol(FakeChip *f, const uint8_t *const kb, uint32_t kdLen)
{
	uint8_t frame[200];
	const uint32_t eapolTotal = 4 + 95 + kdLen;
	if(14 + eapolTotal > sizeof(frame)) return;
	memset(frame, 0, sizeof(frame));
	memcpy(frame, g_staMac, 6);
	memcpy(frame + 6, g_apMac, 6);
	wr16be(frame + 12, 0x888E);
	uint8_t *e = frame + 14;
	e[0] = 2; e[1] = 3; wr16be(e + 2, (uint16_t)(95 + kdLen));
	memcpy(e + 4, kb, 95);
	if(kdLen) memcpy(e + 4 + 95, kb + 95, kdLen);
	postDataFrame(f, frame, 14 + eapolTotal);
}

static void apBuildM3(FakeChip *f, const uint8_t *const m2, uint32_t m2Len)
{
	const uint8_t *const e = m2 + 14;
	const uint8_t *const kb = e + 4;
	memcpy(f->snonce, kb + 13, 32);
	// PTK = PRF-384(PMK, "Pairwise key expansion", addrs || nonces)
	uint8_t data[76];
	uint8_t *p = data;
	if(memcmp(g_apMac, g_staMac, 6) <= 0) { memcpy(p, g_apMac, 6); memcpy(p + 6, g_staMac, 6); }
	else { memcpy(p, g_staMac, 6); memcpy(p + 6, g_apMac, 6); }
	p += 12;
	if(memcmp(f->anonce, f->snonce, 32) <= 0) { memcpy(p, f->anonce, 32); memcpy(p + 32, f->snonce, 32); }
	else { memcpy(p, f->snonce, 32); memcpy(p + 32, f->anonce, 32); }
	wifiWpaPrf(f->pmk, 32, "Pairwise key expansion", data, 76, f->ptk, 48);
	uint8_t wrapped[32];
	wifiAesKeyWrap(f->ptk + 16, g_kde, 24, wrapped);
	uint8_t kb3[95 + 32];
	memset(kb3, 0, sizeof(kb3));
	kb3[0] = 2;
	wr16be(kb3 + 1, 0x13CA);
	wr16be(kb3 +3, 16);
	kb3[12] = 2; // replay counter incremented by the AP for M3
	memcpy(kb3 + 13, f->anonce, 32);
	wr16be(kb3 + 93, 32);
	memcpy(kb3 + 95, wrapped, 32);
	uint8_t mic[20];
	uint8_t eapol[4 + 95 + 32];
	eapol[0] = 2; eapol[1] = 3; wr16be(eapol + 2, 95 + 32);
	memcpy(eapol + 4, kb3, 95 + 32);
	wifiHmacSha1(f->ptk, 16, eapol, sizeof(eapol), mic);
	memcpy(kb3 + 77, mic, 16);
	apSendEapol(f, kb3, 32);
	f->m3Sent = 1;
	(void)m2Len;
}

static uint16_t csum(const uint8_t *p, uint32_t len)
{
	uint32_t s = 0;
	for(uint32_t i = 0; i + 1 < len; i += 2) s += ((uint32_t)p[i] << 8) | p[i + 1];
	if(len & 1) s += (uint32_t)p[len - 1] << 8;
	while(s >> 16) s = (s & 0xFFFF) + (s >> 16);
	return (uint16_t)~s;
}

static void apSendDhcp(FakeChip *f, const uint8_t *const req, uint32_t reqLen, uint8_t type)
{
	if(reqLen < 244) return;
	uint8_t dh[300];
	memset(dh, 0, sizeof(dh));
	dh[0] = 2; dh[1] = 1; dh[2] = 6;
	memcpy(dh + 4, req + 4, 4); // xid
	wr16be(dh + 10, 0x8000);
	const uint32_t yiaddr = 0xC0A80132u; // 192.168.1.50
	const uint32_t server = 0xC0A80101u;
	wr32be(dh + 16, yiaddr);
	wr32be(dh + 20, server);
	memcpy(dh + 28, g_staMac, 6);
	dh[236] = 63; dh[237] = 82; dh[238] = 83; dh[239] = 99;
	uint32_t o = 240;
	dh[o++] = 53; dh[o++] = 1; dh[o++] = type;
	dh[o++] = 54; dh[o++] = 4; wr32be(dh + o, server); o += 4;
	dh[o++] = 1; dh[o++] = 4; wr32be(dh + o, 0xFFFFFF00u); o += 4;
	dh[o++] = 3; dh[o++] = 4; wr32be(dh + o, server); o += 4;
	dh[o++] = 255;

	uint8_t frame[14 + 20 + 8 + 300];
	memset(frame, 0, sizeof(frame));
	memset(frame, 0xFF, 6);
	memcpy(frame + 6, g_apMac, 6);
	wr16be(frame + 12, 0x0800);
	uint8_t *ip = frame + 14;
	ip[0] = 0x45; ip[8] = 64; ip[9] = 17;
	wr16be(ip + 2, (uint16_t)(20 + 8 + 300));
	wr16be(ip + 4, 0x1234);
	wr32be(ip + 12, server);
	wr32be(ip + 16, 0xFFFFFFFFu);
	wr16be(ip + 10, csum(ip, 20));
	uint8_t *udp = ip + 20;
	wr16be(udp, 67); wr16be(udp + 2, 68); wr16be(udp + 4, (uint16_t)(8 + 300)); wr16be(udp + 6, 0);
	memcpy(udp + 8, dh, 300);
	postDataFrame(f, frame, 14 + 20 + 8 + 300);
	f->dhcpDone = (type == 5) ? 1 : 0;
}

// AP -> station UDP datagram (Ethernet src = AP MAC, IP src = srcIp).
static void apSendUdp(FakeChip *f, const uint32_t srcIp, const uint32_t dstIp,
                      const uint16_t sport, const uint16_t dport,
                      const uint8_t *const payload, const uint32_t len)
{
	if(len > 1200) return;
	uint8_t frame[14 + 20 + 8 + 1200];
	memset(frame, 0, 14 + 20 + 8 + len);
	memcpy(frame, g_staMac, 6);
	memcpy(frame + 6, g_apMac, 6);
	wr16be(frame + 12, 0x0800);
	uint8_t *const ip = frame + 14;
	ip[0] = 0x45; ip[8] = 64; ip[9] = 17;
	wr16be(ip + 2, (uint16_t)(20 + 8 + len));
	wr16be(ip + 4, 0x4242);
	wr32be(ip + 12, srcIp);
	wr32be(ip + 16, dstIp);
	wr16be(ip + 10, csum(ip, 20));
	uint8_t *const udp = ip + 20;
	wr16be(udp, sport);
	wr16be(udp + 2, dport);
	wr16be(udp + 4, (uint16_t)(8 + len));
	wr16be(udp + 6, 0); // checksum 0 = not computed
	if(len) memcpy(udp + 8, payload, len);
	postDataFrame(f, frame, 14 + 20 + 8 + len);
}

static void fakeApRxEth(FakeChip *f, const uint8_t *const eth, const uint32_t len)
{
	if(len < 14) return;
	const uint16_t type = (uint16_t)((eth[12] << 8) | eth[13]);
	if(type == 0x888E && len >= 14 + 4 + 95)
	{
		const uint8_t *const e = eth + 14;
		const uint8_t *const kb = e + 4;
		const uint16_t ki = (uint16_t)((kb[1] << 8) | kb[2]);
		if(ki == 0x010A && !f->m2Seen)
		{
			f->m2Seen = 1;
			apBuildM3(f, eth, len);
		}
		else if(ki == 0x030A)
		{
			f->m4Seen = 1;
			f->m4ReplayOk = (kb[12] == 2 && kb[5] == 0 && kb[6] == 0 && kb[7] == 0 &&
			                 kb[8] == 0 && kb[9] == 0 && kb[10] == 0 && kb[11] == 0) ? 1 : 0;
		}
		return;
	}
	if(type == 0x0800 && len >= 14 + 20 + 8)
	{
		const uint8_t *ip = eth + 14;
		const uint8_t *udp = ip + 20;
		const uint16_t sport = (uint16_t)((udp[0] << 8) | udp[1]);
		const uint16_t dport = (uint16_t)((udp[2] << 8) | udp[3]);
		const uint32_t ulenTotal = (uint32_t)((udp[4] << 8) | udp[5]);
		if(dport != 67 && ulenTotal >= 8 && len >= 14 + 20 + ulenTotal)
		{
			const uint32_t dlen = ulenTotal - 8;
			f->udpRxCount++;
			f->udpLastSrcIp = rd32be(ip + 12);
			f->udpLastDstIp = rd32be(ip + 16);
			f->udpLastSport = sport;
			f->udpLastDport = dport;
			f->udpLastLen = dlen;
			memcpy(f->udpLastSrcMac, eth + 6, 6);
			memcpy(f->udpLastDstMac, eth, 6);
			const uint32_t copy = dlen > sizeof(f->udpLastData) ? sizeof(f->udpLastData) : dlen;
			if(copy) memcpy(f->udpLastData, udp + 8, copy);
			return;
		}
		if(dport == 67)
		{
			const uint8_t *dh = udp + 8;
			const uint32_t ulen = (uint32_t)((udp[4] << 8) | udp[5]) - 8;
			if(ulen < 244) return;
			uint8_t msgType = 0;
			for(uint32_t o = 240; o + 2 <= ulen && dh[o] != 255; o += 2u + dh[o + 1])
				if(dh[o] == 53 && dh[o + 1] == 1) msgType = dh[o + 2];
			if(msgType == 1) apSendDhcp(f, dh, ulen, 2);      // OFFER
			else if(msgType == 3) apSendDhcp(f, dh, ulen, 5); // ACK
		}
	}
}

static void handleHtcFrame(FakeChip *f, const uint8_t *const msg, const uint32_t len)
{
	if(len < 6) return;
	f->htcFrames++;
	const uint8_t ep = msg[0];
	const uint32_t plen = (uint32_t)msg[2] | ((uint32_t)msg[3] << 8);
	if(6u + plen > len) return;
	const uint8_t *const p = msg + 6;
	if(ep != 0)
	{
		// Data endpoint frame from the station: NWM prefix + 802.3 LLC/SNAP.
		if(ep == 2 && plen >= 24 && p[0] == 0 && p[1] == 0)
		{
			const uint8_t *const f8023 = p + 2;
			const uint32_t flen = plen - 2;
			if(flen >= 22)
			{
				uint8_t eth[1700];
				const uint32_t payLen = flen - 22;
				if(payLen + 14 > sizeof(eth)) return;
				memcpy(eth, f8023, 12);
				memcpy(eth + 12, f8023 + 20, 2);
				memcpy(eth + 14, f8023 + 22, payLen);
				fakeApRxEth(f, eth, 14 + payLen);
			}
		}
		return;
	}
	if(plen < 2) return;
	const uint16_t id = rd16le(p);
	if(id == AR6014_HTC_MSG_CONNECT_SERVICE && plen >= 8)
	{
		const uint16_t svc = rd16le(p + 2);
		uint8_t resp[8] = {0};
		resp[0] = AR6014_HTC_MSG_CONNECT_RESPONSE;
		resp[2] = (uint8_t)svc; resp[3] = (uint8_t)(svc >> 8);
		if(svc == AR6014_WMI_CONTROL_SVC) resp[5] = 1;
		else if(svc >= AR6014_WMI_DATA_BE_SVC && svc <= AR6014_WMI_DATA_VO_SVC)
			resp[5] = (uint8_t)(2u + (svc - AR6014_WMI_DATA_BE_SVC));
		else resp[4] = 1;
		resp[6] = 0x02; resp[7] = 0x06; // 1538
		postHtc(f, 0, 0, resp, 8);
		return;
	}
	if(id == AR6014_HTC_MSG_SETUP_COMPLETE)
	{
		uint8_t ev[14] = {0};
		wr16le(ev, AR6014_WMI_READY_EVENT);
		memcpy(ev + 2, g_staMac, 6);
		ev[8] = 1; wr32le2(ev + 10, 0x230000EBu);
		postHtc(f, 1, 0, ev, sizeof(ev));
		return;
	}
	if(ep != 1 || plen < 4) return; // WMI commands arrive on ep 1
	// Note: WMI endpoint frames have ep==1; handled below via fallthrough by
	// re-checking ep (the ep!=0 branch above already returned for ep==1!).
	(void)id;
}

static void postCmdError(FakeChip *f, const uint16_t cmd)
{
	uint8_t ev[8];
	memset(ev, 0, sizeof(ev));
	wr16le(ev, AR6014_WMI_CMDERROR_EVENT);
	wr16le(ev + 2, cmd); // failing command id (first data field)
	wr16le(ev + 4, 1);   // error code
	postHtc(f, 1, 0, ev, sizeof(ev));
}

static void postConnectEvent(FakeChip *f)
{
	uint8_t ev[16];
	memset(ev, 0, sizeof(ev));
	wr16le(ev, AR6014_WMI_CONNECT_EVENT);
	wr16le(ev + 2, 2437);
	memcpy(ev + 4, g_apMac, 6);
	postHtc(f, 1, 0, ev, sizeof(ev));
}

static void handleWmiCommand(FakeChip *f, const uint8_t *const p, const uint32_t plen)
{
	const uint16_t cmd = rd16le(p);
	if(cmd < 32) f->cmdCount[cmd]++;
	const uint8_t *const d = p + 2;
	const uint32_t dl = plen - 2u;
	if(cmd == AR6014_WMI_AP_CONFIG_COMMIT)
	{
		f->apCount++;
		if(dl >= 52) memcpy(f->apPayload, d, 52);
		// Bit 3: reject only the ADHOC_CREATOR (4) variant to exercise the
		// AP_NETWORK (0x10) fallback.
		if((f->probeAccept & 8u) && dl >= 1 && d[0] == 4u) postCmdError(f, cmd);
		else if(f->probeAccept & 2u) postConnectEvent(f);
		else postCmdError(f, cmd);
		return;
	}
	if(cmd == AR6014_WMI_START_SCAN)
	{
		// BSSINFO event: id, NWM 16-byte header, beacon body (12) + SSID IE + RSN IE.
		uint8_t ev[128];
		uint32_t o = 0;
		wr16le(ev + 0, AR6014_WMI_BSSINFO_EVENT);
		o = 2;
		wr16le(ev + o, 2437); o += 2; // channel MHz (NWM little endian)
		ev[o++] = 0; ev[o++] = 0;      // frame type, SNR
		wr16le(ev + o, (uint16_t)(int16_t)-40); o += 2; // RSSI
		memcpy(ev + o, g_apMac, 6); o += 6;
		memset(ev + o, 0, 4); o += 4; // IE mask (header is 16 bytes)
		// beacon body: timestamp(8), interval(2), capability(2)
		memset(ev + o, 0, 8); o += 8;
		wr16le(ev + o, 100); o += 2;
		wr16le(ev + o, (uint16_t)(0x0401u | (f->protocol ? 0x0010u : 0u))); o += 2;
		// SSID IE
		ev[o++] = 0; ev[o++] = (uint8_t)strlen(g_ssid);
		memcpy(ev + o, g_ssid, strlen(g_ssid)); o += (uint32_t)strlen(g_ssid);
		if(f->protocol == 1)
		{
			static const uint8_t rsn[22] = {
				48,20, 1,0, 0,0x0F,0xAC,4, 1,0, 0,0x0F,0xAC,4, 1,0, 0,0x0F,0xAC,2, 0,0
			};
			memcpy(ev + o, rsn, sizeof(rsn)); o += sizeof(rsn);
		}
		postHtc(f, 1, 0, ev, o);
		uint8_t sc[6] = {0};
		wr16le(sc, AR6014_WMI_SCAN_COMPLETE_EVENT);
		wr32le2(sc + 2, 0);
		postHtc(f, 1, 0, sc, sizeof(sc));
		f->scanDone = 1;
		return;
	}
	if(cmd == AR6014_WMI_CONNECT)
	{
		// Local-mode probes use ADHOC_CREATOR (4) and P2P (0x20); the
		// station path uses INFRA (1).
		if(dl >= 1 && d[0] == AR6014_NETTYPE_ADHOC_CREATOR)
		{
			if(f->probeAccept & 1u) postConnectEvent(f);
			else postCmdError(f, cmd);
			return;
		}
		if(dl >= 1 && d[0] == AR6014_NETTYPE_P2P)
		{
			if(f->probeAccept & 4u) postConnectEvent(f);
			else postCmdError(f, cmd);
			return;
		}
		// CONNECT_EVENT: id + channel(2) + bssid(6) + intervals/type (>=8 data)
		uint8_t ev[16];
		memset(ev, 0, sizeof(ev));
		wr16le(ev, AR6014_WMI_CONNECT_EVENT);
		wr16le(ev + 2, 2437);
		memcpy(ev + 4, g_apMac, 6);
		postHtc(f, 1, 0, ev, sizeof(ev));
		f->connectDone = 1;
		(void)dl;
		if(f->protocol == 1)
		{
			// Message 1: pairwise, Ack, no MIC, replay 1, ANonce.
			uint8_t kb[95];
			memset(kb, 0, sizeof(kb));
			kb[0] = 2;
			wr16be(kb + 1, 0x008A);
			wr16be(kb + 3, 16);
			kb[11] = 1; // replay counter 1 (big-endian 64-bit)
			for(unsigned i = 0; i < 32; i++) f->anonce[i] = (uint8_t)(0x80 + i);
			memcpy(f->replay, kb + 5, 8);
			memcpy(kb + 13, f->anonce, 32);
			apSendEapol(f, kb, 0);
		}
		return;
	}
	if(cmd == AR6014_WMI_ADD_CIPHER_KEY && dl >= 45)
	{
		if(d[2] == 0) { f->addKeyPairwise++; }
		else if(d[2] == 1) { f->addKeyGroup++; }
		if(d[2] < 4) f->keyUsage[d[2]] = 1;
		return;
	}
}

static void handleMessage(FakeChip *f, const uint8_t *const msg, const uint32_t len)
{
	if(f->mode == 0)
	{
		if(len < 4) return;
		const uint32_t cmd = rd32le(msg);
		if(cmd == 8) { const uint32_t r[4] = {0xFFFFFFFFu, 12u, 0x2300006Fu, 2u}; postBmiWords(f, r, 4); }
		else if(cmd == 3)
		{
			const uint32_t addr = rd32le(msg + 4), wlen = rd32le(msg + 8);
			if(len >= 12 + wlen) { uint8_t *p = memAt(f, addr); if(p) memcpy(p, msg + 12, wlen); }
		}
		else if(cmd == 4) { const uint32_t r = 0; postBmiWords(f, &r, 1); }
		else if(cmd == 13) { if(rd32le(msg + 4) == 0) f->lzFlush++; }
		else if(cmd == 14)
		{
			const uint32_t dlen = rd32le(msg + 4);
			if(len >= 8 + dlen)
			{
				uint8_t *dst = memAt(f, AR6014_PART_MAIN_DST + f->lzBytes);
				if(dst) memcpy(dst, msg + 8, dlen);
				f->lzBytes += dlen;
			}
		}
		else if(cmd == 1)
		{
			f->mode = 1;
			uint8_t ready[8] = {0};
			ready[0] = AR6014_HTC_MSG_READY;
			ready[2] = 64; ready[3] = 0; // plenty of credits for the host test
			ready[4] = 0x08; ready[5] = 0x06; // 1544
			ready[6] = 5;
			postHtc(f, 0, 0, ready, sizeof(ready));
		}
	}
	else
	{
		if(len < 6) return;
		const uint8_t ep = msg[0];
		const uint32_t plen = (uint32_t)msg[2] | ((uint32_t)msg[3] << 8);
		if(6u + plen > len) return;
		if(ep == 1) handleWmiCommand(f, msg + 6, plen);
		else handleHtcFrame(f, msg, len);
	}
}

static void hostMboxWrite(FakeChip *f, const uint32_t addr, const uint8_t *const data, const uint32_t len)
{
	if(addr < 0x800 || addr + len > 0x1000) return;
	if(!f->writeActive) { f->writeStart = addr; f->writeActive = true; }
	memcpy(&f->mbox[addr - 0x800], data, len);
	if(addr + len == 0x1000)
	{
		f->writeActive = false;
		handleMessage(f, &f->mbox[f->writeStart - 0x800], 0x1000 - f->writeStart);
	}
}

static bool fakeCmd52Read(void *const ctx, const uint8_t func, const uint32_t addr, uint8_t *const out)
{
	FakeChip *const f = (FakeChip*)ctx;
	if(func != 1) { *out = 0; return true; }
	if(addr >= 0x400 && addr < 0x40C)
	{
		if(addr == AR6014_HIF_HOST_INT_STATUS || addr == AR6014_HIF_RX_LOOKAHEAD_VALID)
		{
			*out = f->mode == 0 ? (f->rxCount != 0 ? 1 : 0) :
			       ((f->lookCount != 0 && f->rxCount != 0) ? 1 : 0);
			return true;
		}
		if(addr >= AR6014_HIF_RX_LOOKAHEAD && addr < AR6014_HIF_RX_LOOKAHEAD + 4)
		{
			const uint32_t look = (f->mode != 0 && f->lookCount) ? f->lookQ[f->lookHead] : 0;
			*out = (uint8_t)(look >> (8 * (addr - AR6014_HIF_RX_LOOKAHEAD)));
			return true;
		}
		*out = 0;
		return true;
	}
	if(addr == AR6014_HIF_COUNT_DEC) { *out = 1; return true; }
	if(addr >= AR6014_HIF_MBOX0 && addr < AR6014_HIF_MBOX_END)
	{
		if(f->mode == 0) { *out = popRx(f); return true; }
		if(f->curFrameRemain == 0 && f->lookCount != 0)
		{
			const uint32_t look = f->lookQ[f->lookHead];
			const uint32_t len = (look >> 16) & 0xFFFFu;
			f->curFrameRemain = (6u + len + 127u) & ~127u;
		}
		if(f->curFrameRemain == 0) { *out = 0; return true; }
		*out = popRx(f);
		if(--f->curFrameRemain == 0)
		{
			f->lookHead = (uint8_t)((f->lookHead + 1u) & 7u);
			f->lookCount--;
		}
		return true;
	}
	*out = f->regs[addr & 0x1FF];
	return true;
}

static bool fakeCmd52Write(void *const ctx, const uint8_t func, const uint32_t addr, const uint8_t val)
{
	FakeChip *const f = (FakeChip*)ctx;
	if(func != 1) return true;
	if(addr >= AR6014_HIF_MBOX0 && addr < AR6014_HIF_MBOX_END)
	{
		hostMboxWrite(f, addr, &val, 1);
		return true;
	}
	f->regs[addr & 0x1FF] = val;
	return true;
}

static bool fakeCmd53Read(void *const ctx, const uint8_t func, const uint32_t addr,
                          void *const buf, const uint32_t len, const uint32_t blkSize)
{
	(void)blkSize;
	if(func != 1 || addr < 0x800 || addr + len > 0x1000) return false;
	uint8_t *const p = (uint8_t*)buf;
	for(uint32_t i = 0; i < len; i++)
	{
		uint8_t v = 0;
		fakeCmd52Read(ctx, 1, AR6014_HIF_MBOX0, &v);
		p[i] = v;
	}
	return true;
}

static bool fakeCmd53Write(void *const ctx, const uint8_t func, const uint32_t addr,
                           const void *const buf, const uint32_t len, const uint32_t blkSize)
{
	(void)blkSize;
	FakeChip *const f = (FakeChip*)ctx;
	if(func != 1 || addr < 0x800 || addr + len > 0x1000) return false;
	hostMboxWrite(f, addr, (const uint8_t*)buf, len);
	return true;
}

static void fakeDelay(void *const ctx, const uint32_t ms) { ((FakeChip*)ctx)->nowMs += ms; }
static uint32_t fakeNow(void *const ctx) { return ((FakeChip*)ctx)->nowMs; }

static const WifiBus g_bus =
{
	.cmd52_read = fakeCmd52Read, .cmd52_write = fakeCmd52Write,
	.cmd53_read = fakeCmd53Read, .cmd53_write = fakeCmd53Write,
	.delayMs = fakeDelay, .nowMs = fakeNow,
};

#define STUB_DATA_SIZE 0x38u
#define STUB_CODE_SIZE 0x316u
#define DB_SIZE 0x1E8u
static FakeChip g_chip;
static uint8_t g_stubData[STUB_DATA_SIZE], g_stubCode[STUB_CODE_SIZE], g_database[DB_SIZE];
static uint8_t g_main[0x400]; // short fake main image is enough for the fake BMI

static void fillPattern(uint8_t *p, uint32_t n, uint8_t seed)
{
	for(uint32_t i = 0; i < n; i++) p[i] = (uint8_t)(seed + i * 13u + (i >> 8));
}

static unsigned g_rxCount;
static uint32_t g_rxSrcIp;
static uint16_t g_rxSrcPort;
static uint8_t g_rxData[256];
static uint32_t g_rxLen;

static void testUdpRx(void *const ctx, const uint32_t srcIp, const uint16_t srcPort,
                      const uint8_t *const data, const uint32_t len)
{
	(void)ctx;
	g_rxCount++;
	g_rxSrcIp = srcIp;
	g_rxSrcPort = srcPort;
	g_rxLen = len;
	if(len <= sizeof(g_rxData)) memcpy(g_rxData, data, len);
}

static void runStation(int protocol, const char *pass)
{
	FakeChip *const f = &g_chip;
	memset(f, 0, sizeof(*f));
	f->protocol = protocol;
	fillPattern(g_stubData, sizeof(g_stubData), 0x11);
	fillPattern(g_stubCode, sizeof(g_stubCode), 0x22);
	fillPattern(g_database, sizeof(g_database), 0x33);
	fillPattern(g_main, sizeof(g_main), 0x44);

	Ar6014 chip;
	ar6014Init(&chip, &g_bus, f);
	CHECK(ar6014SetFirmware(&chip, g_stubData, sizeof(g_stubData), g_stubCode,
	                        sizeof(g_stubCode), g_database, sizeof(g_database),
	                        g_main, sizeof(g_main)));
	CHECK(ar6014Boot(&chip));
	CHECK(ar6014WmiStart(&chip));

	if(protocol == 1)
	{
		wifiPbkdf2Sha1((const uint8_t*)g_pass, (uint32_t)strlen(g_pass),
		               (const uint8_t*)g_ssid, (uint32_t)strlen(g_ssid), 4096, f->pmk, 32);
	}

	WifiStation st;
	g_rxCount = 0;
	const bool ok = wifiStationConnect(&st, &chip, g_ssid, pass, 47800, testUdpRx, NULL);
	if(!ok)
	{
		printf("station connect failed: stage=%u lastError=%u events=%u scan=%u connect=%u m2=%u m3=%u m4=%u bss=%u\n",
		       (unsigned)st.stage, (unsigned)st.lastError, (unsigned)st.events,
		       (unsigned)f->scanDone, (unsigned)f->connectDone, (unsigned)f->m2Seen,
		       (unsigned)f->m3Sent, (unsigned)f->m4Seen, (unsigned)st.bssCount);
		for(unsigned i = 0; i < st.bssCount; i++)
			printf("  bss[%u] ssidLen=%u ssid='%.*s' sec=%u rssi=%d ch=%u\n", i,
			       (unsigned)st.bss[i].ssidLen, (int)st.bss[i].ssidLen,
			       (const char*)st.bss[i].ssid, (unsigned)st.bss[i].sec,
			       (int)st.bss[i].rssi, (unsigned)st.bss[i].channel);
	}
	CHECK(ok);
	CHECK(wifiStationReady(&st));
	CHECK(wifiStationIp(&st) == 0xC0A80132u);
	CHECK(st.stage == WIFI_STAGE_READY);
	CHECK(f->scanDone && f->connectDone && f->dhcpDone);

	if(protocol == 1)
	{
		CHECK(f->m2Seen && f->m3Sent && f->m4Seen && f->m4ReplayOk);
		CHECK(st.useWpa && st.wpa.complete && st.wpa.haveGtk);
		CHECK(f->addKeyPairwise == 1 && f->addKeyGroup == 1);
		// Installed keys must match the independently derived PTK/GTK.
		CHECK(memcmp(st.wpa.ptk, f->ptk, 48) == 0);
		CHECK(st.wpa.gtkLen == 16 && st.wpa.gtk[0] == 0x40 && st.wpa.gtk[15] == 0x4F);
		CHECK(st.wpaVariant == 0);
	}
	else
	{
		CHECK(!st.useWpa && !f->m2Seen && f->addKeyPairwise == 0);
	}
	CHECK(st.cmdErrors == 0 && st.disconnectReason == 0);
	CHECK(st.scanEvents >= 1);
	CHECK(f->cmdCount[AR6014_WMI_START_SCAN] == 1);
	CHECK(f->cmdCount[AR6014_WMI_CONNECT] == 1);
	CHECK(f->cmdCount[AR6014_WMI_ADD_CIPHER_KEY] == (protocol ? 2u : 0u));

	// --- UDP data path after ready (used by the RFU/UDP transport) ---
	const uint32_t staIp = 0xC0A80132u;
	const uint32_t peerIp = 0xC0A8014Du;
	const uint8_t in[9] = {'r','f','u','d','a','t','a','!'};
	apSendUdp(f, peerIp, staIp, 47801, 47800, in, sizeof(in));
	CHECK(wifiStationService(&st, 5000) >= 1);
	CHECK(g_rxCount == 1 && g_rxSrcIp == peerIp && g_rxSrcPort == 47801 &&
	      g_rxLen == sizeof(in) && memcmp(g_rxData, in, sizeof(in)) == 0);

	// Unicast back: peer MAC/IP learned from the received IP frame, so the
	// datagram goes straight to the peer's MAC without an ARP exchange.
	const uint8_t out[6] = {1,2,3,4,5,6};
	g_rxCount = 0;
	f->udpRxCount = 0;
	CHECK(!wifiStationUdpSend(&st, 0xC0A80177u, 47800, out, sizeof(out), 5010)); // ARP pending
	CHECK(f->udpRxCount == 0);
	CHECK(wifiStationUdpSend(&st, peerIp, 47800, out, sizeof(out), 5020));
	CHECK(f->udpRxCount == 1 && f->udpLastSrcIp == staIp && f->udpLastDstIp == peerIp);
	CHECK(f->udpLastSport == 47800 && f->udpLastDport == 47800 && f->udpLastLen == sizeof(out));
	CHECK(memcmp(f->udpLastData, out, sizeof(out)) == 0);
	CHECK(memcmp(f->udpLastDstMac, g_apMac, 6) == 0);

	// Broadcast: Ethernet broadcast + limited broadcast when unconfigured? The
	// station is configured, so subnet broadcast 192.168.1.255 is used.
	f->udpRxCount = 0;
	CHECK(wifiStationUdpBroadcast(&st, 47800, out, sizeof(out)));
	CHECK(f->udpRxCount == 1 && f->udpLastDstIp == 0xC0A801FFu);
	CHECK(memcmp(f->udpLastDstMac, (const uint8_t[6]){0xFF,0xFF,0xFF,0xFF,0xFF,0xFF}, 6) == 0);
}

static void bootFakeChip(FakeChip *const f, Ar6014 *const chip)
{
	memset(f, 0, sizeof(*f));
	fillPattern(g_stubData, sizeof(g_stubData), 0x11);
	fillPattern(g_stubCode, sizeof(g_stubCode), 0x22);
	fillPattern(g_database, sizeof(g_database), 0x33);
	fillPattern(g_main, sizeof(g_main), 0x44);
	ar6014Init(chip, &g_bus, f);
	CHECK(ar6014SetFirmware(chip, g_stubData, sizeof(g_stubData), g_stubCode,
	                        sizeof(g_stubCode), g_database, sizeof(g_database),
	                        g_main, sizeof(g_main)));
	CHECK(ar6014Boot(chip));
	CHECK(ar6014WmiStart(chip));
}

static void testLocalProbe(void)
{
	// Payload shape of the Type4 softAP start command.
	uint8_t ap[52];
	const uint8_t ssid[] = "OAF-3DS-LINK";
	CHECK(wifiLocalBuildApCommit(ap, ssid, sizeof(ssid) - 1u, 2437u, 4u));
	CHECK(ap[0] == 4u && ap[1] == 1u && ap[2] == 1u && ap[3] == 1u && ap[5] == 1u);
	CHECK(ap[7] == sizeof(ssid) - 1u && memcmp(ap + 8, ssid, sizeof(ssid) - 1u) == 0);
	CHECK(ap[40] == 0x85u && ap[41] == 0x09u); // 2437 MHz LE
	CHECK(!wifiLocalBuildApCommit(ap, ssid, 33u, 2437u, 4u));
	CHECK(!wifiLocalBuildApCommit(ap, ssid, 0u, 2437u, 4u));

	FakeChip *const f = &g_chip;
	Ar6014 chip;
	WifiLocalProbeResult res;

	// IBSS accepted.
	bootFakeChip(f, &chip);
	f->probeAccept = 1u;
	wifiLocalRunProbe(&chip, WIFI_LOCAL_PROBE_IBSS, &res);
	CHECK(res.ibssRc == WIFI_LOCAL_RC_OK && res.ibssConnectEvents == 1u);
	CHECK(res.ibssCmdErrors == 0u && res.apRc == WIFI_LOCAL_RC_NOT_RUN);
	CHECK(f->cmdCount[AR6014_WMI_CONNECT] == 1u);
	CHECK(!res.fwAsserted);

	// IBSS refused with WMI_CMDERROR -> REFUSED + command id recorded.
	bootFakeChip(f, &chip);
	f->probeAccept = 0u;
	wifiLocalRunProbe(&chip, WIFI_LOCAL_PROBE_IBSS, &res);
	CHECK(res.ibssRc == WIFI_LOCAL_RC_REFUSED);
	CHECK(res.ibssCmdErrors == 1u && res.ibssLastCmdError == AR6014_WMI_CONNECT);

	// SoftAP variant 4 (ADHOC_CREATOR) accepted.
	bootFakeChip(f, &chip);
	f->probeAccept = 2u;
	wifiLocalRunProbe(&chip, WIFI_LOCAL_PROBE_SOFTAP, &res);
	CHECK(res.apRc == WIFI_LOCAL_RC_OK && res.apVariant == 4u);
	CHECK(res.apConnectEvents == 1u && res.apCmdErrors == 0u);
	CHECK(f->apCount == 1u && f->apPayload[0] == 4u && f->apPayload[7] == sizeof(ssid) - 1u);
	CHECK(memcmp(f->apPayload + 8, ssid, sizeof(ssid) - 1u) == 0);

	// SoftAP variant 4 refused, 0x10 (AP_NETWORK) accepted on retry.
	bootFakeChip(f, &chip);
	f->probeAccept = 2u | 8u;
	wifiLocalRunProbe(&chip, WIFI_LOCAL_PROBE_SOFTAP, &res);
	CHECK(res.apRc == WIFI_LOCAL_RC_OK && res.apVariant == 0x10u);
	CHECK(res.apCmdErrors == 1u && res.apConnectEvents == 1u);
	CHECK(f->apCount == 2u && f->apPayload[0] == 0x10u);

	// P2P rejected.
	bootFakeChip(f, &chip);
	f->probeAccept = 0u;
	wifiLocalRunProbe(&chip, WIFI_LOCAL_PROBE_P2P, &res);
	CHECK(res.p2pRc == WIFI_LOCAL_RC_REFUSED && res.p2pCmdErrors == 1u);
	CHECK(res.p2pLastCmdError == AR6014_WMI_CONNECT);

	// ALL runs IBSS, softAP and P2P.
	bootFakeChip(f, &chip);
	f->probeAccept = 3u; // IBSS + softAP accepted, P2P refused
	wifiLocalRunProbe(&chip, WIFI_LOCAL_PROBE_ALL, &res);
	CHECK(res.mode == WIFI_LOCAL_PROBE_ALL);
	CHECK(res.ibssRc == WIFI_LOCAL_RC_OK && res.apRc == WIFI_LOCAL_RC_OK);
	CHECK(res.p2pRc == WIFI_LOCAL_RC_REFUSED && res.p2pCmdErrors == 1u);

	// OFF does nothing.
	bootFakeChip(f, &chip);
	wifiLocalRunProbe(&chip, WIFI_LOCAL_PROBE_OFF, &res);
	CHECK(res.ibssRc == 0u && res.apRc == 0u && res.p2pRc == 0u);
}

int main(void)
{
	runStation(0, "");
	runStation(1, g_pass);
	testLocalProbe();
	if(g_failures)
	{
		printf("%u FAILURE(S)\n", g_failures);
		return 1;
	}
	printf("all Wi-Fi station (scan/WPA2/DHCP) host tests passed\n");
	return 0;
}
