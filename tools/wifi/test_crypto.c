/* Host test vectors for WPA2-PSK crypto helpers (wifi_crypto.c). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "arm11/drivers/wifi/wifi_crypto.h"

static unsigned g_failures = 0;
#define CHECK(cond) do { \
	if(!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } \
} while(0)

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

static void checkHex(const char *what, const uint8_t *got, const unsigned len, const char *hex)
{
	uint8_t want[128];
	const unsigned wn = unhex(hex, want);
	if(wn != len || memcmp(got, want, len) != 0)
	{
		printf("FAIL %s: got ", what);
		for(unsigned i = 0; i < len; i++) printf("%02x", got[i]);
		printf("\n");
		g_failures++;
	}
}

static void testSha1HmacPbkdf2(void)
{
	uint8_t out[64];
	wifiSha1((const uint8_t*)"abc", 3, out);
	checkHex("sha1(abc)", out, 20, "a9993e364706816aba3e25717850c26c9cd0d89d");
	wifiSha1((const uint8_t*)"", 0, out);
	checkHex("sha1()", out, 20, "da39a3ee5e6b4b0d3255bfef95601890afd80709");

	const uint8_t key[] = "Jefe";
	const uint8_t data[] = "what do ya want for nothing?";
	wifiHmacSha1(key, 4, data, sizeof(data) - 1, out);
	checkHex("hmac-sha1 rfc2202-2", out, 20, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");

	wifiPbkdf2Sha1((const uint8_t*)"password", 8, (const uint8_t*)"IEEE", 4, 4096, out, 32);
	checkHex("pbkdf2 WPA vector", out, 32,
	         "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e");

	uint8_t key32[32], dat[76], prf[48];
	for(unsigned i = 0; i < 32; i++) key32[i] = (uint8_t)i;
	for(unsigned i = 0; i < 76; i++) dat[i] = (uint8_t)(0x10 + i);
	wifiWpaPrf(key32, 32, "Pairwise key expansion", dat, 76, prf, 48);
	checkHex("wpa prf-384", prf, 48,
	         "5d758c771e515cb4c7b146bab46965c0eb5fdb3a8ec656149f6eea4f2b56b9fe05785f070b43e91d74f1161151c51d8f");
}

static void testAesWrap(void)
{
	uint8_t key[16], pt[16], ct[16];
	unhex("000102030405060708090a0b0c0d0e0f", key);
	unhex("00112233445566778899aabbccddeeff", pt);
	wifiAes128EncryptBlock(key, pt, ct);
	checkHex("aes128 fips197", ct, 16, "69c4e0d86a7b0430d8cdb78070b4c55a");
	uint8_t back[16];
	wifiAes128DecryptBlock(key, ct, back);
	CHECK(memcmp(back, pt, 16) == 0);

	// RFC 3394 4-block example.
	uint8_t plain[16], wrapped[24], unwrapped[16];
	unhex("00112233445566778899AABBCCDDEEFF", plain);
	wifiAesKeyWrap(key, plain, 16, wrapped);
	checkHex("aes key wrap rfc3394", wrapped, 24,
	         "1FA68B0A8112B447AEF34BD8FB5A7B829D3E862371D2CFE5");
	CHECK(wifiAesKeyUnwrap(key, wrapped, 24, unwrapped));
	CHECK(memcmp(unwrapped, plain, 16) == 0);
	// Corrupted wrap must fail (integrity check).
	wrapped[5] ^= 1;
	CHECK(!wifiAesKeyUnwrap(key, wrapped, 24, unwrapped));
}

int main(void)
{
	testSha1HmacPbkdf2();
	testAesWrap();
	if(g_failures)
	{
		printf("%u FAILURE(S)\n", g_failures);
		return 1;
	}
	printf("all Wi-Fi crypto host tests passed\n");
	return 0;
}
