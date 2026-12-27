/*---------------------------------------------------------------------------------
 * swi_probe v3 - probe do overlay persistente + vetor SWI via PXI (sem mailbox)
 *
 * O firmware modificado detecta o titulo "SWIPROBE" no header do ROM e, logo
 * apos LGY11_switchMode(), envia IPC_CMD9_SET_GBA_SWI_HOOK ao ARM9 com o
 * endereco fixo 0x0800F000 (swiTrapHandler, secao .swi_trap_fixed). O ARM9
 * escreve a7_vector[2] = ldr pc,[pc,#0x0C] e a7_vector[7] = 0x0800F000.
 *
 * Testes:
 *   1. BIOS SWIs com o hook ativo (encaminhamento para 0x140):
 *      VBlankIntrWait (Thumb), CpuSet (Thumb), CpuFastSet (Thumb) e CpuSet
 *      chamado de codigo ARM (armCpuSet -> SWI 0x0B).
 *   2. SWIs customizados 0x80/0x81 chamados do Thumb e do ARM.
 *
 * Resultado em SRAM (0x0E000000, SwiProbeResult v3, 64 bytes) + resumo na tela.
 *--------------------------------------------------------------------------------- */
#include <gba_console.h>
#include <gba_video.h>
#include <gba_interrupt.h>
#include <gba_systemcalls.h>
#include <gba_timers.h>
#include <stdio.h>
#include <string.h>

__attribute__((used)) static const char kSaveSignature[] = "SRAM_V113";

#define SWI_PROBE_MAGIC   0x50495753u /* "SWIP" little-endian */
#define SWI_PROBE_VERSION 3u

typedef struct
{
	u32 magic;
	u32 version;
	u32 bios_vblank_ticks;
	u32 bios_vblank_ok;
	u32 bios_cpuset_ok;
	u32 bios_cpufast_ok;
	u32 bios_armcpuset_ok;
	u32 t80_in, t80_out;
	u32 t81_in, t81_out;
	u32 a80_in, a80_out;
	u32 a81_in, a81_out;
	u32 checksum;
} SwiProbeResult;

static SwiProbeResult g_res;

extern u32 thumbSwi80(u32 v);
extern u32 thumbSwi81(u32 v);
extern u32 armSwi80(u32 v);
extern u32 armSwi81(u32 v);
extern void armCpuSet(const void *src, void *dst, u32 mode);
extern void swiTrapHandler(void);

/* Descritor procurado pelo firmware (open_agb_firm.c) no ROM carregado:
 * "OAFL" "SWH1" + endereco do handler. O firmware instala esse endereco no
 * vetor SWI via PXI antes do jogo rodar. */
typedef struct
{
	u32 magic0;  // 0x4C46414F "OAFL" little-endian
	u32 magic1;  // 0x31485753 "SWH1" little-endian
	u32 handler; // &swiTrapHandler
} SwiHookDescriptor;

__attribute__((used)) static const SwiHookDescriptor g_swiHookDesc =
{
	0x4C46414Fu,
	0x31485753u,
	(u32)&swiTrapHandler
};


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

static void stage(const char *const text)
{
	iprintf("\x1b[5;0H%-29s", text);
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
	static u32 src[16];
	static u32 dst[16];

	irqInit();
	irqEnable(IRQ_VBLANK);
	consoleDemoInit();
	timerInit();

	memset(&g_res, 0, sizeof(g_res));
	g_res.magic = SWI_PROBE_MAGIC;
	g_res.version = SWI_PROBE_VERSION;

	/* Mantem o descritor (e o swiTrapHandler) no ROM: o linker usa
	 * --gc-sections, entao forca uma referencia real via ponteiro volatil. */
	{
		const SwiHookDescriptor *volatile descRef = &g_swiHookDesc;
		(void)descRef->magic0;
	}

	iprintf("SWI PROBE v3\nrunning...\n");

	/* 1. BIOS SWIs com o hook ativo (devem ser encaminhados para 0x140). */
	stage("1 vblank (thumb)");
	VBlankIntrWait(); /* descarta flag pendente */
	const u32 t0 = timerGet();
	for(u32 i = 0; i < 3; i++) VBlankIntrWait();
	const u32 t1 = timerGet();
	g_res.bios_vblank_ticks = t1 - t0;
	g_res.bios_vblank_ok = (g_res.bios_vblank_ticks > 700000u &&
	                        g_res.bios_vblank_ticks < 980000u) ? 1u : 0u;

	stage("2 cpuset (thumb)");
	for(u32 i = 0; i < 16; i++)
	{
		src[i] = 0x12340000u + i * 0x1111u;
		dst[i] = 0;
	}
	CpuSet((const void*)src, (void*)dst, 16u | (1u<<26));
	u32 ok = 1;
	for(u32 i = 0; i < 16; i++) if(dst[i] != src[i]) ok = 0;
	g_res.bios_cpuset_ok = ok;

	stage("3 cpufast (thumb)");
	for(u32 i = 0; i < 16; i++) dst[i] = 0;
	CpuFastSet((const void*)src, (void*)dst, 16u | (1u<<26));
	ok = 1;
	for(u32 i = 0; i < 16; i++) if(dst[i] != src[i]) ok = 0;
	g_res.bios_cpufast_ok = ok;

	stage("4 cpuset (ARM)");
	for(u32 i = 0; i < 16; i++) dst[i] = 0;
	armCpuSet((const void*)src, (void*)dst, 16u | (1u<<26));
	ok = 1;
	for(u32 i = 0; i < 16; i++) if(dst[i] != src[i]) ok = 0;
	g_res.bios_armcpuset_ok = ok;

	/* 2. SWIs customizados (trap) do Thumb e do ARM. */
	stage("5 swis custom (thumb/arm)");
	g_res.t80_in = 0x1000u;
	g_res.t80_out = thumbSwi80(g_res.t80_in);
	g_res.t81_in = 0x1000u;
	g_res.t81_out = thumbSwi81(g_res.t81_in);
	g_res.a80_in = 0x2000u;
	g_res.a80_out = armSwi80(g_res.a80_in);
	g_res.a81_in = 0x2000u;
	g_res.a81_out = armSwi81(g_res.a81_in);

	const int sramOk = sramSave();

	iprintf("\x1b[2J");
	iprintf("SWI PROBE v3\n");
	iprintf("bios vb=%u cs=%u cf=%u ac=%u\n",
	        (unsigned)g_res.bios_vblank_ok, (unsigned)g_res.bios_cpuset_ok,
	        (unsigned)g_res.bios_cpufast_ok, (unsigned)g_res.bios_armcpuset_ok);
	iprintf("vb ticks=%lu\n", (unsigned long)g_res.bios_vblank_ticks);
	iprintf("t80 %04lX>%04lX t81 %04lX>%04lX\n",
	        (unsigned long)g_res.t80_in, (unsigned long)g_res.t80_out,
	        (unsigned long)g_res.t81_in, (unsigned long)g_res.t81_out);
	iprintf("a80 %04lX>%04lX a81 %04lX>%04lX\n",
	        (unsigned long)g_res.a80_in, (unsigned long)g_res.a80_out,
	        (unsigned long)g_res.a81_in, (unsigned long)g_res.a81_out);
	iprintf("sram=%s DONE\n", sramOk ? "OK" : "FAIL");

	while(1) VBlankIntrWait();
	return 0;
}
