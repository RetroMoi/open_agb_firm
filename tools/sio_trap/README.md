# tools/sio_trap — scanner de acessos SIO (Marco 1)

Ferramenta em Python que varre uma imagem de ROM GBA (ARMv4T + Thumb-1) e lista
instruções de load/store que acessam os registradores SIO do Wireless Adapter:

- `0x04000120..0x0400012F` — SIODATA32/SIOMULTI0-3/SIOCNT/SIODATA8/SIOMLT_SEND
- `0x04000134..0x0400013F` — RCNT/JOYCNT/JOY_RECV/JOY_TRANS/JOYSTAT

`0x04000130`/`0x04000132` (KEYINPUT/KEYCNT) ficam de fora de propósito.

Esses são os "sites" que, no plano do shim ARM7, serão substituídos por
instruções `SWI` (trap) — o handler SWI emula a instrução original contra o
modelo virtual de SIO (ver `docs/wireless_adapter_estudo.md`).

## Uso

```powershell
py -3 tools/sio_trap/scan_sio.py CAMINHO\ROM.gba
py -3 tools/sio_trap/scan_sio.py CAMINHO\ROM.gba --format json
py -3 tools/sio_trap/scan_sio.py CAMINHO\ROM.gba --arm-only
py -3 tools/sio_trap/scan_sio.py CAMINHO\ROM.gba --thumb-only
py -3 tools/sio_trap/scan_sio.py blob.bin --base 0x08000000
```

Campos da saída (texto ou JSON):

| Campo | Significado |
|---|---|
| `address` | endereço GBA da instrução de acesso |
| `mode` | `arm` ou `thumb` |
| `mnemonic` | `ldr/str/ldrh/strh/ldrb/strb/ldrsb/ldrsh/...` (SWP vira `swp`) |
| `access` | `load` ou `store` |
| `size` | 1, 2 ou 4 bytes |
| `signed` | extensão com sinal (LDRSB/LDRSH) |
| `cond` | condição ARM (0..14; `0xE` = AL/incondicional; Thumb sempre AL) |
| `conditional` | true se for acesso ARM condicional |
| `rd` | registro de dado |
| `base_reg` | registro base |
| `effective_addr` | endereço efetivo calculado (dentro do range SIO) |
| `offset` | deslocamento aplicado sobre a base |
| `writeback` | `pre`, `post` ou `null` |
| `raw_insn` | codificação original (16 bits Thumb / 32 bits ARM) |

## Como funciona

- Faz duas varreduras lineares: uma em palavras (ARM, alinhamento 4) e outra em
  halfwords (Thumb, alinhamento 2), com rastreamento de constantes por registrador
  dentro de blocos básicos.
- Reconhece formação de endereço via: literais PC-relativos (`LDR Rd, [PC, #imm]`),
  `MOV/MVN/ADD/SUB/AND/ORR/EOR/BIC` imediatos, operações com registradores
  conhecidos, `ADD`/`SUB`/shift no índice e writeback pré/pós-indexado.
- Reconhece acessos ARM `LDR/STR/LDRB/STRB` (imediato e registrador com shift),
  `LDRH/STRH/LDRSB/STRSB/LDRSH/STRSH` (imediato e registrador) e SWP/SWPB;
  em Thumb: `LDR/STR/LDRB/STRB/LDRH/STRH/LDRSB/LDSH` imediato e registrador.
- Reseta o estado de constantes em branches incondicionais, `BL`, `BX`, retornos
  (`POP {pc}`, `LDM {...,pc}`), etc. Branches condicionais preservam o fall-through.
- Um acesso só é reportado se o endereço efetivo cair inteiramente dentro de um
  dos ranges SIO.

## Testes

```powershell
py -3 tools/sio_trap/test_scan_sio.py
```

Os testes montam blobs sintéticos com instruções ARM/Thumb codificadas à mão
(sem toolchain ARM) cobrindo: literal + todos os tamanhos, base `0x04000000` +
offset, EXCLUSÃO de KEYINPUT/KEYCNT, `ADD`/`MOV` propagando constantes,
writeback pré/pós, acesso condicional ARM, índice com shift, offsets de
registrador Thumb, reset em branch/BL/BX e limites dos ranges.

Resultado atual: **15 testes, todos passando**.

