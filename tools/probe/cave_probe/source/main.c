/*---------------------------------------------------------------------------------
 * cave_probe - testa se a CPU GBA consegue escrever na "cave" FCRAM da área de
 * ROM (0x09F60000..0x09FFFFFF) quando rodando pelo open_agb_firm.
 *
 * Motivação: o estado+stack do shim RFU hoje ocupam os 8 KiB do topo da EWRAM
 * (0x0203E000..0x0203FFFF), área usada como dados fixos por alguns jogos
 * comerciais (ex.: Digimon Battle Spirit em 0x0203F000, FireRed em 0x0203F177).
 * Se o GBA conseguir escrever na FCRAM mapeada como ROM, o shim pode mover
 * estado/stack para lá e liberar a EWRAM.
 *
 * Resultados: tela do console + struct CaveProbeResult na SRAM (0x0E000000,
 * assinatura "SRAM_V113" => save type SRAM 256k), lido por read_sav.py.
 *--------------------------------------------------------------------------------- */
#include <gba_console.h>
#include <gba_video.h>
#include <gba_interrupt.h>
#include <gba_systemcalls.h>
#include <stdio.h>
#include <string.h>

__attribute__((used)) static const char kSaveSignature[] = "SRAM_V113";

#define PROBE_MAGIC   0x50564143u /* "CAVP" little-endian */
#define PROBE_VERSION 1u
#define NUM_TESTS     4

typedef struct {
    u32 addr;
    u32 orig;
    u32 wr32_1;
    u32 rd32_1;
    u32 rd32_2;   /* after a delay */
    u32 wr16;
    u32 rd16;
    u32 wr8;
    u32 rd8;
    u32 writable; /* 1 if rd32_1 == wr32_1 */
} CaveTest;

typedef struct {
    u32 magic;
    u32 version;
    u32 test_count;
    CaveTest tests[NUM_TESTS];
    u32 sram_ok;
    u32 any_writable;
    u32 checksum;
} CaveProbeResult;

static CaveProbeResult g_res;

static void run_test(u32 idx, u32 addr) {
    CaveTest *t = &g_res.tests[idx];
    volatile u32 *p32 = (volatile u32*)addr;
    volatile u16 *p16 = (volatile u16*)addr;
    volatile u8  *p8  = (volatile u8*)addr;

    t->addr = addr;
    t->orig = *p32;

    t->wr32_1 = 0xA5A55A5Au;
    *p32 = t->wr32_1;
    t->rd32_1 = *p32;
    for (volatile u32 d = 0; d < 20000u; d++) { }
    t->rd32_2 = *p32;

    t->wr16 = 0x5AA5A55Au;
    p16[0] = 0x5AA5u;
    p16[1] = 0xA55Au;
    t->rd16 = (u32)p16[0] | ((u32)p16[1] << 16);

    t->wr8 = 0x12345678u;
    p8[0] = 0x78u; p8[1] = 0x56u; p8[2] = 0x34u; p8[3] = 0x12u;
    t->rd8 = (u32)p8[0] | ((u32)p8[1] << 8) | ((u32)p8[2] << 16) | ((u32)p8[3] << 24);

    t->writable = (t->rd32_1 == t->wr32_1) ? 1u : 0u;
    if (t->writable) g_res.any_writable = 1u;
}

static u32 calc_checksum(const CaveProbeResult *r) {
    const u32 *p = (const u32*)r;
    u32 words = (sizeof(CaveProbeResult) - sizeof(u32)) / 4u;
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

static void print_summary(void) {
    iprintf("\x1b[2J");
    iprintf("CAVE PROBE v1 (FCRAM via GBA)\n");
    for (u32 i = 0; i < g_res.test_count; i++) {
        const CaveTest *t = &g_res.tests[i];
        iprintf("%08lX %s orig=%08lX\n", (unsigned long)t->addr,
                t->writable ? "WR OK" : "RO   ", (unsigned long)t->orig);
        iprintf("  32=%08lX 16=%08lX 8=%08lX\n",
                (unsigned long)t->rd32_2, (unsigned long)t->rd16,
                (unsigned long)t->rd8);
    }
    iprintf("ANY WRITABLE: %s\n", g_res.any_writable ? "YES" : "NO");
    iprintf("SRAM: %s\n", g_res.sram_ok ? "OK" : "FAIL");
    iprintf("DONE - press POWER\n");
}

int main(void) {
    irqInit();
    irqEnable(IRQ_VBLANK);
    consoleDemoInit();

    memset(&g_res, 0, sizeof(g_res));
    g_res.magic = PROBE_MAGIC;
    g_res.version = PROBE_VERSION;

    /* Endereços na cave FCRAM (janela ROM de 32 MiB), acima do blob/tabela do
     * shim (0x09F00000..0x09F48000) e no fim da janela. */
    static const u32 addrs[NUM_TESTS] = {
        0x09F60000u, 0x09F70000u, 0x09F80000u, 0x09FFFF00u
    };
    for (u32 i = 0; i < NUM_TESTS; i++) {
        g_res.test_count = i + 1u;
        run_test(i, addrs[i]);
    }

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
