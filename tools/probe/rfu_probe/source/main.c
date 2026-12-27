/*---------------------------------------------------------------------------------
 * rfu_probe - probe do shim RFU (trap SWI + modelo RFU no ARM7)
 *
 * Roda com o firmware open_agb_firm modificado (branch wireless-adapter). O
 * firmware encontra o descritor "OAFLRFU1" anexado a esta ROM, copia o shim
 * para a cave (0x09F00000), instala a tabela de sites, patcheia as instrucoes
 * de acesso SIO para SWI e instala o vetor SWI via PXI.
 *
 * Testa (via acessos SIO reais, trapados pelo shim):
 *   login GPIO + 10 passos + HELLO, SYSVER, SYSSTAT (idle/host), SYSCFG,
 *   HOST_START, HOST_ACCEPT, Wait no modo host (evento de retransmissao),
 *   HOST_STOP + erro HOST_ACCEPT (0x996601EE/codigo 1), reset + Wait em IDLE
 *   (evento desconectado 0x99660129), acessos ARM ao SIODATA32.
 *
 * Resultado na SRAM (0x0E000000, RfuProbeResult) + resumo na tela.
 *--------------------------------------------------------------------------------- */
#include <gba_console.h>
#include <gba_video.h>
#include <gba_interrupt.h>
#include <gba_systemcalls.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;

__attribute__((used)) static const char kSaveSignature[] = "SRAM_V113";

// All SIO accesses go through these assembly helpers (sio_helpers.s /
// arm_helpers.s) so every access is a self-contained trap site.
extern u16 rdSiocnt(void);
extern void wrSiocnt(u16 v);
extern u32 rdSiodata32(void);
extern void wrSiodata32(u32 v);
extern u16 rdRcnt(void);
extern void wrRcnt(u16 v);

#define RFU_PROBE_MAGIC   0x50554652u /* "RFUP" little-endian */
#define RFU_PROBE_VERSION 2u

#define SHIM_STATE_ADDR   0x0203E000u
#define SHIM_TRAPCOUNT_OFF 20u

enum {
	FLAG_LOGIN      = 1u << 0,
	FLAG_SYSVER     = 1u << 1,
	FLAG_SYSSTAT    = 1u << 2,
	FLAG_SYSCFG     = 1u << 3,
	FLAG_HOSTSTART  = 1u << 4,
	FLAG_HOSTACCEPT = 1u << 5,
	FLAG_WAIT_HOST  = 1u << 6,
	FLAG_HOSTSTOP   = 1u << 7,
	FLAG_WAIT_DISC  = 1u << 8,
	FLAG_ARM_RW     = 1u << 9,
	FLAG_SRAM       = 1u << 10,
	FLAGS_ALL       = (1u << 11) - 1u
};

typedef struct
{
	u32 magic;
	u32 version;
	u32 flags;
	u32 sysver_val;
	u32 hoststat_val;
	u32 wait_words[3];
	u32 err_header;
	u32 err_code;
	u32 disc_words[3];
	u32 arm_val;
	u32 trap_count;
	// Diagnostics of the shim (saved even if all tests fail).
	u32 state_magic;   // 0x0203E000
	u32 sio_siocnt;    // 0x0203E004 (u16)
	u32 sio_siodata32; // 0x0203E008
	u32 sio_rcnt;      // 0x0203E006 (u16)
	u32 tbl_magic;     // 0x09F08000
	u32 tbl_thumb;     // 0x09F08008
	u32 tbl_arm;       // 0x09F0800C
	u32 test_rd;       // rdSiodata32() after wrSiodata32(0x11223344)
	u32 test_traps;    // trapCount after the test above
	u32 checksum;
} RfuProbeResult;

static RfuProbeResult g_res;

extern u32 armReadSiodata(void);
extern void armWriteSiodata(u32 v);
extern u32 armReadSiocnt(void);

static u32 calcChecksum(const u32 *p, u32 words)
{
	u32 s = 2166136261u;
	for(u32 i = 0; i < words; i++)
	{
		s ^= p[i];
		s *= 16777619u;
	}
	return s;
}

