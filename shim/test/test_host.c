/*
 * Host test harness for the ARM7 RFU shim model (no GBA needed).
 * Build/run in WSL:
 *   gcc -std=c99 -O1 -Wall -Wextra -DSHIM_HOST_TEST -Iinclude \
 *       source/rfu_model.c source/sio_model.c test/test_host.c -o test_host && ./test_host
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include "shim_config.h"
#include "rfu_model.h"
#include "sio_model.h"

u16 shim_host_vcount = 0;

static int g_failures = 0;
#define CHECK(cond) do { \
	if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } \
} while (0)

// ---------------------------------------------------------------------------
// Captured network packets.
// ---------------------------------------------------------------------------
typedef struct { u16 client; unsigned len; u8 data[128]; } Pkt;
static Pkt g_pkts[64];
static unsigned g_npkts;

void rfu_net_send(u16 client_id, const void *buf, unsigned len)
{
	if (g_npkts < 64 && len <= 128)
	{
		g_pkts[g_npkts].client = client_id;
		g_pkts[g_npkts].len = len;
		memcpy(g_pkts[g_npkts].data, buf, len);
		g_npkts++;
	}
}

void rfu_net_poll(void) {}
void rfu_net_poll_cmd(void) {}

static void tickLines(unsigned lines)
{
	shim_host_vcount = (u16)((shim_host_vcount + lines) % 228u);
}

// ---------------------------------------------------------------------------
// Site table with helpers to read/write SIO registers through real encodings.
// ---------------------------------------------------------------------------
enum { SITE_T_STRH = 0, SITE_T_LDRH, SITE_T_STR, SITE_T_LDR, SITE_T_STR_REG, SITE_T_LDR_REG,
       SITE_T_COUNT };

enum { ASITE_STR = 0, ASITE_LDR, ASITE_STRH, ASITE_LDRH, ASITE_LDR_REG, ASITE_STRH_POST,
       ASITE_LDRSH, ASITE_LDRH_REG, ASITE_LDR_LR, ASITE_STR_LR, ASITE_COUNT };

static u32 g_regs[16];

static void setupSites(void)
{
	ShimSiteTable *t = (ShimSiteTable*)SHIM_SITE_TABLE_BASE;
	memset(t, 0, sizeof(*t));
	t->magic = SHIM_SITE_TABLE_MAGIC;
	t->version = 1;
	t->countThumb = SITE_T_COUNT;
	t->countArm = ASITE_COUNT;
	// Thumb: r1 = base address, r0 = data, r2 = index.
	t->thumb[SITE_T_STRH].origInstr = 0x8008; // strh r0,[r1,#0]
	t->thumb[SITE_T_LDRH].origInstr = 0x8808; // ldrh r0,[r1,#0]
	t->thumb[SITE_T_STR].origInstr  = 0x6008; // str  r0,[r1,#0]
	t->thumb[SITE_T_LDR].origInstr  = 0x6808; // ldr  r0,[r1,#0]
	t->thumb[SITE_T_STR_REG].origInstr = 0x5088; // str  r0,[r1,r2]
	t->thumb[SITE_T_LDR_REG].origInstr = 0x5888; // ldr  r0,[r1,r2]
	// ARM: rn = r1, rd = r0, rm = r2.
	t->arm[ASITE_STR].origInstr = 0xE5810000; // str  r0,[r1,#0]
	t->arm[ASITE_LDR].origInstr = 0xE5910000; // ldr  r0,[r1,#0]
	t->arm[ASITE_STRH].origInstr = 0xE1C100B0; // strh r0,[r1,#0]
	t->arm[ASITE_LDRH].origInstr = 0xE1D100B0; // ldrh r0,[r1,#0]
	t->arm[ASITE_LDR_REG].origInstr = 0xE7910002; // ldr r0,[r1,r2]
	t->arm[ASITE_STRH_POST].origInstr = 0xE0C100B2; // strh r0,[r1],#2
	t->arm[ASITE_LDRSH].origInstr = 0xE1D100F0; // ldrsh r0,[r1,#0]
	t->arm[ASITE_LDRH_REG].origInstr = 0xE19100B2; // ldrh r0,[r1,r2]
	t->arm[ASITE_LDR_LR].origInstr = 0xE591E000;   // ldr  lr,[r1,#0]
	t->arm[ASITE_STR_LR].origInstr = 0xE581E000;   // str  lr,[r1,#0]
}

static void t16w(u32 addr, u32 val)
{
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = val; g_regs[1] = addr;
	shim_sio_site(SHIM_SWI_BASE + SITE_T_STRH, g_regs, 0x20);
}
static u32 t16r(u32 addr)
{
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[1] = addr;
	shim_sio_site(SHIM_SWI_BASE + SITE_T_LDRH, g_regs, 0x20);
	return g_regs[0];
}
static void t32w(u32 addr, u32 val)
{
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = val; g_regs[1] = addr;
	shim_sio_site(SHIM_SWI_BASE + SITE_T_STR, g_regs, 0x20);
}
static u32 t32r(u32 addr)
{
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[1] = addr;
	shim_sio_site(SHIM_SWI_BASE + SITE_T_LDR, g_regs, 0x20);
	return g_regs[0];
}
static u32 a16r(u32 addr)
{
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[1] = addr;
	shim_sio_site(SHIM_SWI_BASE + ASITE_LDRH, g_regs, 0x00);
	return g_regs[0] & 0xFFFF;
}
static void a16w(u32 addr, u32 val)
{
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = val; g_regs[1] = addr;
	shim_sio_site(SHIM_SWI_BASE + ASITE_STRH, g_regs, 0x00);
}
static u32 a32r(u32 addr)
{
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[1] = addr;
	shim_sio_site(SHIM_SWI_BASE + ASITE_LDR, g_regs, 0x00);
	return g_regs[0];
}
static void a32w(u32 addr, u32 val)
{
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = val; g_regs[1] = addr;
	shim_sio_site(SHIM_SWI_BASE + ASITE_STR, g_regs, 0x00);
}

// ---------------------------------------------------------------------------
// Game-side LinkSPI / LinkRawWireless-like driver using the traps.
// ---------------------------------------------------------------------------
#define SIOCNT  0x04000128u
#define SIODATA 0x04000120u
#define RCNT    0x04000134u

static int g_timeout;

static u32 rdSiocnt(void) { tickLines(1); return t16r(SIOCNT); }
static void wrSiocnt(u32 v) { t16w(SIOCNT, v); }
static void setBitSiocnt(u32 bit, int on)
{
	u32 v = t16r(SIOCNT);
	if (on) v |= (1u << bit); else v &= ~(1u << bit);
	wrSiocnt(v);
}

static u32 spiTransfer(u32 data, int customAck, int async, int maxPolls)
{
	t32w(SIODATA, data);
	setBitSiocnt(14, async ? 1 : 0); // interrupts on/off
	setBitSiocnt(3, 0);              // SO low (enableTransfer)
	setBitSiocnt(7, 1);              // start
	u32 guard = (u32)maxPolls;
	while (rdSiocnt() & 0x80u)
	{
		if (--guard == 0u)
		{
			g_timeout = 1;
			printf("spiTransfer timeout data=%08X siocnt=%04X siodata=%08X\n",
			       data, t16r(SIOCNT), t32r(SIODATA));
			return 0xFFFFFFFFu;
		}
	}
	if (!customAck)
		setBitSiocnt(3, 1); // SO high (disableTransfer)
	return t32r(SIODATA);
}

static int reverseAck(int last)
{
	u32 guard = 5000;
	setBitSiocnt(3, 0); // SO low
	while (rdSiocnt() & 0x04u) { if (--guard == 0) return 0; } // wait SI low
	setBitSiocnt(3, 1); // SO high
	while (!(rdSiocnt() & 0x04u)) { if (--guard == 0) return 0; } // wait SI high
	if (last)
	{
		setBitSiocnt(3, 0);
		while (rdSiocnt() & 0x04u) { if (--guard == 0) return 0; }
	}
	return 1;
}

static int acknowledge(void)
{
	u32 guard = 5000;
	setBitSiocnt(3, 0); // SO low
	while (!(rdSiocnt() & 0x04u)) { if (--guard == 0) return 0; } // wait SI high
	setBitSiocnt(3, 1); // SO high
	while (rdSiocnt() & 0x04u) { if (--guard == 0) return 0; } // wait SI low
	setBitSiocnt(3, 0); // SO low
	return 1;
}

static void spiActivate(int speed2m, int slave)
{
	t16w(RCNT, t16r(RCNT) & ~0x8000u);
	wrSiocnt(0x1000); // setNormalMode (32-bit)
	setBitSiocnt(3, 1); // disableTransfer: SO high
	if (slave)
		setBitSiocnt(0, 0); // setSlaveMode
	else
	{
		setBitSiocnt(0, 1); // setMasterMode
		setBitSiocnt(1, speed2m); // 2 Mbps or 256 kbps
	}
}

static void pingAdapter(void)
{
	// LinkGPIO::reset() + pingAdapter()
	t16w(RCNT, 0x8000);
	wrSiocnt(0);
	t16w(RCNT, t16r(RCNT) | (1u << 7)); // SO output
	t16w(RCNT, t16r(RCNT) | (1u << 5)); // SD output
	t16w(RCNT, t16r(RCNT) | (1u << 1)); // SD high
	tickLines(100);
	tickLines(100);
	tickLines(100);
	t16w(RCNT, t16r(RCNT) & ~(1u << 1)); // SD low
}

static int login(void)
{
	static const u16 parts[10] = {0x494E, 0x494E, 0x494E, 0x544E, 0x544E,
	                              0x4E45, 0x4E45, 0x4F44, 0x4F44, 0x8001};
	u16 prevGba = 0xFFFF, prevAdapter = 0x8000;
	for (int i = 0; i < 10; i++)
	{
		u32 packet = (((u32)(u16)~prevAdapter) << 16) | parts[i];
		u32 resp = spiTransfer(packet, 0, 0, 100);
		u16 adapterData = (u16)(resp >> 16);
		u16 gbaEcho = (u16)(resp & 0xFFFF);
		if (i >= 2 && (adapterData != parts[i] || gbaEcho != (u16)~prevGba))
		{
			printf("login step %d: resp %08X expected %04X/%04X\n", i, resp,
			       parts[i], (u16)~prevGba);
			return 0;
		}
		prevGba = parts[i];
		prevAdapter = adapterData;
	}
	return 1;
}

static void startAdapter(void)
{
	pingAdapter();
	spiActivate(0, 0); // 256 kbps
	CHECK(login());
	// HELLO 0x10
	CHECK(spiTransfer(0x99660010u, 1, 0, 100) == 0x80000000u);
	CHECK(spiTransfer(0x80000000u, 1, 0, 100) == 0x99660090u);
	CHECK(acknowledge());
	spiActivate(1, 0); // 2 Mbps
}

static u32 sendCommandEx(u8 type, const u32 *params, u16 len, int inverts,
                         u32 *out, int *outCount, int *ok)
{
	u32 header = (0x9966u << 16) | ((u32)len << 8) | type;
	*ok = 0; *outCount = 0;
	u32 r = spiTransfer(header, 1, 0, 100);
	CHECK(r == 0x80000000u);
	for (u32 i = 0; i < len; i++)
	{
		r = spiTransfer(params[i], 1, 0, 100);
		CHECK(r == 0x80000000u);
	}
	r = spiTransfer(0x80000000u, 1, 0, 100);
	u16 hdr = (u16)(r >> 16);
	u16 data = (u16)(r & 0xFFFF);
	u8 responses = (u8)(data >> 8);
	u8 ack = (u8)(data & 0xFF);
	if (hdr != 0x9966 || ack != (u8)(type + 0x80))
	{
		if (hdr == 0x9966 && ack == 0xEE && responses == 1)
		{
			// Error response: 0x996601EE + error code word.
			u32 code = spiTransfer(0x80000000u, 1, 0, 100);
			CHECK(acknowledge());
			if (out) out[0] = code;
			*outCount = 1;
		}
		return r;
	}
	CHECK(acknowledge());
	if (!inverts)
	{
		for (u32 i = 0; i < responses; i++)
		{
			u32 d = spiTransfer(0x80000000u, 1, 0, 100);
			CHECK(acknowledge());
			if (out) out[i] = d;
		}
		*outCount = responses;
	}
	*ok = 1;
	return r;
}

static u32 slaveTransferWord(int *ok)
{
	u32 guard = 20000;
	setBitSiocnt(3, 0); // SO low
	setBitSiocnt(7, 1); // start
	while (rdSiocnt() & 0x80u)
	{
		if (--guard == 0) { g_timeout = 1; *ok = 0; return 0xFFFFFFFFu; }
	}
	*ok = 1;
	return t32r(SIODATA);
}

static void receiveFromAdapter(u32 *words, int *count, int maxWords)
{
	spiActivate(0, 1); // LinkSPI::activate(SLAVE)
	int ok = 0;
	u32 first = slaveTransferWord(&ok);
	CHECK(ok);
	if (!ok) { *count = 0; return; }
	u32 hdr = first >> 16;
	u32 data = first & 0xFFFF;
	u8 params = (u8)(data >> 8);
	CHECK(hdr == 0x9966);
	words[0] = first;
	int n = 1;
	CHECK(reverseAck(0));
	for (int i = 0; i < params && n < maxWords; i++)
	{
		words[n++] = slaveTransferWord(&ok);
		CHECK(ok);
		CHECK(reverseAck(0));
	}
	// "sending ack" transfer (ignored by the adapter) and final reverse ack.
	u32 r = slaveTransferWord(&ok);
	CHECK(ok && r == 0x80000000u);
	CHECK(reverseAck(1));
	if (n < maxWords) words[n++] = r;
	*count = n;
	spiActivate(1, 0);
}

static void setupGameState(void)
{
	memset(g_regs, 0, sizeof(g_regs));
	shim_host_vcount = 0;
	g_timeout = 0;
	setupSites();
	// Start-of-game shadow defaults.
	t16w(RCNT, 0x0000);
	t16w(SIOCNT, 0x0000);
	t32w(SIODATA, 0);
}

static void testRegisters(void)
{
	setupGameState();
	t16w(SIOCNT, 0x1234);
	CHECK(t16r(SIOCNT) == (0x1234 & 0x7F8B));
	CHECK(a16r(SIOCNT) == (0x1234 & 0x7F8B));
	a16w(SIOCNT, 0x1001);
	CHECK(t16r(SIOCNT) == 0x1001);
	t32w(SIODATA, 0xDEADBEEF);
	CHECK(t32r(SIODATA) == 0xDEADBEEF);
	CHECK(a32r(SIODATA) == 0xDEADBEEF);
	a32w(SIODATA, 0x11223344);
	CHECK(t32r(SIODATA) == 0x11223344);

	// Byte and halfword pieces.
	t16w(SIODATA + 2, 0x5566);
	CHECK(t32r(SIODATA) == 0x55663344);
	t16w(SIODATA, 0x7788);
	CHECK(t32r(SIODATA) == 0x55667788);

	// Register-offset forms.
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = 0xCAFEBABE; g_regs[1] = SIODATA; g_regs[2] = 0;
	shim_sio_site(SHIM_SWI_BASE + SITE_T_STR_REG, g_regs, 0x20);
	CHECK(t32r(SIODATA) == 0xCAFEBABE);
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[1] = SIODATA; g_regs[2] = 0;
	shim_sio_site(SHIM_SWI_BASE + SITE_T_LDR_REG, g_regs, 0x20);
	CHECK(g_regs[0] == 0xCAFEBABE);

	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = 0x0BADF00D; g_regs[1] = 0x04000120; g_regs[2] = 0;
	shim_sio_site(SHIM_SWI_BASE + ASITE_STR, g_regs, 0x00);
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[1] = 0x04000120; g_regs[2] = 0;
	shim_sio_site(SHIM_SWI_BASE + ASITE_LDR_REG, g_regs, 0x00);
	CHECK(g_regs[0] == 0x0BADF00D);
	CHECK(a32r(SIODATA) == 0x0BADF00D);

	// ARM post-index writeback (strh r0,[r1],#2) and LDRSH sign extension.
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = 0xFFFF8001; g_regs[1] = 0x04000120;
	shim_sio_site(SHIM_SWI_BASE + ASITE_STRH_POST, g_regs, 0x00);
	CHECK(g_regs[1] == 0x04000122);
	CHECK((t32r(SIODATA) & 0xFFFF) == 0x8001);
	t16w(SIODATA + 2, 0xFFFF);
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[1] = 0x04000122;
	shim_sio_site(SHIM_SWI_BASE + ASITE_LDRSH, g_regs, 0x00);
	CHECK(g_regs[0] == 0xFFFFFFFF);

	// Register-offset halfword load (I bit 22 == 0): ldrh r0,[r1,r2]
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[1] = 0x04000120; g_regs[2] = 2;
	shim_sio_site(SHIM_SWI_BASE + ASITE_LDRH_REG, g_regs, 0x00);
	CHECK(g_regs[0] == 0x0000FFFF);

	// ARM LR as data operand: `ldr lr,[r1]` must update frame[13] (caller
	// LR slot) and not write past the 14-word frame (frame[14]/[15] canary).
	// Seen in commercial games: ldr lr, [r4] with r4 = SIO base.
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[1] = SIODATA;
	g_regs[13] = 0x11111111;
	g_regs[14] = 0x22222222;
	g_regs[15] = 0x33333333;
	shim_sio_site(SHIM_SWI_BASE + ASITE_LDR_LR, g_regs, 0x00);
	CHECK(g_regs[13] == 0xFFFF8001);
	CHECK(g_regs[14] == 0x22222222);
	CHECK(g_regs[15] == 0x33333333);
	g_regs[13] = 0xCAFEBABE;
	shim_sio_site(SHIM_SWI_BASE + ASITE_STR_LR, g_regs, 0x00);
	CHECK(t32r(SIODATA) == 0xCAFEBABE);
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[1] = SIODATA;
	g_regs[13] = 0x44444444;
	g_regs[14] = 0x55555555;
	shim_sio_site(SHIM_SWI_BASE + ASITE_LDR_LR, g_regs, 0x00);
	CHECK(g_regs[13] == 0xCAFEBABE);
	CHECK(g_regs[14] == 0x55555555);
}

static void testAdapterIdleAndHost(void)
{
	setupGameState();
	startAdapter();

	// SYSVER 0x12 -> 0x00830117.
	u32 out[32]; int n, ok;
	sendCommandEx(0x12, NULL, 0, 0, out, &n, &ok);
	CHECK(ok && n == 1 && out[0] == 0x00830117u);

	// SYSSTAT 0x13 -> 0 before host.
	sendCommandEx(0x13, NULL, 0, 0, out, &n, &ok);
	CHECK(ok && n == 1 && out[0] == 0u);

	// SYSCFG 0x17: timeout=4 frames, rtx_max=2.
	u32 cfg = (2u << 8) | 4u;
	sendCommandEx(0x17, &cfg, 1, 0, out, &n, &ok);
	CHECK(ok && n == 0);

	// HOST_START 0x19 -> no data.
	sendCommandEx(0x19, NULL, 0, 0, out, &n, &ok);
	CHECK(ok && n == 0);

	// SYSSTAT now reports host state + device id.
	sendCommandEx(0x13, NULL, 0, 0, out, &n, &ok);
	CHECK(ok && n == 1 && (out[0] >> 24) == 1u && (out[0] & 0xFFFFu) != 0u);

	// HOST_ACCEPT 0x1a -> 0 clients.
	sendCommandEx(0x1a, NULL, 0, 0, out, &n, &ok);
	CHECK(ok && n == 0);

	// BCST_DATA 0x16 (6 words) + LINKPWR.
	u32 bdata[6] = {1, 2, 3, 4, 5, 6};
	sendCommandEx(0x16, bdata, 6, 0, out, &n, &ok);
	CHECK(ok && n == 0);
	sendCommandEx(0x11, NULL, 0, 0, out, &n, &ok);
	CHECK(ok && n == 1 && out[0] == 0u);

	// HOST_STOP 0x1b (no clients -> returns to IDLE) then HOST_ACCEPT fails.
	sendCommandEx(0x1b, NULL, 0, 0, out, &n, &ok);
	CHECK(ok && n == 0);
	sendCommandEx(0x1a, NULL, 0, 0, out, &n, &ok);
	// gpSP returns -1 for HOST_ACCEPT when idle: 0x996601EE + error code 1.
	CHECK(!ok && n == 1 && out[0] == 1u);
}

static void testWaitEvents(void)
{
	setupGameState();
	startAdapter();

	// Wait in IDLE state: adapter answers RESP_DISC (0x29) with 1 param.
	u32 out[32]; int n, ok;
	sendCommandEx(0x27, NULL, 0, 1, out, &n, &ok);
	CHECK(ok);
	u32 words[8]; int wc = 0;
	receiveFromAdapter(words, &wc, 8);
	CHECK(wc == 3);
	CHECK(words[0] == 0x99660129u);
	CHECK(words[1] == 0x0000000Fu);
	CHECK(words[2] == 0x80000000u);

	// Configure short timeout/rtx and become host: Wait -> retransmit-exhausted
	// event (0x99660128, 0x00000F0F, 0x80000000).
	u32 cfg = (2u << 8) | 4u;
	sendCommandEx(0x17, &cfg, 1, 0, out, &n, &ok);
	sendCommandEx(0x19, NULL, 0, 0, out, &n, &ok);
	g_npkts = 0;
	sendCommandEx(0x27, NULL, 0, 1, out, &n, &ok);
	CHECK(ok);
	// In slave mode the game polls; tick lines so resp_timeout (2 * frame/6) expires.
	wc = 0;
	receiveFromAdapter(words, &wc, 8);
	CHECK(wc == 3);
	CHECK(words[0] == 0x99660128u);
	CHECK(words[1] == 0x00000F0Fu);
	CHECK(words[2] == 0x80000000u);

	// Client-side timeout: timeout=1 frame, no peers. Reset via GPIO + login.
	setupGameState();
	startAdapter();
	u32 cfg2 = (1u << 8) | 1u;
	sendCommandEx(0x17, &cfg2, 1, 0, out, &n, &ok);
	// Force client-ish state: not host, not connected -> IDLE (disc). Instead
	// set up CONNECT to a fake broadcast peer, then ISCONNECTED=INPROGRESS and Wait timeout.
	// Fake broadcast from a peer: RFU1 = 0x52465531 on wire (big endian).
	u8 bcast[36];
	memset(bcast, 0, sizeof(bcast));
	bcast[0] = 'R'; bcast[1] = 'F'; bcast[2] = 'U'; bcast[3] = '1';
	bcast[8] = 0; bcast[9] = 0; bcast[10] = 0x12; bcast[11] = 0x34;
	rfu_net_receive(bcast, sizeof(bcast), 3);
	sendCommandEx(0x1c, NULL, 0, 0, out, &n, &ok); // BCRD_START
	sendCommandEx(0x1d, NULL, 0, 0, out, &n, &ok); // BCRD_FETCH
	CHECK(ok && n == 7 && out[0] == 0x1234u);
	sendCommandEx(0x1f, &(u32){0x1234u}, 1, 0, out, &n, &ok); // CONNECT
	CHECK(ok);
	sendCommandEx(0x20, NULL, 0, 0, out, &n, &ok); // ISCONNECTED
	CHECK(ok && n == 1 && out[0] == 0x01000000u);
	// Wait now in CONNECTING state, with timeout=1 frame -> RESP_TIMEO 0x27.
	sendCommandEx(0x27, NULL, 0, 1, out, &n, &ok);
	CHECK(ok);
	wc = 0;
	receiveFromAdapter(words, &wc, 8);
	CHECK(wc == 2);
	if (wc == 2)
	{
		CHECK(words[0] == 0x99660027u);
		CHECK(words[1] == 0x80000000u);
	}
}

static void advanceFrames(int frames)
{
	// Make VCOUNT wrap visible to update_time (which detects frame wraps by v < last).
	for (int f = 0; f < frames; f++)
	{
		u32 v = shim_host_vcount;
		// Move to line 100, 227, then 0 (traps at each step).
		while (v != 100) { tickLines(1); v = shim_host_vcount; }
		t16r(RCNT);
		while (v != 227) { tickLines(1); v = shim_host_vcount; }
		t16r(RCNT);
		tickLines(1); // 227 -> 0
		t16r(RCNT);
	}
}

static void testClientConnectRetry(void)
{
	setupGameState();
	startAdapter();
	u32 out[32]; int n, ok;
	u32 cfg = (4u << 8) | 16u;
	sendCommandEx(0x17, &cfg, 1, 0, out, &n, &ok);

	// Fake host broadcast with device id 0x4321 from network node 7.
	u8 bcast[36];
	memset(bcast, 0, sizeof(bcast));
	bcast[0] = 'R'; bcast[1] = 'F'; bcast[2] = 'U'; bcast[3] = '1';
	bcast[10] = 0x43; bcast[11] = 0x21;
	g_npkts = 0;
	rfu_net_receive(bcast, sizeof(bcast), 7);
	sendCommandEx(0x1c, NULL, 0, 0, out, &n, &ok); // BCRD_START
	sendCommandEx(0x1d, NULL, 0, 0, out, &n, &ok); // BCRD_FETCH
	CHECK(ok && n == 7 && out[0] == 0x4321u);

	g_npkts = 0;
	u32 server = 0x4321u;
	sendCommandEx(0x1f, &server, 1, 0, out, &n, &ok); // CONNECT
	CHECK(ok && g_npkts == 1);
	if (g_npkts == 1)
	{
		CHECK(g_pkts[0].client == 7u && g_pkts[0].len == 16u);
		u32 ptype, h;
		memcpy(&ptype, g_pkts[0].data + 4, 4);
		memcpy(&h, g_pkts[0].data + 8, 4);
		CHECK(ptype == 0x01000000u); // CONNECT_REQ
		CHECK(h == 0x21430000u);     // netorder32(0x4321)
	}

	// ISCONNECTED -> INPROGRESS; no retry before the retry interval.
	g_npkts = 0;
	sendCommandEx(0x20, NULL, 0, 0, out, &n, &ok);
	CHECK(ok && n == 1 && out[0] == 0x01000000u);
	CHECK(g_npkts == 0);

	// After >= 0.125 s of shim ticks, ISCONNECTED retransmits CONNECT_REQ.
	advanceFrames(8);
	sendCommandEx(0x20, NULL, 0, 0, out, &n, &ok);
	CHECK(ok && n == 1 && out[0] == 0x01000000u);
	CHECK(g_npkts == 1);
	if (g_npkts == 1)
	{
		CHECK(g_pkts[0].client == 7u && g_pkts[0].len == 16u);
		u32 ptype, h;
		memcpy(&ptype, g_pkts[0].data + 4, 4);
		memcpy(&h, g_pkts[0].data + 8, 4);
		CHECK(ptype == 0x01000000u);
		CHECK(h == 0x21430000u);
	}

	// CONNECT_ACK from host node 7: assigned devid 0x5678 in slot 1.
	u8 ack[16];
	u32 ackw[4] = { 0x31554652u, 0x02000000u, 0, 0 }; // RFU1 / CONNECT_ACK
	ackw[2] = __builtin_bswap32(0x00015678u);
	memcpy(ack, ackw, 16);
	g_npkts = 0;
	rfu_net_receive(ack, 16, 7);
	sendCommandEx(0x20, NULL, 0, 0, out, &n, &ok); // ISCONNECTED
	CHECK(ok && n == 1 && out[0] == 0x00015678u);
	sendCommandEx(0x21, NULL, 0, 0, out, &n, &ok); // CONCOMPL
	CHECK(ok && n == 1 && out[0] == 0x00015678u);

	// Unknown server id (peer cache empty): CONNECT falls back to a broadcast
	// probe (dst 0xFFFF) and accepts the ACK from any host node.
	setupGameState();
	startAdapter();
	sendCommandEx(0x17, &cfg, 1, 0, out, &n, &ok);
	g_npkts = 0;
	u32 unknown = 0x7777u;
	sendCommandEx(0x1f, &unknown, 1, 0, out, &n, &ok); // CONNECT
	CHECK(ok && g_npkts == 1);
	if (g_npkts == 1)
	{
		CHECK(g_pkts[0].client == 0xFFFFu && g_pkts[0].len == 16u);
		u32 ptype, h;
		memcpy(&ptype, g_pkts[0].data + 4, 4);
		memcpy(&h, g_pkts[0].data + 8, 4);
		CHECK(ptype == 0x01000000u); // CONNECT_REQ
		CHECK(h == 0x77770000u);     // netorder32(0x7777)
	}
	u32 ack2w[4] = { 0x31554652u, 0x02000000u, 0, 0 };
	ack2w[2] = __builtin_bswap32(0x00005678u);
	memcpy(ack, ack2w, 16);
	rfu_net_receive(ack, 16, 9);
	sendCommandEx(0x20, NULL, 0, 0, out, &n, &ok); // ISCONNECTED
	CHECK(ok && n == 1 && out[0] == 0x00005678u);
}

static void testNetworkPeers(void)
{
	setupGameState();
	startAdapter();
	u32 out[32]; int n, ok;
	u32 cfg = (2u << 8) | 16u;
	sendCommandEx(0x17, &cfg, 1, 0, out, &n, &ok);
	g_npkts = 0;
	sendCommandEx(0x19, NULL, 0, 0, out, &n, &ok); // HOST_START
	// Advance >= 31 frames to trigger broadcasts from rfu_frame_update.
	advanceFrames(31);
	CHECK(g_npkts >= 1);
	if (g_npkts >= 1)
	{
		CHECK(g_pkts[0].client == 0xFFFFu);
		CHECK(g_pkts[0].len == 36u);
		u32 w0, w1; memcpy(&w0, g_pkts[0].data, 4); memcpy(&w1, g_pkts[0].data + 4, 4);
		CHECK(w0 == 0x31554652u); // netorder32("RFU1")
		CHECK(w1 == 0x00000000u); // NET_RFU_BROADCAST
	}
	// Client sends CONNECT_REQ to us: expect CONNECT_ACK and slot allocation.
	u8 creq[16];
	u32 req[4] = { 0x31554652u, 0x01000000u, 0x34120000u, 0 }; // RFU1 / CONNECT_REQ / h=0x1234
	memcpy(creq, req, 16);
	g_npkts = 0;
	rfu_net_receive(creq, 16, 5);
	CHECK(g_npkts == 1);
	u32 ack_h_raw = 0;
	if (g_npkts == 1)
	{
		CHECK(g_pkts[0].client == 5u);
		CHECK(g_pkts[0].len == 16u);
		u32 ptype, h;
		memcpy(&ptype, g_pkts[0].data + 4, 4);
		memcpy(&h, g_pkts[0].data + 8, 4);
		CHECK(ptype == 0x02000000u); // netorder32(2) = CONNECT_ACK
		// h is stored big-endian on the wire: convert back.
		h = __builtin_bswap32(h);
		CHECK((h & 0xFFFF0000u) == 0u); // slot 0
		CHECK((h & 0xFFFFu) != 0u); // assigned devid
		ack_h_raw = h;
	}
	// A retransmitted CONNECT_REQ from the same client must be answered with
	// the same ACK (idempotent), not ignored.
	g_npkts = 0;
	rfu_net_receive(creq, 16, 5);
	CHECK(g_npkts == 1);
	if (g_npkts == 1)
	{
		u32 ptype, h;
		CHECK(g_pkts[0].client == 5u && g_pkts[0].len == 16u);
		memcpy(&ptype, g_pkts[0].data + 4, 4);
		memcpy(&h, g_pkts[0].data + 8, 4);
		CHECK(ptype == 0x02000000u);
		CHECK(__builtin_bswap32(h) == ack_h_raw);
	}
	// HOST_ACCEPT should list the connected client.
	sendCommandEx(0x1a, NULL, 0, 0, out, &n, &ok);
	CHECK(ok && n == 1 && (out[0] >> 16) == 0u);
	// SLOTSTAT lists header count + entry.
	sendCommandEx(0x14, NULL, 0, 0, out, &n, &ok);
	CHECK(ok && n == 2 && out[0] == 1u);
}

// Host-side hooks (see sio_model.c, SHIM_HOST_TEST).
void shim_host_set_ie(u16 v);
void shim_host_set_ime(u16 v);
void shim_host_set_if(u16 v);
u16  shim_host_get_real_siocnt(void);
u8   shim_host_get_irq_mode(void);
u8   shim_host_get_forward_on_tick(void);

static void testAsyncSlaveTickInsideIsr(void)
{
	// Reproduces the async 0x25 (SendDataAndWait, clock inversion) receive
	// phase: the game learns the command response in its serial ISR and
	// switches SPI to SLAVE inside that ISR. libugba's dispatcher runs the
	// user handler with REG_IME == 0, so the tick must be armed without
	// requiring IME (the real SIO IRQ stays pending in IF until the ISR
	// returns and IME is restored). Without this, the demo busy-waits on
	// getAsyncState() forever (frozen screen).
	setupGameState();
	startAdapter();
	u32 out[8]; int n, ok;
	u32 cfg = (4u << 8) | 4u; // timeout=4 frames, rtx_max=4
	sendCommandEx(0x17, &cfg, 1, 0, out, &n, &ok);
	CHECK(ok);
	sendCommandEx(0x19, NULL, 0, 0, out, &n, &ok); // HOST_START -> SERVING
	CHECK(ok);

	// Inside the game's serial ISR: IME=0, IE7=1.
	shim_host_set_ie(0x0080);
	shim_host_set_ime(0);

	// Master side of the async command with bit14 set (one-shot IRQs).
	CHECK(spiTransfer(0x99660125u, 1, 1, 100) == 0x80000000u); // cmd 0x25, 1 param
	CHECK(spiTransfer(10u, 1, 1, 100) == 0x80000000u);         // param: bytes=10
	// Response request -> RESP_DATA ack, 0 params; adapter enters WAITEVENT.
	CHECK(spiTransfer(0x80000000u, 1, 1, 100) == 0x996600A5u);
	CHECK(shim_host_get_irq_mode() == 1);          // one-shot queued for the game
	CHECK(shim_host_get_real_siocnt() == 0x4083u); // real SIO one-shot armed

	// One-shot IRQ forwarded to the game; its ISR switches to SLAVE.
	shim_host_set_if(0x0080);
	CHECK(shim_sio_irq_handler() == 0u);
	CHECK(shim_host_get_irq_mode() == 0);
	CHECK(t32r(SIODATA) == 0x996600A5u);
	setBitSiocnt(14, 0); // linkSPI._onSerial -> setInterruptsOff
	spiActivate(0, 1);   // linkSPI.activate(SLAVE)
	t32w(SIODATA, 0x80000000u);
	setBitSiocnt(14, 1);
	setBitSiocnt(3, 0);
	setBitSiocnt(7, 1);  // start slave transfer
	// Tick must be armed even though IME == 0.
	CHECK(shim_host_get_irq_mode() == 2);
	CHECK(shim_host_get_real_siocnt() == 0x5081u);
	CHECK((t16r(SIOCNT) & 0x0080u) != 0);

	// Tick IRQ fires after ~11 ms (resp_timeout); it must be swallowed.
	tickLines(170);
	shim_host_set_if(0x0080);
	CHECK(shim_sio_irq_handler() == 1u);
	// Timeout transitioned WAITEVENT -> WAITRESP and delivered the first word.
	CHECK(t32r(SIODATA) == 0x99660128u);
	CHECK((t16r(SIOCNT) & 0x0080u) == 0); // delivery cleared the start bit
	CHECK(shim_host_get_irq_mode() == 1);          // one-shot for the game
	CHECK(shim_host_get_real_siocnt() == 0x4083u);

	// Word 1 (0x99660128: 1 param) -> ISR: reverseAck + next slave transfer.
	shim_host_set_if(0x0080);
	CHECK(shim_sio_irq_handler() == 0u);
	setBitSiocnt(14, 0);
	CHECK(reverseAck(0));
	t32w(SIODATA, 0x80000000u);
	setBitSiocnt(14, 1);
	setBitSiocnt(3, 0);
	setBitSiocnt(7, 1);
	// Word 2 (0x00000F0F) is delivered as soon as the slave waits.
	CHECK(t32r(SIODATA) == 0x00000F0Fu);
	CHECK(shim_host_get_irq_mode() == 1);
	CHECK(shim_host_get_real_siocnt() == 0x4083u);

	// Word 2 -> ISR: reverseAck + ack transfer -> word 3 delivered.
	shim_host_set_if(0x0080);
	CHECK(shim_sio_irq_handler() == 0u);
	setBitSiocnt(14, 0);
	CHECK(reverseAck(0));
	t32w(SIODATA, 0x996600A8u);
	setBitSiocnt(14, 1);
	setBitSiocnt(3, 0);
	setBitSiocnt(7, 1);
	CHECK(t32r(SIODATA) == 0x80000000u);
	CHECK(shim_host_get_irq_mode() == 1);

	// Word 3 (0x80000000 = DATA_REQUEST_VALUE) -> ISR: last reverseAck, back
	// to MASTER; no longer waiting, so no tick/one-shot is armed.
	shim_host_set_if(0x0080);
	CHECK(shim_sio_irq_handler() == 0u);
	setBitSiocnt(14, 0);
	CHECK(reverseAck(1));
	spiActivate(1, 0);
	CHECK(shim_host_get_irq_mode() == 0);
	CHECK((t16r(SIOCNT) & 0x0001u) == 1); // master mode
}

static void testV2Table(void)
{
	// v2 table: entries sorted by instruction address, looked up by LR.
	u8 *const base = (u8*)SHIM_SITE_TABLE_BASE;
	ShimSiteTableHeader *const hdr = (ShimSiteTableHeader*)base;
	ShimSiteV2 *const thumb = (ShimSiteV2*)(base + sizeof(ShimSiteTableHeader));
	ShimSiteV2 *const arm = thumb + 2;
	hdr->magic = SHIM_SITE_TABLE_MAGIC;
	hdr->version = SHIM_SITE_TABLE_VERSION2;
	hdr->countThumb = 2;
	hdr->countArm = 1;
	thumb[0].addr = 0x08001234u; thumb[0].origInstr = 0x6008u;     // str r0,[r1,#0]
	thumb[1].addr = 0x08001240u; thumb[1].origInstr = 0x8808u;     // ldrh r0,[r1,#0]
	arm[0].addr = 0x08002000u;   arm[0].origInstr = 0xE5810000u;   // str r0,[r1,#0]
	volatile u32 *const siodata32State = (volatile u32*)(SHIM_STATE_BASE + 8u);

	// Thumb store lookup via LR = insnAddr + 2.
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = 0xCAFEBABEu; g_regs[1] = 0x04000120u; g_regs[14] = 0x08001236u;
	shim_sio_site(0x80u, g_regs, 0x20u);
	CHECK(*siodata32State == 0xCAFEBABEu);

	// Thumb load lookup: ldrh r0,[r1] -> low half of siodata32.
	*siodata32State = 0xAABBCCDDu;
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[1] = 0x04000120u; g_regs[14] = 0x08001242u;
	shim_sio_site(0x80u, g_regs, 0x20u);
	CHECK(g_regs[0] == 0x0000CCDDu);

	// ARM store lookup via LR = insnAddr + 4.
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = 0x13572468u; g_regs[1] = 0x04000120u; g_regs[14] = 0x08002004u;
	shim_sio_site(0x80u, g_regs, 0x00u);
	CHECK(*siodata32State == 0x13572468u);

	// Unknown instruction address: no emulation, registers untouched.
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = 0x11111111u; g_regs[1] = 0x04000120u; g_regs[14] = 0x08001246u;
	shim_sio_site(0x80u, g_regs, 0x20u);
	CHECK(*siodata32State == 0x13572468u);
	CHECK(g_regs[0] == 0x11111111u);
}

static void testV3Table(void)
{
	// v3 table: the trap opcode encodes a class id (unique original
	// instruction), no runtime address lookup. Works for code copied to RAM.
	u8 *const base = (u8*)SHIM_SITE_TABLE_BASE;
	ShimSiteTableHeader *const hdr = (ShimSiteTableHeader*)base;
	u16 *const thumbOrig = (u16*)(base + SHIM_SITE_TABLE_V3_THUMB_OFFSET);
	u32 *const armOrig = (u32*)(base + SHIM_SITE_TABLE_V3_ARM_OFFSET);
	memset(base, 0, 0x800);
	hdr->magic = SHIM_SITE_TABLE_MAGIC;
	hdr->version = SHIM_SITE_TABLE_VERSION3;
	hdr->countThumb = 2;
	hdr->countArm = 1;
	thumbOrig[0] = 0x6008u; // str  r0,[r1,#0]
	thumbOrig[1] = 0x8808u; // ldrh r0,[r1,#0]
	armOrig[0]   = 0xE5810000u; // str r0,[r1,#0]
	volatile u32 *const siodata32State = (volatile u32*)(SHIM_STATE_BASE + 8u);

	// Thumb class 0 (SWI 0xDF80, imm 0x80): str r0,[r1].
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = 0xCAFEBABEu; g_regs[1] = 0x04000120u; g_regs[14] = 0x08001236u;
	shim_sio_site(0x80u, g_regs, 0x20u);
	CHECK(*siodata32State == 0xCAFEBABEu);

	// Thumb class 1 (SWI 0xDF81, imm 0x81): ldrh r0,[r1].
	*siodata32State = 0xAABBCCDDu;
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[1] = 0x04000120u; g_regs[14] = 0x08001242u;
	shim_sio_site(0x81u, g_regs, 0x20u);
	CHECK(g_regs[0] == 0x0000CCDDu);

	// Unknown Thumb class (imm 0x82): no emulation, register untouched.
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = 0x11111111u; g_regs[1] = 0x04000120u; g_regs[14] = 0x08001246u;
	shim_sio_site(0x82u, g_regs, 0x20u);
	CHECK(g_regs[0] == 0x11111111u);

	// ARM class 0: SWI trap word = cond|0x0F000000|0x800000|class at LR-4.
	volatile u32 *const insnMem = (volatile u32*)(SHIM_SITE_TABLE_BASE + 0x700u);
	*insnMem = 0xEF800000u; // class 0
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = 0x13572468u; g_regs[1] = 0x04000120u;
	g_regs[14] = (u32)(uintptr_t)insnMem + 4u;
	shim_sio_site(0x80u, g_regs, 0x00u);
	CHECK(*siodata32State == 0x13572468u);

	// Unknown ARM class (5): no emulation.
	*insnMem = 0xEF800005u;
	memset(g_regs, 0, sizeof(g_regs));
	g_regs[0] = 0x22222222u; g_regs[1] = 0x04000120u;
	g_regs[14] = (u32)(uintptr_t)insnMem + 4u;
	shim_sio_site(0x80u, g_regs, 0x00u);
	CHECK(*siodata32State == 0x13572468u);

	// Diagnostic snapshot: last trap info and SIO/RFU state are exposed.
	ShimDiag d;
	memset(&d, 0, sizeof(d));
	shim_sio_get_diag(&d);
	rfu_get_diag(&d);
	CHECK(d.trapCount >= 5u);
	CHECK(d.lastTrapLr == (u32)(uintptr_t)insnMem + 4u);
	CHECK(d.lastTrapSpsr == 0x00u && d.lastTrapImm == 0x80u);
	CHECK(d.siodata32 == 0x13572468u);
}

int main(void)
{
	void *m1 = mmap((void*)SHIM_STATE_BASE, SHIM_STATE_SIZE + 4096, PROT_READ | PROT_WRITE,
	                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	void *m2 = mmap((void*)(SHIM_SITE_TABLE_BASE & ~0xFFFu), 0x2000, PROT_READ | PROT_WRITE,
	                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	if (m1 == MAP_FAILED || m2 == MAP_FAILED)
	{
		perror("mmap");
		return 2;
	}

	testRegisters();
	testAdapterIdleAndHost();
	testWaitEvents();
	testNetworkPeers();
	testClientConnectRetry();
	testAsyncSlaveTickInsideIsr();
	testV2Table();
	testV3Table();

	if (g_failures)
	{
		printf("%d FAILURE(S)\n", g_failures);
		return 1;
	}
	printf("all shim host tests passed\n");
	return 0;
}