## Scanner em C (firmware ARM11): `source/arm11/scan_sio.c`

Porte do scanner para C (`include/arm11/scan_sio.h`, `source/arm11/scan_sio.c`,
compilado junto com o firmware ARM11), com uma melhoria sobre o sweep linear
do Python: **estados pendentes de branch** — em branches com alvo para frente,
o estado de constantes dos registradores é guardado e aplicado quando a
varredura linear alcança o alvo (com filtro para não sobrescrever estado
linear válido com estados conflitantes/vindos de dados). Isso recupera acessos
SIO em cabeçalhos de loop / blocos mesclados que o scanner Python perde
(ex.: `ldrh` no header do loop de polling).

Validação no host (WSL):

```powershell
wsl -d Ubuntu -u root -- bash /mnt/c/Users/santa/open_agb_firm/tools/sio_trap/run_scan_all.sh <ROMs...>
```

- `test_pending.py`: blob Thumb sintético (ldr literal → branch sobre código
  morto → `ldrh [r1]`): o Python acha 0 sites, o C acha 1.
- `compare_scan.py`: compara campo a campo com o `scan_sio.py`; o C deve
  conter todos os sites do Python (superconjunto). Resultados atuais (todos
  com `missing=0`):

| ROM | Python | C | extras |
|---|---|---|---|
| rfu_probe.gba | 9 | 9 | 0 |
| LinkCable_basic | 49 | 53 | 4 |
| LinkRawWireless_demo | 260 | 290 | 30 |
| LinkWireless_demo | 824 | 1164 | 340 |
| LinkWireless_prof_code_rom | 461 | 628 | 167 |
| LinkWireless_prof_code_iwram | 868 | 1222 | 354 |
| LinkUniversal_full | 836 | 1140 | 304 |

Otimizações de desempenho (29/12): a tabela de pendências agora é um hash
encadeado (2048 buckets, 1024 nós) em vez de endereçamento aberto com sondagem
linear (que fazia ~72 milhões de iterações de probe no FireRed de 16 MiB e
~88 milhões no Emerald, mesmo com o Bloom); o filtro Bloom é reconstruído a
cada 2048 inserções a partir dos nós vivos (antes saturava e virava falso
positivo em quase toda consulta); o Bloom usa um único multiply (dois índices
de 16 bits); e as varreduras ARM/Thumb leem palavras/halfwords alinhadas
diretamente. No host o FireRed caiu de ~0,30 s para ~0,22 s; no ARM11 a
eliminação dos probes deve dominar (é um loop de 1024 iterações por insert).
A saída mudou em 1–3 sites apenas em regiões de dados interpretados como
código (FireRed/Emerald), mantendo todos os sites RFU reais (ex.: `E594E000`
em FireRed `0x081DFD44` / Emerald `0x082E35D8`); `run_scan_all.sh` continua
com `missing=0` em todas as ROMs de referência. Além disso, o firmware de teste
no hardware estava sendo compilado em modo **debug** (`-fno-inline` +
stack protector do `arm11/Makefile`); para hardware usar build
`NO_DEBUG=1` (release).

Além dos estados pendentes de branch, o scanner C preserva os registradores
**callee-saved (r4-r11)** através de chamadas `BL/BLX` (só limpa r0-r3/r12),
pois o GCC guarda endereços-base de SIO neles antes de chamadas (ex.:
`LinkRawWireless_demo` 0x0800D9DA/D9DE, D9F8/D9FC, DA16/DA1A e DA86/DA8C —
escritas de RCNT no `pingAdapter`/`activate` que o scanner Python perdia e
que faziam o login falhar com 0xFFFFFFFF em hardware).

Os extras foram conferidos por disassembly (ex.: loops de polling em
`LinkRawWireless_demo` 0x080003BE e 0x0800093E; código ARM de
`LinkWireless_demo` 0x080134F4 `ldrh r2,[r3,#0x28]`) — são acessos SIO reais.

