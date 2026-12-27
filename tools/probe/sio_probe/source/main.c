/*---------------------------------------------------------------------------------
 * sio_probe - probe de hardware SIO do modo GBA (3DS legacy / open_agb_firm)
 *
 * Objetivo (Marco 2 do estudo do Wireless Adapter):
 *   - confirmar se o bloco SIO real completa transferencia sem parceiro;
 *   - medir o tempo de busy (ciclos) em 2 MHz e 256 kHz (32 e 8 bits);
 *   - verificar se IF bit 7 (IRQ serial) e setado;
 *   - verificar comportamento de clock externo (deve ficar busy);
 *   - ler de volta RCNT/GPIO e SIOCNT em varios estados;
 *   - testar a sequencia de reset do RFU + primeira palavra de login;
 *   - testar entrega de IRQ serial via handler proprio.
 *
 * Os resultados sao salvos em SRAM (0x0E000000) no formato ProbeResult abaixo e
 * tambem mostrados na tela. O open_agb_firm grava a SRAM em
 * /3ds/open_agb_firm/saves/sio_probe.sav ao sair (game code "SIOS" =>
 * save type SRAM 256k).
 *--------------------------------------------------------------------------------- */
#include <gba_console.h>
#include <gba_video.h>
#include <gba_interrupt.h>
#include <gba_systemcalls.h>
#include <gba_sio.h>
#include <gba_timers.h>
#include <stdio.h>
#include <string.h>

/* Assinatura para o detectSaveType() do open_agb_firm (SRAM 256k). */
__attribute__((used)) static const char kSaveSignature[] = "SRAM_V113";

#define PROBE_MAGIC   0x504F4953u /* "SIOP" little-endian */
#define PROBE_VERSION 1u
#define MAX_TESTS     10
#define MAX_GPIO      12

typedef struct {
    u32 id;
    u32 cfg;                  /* SIOCNT configurado (sem start) */
    u32 tx;
    u32 siocnt_after_start;   /* SIOCNT lido imediatamente apos escrever start */
    u32 polls;                /* iteracoes do loop de espera */
    u32 cycles;               /* delta do Timer 2 (1 ciclo por tick) */
    u32 siocnt_final;         /* SIOCNT apos busy limpar (ou timeout) */
    u32 iflags;               /* REG_IF apos a espera */
    u32 rx32;                 /* REG_SIODATA32 lido apos a espera */
    u32 rx8;                  /* REG_SIODATA8 lido apos a espera */
    u32 extra;                /* timeout: (IF<<16)|SIOCNT apos abortar */
    u32 timeout;              /* 1 se estourou max_polls */
} ProbeTest;

typedef struct {
    u16 wr;
    u16 rd;
    u16 siocnt_rd;
    u16 pad;
} ProbeGpio;

typedef struct {
    u32 magic;
    u32 version;
    u32 test_count;
    ProbeTest tests[MAX_TESTS];
    u32 gpio_count;
    ProbeGpio gpio[MAX_GPIO];
    u32 irq_count;
    u32 irq_if_seen;
    u32 irq_rx;
    u32 irq_cycles;
    u32 multi_siocnt;
    u32 multi_rcnt;
    u32 checksum;
} ProbeResult;

static ProbeResult g_res;
static volatile u32 g_serial_irqs;
static volatile u32 g_serial_if;

static void serialIsr(void) {
    g_serial_irqs++;
    g_serial_if |= REG_IF;
    REG_IF = IRQ_SERIAL;
}

static void tm2_start(void) {
    REG_TM2CNT_H = 0;
    REG_TM2CNT_L = 0;
    REG_TM2CNT_H = TIMER_START;
}

static u16 tm2_now(void) {
    return REG_TM2CNT_L;
}

static ProbeTest *new_test(u32 id, u32 cfg, u32 tx) {
    if (g_res.test_count >= MAX_TESTS) return NULL;
    ProbeTest *t = &g_res.tests[g_res.test_count++];
    memset(t, 0, sizeof(*t));
    t->id = id;
    t->cfg = cfg;
    t->tx = tx;
    return t;
}

static void finish_transfer(ProbeTest *t, u32 max_polls, u16 t0) {
    u32 polls = 0;
    while ((REG_SIOCNT & SIO_START) && polls < max_polls) polls++;
    u16 t1 = tm2_now();

    t->polls = polls;
    t->cycles = (u16)(t1 - t0);
    t->siocnt_final = REG_SIOCNT;
    t->iflags = REG_IF;
    t->rx32 = REG_SIODATA32;
    t->rx8 = REG_SIODATA8;
    t->timeout = (polls >= max_polls) ? 1u : 0u;

    if (t->timeout) {
        REG_SIOCNT = (u16)t->cfg; /* aborta: limpa start */
        t->extra = ((u32)REG_IF << 16) | REG_SIOCNT;
    }

    REG_SIOCNT = 0;
    REG_IF = 0xFFFF;
}

static void run_transfer(u32 id, u32 cfg, u32 tx, int mode8, u32 max_polls) {
    ProbeTest *t = new_test(id, cfg, tx);
    if (!t) return;

    REG_RCNT = R_NORMAL;
    REG_SIOCNT = (u16)cfg;
    REG_IF = 0xFFFF;

    if (mode8) REG_SIODATA8 = (u16)tx;
    else       REG_SIODATA32 = tx;

    tm2_start();
    u16 t0 = tm2_now();
    REG_SIOCNT = (u16)(cfg | SIO_START);
    t->siocnt_after_start = REG_SIOCNT;

    finish_transfer(t, max_polls, t0);
}

