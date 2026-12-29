/*---------------------------------------------------------------------------------
 * perf_probe - probe de desempenho/baseline GBA para o open_agb_firm.
 *
 * Mede, em execução nativa do ARM7:
 *   - frames: 60 VBlankIntrWait com Timer0 (prescaler 1024) -> frame_ticks;
 *   - IRQs: contagem de IRQs de VBlank e Timer3 (~1 kHz) durante esses frames;
 *   - CPU: iterações de loop e ticks do Timer2 durante ~1 frame;
 *   - DMA: cópia imediata de 16 KiB (DMA3, 32 bits) verificada + ticks;
 *   - input: amostragem de KEYINPUT por frame e contagem de mudanças
 *     (a fase mostra "PRESS BUTTONS" e espera até 4 mudanças ou ~2 s);
 *   - SIO: custo de 64 leituras de SIOCNT (com wirelessShim=true viram traps
 *     do shim; sem shim são leituras reais do bloco SIO) medido com Timer2.
 *
 * Resultado: tela do console + struct PerfProbeResult na SRAM (0x0E000000,
 * assinatura "SRAM_V113" => save type SRAM 256k), lido por read_perf_sav.py.
 *--------------------------------------------------------------------------------- */
#include <gba_console.h>
#include <gba_video.h>
#include <gba_interrupt.h>
#include <gba_systemcalls.h>
#include <gba_dma.h>
#include <gba_timers.h>
#include <gba_input.h>
#include <gba_sio.h>
#include <stdio.h>
#include <string.h>

__attribute__((used)) static const char kSaveSignature[] = "SRAM_V113";

#define PERF_MAGIC   0x46524550u /* "PERF" little-endian */
#define PERF_VERSION 1u

typedef struct {
    u32 magic;
    u32 version;

    /* VBlank / Timer3 IRQ / Timer0 (prescaler 1024, 16384 Hz) over 60 frames. */
    u32 frames;
    u32 vblank_irqs;
    u32 timer_irqs;
    u32 frame_ticks;

    /* CPU throughput during ~1 frame (Timer2 prescaler 64, 262144 Hz). */
    u32 cpu_iters;
    u32 cpu_ticks;

    /* DMA3 16 KiB immediate 32-bit copy (Timer2 prescaler 1, 16.78 MHz). */
    u32 dma_words;
    u32 dma_ticks;
    u32 dma_ok;

    /* KEYINPUT sampling (active-low mask) during the input phase. */
    u32 input_polls;
    u32 input_changes;
    u32 input_last;

    /* 64 reads of REG_SIOCNT (Timer2 prescaler 64 -> ticks of 64 cycles). */
    u32 sio_reads;
    u32 sio_ticks;
    u32 sio_sum;
    u32 sio_ok;

    u32 sram_ok;
    u32 checksum;
} PerfProbeResult;

static PerfProbeResult g_res;
static volatile u32 g_vblank_irqs;
static volatile u32 g_timer_irqs;

static void on_vblank(void) {
    g_vblank_irqs++;
    REG_IF = IRQ_VBLANK;
}

static void on_timer3(void) {
    g_timer_irqs++;
    REG_IF = IRQ_TIMER3;
}

static u32 calc_checksum(const PerfProbeResult *r) {
    const u32 *p = (const u32*)r;
    u32 words = (sizeof(PerfProbeResult) - sizeof(u32)) / 4u;
    u32 s = 2166136261u;
    for (u32 i = 0; i < words; i++) {
        s ^= p[i];
        s *= 16777619u;
    }
    return s;
}

static int sram_save(void) {
    g_res.checksum = calc_checksum(&g_res);
    volatile u8 *sram = (volatile u8*)0x0E000000;
    const u8 *src = (const u8*)&g_res;
    for (u32 i = 0; i < sizeof(g_res); i++) sram[i] = src[i];
    for (u32 i = 0; i < sizeof(g_res); i++) {
        if (sram[i] != src[i]) return 0;
    }
    return 1;
}

static void test_frames_and_irqs(void) {
    g_vblank_irqs = 0;
    g_timer_irqs = 0;
    irqSet(IRQ_VBLANK, on_vblank);
    irqSet(IRQ_TIMER3, on_timer3);
    REG_IME = 1;
    irqEnable(IRQ_VBLANK | IRQ_TIMER3);

    /* Timer0: prescaler 1024 (16384 Hz), one 16-bit wrap = 4 s. */
    REG_TM0CNT_H = 0;
    REG_TM0CNT_L = 0;
    REG_TM0CNT_H = TIMER_START | 3u;

    /* Timer3: prescaler 64 (262144 Hz), reload 0xFF00 -> IRQ ~1 kHz. */
    REG_TM3CNT_H = 0;
    REG_TM3CNT_L = 0xFF00u;
    REG_TM3CNT_H = TIMER_START | TIMER_IRQ | 1u;

    for (u32 i = 0; i < 60u; i++)
        VBlankIntrWait();

    REG_TM3CNT_H = 0;
    REG_TM0CNT_H = 0;
    g_res.frames = 60u;
    g_res.vblank_irqs = g_vblank_irqs;
    g_res.timer_irqs = g_timer_irqs;
    g_res.frame_ticks = REG_TM0CNT_L;

    irqDisable(IRQ_VBLANK | IRQ_TIMER3);
    REG_IME = 0;
}

