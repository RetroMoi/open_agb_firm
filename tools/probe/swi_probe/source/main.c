/*---------------------------------------------------------------------------------
 * swi_probe - probe de hardware (Marco 2b) para o estudo do Wireless Adapter
 *
 * Testa, com o firmware modificado (branch wireless-adapter):
 *   1. SWIs reais da BIOS (VBlankIntrWait, CpuSet, CpuFastSet) antes do hook.
 *   2. Mailbox ARM9 <-> EWRAM do GBA (0x0203F000 / 0x080FF000): PINGs com
 *      validacao de dados e medicao de latencia (Timer 2+3 32-bit).
 *   3. Overlay persistente + redirecionamento do vetor SWI em runtime:
 *      pede ao ARM9 para instalar swiTrapHandler no vetor SWI.
 *   4. SWIs customizados (0x80/0x81) chamados do Thumb e do ARM, verificando
 *      o imediato e o retorno correto nos dois modos.
 *   5. SWIs reais da BIOS de novo DEPOIS do hook (encaminhamento para 0x140).
 *   6. Limpeza do hook (vetor SWI volta para a BIOS).
 *
 * Resultado em SRAM (0x0E000000, SwiProbeResult) + resumo na tela.
 *--------------------------------------------------------------------------------- */
#include <gba_console.h>
#include <gba_video.h>
#include <gba_interrupt.h>
#include <gba_systemcalls.h>
#include <gba_timers.h>
#include <stdio.h>
#include <string.h>
#include "probe_mb.h"

__attribute__((used)) static const char kSaveSignature[] = "SRAM_V113";

#define SWI_PROBE_MAGIC   0x50495753u /* "SWIP" little-endian */
#define SWI_PROBE_VERSION 2u
#define MB_TIMEOUT_LOOPS  150000u

/* Marcador em IWRAM para o ARM9 ler pela janela 0x080B8000 (probe query). */
#define PROBE_IWRAM_MARKER_GBA (0x03007C00u)
#define PROBE_IWRAM_MARKER_VAL (0xDEADC0DEu)

typedef struct
{
	u32 magic;
	u32 version;
	u32 mb_ready;
	u32 ping_count;
	u32 ping_ok;
	u32 ping_bad;
	u32 ping_cycles_avg;
	u32 ping_cycles_max;
	u32 vblank_before_ticks;
	u32 vblank_before_ok;
	u32 cpuset_before_ok;
	u32 cpufast_before_ok;
	u32 set_status;
	u32 vect_set_0;
	u32 vect_set_1;
	u32 t80_in, t80_out;
	u32 t81_in, t81_out;
	u32 a80_in, a80_out;
	u32 a81_in, a81_out;
	u32 vblank_after_ticks;
	u32 vblank_after_ok;
	u32 cpuset_after_ok;
	u32 cpufast_after_ok;
	u32 clr_status;
	u32 vect_clr_0;
	u32 vect_clr_1;
	u32 hb_first;
	u32 hb_last;
	u32 checksum;
} SwiProbeResult;

static SwiProbeResult g_res;
static ProbeMailbox *const g_mb = (ProbeMailbox*)PROBE_MB_GBA_ADDR;
static u32 g_seq;

extern u32 thumbSwi80(u32 v);
extern u32 thumbSwi81(u32 v);
extern u32 armSwi80(u32 v);
extern u32 armSwi81(u32 v);
extern void swiTrapHandler(void);


static void timerInit(void)
{
	REG_TM2CNT_L = 0;
	REG_TM3CNT_L = 0;
	REG_TM3CNT_H = TIMER_COUNT | TIMER_START;
	REG_TM2CNT_H = TIMER_START; /* prescaler 1: 16.78 MHz */
}

static u32 timerGet(void)
{
	u32 hi, lo;
	do
	{
		hi = REG_TM3CNT_L;
		lo = REG_TM2CNT_L;
	} while(hi != REG_TM3CNT_L);
	return hi<<16 | lo;
}

static u32 mbCall(u32 cmd, u32 a0, u32 a1, u32 a2)
{
	g_mb->cmd  = cmd;
	g_mb->arg0 = a0;
	g_mb->arg1 = a1;
	g_mb->arg2 = a2;
	__asm__ volatile("" ::: "memory");

	const u32 seq = ++g_seq;
	g_mb->reqSeq = seq;
	__asm__ volatile("" ::: "memory");

	for(u32 i = 0; i < MB_TIMEOUT_LOOPS; i++)
	{
		if(g_mb->ackSeq == seq) return g_mb->status;
	}
	return 0xDEAD0001u; /* timeout */
}