static int sramSave(void)
{
	const u32 words = (sizeof(RfuProbeResult) / 4u) - 1u;
	g_res.checksum = calcChecksum((const u32*)&g_res, words);
	volatile u8 *const sram = (volatile u8*)0x0E000000u;
	const u8 *const src = (const u8*)&g_res;
	for(u32 i = 0; i < sizeof(g_res); i++) sram[i] = src[i];
	for(u32 i = 0; i < sizeof(g_res); i++) if(sram[i] != src[i]) return 0;
	return 1;
}

// ---------------------------------------------------------------------------
// Game-side driver (LinkSPI/LinkRawWireless-like), using real SIO accesses.
// ---------------------------------------------------------------------------
static void setBitSiocnt(int bit, int on)
{
	u16 v = rdSiocnt();
	if(on) v |= (u16)(1u << bit);
	else   v &= (u16)~(1u << bit);
	wrSiocnt(v);
}

static int spiTransfer(u32 data, int customAck, u32 maxPolls, u32 *out)
{
	wrSiodata32(data);
	setBitSiocnt(14, 0);
	setBitSiocnt(3, 0);  // SO low (enableTransfer)
	setBitSiocnt(7, 1);  // start
	while(rdSiocnt() & 0x80u)
	{
		if(--maxPolls == 0u) return 0;
	}
	if(!customAck)
		setBitSiocnt(3, 1); // SO high (disableTransfer)
	*out = rdSiodata32();
	return 1;
}

static int acknowledge(void)
{
	u32 guard = 20000u;
	setBitSiocnt(3, 0); // SO low
	while(!(rdSiocnt() & 0x04u)) { if(--guard == 0u) return 0; }
	setBitSiocnt(3, 1); // SO high
	while(rdSiocnt() & 0x04u) { if(--guard == 0u) return 0; }
	setBitSiocnt(3, 0); // SO low
	return 1;
}

static int reverseAck(int last)
{
	u32 guard = 20000u;
	setBitSiocnt(3, 0); // SO low
	while(rdSiocnt() & 0x04u) { if(--guard == 0u) return 0; }
	setBitSiocnt(3, 1); // SO high
	while(!(rdSiocnt() & 0x04u)) { if(--guard == 0u) return 0; }
	if(last)
	{
		setBitSiocnt(3, 0);
		while(rdSiocnt() & 0x04u) { if(--guard == 0u) return 0; }
	}
	return 1;
}

static void spiActivate(int speed2m, int slave)
{
	wrRcnt(rdRcnt() & (u16)~0x8000u);
	wrSiocnt(0x1000u); // normal mode, 32-bit
	setBitSiocnt(3, 1); // disableTransfer: SO high
	if(slave)
	{
		setBitSiocnt(0, 0); // slave (external clock)
	}
	else
	{
		setBitSiocnt(0, 1); // master (internal clock)
		setBitSiocnt(1, speed2m);
	}
}

static void pingAdapter(void)
{
	// LinkGPIO::reset() + pingAdapter()
	wrRcnt(0x8000u);
	wrSiocnt(0u);
	wrRcnt(rdRcnt() | (u16)(1u << 7)); // SO output
	wrRcnt(rdRcnt() | (u16)(1u << 5)); // SD output
	wrRcnt(rdRcnt() | (u16)(1u << 1)); // SD high
	for(volatile u32 i = 0; i < 20000u; i++);
	wrRcnt(rdRcnt() & (u16)~(1u << 1)); // SD low
}

static int login(void)
{
	static const u16 parts[10] = {0x494E, 0x494E, 0x494E, 0x544E, 0x544E,
	                              0x4E45, 0x4E45, 0x4F44, 0x4F44, 0x8001};
	u16 prevGba = 0xFFFFu, prevAdapter = 0x8000u;
	for(u32 i = 0; i < 10u; i++)
	{
		u32 packet = (((u32)(u16)~prevAdapter) << 16) | parts[i];
		u32 resp;
		if(!spiTransfer(packet, 0, 20000u, &resp)) return 0;
		u16 adapterData = (u16)(resp >> 16);
		u16 gbaEcho = (u16)(resp & 0xFFFFu);
		if(i >= 2u && (adapterData != parts[i] || gbaEcho != (u16)~prevGba)) return 0;
		prevGba = parts[i];
		prevAdapter = adapterData;
	}
	return 1;
}

