/* Host tests for WPA2-PSK 4-way handshake state machine (wifi_wpa.c). */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "arm11/drivers/wifi/wifi_wpa.h"
#include "arm11/drivers/wifi/wifi_crypto.h"

static unsigned g_failures = 0;
#define CHECK(cond) do { \
	if(!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } \
} while(0)

typedef struct
{
	unsigned count;
	uint8_t frame[256];
	uint32_t len;
} Capture;
static Capture g_tx;

static bool txCb(void *const ctx, const uint8_t *const frame, const uint32_t len)
{
	(void)ctx;
	if(g_tx.count == 0 && len <= sizeof(g_tx.frame))
	{
		memcpy(g_tx.frame, frame, len);
		g_tx.len = len;
	}
	g_tx.count++;
	return true;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

static unsigned unhex(const char *s, uint8_t *out)
{
	unsigned n = 0;
	while(s[0] && s[1])
	{
		unsigned v = 0;
		for(int k = 0; k < 2; k++)
		{
			const char c = s[k];
			v <<= 4;
			if(c >= '0' && c <= '9') v |= (unsigned)(c - '0');
			else if(c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
			else if(c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
		}
		out[n++] = (uint8_t)v;
		s += 2;
	}
	return n;
}

// Builds an Ethernet EAPOL-Key frame for the fake AP. Returns total length.
static uint32_t buildApFrame(uint8_t *const frame, const uint8_t *const sta,
                             const uint8_t *const ap, const uint16_t keyInfo,
                             const uint8_t replay[8], const uint8_t *const nonce,
                             const uint8_t *const keyData, const uint32_t kdLen,
                             const uint8_t kck[16], uint8_t micOut[16])
{
	uint8_t *const eapol = frame + 14;
	memset(frame, 0, 14 + 4 + 95 + kdLen);
	memcpy(frame, sta, 6);
	memcpy(frame + 6, ap, 6);
	wr16(frame + 12, WIFI_WPA_ETHERTYPE);
	const uint32_t eapolLen = 4 + 95 + kdLen;
	eapol[0] = 2; eapol[1] = 3;
	wr16(eapol + 2, (uint16_t)(eapolLen - 4));
	uint8_t *const kb = eapol + 4;
	kb[0] = 2;
	wr16(kb + 1, keyInfo);
	wr16(kb + 3, 16);
	memcpy(kb + 5, replay, 8);
	if(nonce != NULL) memcpy(kb + 13, nonce, 32);
	wr16(kb + 93, (uint16_t)kdLen);
	if(kdLen != 0) memcpy(kb + 95, keyData, kdLen);
	uint8_t mic[20];
	wifiHmacSha1(kck, 16, eapol, eapolLen, mic);
	memcpy(kb + 77, mic, 16);
	if(micOut != NULL) memcpy(micOut, mic, 16);
	return 14u + eapolLen;
}

static void setupWpa(WifiWpa *const w, const uint8_t pmk[32], const uint8_t sta[6],
                     const uint8_t ap[6], const uint8_t snonce[32])
{
	wifiWpaInit(w, pmk, sta, ap, snonce, WIFI_RSN_GROUP_CCMP);
	w->rsnVariant = 0;
}

static void testHandshake(void)
{
	const uint8_t sta[6] = {0x02,0,0,0,0,1};
	const uint8_t ap[6] = {0x02,0xAA,0xBB,0xCC,0xDD,0xEE};
	uint8_t pmk[32], expectedPtk[48], snonce[32], anonce[32];
	unhex("8a7e12bc50ea563974b65a074bda81f2fc37f262dc312b7f82c91c6d3941d1e2", pmk);
	unhex("6b24f771098238a1b44ef9fb6baa0426b09fa40b60e114132e22a6a4b14bff8be6cc3b86c3bf1a25ff713692609d76f0", expectedPtk);
	for(unsigned i = 0; i < 32; i++) { snonce[i] = (uint8_t)i; anonce[i] = (uint8_t)(0x20 + i); }
	const uint8_t replay[8] = {0,0,0,0,0,0,0,1};

	WifiWpa w;
	setupWpa(&w, pmk, sta, ap, snonce);
	CHECK(w.state == 1);

	// Message 1 (ANonce, Ack, no MIC) -> Message 2.
	uint8_t m1[14 + 4 + 95];
	memset(m1, 0, sizeof(m1));
	uint8_t *const e1 = m1 + 14;
	memcpy(m1, sta, 6); memcpy(m1 + 6, ap, 6); wr16(m1 + 12, WIFI_WPA_ETHERTYPE);
	e1[0] = 2; e1[1] = 3; wr16(e1 + 2, 95);
	uint8_t *const kb1 = e1 + 4;
	kb1[0] = 2; wr16(kb1 + 1, 0x008A); wr16(kb1 + 3, 16);
	memcpy(kb1 + 5, replay, 8); memcpy(kb1 + 13, anonce, 32); wr16(kb1 + 93, 0);
	g_tx.count = 0;
	CHECK(wifiWpaHandleFrame(&w, m1, sizeof(m1), 1000, txCb, NULL));
	CHECK(g_tx.count == 1);
	CHECK(w.havePtk && memcmp(w.ptk, expectedPtk, 48) == 0);
	CHECK(w.state == 2 && w.m1Count == 1);

	// Check Message 2 contents and MIC against the independent Python vector.
	CHECK(g_tx.len == 14 + 121);
	CHECK(rd16(g_tx.frame + 12) == WIFI_WPA_ETHERTYPE);
	CHECK(memcmp(g_tx.frame, ap, 6) == 0 && memcmp(g_tx.frame + 6, sta, 6) == 0);
	const uint8_t *const e2 = g_tx.frame + 14;
	const uint8_t *const kb2 = e2 + 4;
	CHECK(e2[0] == 2 && e2[1] == 3 && rd16(e2 + 2) == 117);
	CHECK(kb2[0] == 2 && rd16(kb2 + 1) == 0x010A && rd16(kb2 + 3) == 16);
	CHECK(memcmp(kb2 + 5, replay, 8) == 0);
	CHECK(memcmp(kb2 + 13, snonce, 32) == 0);
	CHECK(rd16(kb2 + 93) == 22);
	uint8_t expectedMic2[16], expectedMic4[16];
	unhex("aa38b6a31ad37700404b52f10778901e", expectedMic2);
	CHECK(memcmp(kb2 + 77, expectedMic2, 16) == 0);
	// RSN IE: id 48, len 20, group CCMP, pairwise CCMP, AKM PSK, caps 0x0000.
	const uint8_t *const rsn = kb2 + 95;
	CHECK(rsn[0] == 48 && rsn[1] == 20 && rsn[2] == 1 && rsn[3] == 0);
	CHECK(rd16(rsn + 20) == 0x0000);

	// Message 3 (encrypted GTK) -> Message 4. AP increments the replay counter
	// from 1 (M1) to 2 (M3); M4 must echo the counter of M3.
	const uint8_t replay3[8] = {0,0,0,0,0,0,0,2};
	uint8_t kde[24];
	unhex("dd16000fac010100404142434445464748494a4b4c4d4e4f", kde);
	uint8_t wrapped[32];
	wifiAesKeyWrap(w.ptk + 16, kde, sizeof(kde), wrapped);
	uint8_t m3[14 + 4 + 95 + 32];
	const uint32_t m3Len = buildApFrame(m3, sta, ap, 0x13CA, replay3, anonce,
	                                    wrapped, sizeof(wrapped), w.ptk, NULL);
	CHECK(m3Len == sizeof(m3));
	g_tx.count = 0;
	CHECK(wifiWpaHandleFrame(&w, m3, m3Len, 2000, txCb, NULL));
	CHECK(g_tx.count == 1);
	CHECK(w.complete && w.haveGtk && w.gtkLen == 16 && w.gtkKeyId == 1);
	for(unsigned i = 0; i < 16; i++) CHECK(w.gtk[i] == (uint8_t)(0x40 + i));
	CHECK(w.gtkCipher == WIFI_WMI_CIPHER_AES);

	// Check Message 4 MIC against the independent Python vector.
	CHECK(g_tx.len == 14 + 4 + 95);
	const uint8_t *const e4 = g_tx.frame + 14;
	const uint8_t *const kb4 = e4 + 4;
	CHECK(memcmp(g_tx.frame, ap, 6) == 0);
	CHECK(rd16(kb4 + 1) == 0x030A);
	CHECK(memcmp(kb4 + 5, replay3, 8) == 0);
	unhex("efb118dfa25502610fa04dc4a191e150", expectedMic4);
	CHECK(memcmp(kb4 + 77, expectedMic4, 16) == 0);

	// WMI_ADD_CIPHER_KEY payloads.
	uint8_t add[45];
	wifiWpaBuildAddKey(&w, false, add);
	CHECK(add[0] == 0 && add[1] == WIFI_WMI_CIPHER_AES && add[2] == 0 && add[3] == 16);
	CHECK(memcmp(add + 12, expectedPtk + 32, 16) == 0 && add[44] == 3);
	wifiWpaBuildAddKey(&w, true, add);
	CHECK(add[0] == 1 && add[1] == WIFI_WMI_CIPHER_AES && add[2] == 1 && add[3] == 16);
	for(unsigned i = 0; i < 16; i++) CHECK(add[12 + i] == (uint8_t)(0x40 + i));
	CHECK(add[44] == 3);

	// TKIP group key: 32 bytes with the two 8-byte MIC halves swapped.
	WifiWpa wt = w;
	wt.gtkCipher = WIFI_WMI_CIPHER_TKIP;
	wt.gtkLen = 32;
	for(unsigned i = 0; i < 32; i++) wt.gtk[i] = (uint8_t)(0x10 + i);
	wifiWpaBuildAddKey(&wt, true, add);
	CHECK(add[1] == WIFI_WMI_CIPHER_TKIP && add[2] == 1 && add[3] == 32);
	for(unsigned i = 0; i < 16; i++) CHECK(add[12 + i] == (uint8_t)(0x10 + i));
	for(unsigned i = 0; i < 8; i++) CHECK(add[12 + 16 + i] == (uint8_t)(0x10 + 24 + i));
	for(unsigned i = 0; i < 8; i++) CHECK(add[12 + 24 + i] == (uint8_t)(0x10 + 16 + i));
	CHECK(add[44] == 3);
}

static void testBadMicAndTimeout(void)
{
	const uint8_t sta[6] = {0x02,0,0,0,0,1};
	const uint8_t ap[6] = {0x02,0xAA,0xBB,0xCC,0xDD,0xEE};
	uint8_t pmk[32], snonce[32], anonce[32];
	unhex("8a7e12bc50ea563974b65a074bda81f2fc37f262dc312b7f82c91c6d3941d1e2", pmk);
	for(unsigned i = 0; i < 32; i++) { snonce[i] = (uint8_t)i; anonce[i] = (uint8_t)(0x20 + i); }
	const uint8_t replay[8] = {0,0,0,0,0,0,0,1};
	WifiWpa w;
	setupWpa(&w, pmk, sta, ap, snonce);

	uint8_t m1[14 + 4 + 95];
	memset(m1, 0, sizeof(m1));
	uint8_t *const e1 = m1 + 14;
	memcpy(m1, sta, 6); memcpy(m1 + 6, ap, 6); wr16(m1 + 12, WIFI_WPA_ETHERTYPE);
	e1[0] = 2; e1[1] = 3; wr16(e1 + 2, 95);
	uint8_t *const kb1 = e1 + 4;
	kb1[0] = 2; wr16(kb1 + 1, 0x008A); wr16(kb1 + 3, 16);
	memcpy(kb1 + 5, replay, 8); memcpy(kb1 + 13, anonce, 32);
	g_tx.count = 0;
	CHECK(wifiWpaHandleFrame(&w, m1, sizeof(m1), 100, txCb, NULL));
	CHECK(g_tx.count == 1);

	// Corrupt M3 MIC -> rejected, no M4.
	uint8_t m3[14 + 4 + 95 + 8];
	const uint8_t kd[8] = {0};
	buildApFrame(m3, sta, ap, 0x13CA, replay, anonce, kd, 0, w.ptk, NULL);
	m3[14 + 4 + 77] ^= 0x55;
	g_tx.count = 0;
	CHECK(wifiWpaHandleFrame(&w, m3, sizeof(m3), 200, txCb, NULL));
	CHECK(g_tx.count == 0 && w.micErrors == 1 && !w.complete);

	// Three M1s without M3: wrong password / give up.
	CHECK(wifiWpaHandleFrame(&w, m1, sizeof(m1), 300, txCb, NULL));
	CHECK(wifiWpaHandleFrame(&w, m1, sizeof(m1), 400, txCb, NULL));
	CHECK(wifiWpaTimedOut(&w, 500));
	CHECK(w.failed);
}

static void testRsnVariants(void)
{
	uint8_t rsn[32];
	CHECK(wifiWpaBuildRsnIe(0, WIFI_RSN_GROUP_CCMP, rsn) == 22);
	CHECK(rd16(rsn + 20) == 0x0000);
	CHECK(wifiWpaBuildRsnIe(1, WIFI_RSN_GROUP_CCMP, rsn) == 22);
	CHECK(rd16(rsn + 20) == 0x000C);
	CHECK(wifiWpaBuildRsnIe(2, WIFI_RSN_GROUP_CCMP, rsn) == 20);
	CHECK(rsn[0] == 48 && rsn[1] == 18 && rsn[16] == 0x00 && rsn[19] == 0x02);
	CHECK(wifiWpaBuildRsnIe(0, WIFI_RSN_GROUP_TKIP, rsn) == 22);
	CHECK(rsn[7] == WIFI_RSN_GROUP_TKIP);
}

int main(void)
{
	testHandshake();
	testBadMicAndTimeout();
	testRsnVariants();
	if(g_failures)
	{
		printf("%u FAILURE(S)\n", g_failures);
		return 1;
	}
	printf("all WPA2 handshake host tests passed\n");
	return 0;
}