static void test_cpu(void) {
    /* Wait for VCOUNT == 160, leave it, then count iterations until the next
     * VCOUNT == 160 (~1 frame minus one scanline). */
    while (REG_VCOUNT != 160u) { }
    while (REG_VCOUNT == 160u) { }

    REG_TM2CNT_H = 0;
    REG_TM2CNT_L = 0;
    REG_TM2CNT_H = TIMER_START | 1u; /* prescaler 64 */
    volatile u32 iters = 0;
    while (REG_VCOUNT != 160u) {
        iters++;
    }
    REG_TM2CNT_H = 0;
    g_res.cpu_iters = iters;
    g_res.cpu_ticks = REG_TM2CNT_L;
}

static void test_dma(void) {
    const u32 nwords = 4096u; /* 16 KiB */
    volatile u32 *src = (volatile u32*)0x02010000;
    volatile u32 *dst = (volatile u32*)0x02020000;

    for (u32 i = 0; i < nwords; i++)
        src[i] = 0xA5000000u ^ (i * 2654435761u);
    for (u32 i = 0; i < nwords; i++)
        dst[i] = 0;

    REG_TM2CNT_H = 0;
    REG_TM2CNT_L = 0;
    REG_TM2CNT_H = TIMER_START; /* prescaler 1 (16.78 MHz) */
    REG_DMA3CNT = 0;
    REG_DMA3SAD = (u32)src;
    REG_DMA3DAD = (u32)dst;
    REG_DMA3CNT = DMA_ENABLE | DMA32 | nwords;
    u32 ticks = REG_TM2CNT_L;
    REG_TM2CNT_H = 0;

    u32 ok = 1u;
    for (u32 i = 0; i < nwords; i++) {
        if (dst[i] != src[i]) { ok = 0u; break; }
    }
    g_res.dma_words = nwords;
    g_res.dma_ticks = ticks;
    g_res.dma_ok = ok;
}

static void test_input(void) {
    g_res.input_polls = 0;
    g_res.input_changes = 0;
    g_res.input_last = REG_KEYINPUT & 0x3FFu;

    iprintf("\x1b[2J");
    iprintf("PERF PROBE - INPUT\n\n");
    iprintf("Press buttons / D-pad\n");
    iprintf("(up to 4 changes or 2 s)\n");

    REG_IME = 1;
    irqEnable(IRQ_VBLANK);
    u32 last = REG_KEYINPUT & 0x3FFu;
    for (u32 i = 0; i < 120u && g_res.input_changes < 4u; i++) {
        VBlankIntrWait();
        g_res.input_polls++;
        const u32 cur = REG_KEYINPUT & 0x3FFu;
        if (cur != last) {
            g_res.input_changes++;
            last = cur;
            g_res.input_last = cur;
        }
    }
    irqDisable(IRQ_VBLANK);
    REG_IME = 0;
}

static void test_sio(void) {
    /* Warmup: on wirelessShim=true the first trap does the INFO handshake. */
    volatile u32 sum = 0;
    for (u32 i = 0; i < 4u; i++)
        sum += REG_SIOCNT;

    REG_TM2CNT_H = 0;
    REG_TM2CNT_L = 0;
    REG_TM2CNT_H = TIMER_START | 1u; /* prescaler 64 */
    for (u32 i = 0; i < 64u; i++)
        sum += REG_SIOCNT;
    REG_TM2CNT_H = 0;

    g_res.sio_reads = 64u;
    g_res.sio_ticks = REG_TM2CNT_L;
    g_res.sio_sum = sum;
    g_res.sio_ok = 1u;
}

static void print_summary(void) {
    iprintf("\x1b[2J");
    iprintf("PERF PROBE v1\n");
    iprintf("frames=%lu vbIRQ=%lu t3IRQ=%lu\n",
            (unsigned long)g_res.frames, (unsigned long)g_res.vblank_irqs,
            (unsigned long)g_res.timer_irqs);
    iprintf("frameTicks=%lu\n", (unsigned long)g_res.frame_ticks);
    iprintf("cpuIters=%lu cpuTicks=%lu\n",
            (unsigned long)g_res.cpu_iters, (unsigned long)g_res.cpu_ticks);
    iprintf("dmaOk=%lu dmaTicks=%lu\n",
            (unsigned long)g_res.dma_ok, (unsigned long)g_res.dma_ticks);
    iprintf("input: polls=%lu changes=%lu last=%03lX\n",
            (unsigned long)g_res.input_polls, (unsigned long)g_res.input_changes,
            (unsigned long)g_res.input_last);
    iprintf("sio: reads=%lu ticks=%lu sum=%08lX\n",
            (unsigned long)g_res.sio_reads, (unsigned long)g_res.sio_ticks,
            (unsigned long)g_res.sio_sum);
    iprintf("SRAM: %s\n", g_res.sram_ok ? "OK" : "FAIL");
    iprintf("DONE - press POWER\n");
}

int main(void) {
    irqInit();
    consoleDemoInit();
    REG_IME = 0;

    memset(&g_res, 0, sizeof(g_res));
    g_res.magic = PERF_MAGIC;
    g_res.version = PERF_VERSION;

    test_frames_and_irqs();
    test_cpu();
    test_dma();
    test_input();
    test_sio();

    g_res.sram_ok = 1u;
    if (!sram_save()) {
        g_res.sram_ok = 0u;
        sram_save();
    }
    print_summary();

    while (1) {
        VBlankIntrWait();
    }
    return 0;
}