static int startAdapter(void)
{
	u32 r;
	pingAdapter();
	spiActivate(0, 0); // 256 kbps
	if(!login()) return 0;
	// HELLO (0x10): header, response request, ack
	if(!spiTransfer(0x99660010u, 1, 20000u, &r)) return 0;
	if(r != 0x80000000u) return 0;
	if(!spiTransfer(0x80000000u, 1, 20000u, &r)) return 0;
	if(r != 0x99660090u) return 0;
	if(!acknowledge()) return 0;
	spiActivate(1, 0); // 2 Mbps
	return 1;
}

// Returns 0 = ok, -1 = adapter error (0x996601EE), -2 = protocol/timeout.
static int sendCommand(u8 type, const u32 *params, u32 len, int inverts,
                       u32 *out, u32 *outCount, u32 *errCode)
{
	u32 r;
	const u32 header = (0x9966u << 16) | (len << 8) | type;
	if(outCount) *outCount = 0u;
	if(!spiTransfer(header, 1, 20000u, &r) || r != 0x80000000u) return -2;
	for(u32 i = 0; i < len; i++)
	{
		if(!spiTransfer(params[i], 1, 20000u, &r) || r != 0x80000000u) return -2;
	}
	if(!spiTransfer(0x80000000u, 1, 20000u, &r)) return -2;
	const u16 rh = (u16)(r >> 16);
	const u16 rd = (u16)(r & 0xFFFFu);
	const u8 responses = (u8)(rd >> 8);
	const u8 ack = (u8)(rd & 0xFFu);
	if(rh != 0x9966u) return -2;
	if(ack != (u8)(type + 0x80u))
	{
		g_res.err_header = r;
		if(ack == 0xEEu && responses == 1u)
		{
			if(!spiTransfer(0x80000000u, 1, 20000u, &r)) return -2;
			if(!acknowledge()) return -2;
			if(errCode) *errCode = r;
			return -1;
		}
		return -2;
	}
	if(!acknowledge()) return -2;
	if(!inverts)
	{
		for(u32 i = 0; i < responses; i++)
		{
			if(!spiTransfer(0x80000000u, 1, 20000u, &r)) return -2;
			if(!acknowledge()) return -2;
			if(out) out[i] = r;
		}
		if(outCount) *outCount = responses;
	}
	return 0;
}

static int slaveTransferWord(u32 *out)
{
	u32 guard = 200000u;
	setBitSiocnt(3, 0); // SO low
	setBitSiocnt(7, 1); // start
	while(rdSiocnt() & 0x80u)
	{
		if(--guard == 0u) return 0;
	}
	*out = rdSiodata32();
	return 1;
}

static int receiveFromAdapter(u32 *words, u32 *count)
{
	u32 first;
	int ok = 1;
	spiActivate(0, 1); // SLAVE mode
	if(!slaveTransferWord(&first)) return 0;
	u32 hdr = first >> 16;
	u32 data = first & 0xFFFFu;
	u8 params = (u8)(data >> 8);
	words[0] = first;
	u32 n = 1u;
	if(hdr != 0x9966u) ok = 0;
	if(!reverseAck(0)) ok = 0;
	for(u32 i = 0; i < params && n < 8u; i++)
	{
		u32 w;
		if(!slaveTransferWord(&w)) { ok = 0; break; }
		words[n++] = w;
		if(!reverseAck(0)) ok = 0;
	}
	u32 r;
	if(!slaveTransferWord(&r)) ok = 0;
	if(r != 0x80000000u) ok = 0;
	if(!reverseAck(1)) ok = 0;
	if(n < 8u) words[n++] = r;
	*count = n;
	spiActivate(1, 0);
	return ok;
}

static void stage(const char *const text)
{
	iprintf("\x1b[2;0H%-28s", text);
}