/* Mostra a etapa atual na linha 5 da tela (diagnostico de travamentos). */
static void stage(const char *const text)
{
	iprintf("\x1b[5;0H%-29s", text);
}

static void testBiosSwi(u32 *const vblankTicks, u32 *const vblankOk,
                        u32 *const cpusetOk, u32 *const cpufastOk,
                        const int after)
{
	static u32 src[16];
	static u32 dst[16];

	stage(after ? "6 vblank after" : "1 vblank before");
	// A primeira chamada pode retornar imediatamente se a flag do BIOS ja
	// estiver setada; descarta uma chamada antes de medir 3 frames.
	VBlankIntrWait();
	const u32 t0 = timerGet();
	for(u32 i = 0; i < 3; i++) VBlankIntrWait();
	const u32 t1 = timerGet();
	*vblankTicks = t1 - t0;
	/* 3 frames = 3 * 280896 = 842688 ciclos (tolerancia de +-15%). */
	*vblankOk = (*vblankTicks > 700000u && *vblankTicks < 980000u) ? 1u : 0u;

	stage(after ? "7 cpuset after" : "2 cpuset before");
	for(u32 i = 0; i < 16; i++)
	{
		src[i] = 0x12340000u + i * 0x1111u;
		dst[i] = 0;
	}
	CpuSet((const void*)src, (void*)dst, 16u | (1u<<26));
	u32 ok = 1;
	for(u32 i = 0; i < 16; i++) if(dst[i] != src[i]) ok = 0;
	*cpusetOk = ok;

	stage(after ? "8 cpufast after" : "3 cpufast before");
	for(u32 i = 0; i < 16; i++) dst[i] = 0;
	CpuFastSet((const void*)src, (void*)dst, 16u | (1u<<26));
	ok = 1;
	for(u32 i = 0; i < 16; i++) if(dst[i] != src[i]) ok = 0;
	*cpufastOk = ok;
	stage(after ? "9 bios after ok" : "4 bios before ok");
}

static u32 calcChecksum(const SwiProbeResult *const r)
{
	const u32 *p = (const u32*)r;
	const u32 words = (sizeof(SwiProbeResult) - sizeof(u32)) / 4u;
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
	g_res.checksum = calcChecksum(&g_res);
	volatile u8 *const sram = (volatile u8*)0x0E000000;
	const u8 *const src = (const u8*)&g_res;
	for(u32 i = 0; i < sizeof(g_res); i++) sram[i] = src[i];
	for(u32 i = 0; i < sizeof(g_res); i++) if(sram[i] != src[i]) return 0;
	return 1;
}