> Nota: o caminho genérico (`wirelessShim=true` no `[advanced]` do
> config.ini) já usa o scanner C e a tabela v2 por endereço (busca binária
> por LR na cave, sem limite de 128/modo): o `setupRfuShimScanned()` em
> `source/arm11/open_agb_firm.c` varre o ROM, monta a tabela v2 e patcheia
> todos os sites (Thumb `SWI 0x80` = `0xDF80`; ARM `cond|0x0F800000`).
> Limite atual: ROM padded ≤ 16 MiB (cave em `0x09F00000` livre) e 4096
> sites. O descritor `OAFLRFU1` (tabela v1 por índice) continua funcionando
> para o `rfu_probe`.

## Validação em ROMs reais (homebrew)

Foram baixadas ROMs pré-compiladas de `afska/gba-link-connection` v8.0.5 para
`C:\Users\santa\references\roms\` e o scanner foi rodado nelas (modo ARM+Thumb).
Números após corrigir o alinhamento do `LDR Rd,[PC,#imm]` Thumb (base
`(addr+4)&~3`, achado comparando com `objdump` do `sio_probe`):

| ROM | Sites | ARM | Thumb | Endereços efetivos (contagem) |
|---|---:|---:|---:|---|
| `LinkRawWireless_demo.gba` | 260 | 0 | 260 | `0x128` 192, `0x12A` 22, `0x120` 22, `0x134` 24 |
| `LinkCable_basic.gba` | 49 | 0 | 49 | `0x128` 24, `0x134` 12, `0x12A` 9, `0x120/122/124/126` 1 cada |
| `LinkWireless_demo.gba` | 824 | 49 | 775 | `0x128` 635, `0x12A` 75, `0x120` 74, `0x134` 40 |
| `LinkWireless_prof_code_rom.gba` | 461 | 0 | 461 | `0x128` 344, `0x12A` 46, `0x120` 46, `0x134` 25 |
| `LinkWireless_prof_code_iwram.gba` | 868 | 48 | 820 | `0x128` 672, `0x12A` 78, `0x120` 78, `0x134` 40 |
| `LinkUniversal_full.gba` | 836 | 49 | 787 | `0x128` 611, `0x12A` 82, `0x120` 67, `0x134` 73, `0x122/124/126` 1 cada |
| `sio_probe.gba` (probe local) | 30 | 0 | 30 | `0x128` 17, `0x120` 4, `0x12A` 2, `0x134` 7 |

Sinais positivos: só aparecem registradores que a biblioteca realmente usa
(SIOCNT/SIODATA32/SIODATA8/RCNT/SIOMULTI), com larguras coerentes (word para
SIODATA32, halfword para os demais), instruções ARM válidas e repetidas
(ex.: `LDRH r2,[r3,#0x28]` = `0xE1D322B8`) e a demo de link cable (sem RFU) não
gera falsos positivos de ARM. Muitos sites são esperados por causa de inlining
da biblioteca header-only `gba-link-connection` e da biblioteca `libgba-sprite-engine`.

Ainda falta medir precisão/recall em ROMs comerciais e confirmar que nenhum site
real ficou de fora (ex.: base mantida em registrador callee-saved através de
`BL`).

## Limitações conhecidas (a validar em ROMs reais)

- Varredura linear sem descoberta de código/símbolos: dados/literal pools também
  são decodificados e podem gerar raros falsos positivos (mitigado pelo reset de
  estado em branches e pelo filtro de endereço SIO). Ainda não medido em ROM
  comercial; rodar em homebrew/decomp para calibrar.
- Constantes são rastreadas por bloco básico; um endereço base mantido em
  registrador callee-saved através de chamadas (`BL`) ou em outro bloco após
  branch incondicional não é acompanhado (o reset em `BL`/branch pode gerar
  falsos negativos nesses casos).
- Não cobre acesso via DMA, `LDM/STM` no bloco SIO, ou `SWP` como site de SIO
  (SWP é decodificado, mas não tratado como acesso SIO pelo RFU).
- Registradores SP/LR/PC não são rastreados como constantes.

## Próximos passos

1. Validar/calibrar o scanner em ROMs reais (homebrew com RFU, decompilações
   compiladas ou jogos da lista do adaptador) e medir falsos positivos/negativos.
2. Gerar a tabela de sites no formato do shim (instrução original + descritor) e
   o ROM patchado com `SWI` (Thumb `0xDF80|id`, ARM `0xEF800000|id`), quando o
   handler SWI do ARM7 for definido.
3. Portar o núcleo do scanner para C no firmware (execução no carregamento do ROM
   pelo ARM11).