int main(void)
{
	irqInit();
	irqEnable(IRQ_VBLANK);
	consoleDemoInit();

	memset(&g_res, 0, sizeof(g_res));
	g_res.magic = RFU_PROBE_MAGIC;
	g_res.version = RFU_PROBE_VERSION;

	iprintf("RFU PROBE v2\nrunning...\n");
	u32 flags = 0u;

	// Give the ARM11/ARM9 time to install the SWI hook via PXI (3 frames).
	{
		volatile u16 *const vcount = (volatile u16*)0x04000006u;
		u32 last = *vcount & 0xFFu, wraps = 0u;
		while(wraps < 3u)
		{
			u32 v = *vcount & 0xFFu;
			if(v < last) wraps++;
			last = v;
		}
	}

	// Stage 0: basic trap sanity check + shim/site-table diagnostics.
	stage("0 trap test");
	wrSiodata32(0x11223344u);
	g_res.test_rd = rdSiodata32();
	g_res.state_magic = *(volatile u32*)(SHIM_STATE_ADDR);
	g_res.sio_siocnt = *(volatile u16*)(SHIM_STATE_ADDR + 4u);
	g_res.sio_siodata32 = *(volatile u32*)(SHIM_STATE_ADDR + 8u);
	g_res.sio_rcnt = *(volatile u16*)(SHIM_STATE_ADDR + 6u);
	g_res.test_traps = *(volatile u32*)(SHIM_STATE_ADDR + SHIM_TRAPCOUNT_OFF);
	g_res.tbl_magic = *(volatile u32*)0x09F08000u;
	g_res.tbl_thumb = *(volatile u32*)0x09F08008u;
	g_res.tbl_arm = *(volatile u32*)0x09F0800Cu;

	// 1. Reset GPIO + login + HELLO.
	stage("1 login");
	if(startAdapter()) flags |= FLAG_LOGIN;

	// 2. SYSVER (0x12) -> 0x00830117.
	stage("2 sysver");
	u32 out[8], n = 0u;
	if(sendCommand(0x12, 0, 0, 0, out, &n, 0) == 0 && n == 1u)
	{
		g_res.sysver_val = out[0];
		if(out[0] == 0x00830117u) flags |= FLAG_SYSVER;
	}

	// 3. SYSSTAT (0x13) idle -> 0.
	stage("3 sysstat idle");
	if(sendCommand(0x13, 0, 0, 0, out, &n, 0) == 0 && n == 1u && out[0] == 0u)
		flags |= FLAG_SYSSTAT;

	// 4. SYSCFG (0x17): timeout=1 frame, rtx_max=1.
	stage("4 syscfg");
	const u32 cfg = (1u << 8) | 1u;
	if(sendCommand(0x17, &cfg, 1, 0, out, &n, 0) == 0 && n == 0u) flags |= FLAG_SYSCFG;

	// 5. HOST_START (0x19) + SYSSTAT host.
	stage("5 host start");
	if(sendCommand(0x19, 0, 0, 0, out, &n, 0) == 0 && n == 0u)
	{
		if(sendCommand(0x13, 0, 0, 0, out, &n, 0) == 0 && n == 1u)
		{
			g_res.hoststat_val = out[0];
			if((out[0] >> 24) == 1u && (out[0] & 0xFFFFu) != 0u) flags |= FLAG_HOSTSTART;
		}
	}

	// 6. HOST_ACCEPT (0x1a) -> 0 clients.
	stage("6 host accept");
	if(sendCommand(0x1a, 0, 0, 0, out, &n, 0) == 0 && n == 0u) flags |= FLAG_HOSTACCEPT;

	// 7. ARM-mode accesses to SIODATA32.
	stage("7 arm siodata");
	wrSiodata32(0x12345678u);
	armWriteSiodata(0xA5A55A5Au);
	u32 v1 = rdSiodata32();
	wrSiodata32(0x87654321u);
	u32 v2 = armReadSiodata();
	u32 v3 = armReadSiocnt();
	g_res.arm_val = v2;
	if(v1 == 0xA5A55A5Au && v2 == 0x87654321u && (v3 & 0x1000u)) flags |= FLAG_ARM_RW;

	// 8. Wait (0x27) in host mode -> retransmit-exhausted event (0x99660128).
	stage("8 wait host");
	if(sendCommand(0x27, 0, 0, 1, out, &n, 0) == 0)
	{
		u32 words[8], wc = 0u;
		if(receiveFromAdapter(words, &wc) && wc == 3u)
		{
			g_res.wait_words[0] = words[0];
			g_res.wait_words[1] = words[1];
			g_res.wait_words[2] = words[2];
			if(words[0] == 0x99660128u && words[1] == 0x00000F0Fu &&
			   words[2] == 0x80000000u) flags |= FLAG_WAIT_HOST;
		}
	}

	// 9. HOST_STOP (0x1b) then HOST_ACCEPT -> error 0x996601EE / code 1.
	stage("9 host stop");
	if(sendCommand(0x1b, 0, 0, 0, out, &n, 0) == 0 && n == 0u)
	{
		u32 code = 0u;
		if(sendCommand(0x1a, 0, 0, 0, out, &n, &code) == -1 && code == 1u)
		{
			g_res.err_code = code;
			flags |= FLAG_HOSTSTOP;
		}
	}

	// 10. Reset + login + Wait in IDLE -> disconnected event (0x99660129).
	stage("10 wait disconnect");
	if(startAdapter())
	{
		if(sendCommand(0x27, 0, 0, 1, out, &n, 0) == 0)
		{
			u32 words[8], wc = 0u;
			if(receiveFromAdapter(words, &wc) && wc == 3u)
			{
				g_res.disc_words[0] = words[0];
				g_res.disc_words[1] = words[1];
				g_res.disc_words[2] = words[2];
				if(words[0] == 0x99660129u && words[1] == 0x0000000Fu &&
				   words[2] == 0x80000000u) flags |= FLAG_WAIT_DISC;
			}
		}
	}

	g_res.trap_count = *(volatile u32*)(SHIM_STATE_ADDR + SHIM_TRAPCOUNT_OFF);

	stage("11 sram");
	if(sramSave()) flags |= FLAG_SRAM;
	g_res.flags = flags;
	if(sramSave()) flags |= FLAG_SRAM; // save final flags too

	iprintf("\x1b[2J");
	iprintf("RFU PROBE v2\n");
	iprintf("flags=%04lX/%04lX\n", (unsigned long)flags, (unsigned long)FLAGS_ALL);
	iprintf("login=%u ver=%u stat=%u cfg=%u\n",
	        (flags & FLAG_LOGIN) ? 1u : 0u, (flags & FLAG_SYSVER) ? 1u : 0u,
	        (flags & FLAG_SYSSTAT) ? 1u : 0u, (flags & FLAG_SYSCFG) ? 1u : 0u);
	iprintf("host=%u acc=%u wait=%u stop=%u\n",
	        (flags & FLAG_HOSTSTART) ? 1u : 0u, (flags & FLAG_HOSTACCEPT) ? 1u : 0u,
	        (flags & FLAG_WAIT_HOST) ? 1u : 0u, (flags & FLAG_HOSTSTOP) ? 1u : 0u);
	iprintf("disc=%u arm=%u sram=%u\n",
	        (flags & FLAG_WAIT_DISC) ? 1u : 0u, (flags & FLAG_ARM_RW) ? 1u : 0u,
	        (flags & FLAG_SRAM) ? 1u : 0u);
	iprintf("ver=%08lX host=%08lX\n",
	        (unsigned long)g_res.sysver_val, (unsigned long)g_res.hoststat_val);
	iprintf("wait=%08lX %08lX\n",
	        (unsigned long)g_res.wait_words[0], (unsigned long)g_res.wait_words[1]);
	iprintf("disc=%08lX %08lX\n",
	        (unsigned long)g_res.disc_words[0], (unsigned long)g_res.disc_words[1]);
	iprintf("err=%08lX/%lu traps=%lu\n",
	        (unsigned long)g_res.err_header, (unsigned long)g_res.err_code,
	        (unsigned long)g_res.trap_count);
	iprintf("tr=%08lX st=%08lX t=%lu\n",
	        (unsigned long)g_res.test_rd, (unsigned long)g_res.state_magic,
	        (unsigned long)g_res.test_traps);
	iprintf("tb=%08lX %lu/%lu\n", (unsigned long)g_res.tbl_magic,
	        (unsigned long)g_res.tbl_thumb, (unsigned long)g_res.tbl_arm);
	iprintf("sc=%04lX sd=%08lX rc=%04lX\n",
	        (unsigned long)g_res.sio_siocnt, (unsigned long)g_res.sio_siodata32,
	        (unsigned long)g_res.sio_rcnt);
	iprintf("DONE");

	while(1) VBlankIntrWait();
	return 0;
}
