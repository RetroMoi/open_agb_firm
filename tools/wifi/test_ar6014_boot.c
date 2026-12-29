/*
 * Host test for the AR6014 driver core (ar6014_bmi.c + ar6014_htc.c) against
 * a simulated chip behind WifiBus: BMI upload (stub -> main LZ -> database ->
 * HI patch -> BMI_DONE), HTC handshake (HTC_READY -> connect control + data
 * services -> SETUP_COMPLETE -> WMI_READY) and failure/timeout behavior.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arm11/drivers/wifi/ar6014.h"

static unsigned g_failures = 0;
#define CHECK(cond) do { \
	if(!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } \
} while(0)

#define FAKE_MEM_BASE 0x500000u
#define FAKE_MEM_SIZE 0x100000u
#define WIFI_STUB_DATA_SIZE 0x38u
#define WIFI_STUB_CODE_SIZE 0x316u
#define WIFI_DATABASE_SIZE 0x1E8u

typedef struct
{
	uint8_t mem[FAKE_MEM_SIZE];
	uint8_t mode; // 0 = BMI, 1 = HTC
	bool failWmiReady;
	// host -> target message accumulation
	uint8_t mbox[0x800];
	uint32_t writeStart;
	bool writeActive;
	// target -> host byte FIFO (0x800 reads / cmd53 reads pop)
	uint8_t rx[2400];
	uint32_t rxHead, rxCount;
	uint32_t rxLook;
	// fake bookkeeping
	uint32_t lzBytes;
	uint32_t lzFlush;
	uint32_t bmiCommands;
	uint32_t htcFrames;
	uint32_t wmiReadyPosts;
	uint8_t stubCodeCopy[WIFI_STUB_CODE_SIZE + 16u];
	uint32_t stubCodeLen;
	uint8_t regs[0x500];
	uint32_t nowMs;
} FakeChip;

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void rxPush(FakeChip *f, const void *data, uint32_t len)
{
	if(f->rxCount + len > sizeof(f->rx)) return;
	const uint8_t *p = (const uint8_t*)data;
	for(uint32_t i = 0; i < len; i++)
		f->rx[(f->rxHead + f->rxCount + i) % sizeof(f->rx)] = p[i];
	f->rxCount += len;
}

static uint8_t rxPop(FakeChip *f)
{
	if(f->rxCount == 0) return 0;
	const uint8_t b = f->rx[f->rxHead];
	f->rxHead = (f->rxHead + 1) % sizeof(f->rx);
	f->rxCount--;
	return b;
}

static void postHtc(FakeChip *f, uint8_t ep, uint8_t flags, const uint8_t *payload, uint32_t len)
{
	uint8_t frame[1780];
	const uint32_t total = (6u + len + 127u) & ~127u;
	memset(frame, 0, total);
	frame[0] = ep;
	frame[1] = flags;
	frame[2] = (uint8_t)len;
	frame[3] = (uint8_t)(len >> 8);
	if(len) memcpy(frame + 6, payload, len);
	f->rxLook = rd32(frame);
	rxPush(f, frame, total);
	f->htcFrames++;
}

static void postBmiWords(FakeChip *f, const uint32_t *words, uint32_t n)
{
	uint8_t b[64];
	for(uint32_t i = 0; i < n; i++) wr32(b + i * 4, words[i]);
	rxPush(f, b, n * 4);
}

static uint8_t *memAt(FakeChip *f, uint32_t addr)
{
	if(addr < FAKE_MEM_BASE || addr >= FAKE_MEM_BASE + FAKE_MEM_SIZE) return NULL;
	return &f->mem[addr - FAKE_MEM_BASE];
}

static void handleHtcFrame(FakeChip *f, const uint8_t *msg, uint32_t len)
{
	if(len < 6) return;
	f->htcFrames++;
	const uint8_t ep = msg[0];
	const uint32_t plen = (uint32_t)msg[2] | ((uint32_t)msg[3] << 8);
	if(plen + 6u > len) return;
	const uint8_t *p = msg + 6;
	if(ep != 0 || plen < 2) return;
	const uint32_t id = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
	if(id == AR6014_HTC_MSG_CONNECT_SERVICE && plen >= 8)
	{
		const uint32_t svc = (uint32_t)p[2] | ((uint32_t)p[3] << 8);
		uint8_t resp[8] = {0};
		resp[0] = AR6014_HTC_MSG_CONNECT_RESPONSE; resp[1] = 0;
		resp[2] = (uint8_t)svc; resp[3] = (uint8_t)(svc >> 8);
		resp[4] = 0; // status ok
		if(svc == AR6014_WMI_CONTROL_SVC) resp[5] = 1;
		else if(svc >= AR6014_WMI_DATA_BE_SVC && svc <= AR6014_WMI_DATA_VO_SVC)
			resp[5] = (uint8_t)(2u + (svc - AR6014_WMI_DATA_BE_SVC));
		else resp[4] = 1;
		resp[6] = (uint8_t)(1538u & 0xFFu); resp[7] = (uint8_t)(1538u >> 8);
		postHtc(f, 0, 0, resp, sizeof(resp));
	}
	else if(id == AR6014_HTC_MSG_SETUP_COMPLETE)
	{
		if(f->failWmiReady) return;
		uint8_t ev[14] = {0};
		ev[0] = (uint8_t)AR6014_WMI_READY_EVENT;
		ev[1] = (uint8_t)(AR6014_WMI_READY_EVENT >> 8);
		const uint8_t mac[6] = {0x04, 0x03, 0xD6, 0x06, 0xAC, 0xCF};
		memcpy(ev + 2, mac, 6);
		ev[8] = 0x01; // phy
		ev[9] = 0x00;
		wr32(ev + 10, 0x230000EBu);
		postHtc(f, 1, 0, ev, sizeof(ev));
		f->wmiReadyPosts++;
	}
}

static void handleMessage(FakeChip *f, const uint8_t *msg, uint32_t len)
{
	if(f->mode == 0)
	{
		if(len < 4) return;
		f->bmiCommands++;
		const uint32_t cmd = rd32(msg);
		if(cmd == 8) // BMI_GET_TARGET_INFO
		{
			const uint32_t reply[4] = {0xFFFFFFFFu, 12u, 0x2300006Fu, 2u};
			postBmiWords(f, reply, 4);
		}
		else if(cmd == 3) // BMI_WRITE_MEMORY
		{
			const uint32_t addr = rd32(msg + 4), wlen = rd32(msg + 8);
			if(len >= 12 + wlen)
			{
				uint8_t *p = memAt(f, addr);
				if(p != NULL) memcpy(p, msg + 12, wlen);
				if(addr >= AR6014_PART_STUBCODE_DST &&
				   addr - AR6014_PART_STUBCODE_DST <= sizeof(f->stubCodeCopy) &&
				   wlen <= sizeof(f->stubCodeCopy) - (addr - AR6014_PART_STUBCODE_DST))
				{
					const uint32_t off = addr - AR6014_PART_STUBCODE_DST;
					memcpy(f->stubCodeCopy + off, msg + 12, wlen);
					if(off + wlen > f->stubCodeLen) f->stubCodeLen = off + wlen;
				}
			}
		}
		else if(cmd == 4) // BMI_EXECUTE
		{
			const uint32_t reply[1] = {0};
			postBmiWords(f, reply, 1);
		}
		else if(cmd == 13) // BMI_LZ_STREAM_START
		{
			if(rd32(msg + 4) == 0) f->lzFlush++;
		}
		else if(cmd == 14) // BMI_LZ_DATA (fake copies raw bytes to 0x524C00)
		{
			const uint32_t dlen = rd32(msg + 4);
			if(len >= 8 + dlen)
			{
				uint8_t *dst = memAt(f, AR6014_PART_MAIN_DST + f->lzBytes);
				if(dst != NULL) memcpy(dst, msg + 8, dlen);
				f->lzBytes += dlen;
			}
		}
		else if(cmd == 1) // BMI_DONE -> HTC_READY
		{
			f->mode = 1;
			uint8_t ready[8] = {0};
			ready[0] = AR6014_HTC_MSG_READY; ready[1] = 0;
			ready[2] = 10; ready[3] = 0;       // credits
			ready[4] = (uint8_t)(1544u & 0xFFu); ready[5] = (uint8_t)(1544u >> 8);
			ready[6] = 5; ready[7] = 0;
			postHtc(f, 0, 0, ready, sizeof(ready));
		}
	}
	else
	{
		handleHtcFrame(f, msg, len);
	}
}

static void hostMboxWrite(FakeChip *f, uint32_t addr, const uint8_t *data, uint32_t len)
{
	if(addr < 0x800 || addr + len > 0x1000) return;
	if(!f->writeActive)
	{
		f->writeStart = addr;
		f->writeActive = true;
	}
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
		if(addr == AR6014_HIF_HOST_INT_STATUS) { *out = f->rxCount ? 1 : 0; return true; }
		if(addr == AR6014_HIF_RX_LOOKAHEAD_VALID) { *out = f->rxCount ? 1 : 0; return true; }
		if(addr >= AR6014_HIF_RX_LOOKAHEAD && addr < AR6014_HIF_RX_LOOKAHEAD + 4)
		{
			*out = (uint8_t)(f->rxLook >> (8 * (addr - AR6014_HIF_RX_LOOKAHEAD)));
			return true;
		}
		*out = 0;
		return true;
	}
	if(addr == AR6014_HIF_COUNT_DEC) { *out = 1; return true; }
	if(addr >= AR6014_HIF_MBOX0 && addr < AR6014_HIF_MBOX_END)
	{
		*out = rxPop(f);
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
	FakeChip *const f = (FakeChip*)ctx;
	if(func != 1 || addr < AR6014_HIF_MBOX0 || addr + len > AR6014_HIF_MBOX_END) return false;
	uint8_t *p = (uint8_t*)buf;
	for(uint32_t i = 0; i < len; i++) p[i] = rxPop(f);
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

static void fakeDelay(void *const ctx, const uint32_t ms)
{
	((FakeChip*)ctx)->nowMs += ms;
}

static uint32_t fakeNow(void *const ctx)
{
	return ((FakeChip*)ctx)->nowMs;
}

static bool fakeSlowClock(void *const ctx)
{
	(void)ctx;
	return true; // Exercise the 523 kHz CMD52 frame-read path.
}

static const WifiBus g_fakeBus =
{
	.cmd52_read = fakeCmd52Read,
	.cmd52_write = fakeCmd52Write,
	.cmd53_read = fakeCmd53Read,
	.cmd53_write = fakeCmd53Write,
	.delayMs = fakeDelay,
	.nowMs = fakeNow,
	.slowClock = fakeSlowClock,
};

static FakeChip g_chip;
static uint8_t g_stubData[WIFI_STUB_DATA_SIZE];
static uint8_t g_stubCode[WIFI_STUB_CODE_SIZE];
static uint8_t g_database[WIFI_DATABASE_SIZE];
static uint8_t g_main[0xA5EB];

static void fillPattern(uint8_t *p, uint32_t n, uint8_t seed)
{
	for(uint32_t i = 0; i < n; i++) p[i] = (uint8_t)(seed + i * 13u + (i >> 8));
}

static void resetChip(FakeChip *f, bool failWmiReady)
{
	memset(f, 0, sizeof(*f));
	f->failWmiReady = failWmiReady;
}

static void testBootAndWmiReady(void)
{
	FakeChip *const f = &g_chip;
	resetChip(f, false);
	fillPattern(g_stubData, sizeof(g_stubData), 0x11);
	fillPattern(g_stubCode, sizeof(g_stubCode), 0x22);
	fillPattern(g_database, sizeof(g_database), 0x33);
	fillPattern(g_main, sizeof(g_main), 0x44);

	Ar6014 c;
	ar6014Init(&c, &g_fakeBus, f);
	CHECK(ar6014SetFirmware(&c, g_stubData, sizeof(g_stubData), g_stubCode,
	                        sizeof(g_stubCode), g_database, sizeof(g_database),
	                        g_main, sizeof(g_main)));

	CHECK(ar6014Boot(&c));
	CHECK(c.bmiVersion == 0x2300006F);
	CHECK(c.bmiType == 2);
	CHECK(c.busErrors == 0);
	CHECK(f->mode == 1);

	// Memory patches seen by the fake chip.
	const uint8_t *hi = memAt(f, AR6014_HI_BASE);
	const uint8_t *db = memAt(f, AR6014_PART_DB_DST);
	CHECK(hi != NULL && rd32(hi + 0x18) == AR6014_PART_DB_DST);
	CHECK(hi != NULL && rd32(hi + 0x6C) == 0x80u && rd32(hi + 0x74) == 0x63u);
	CHECK(db != NULL && memcmp(db, g_database, sizeof(g_database)) == 0);
	CHECK(f->stubCodeLen >= sizeof(g_stubCode) &&
	      memcmp(f->stubCodeCopy, g_stubCode, sizeof(g_stubCode)) == 0);
	// stubdata is re-written after the main LZ stream (preset 0).
	CHECK(memAt(f, AR6014_PART_STUBDATA_DST) != NULL &&
	      memcmp(memAt(f, AR6014_PART_STUBDATA_DST), g_stubData, sizeof(g_stubData)) == 0);
	CHECK(f->lzBytes >= sizeof(g_main) && f->lzFlush >= 1);
	CHECK(f->bmiCommands > 10);

	CHECK(ar6014WmiStart(&c));
	CHECK(c.stage == AR6014_STAGE_READY);
	CHECK(c.lastError == 0 && c.busErrors == 0 && c.fwAsserted == 0);
	CHECK(c.wmiEp == 1);
	CHECK(c.htcCredits == 10 && c.htcCreditSize == 1544 && c.htcCredit == 10);
	CHECK(c.svcStatus[0] == 0 && c.svcEp[0] == 2);
	CHECK(c.svcStatus[1] == 0 && c.svcEp[1] == 3);
	CHECK(c.svcStatus[2] == 0 && c.svcEp[2] == 4);
	CHECK(c.svcStatus[3] == 0 && c.svcEp[3] == 5);
	const uint8_t mac[6] = {0x04, 0x03, 0xD6, 0x06, 0xAC, 0xCF};
	CHECK(memcmp(c.mac, mac, 6) == 0);
	CHECK(c.fwVersion == 0x230000EBu);
	CHECK(c.htcStyle == AR6014_HTC_STYLE_BYTE);
	CHECK(f->wmiReadyPosts == 1);
	CHECK(c.htcTxFrames == 6); // control + 4 data services + setup complete
}

static void testWmiReadyTimeout(void)
{
	FakeChip *const f = &g_chip;
	resetChip(f, true);
	Ar6014 c;
	ar6014Init(&c, &g_fakeBus, f);
	CHECK(ar6014SetFirmware(&c, g_stubData, sizeof(g_stubData), g_stubCode,
	                        sizeof(g_stubCode), g_database, sizeof(g_database),
	                        g_main, sizeof(g_main)));
	CHECK(ar6014Boot(&c));
	CHECK(!ar6014WmiStart(&c));
	CHECK(c.lastError == 23);
	CHECK(c.stage == AR6014_STAGE_WMI);
	CHECK(f->nowMs > 0);
}

int main(void)
{
	testBootAndWmiReady();
	testWmiReadyTimeout();
	if(g_failures)
	{
		printf("%u FAILURE(S)\n", g_failures);
		return 1;
	}
	printf("all AR6014 boot/HTC host tests passed\n");
	return 0;
}
