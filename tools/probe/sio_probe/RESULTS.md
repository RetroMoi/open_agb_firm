# Resultados do `sio_probe` em hardware (run 1)

Arquivo analisado: `sio_probe.sav` (checksum FNV-1a OK, `0xD708C13F`).
Executado no 3DS via `open_agb_firm` (sem modificações), ROM `sio_probe.gba`
v1 (devkitARM 16.1.0, libgba, Thumb).

## 1. Testes de transferência

| id | config | timeout | polls | ciclos (hex / dec) | SIOCNT após start | SIOCNT final | IF | rx32 | rx8 | extra |
|---:|---|---:|---:|---|---|---|---|---|---|---|
| 1 | `0x5003` 32-bit 2 MHz int + IRQ | 0 | 7 | `0x0156` / 342 (~20,4 µs) | `0x5087` | `0x5007` | `0x0080` | `0xFFFFFFFF` | `0x0000` | 0 |
| 2 | `0x5001` 32-bit 256 kHz int + IRQ | 0 | 67 | `0x085E` / 2142 (~127,7 µs) | `0x5085` | `0x5005` | `0x0080` | `0xFFFFFFFF` | `0x0000` | 0 |
| 3 | `0x4003` 8-bit 2 MHz int + IRQ | 0 | 1 | `0x00A2` / 162 | `0x4087` | `0x4007` | `0x0080` | `0x00000000` | `0x00FF` | 0 |
| 4 | `0x4001` 8-bit 256 kHz int + IRQ | 0 | 16 | `0x0264` / 612 | `0x4085` | `0x4005` | `0x0080` | `0x00000000` | `0x00FF` | 0 |
| 5 | `0x5000` 32-bit clock **externo** + IRQ | **1** | 40000 | `0x51AB` (wrap 16-bit; ~349k reais) | `0x5084` | `0x5084` | `0x0000` | `0xDEADBEEF` | `0x00FF` | `0x00005004` |
| 6 | `0x5003` reset RFU (RCNT GPIO) + 1ª palavra login `0x7FFF494E` | 0 | 7 | `0x0142` / 322 | `0x5087` | `0x5007` | `0x0080` | `0xFFFFFFFF` | `0x00FF` | 0 |
| 7 | `0x5003` 32-bit 2 MHz + IRQ serial no handler | 0 | 7 | `0x021B` / 539 | `0x5087` | `0x5007` | `0x0000`* | `0xFFFFFFFF` | `0x00FF` | 0 |

\* No teste 7 o IRQ foi entregue ao handler (`irq_count=1`) e o handler/dispatcher
limpou `IF` antes da leitura de polling; por isso `IF=0` no registro do teste.

IRQ serial: `count=1`, `if_seen=0x0000`, `rx=0xFFFFFFFF`, `cycles=539`.

## 2. GPIO / RCNT

| # | RCNT escrito | RCNT lido | SIOCNT lido |
|---:|---|---|---|
| 0 | `0x8000` | `0x800F` | `0x0004` |
| 1 | `0x800F` | `0x800F` | `0x0004` |
| 2 | `0x80F0` | `0x80F0` | `0x0000` |
| 3 | `0x80FF` | `0x80FF` | `0x0004` |
| 4 | `0x80A0` | `0x80A5` | `0x0004` |
| 5 | `0x80A2` | `0x80A7` | `0x0004` |
| 6 | `0x80A0` | `0x80A5` | `0x0004` |
| 7 | `0x8080` | `0x8087` | `0x0004` |
| 8 | `0x8000` | `0x800F` | `0x0004` |

Multi-play snapshot: `SIOCNT=0x600C`, `RCNT=0x000F`.

## 3. Conclusões para o shim ARM7

1. **O SIO real do 3DS completa transferência sem parceiro** (normal 8/32-bit,
   clock interno) e seta `IF.7` (`0x0080`); o bit start limpa sozinho.
   - 32-bit 2 MHz: 342 ciclos (≈20,4 µs, incluso overhead do loop de polling).
   - 32-bit 256 kHz: 2142 ciclos (≈127,7 µs).
   - 8-bit 2 MHz: 162 ciclos; 8-bit 256 kHz: 612 ciclos.
2. **IRQ serial funciona de verdade** (`IE.7`/`IMF` + handler): 1 IRQ entregue no
   teste 7. Usar o SIO real como gerador de timing/IRQ dummy é viável.
3. **Clock externo** (`SIOCNT.0=0`): busy fica preso até timeout; escrever
   `SIOCNT` sem start aborta (start limpa, `IF` continua 0, `rx32` permanece o
   valor transmitido). No shim, para o caso Wait/clock invertido, a
   transferência dummy deve ser forçada para clock interno.
4. **Linhas sem parceiro**: `SI = 1` (pull-up) em normal mode; `rx32=0xFFFFFFFF`
   e `rx8=0xFF` (barramento em alto). Em multi-play logo após configurar:
   `SIOCNT=0x600C` (bit2=1 "child", bit3=1 SD "ready"), `RCNT=0x000F` (pinos
   em alto por pull-up).
5. **GPIO/RCNT**:
   - pinos configurados como entrada leem `1` (pull-ups internos);
   - pinos como saída leem o valor escrito;
   - `SIOCNT.2` reflete o nível do pino SI também em modo GPIO
     (ex.: `0x80F0` todos saída baixo → `SIOCNT=0`; `0x80FF` → `SIOCNT=4`);
   - a sequência de reset do RFU (`0x8000→0x80A0→0x80A2→0x80A0`,
     `SIOCNT=0x5003`, `RCNT=0`) funciona e não deixa o SIO travado.
6. Todos os testes de transferência normal terminam com `SIOCNT.2=1` (SI alto);
   `IF=0x0080`; `sram=OK` e checksum validado.