static void run_rfu_login_first(void) {
    ProbeTest *t = new_test(6, 0x5003u, 0x7FFF494Eu);
    if (!t) return;

    /* Sequencia de reset do adaptador (GBATEK / LinkRawWireless). */
    REG_RCNT = 0x8000u;
    REG_RCNT = 0x80A0u;
    REG_RCNT = 0x80A2u;
    for (volatile u32 i = 0; i < 2000u; i++) { }
    REG_RCNT = 0x80A0u;
    REG_SIOCNT = 0x5003u;
    REG_RCNT = 0x0000u;

    REG_IF = 0xFFFF;
    REG_SIODATA32 = 0x7FFF494Eu;

    tm2_start();
    u16 t0 = tm2_now();
    REG_SIOCNT = (u16)(0x5003u | SIO_START);
    t->siocnt_after_start = REG_SIOCNT;

    finish_transfer(t, 40000u, t0);
}

static void run_gpio_probe(void) {
    static const u16 seq[] = {
        0x8000u, 0x800Fu, 0x80F0u, 0x80FFu,
        0x80A0u, 0x80A2u, 0x80A0u, 0x8080u, 0x8000u
    };

    REG_RCNT = R_NORMAL;
    REG_SIOCNT = 0;
    REG_IF = 0xFFFF;

    for (u32 i = 0; i < (u32)(sizeof(seq) / sizeof(seq[0])) && g_res.gpio_count < MAX_GPIO; i++) {
        REG_RCNT = seq[i];
        ProbeGpio *g = &g_res.gpio[g_res.gpio_count++];
        g->wr = seq[i];
        g->rd = REG_RCNT;
        g->siocnt_rd = REG_SIOCNT;
        g->pad = 0;
    }

    REG_RCNT = R_NORMAL;
    REG_IF = 0xFFFF;
}

static void run_multi_snapshot(void) {
    REG_RCNT = R_NORMAL;
    REG_SIOCNT = 0;
    REG_SIOCNT = (u16)(SIO_MULTI | SIO_IRQ);
    g_res.multi_siocnt = REG_SIOCNT;
    g_res.multi_rcnt = REG_RCNT;
    REG_SIOCNT = 0;
    REG_IF = 0xFFFF;
}

static void run_irq_test(void) {
    ProbeTest *t = new_test(7, 0x5003u, 0xCAFEBABEu);
    if (!t) return;

    irqSet(IRQ_SERIAL, serialIsr);
    irqEnable(IRQ_SERIAL);

    g_serial_irqs = 0;
    g_serial_if = 0;

    REG_RCNT = R_NORMAL;
    REG_SIOCNT = 0x5003u;
    REG_IF = 0xFFFF;
    REG_SIODATA32 = 0xCAFEBABEu;

    tm2_start();
    u16 t0 = tm2_now();
    REG_SIOCNT = (u16)(0x5003u | SIO_START);
    t->siocnt_after_start = REG_SIOCNT;

    finish_transfer(t, 40000u, t0);

    for (volatile u32 i = 0; i < 500u; i++) { }

    g_res.irq_count = g_serial_irqs;
    g_res.irq_if_seen = g_serial_if;
    g_res.irq_rx = t->rx32;
    g_res.irq_cycles = t->cycles;

    irqDisable(IRQ_SERIAL);
}

static u32 calc_checksum(const ProbeResult *r) {
    const u32 *p = (const u32*)r;
    u32 words = (sizeof(ProbeResult) - sizeof(u32)) / 4u;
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

static void print_summary(int sram_ok) {
    iprintf("\x1b[2J");
    iprintf("SIO PROBE v1\n");
    for (u32 i = 0; i < g_res.test_count; i++) {
        const ProbeTest *t = &g_res.tests[i];
        iprintf("%u c=%04X t=%04X %s\n",
                (unsigned)t->id, (unsigned)t->cfg, (unsigned)t->cycles,
                t->timeout ? "TO" : "OK");
    }
    iprintf("irq n=%u if=%04X\n",
            (unsigned)g_res.irq_count, (unsigned)g_res.irq_if_seen);
    iprintf("gpio=%u sram=%s\n",
            (unsigned)g_res.gpio_count, sram_ok ? "OK" : "FAIL");
    iprintf("DONE - press POWER\n");
}

int main(void) {
    irqInit();
    irqEnable(IRQ_VBLANK);
    consoleDemoInit();

    memset(&g_res, 0, sizeof(g_res));
    g_res.magic = PROBE_MAGIC;
    g_res.version = PROBE_VERSION;

    /* 1: normal 32-bit, 2 MHz, clock interno, IRQ habilitada */
    run_transfer(1, SIO_32BIT | SIO_IRQ | SIO_CLK_INT | SIO_2MHZ_CLK,
                 0x12345678u, 0, 40000u);
    /* 2: normal 32-bit, 256 kHz, clock interno, IRQ habilitada */
    run_transfer(2, SIO_32BIT | SIO_IRQ | SIO_CLK_INT,
                 0xA5A55A5Au, 0, 40000u);
    /* 3: normal 8-bit, 2 MHz, clock interno, IRQ habilitada */
    run_transfer(3, SIO_IRQ | SIO_CLK_INT | SIO_2MHZ_CLK,
                 0x5Au, 1, 40000u);
    /* 4: normal 8-bit, 256 kHz, clock interno, IRQ habilitada */
    run_transfer(4, SIO_IRQ | SIO_CLK_INT,
                 0xA5u, 1, 40000u);
    /* 5: normal 32-bit, clock externo (sem parceiro: deve ficar busy) */
    run_transfer(5, SIO_32BIT | SIO_IRQ,
                 0xDEADBEEFu, 0, 40000u);

    run_gpio_probe();
    run_rfu_login_first();
    run_multi_snapshot();
    run_irq_test();

    int ok = sram_save();
    print_summary(ok);

    while (1) {
        VBlankIntrWait();
    }

    return 0;
}