int main(void)
{
	irqInit();
	irqEnable(IRQ_VBLANK);
	consoleDemoInit();
	timerInit();

	memset(&g_res, 0, sizeof(g_res));
	g_res.magic = SWI_PROBE_MAGIC;
	g_res.version = SWI_PROBE_VERSION;

	iprintf("SWI PROBE v1\nrunning...\n");
	*(volatile u32*)PROBE_IWRAM_MARKER_GBA = PROBE_IWRAM_MARKER_VAL;

	/* 1. BIOS SWIs antes do hook. */
	testBiosSwi(&g_res.vblank_before_ticks, &g_res.vblank_before_ok,
	            &g_res.cpuset_before_ok, &g_res.cpufast_before_ok, 0);

	/* 2. Mailbox ARM9 <-> EWRAM. */
	stage("5 ping mailbox");
	g_mb->magic = PROBE_MB_MAGIC;
	__asm__ volatile("" ::: "memory");
	g_res.hb_first = *(volatile u32*)PROBE_HB_GBA_ADDR;

	u32 ok = 0, bad = 0, total = 0, maxT = 0;
	const u32 pings = 32;
	for(u32 i = 0; i < pings; i++)
	{
		const u32 a0 = 0x1000u + i * 0x101u;
		const u32 t0 = timerGet();
		const u32 st = mbCall(PROBE_CMD_PING, a0, i, ~i);
		const u32 dt = timerGet() - t0;
		const int good = (st == PROBE_STATUS_OK &&
		                  g_mb->res0 == a0 + 1u &&
		                  g_mb->res1 == (a0 ^ 0xA5A5A5A5u) &&
		                  g_mb->res2 == ((i + ~i) & 0xFFFFFFFFu) &&
		                  g_mb->res3 == (~a0 & 0xFFFFFFFFu));
		if(good) ok++; else bad++;
		total += dt;
		if(dt > maxT) maxT = dt;
	}
	g_res.ping_count = pings;
	g_res.ping_ok = ok;
	g_res.ping_bad = bad;
	g_res.ping_cycles_avg = total / pings;
	g_res.ping_cycles_max = maxT;
	g_res.hb_last = *(volatile u32*)PROBE_HB_GBA_ADDR;
	g_res.mb_ready = (bad == 0 && ok == pings) ? 1u : 0u;

	/* 3. Instala hook SWI via ARM9 (se o mailbox respondeu). */
	if(g_res.mb_ready)
	{
		stage("10 set swi");
		g_res.set_status = mbCall(PROBE_CMD_SET_SWI, (u32)&swiTrapHandler, 0, 0);
		g_res.vect_set_0 = g_mb->res0;
		g_res.vect_set_1 = g_mb->res1;

		if(g_res.set_status == PROBE_STATUS_OK && g_res.vect_set_0 == 0xE59FF00Cu)
		{
			/* 4. SWIs customizados (Thumb e ARM). */
			stage("11 swis custom");
			g_res.t80_in = 0x1000u;
			g_res.t80_out = thumbSwi80(g_res.t80_in);
			g_res.t81_in = 0x1000u;
			g_res.t81_out = thumbSwi81(g_res.t81_in);
			g_res.a80_in = 0x2000u;
			g_res.a80_out = armSwi80(g_res.a80_in);
			g_res.a81_in = 0x2000u;
			g_res.a81_out = armSwi81(g_res.a81_in);

			/* 5. BIOS SWIs depois do hook (encaminhamento para 0x140). */
			testBiosSwi(&g_res.vblank_after_ticks, &g_res.vblank_after_ok,
			            &g_res.cpuset_after_ok, &g_res.cpufast_after_ok, 1);

			/* 6. Limpa o hook. */
			stage("12 clr swi");
			g_res.clr_status = mbCall(PROBE_CMD_CLR_SWI, 0, 0, 0);
			g_res.vect_clr_0 = g_mb->res0;
			g_res.vect_clr_1 = g_mb->res1;
		}
	}
	else
	{
		stage("5b mailbox FAIL");
	}

	const int sramOk = sramSave();

	iprintf("\x1b[2J");
	iprintf("SWI PROBE v1\n");
	iprintf("mb=%s ping %u/%u avg=%u\n",
	        g_res.mb_ready ? "OK" : "FAIL",
	        (unsigned)g_res.ping_ok, (unsigned)g_res.ping_bad,
	        (unsigned)g_res.ping_cycles_avg);
	iprintf("bios1 vb=%u cs=%u cf=%u\n",
	        (unsigned)g_res.vblank_before_ok, (unsigned)g_res.cpuset_before_ok,
	        (unsigned)g_res.cpufast_before_ok);
	iprintf("set=%u vec=%08lX\n",
	        (unsigned)g_res.set_status, (unsigned long)g_res.vect_set_0);
	iprintf("t80 %04lX>%04lX t81 %04lX>%04lX\n",
	        (unsigned long)g_res.t80_in, (unsigned long)g_res.t80_out,
	        (unsigned long)g_res.t81_in, (unsigned long)g_res.t81_out);
	iprintf("a80 %04lX>%04lX a81 %04lX>%04lX\n",
	        (unsigned long)g_res.a80_in, (unsigned long)g_res.a80_out,
	        (unsigned long)g_res.a81_in, (unsigned long)g_res.a81_out);
	iprintf("bios2 vb=%u cs=%u cf=%u\n",
	        (unsigned)g_res.vblank_after_ok, (unsigned)g_res.cpuset_after_ok,
	        (unsigned)g_res.cpufast_after_ok);
	iprintf("clr=%u vec=%08lX\n",
	        (unsigned)g_res.clr_status, (unsigned long)g_res.vect_clr_0);
	iprintf("hb %lu>%lu\n", (unsigned long)g_res.hb_first, (unsigned long)g_res.hb_last);
	iprintf("sram=%s DONE\n", sramOk ? "OK" : "FAIL");

	while(1) VBlankIntrWait();
	return 0;
}
