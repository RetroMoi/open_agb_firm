# Resultados do `swi_probe` v3 em hardware (hook SWI via PXI + trap SWI)

Executado em 2026-12-27 no 3DS via `open_agb_firm` (firmware de 11:23,
124.928 bytes: overlay persistente + `IPC_CMD9_SET_GBA_SWI_HOOK` +
`findSwiHookHandler()`), ROM `swi_probe.gba` (56.748 bytes, 11:37, corrigido
o encoding ARM dos SWIs).

Tela exibida (foto enviada pelo usuário):

```
SWI PROBE v3
bios vb=1 cs=1 cf=1 ac=1
vb ticks=842725
t80 1000>1100 t81 1000>1200
a80 2000>2100 a81 2000>2200
sram=OK DONE
```

Saída do parser (`py -3 tools/probe/read_swi_sav.py swi_probe.sav`):

```
swi_probe v3 - checksum: OK
  [PASS] checksum
  [PASS] BIOS VBlankIntrWait (Thumb, via hook)
  [PASS] BIOS CpuSet (Thumb, via hook)
  [PASS] BIOS CpuFastSet (Thumb, via hook)
  [PASS] BIOS CpuSet (ARM, via hook)
  [PASS] Thumb SWI 0x80 (r0 += 0x100)
  [PASS] Thumb SWI 0x81 (r0 += 0x200)
  [PASS] ARM SWI 0x80 (r0 += 0x100)
  [PASS] ARM SWI 0x81 (r0 += 0x200)

  VBlankIntrWait: 842725 ticks (3 frames ~ 842688)
  Thumb: 80 1000->1100  81 1000->1200
  ARM:   80 2000->2100  81 2000->2200
```

## Conclusões

- O firmware detecta o descritor `OAFLSWH1` no ROM carregado em FCRAM e
  instala o vetor SWI via PXI direto (ARM11 → ARM9 → `a7_vector`), sem
  mailbox: o handler ARM em `0x08000530` (`swiTrapHandler`) foi executado.
- O handler encaminha corretamente os SWIs da BIOS (`imm < 0x80`) para
  `0x140`, tanto de chamadores Thumb (`VBlankIntrWait`, `CpuSet`,
  `CpuFastSet`) quanto ARM (`CpuSet` via `armCpuSet`), preservando o
  retorno/CPSR do chamador.
- Os SWIs customizados são interceptados nos dois estados:
  `0x80` → `r0 += 0x100`; `0x81` → `r0 += 0x200` (Thumb `1000→1100/1200`,
  ARM `2000→2100/2200`).
- VBlank medido: 842.725 ticks para 3 frames (~842.688 esperado).
- SRAM gravada e lida de volta sem erros (`sram=OK`), save de 32.768 bytes em
  `/3ds/open_agb_firm/saves/swi_probe.sav`.
- **Trap SWI genérico validado em hardware** — base pronta para o shim RFU
  no ARM7 (substituir acessos SIO por SWIs de trap + encaminhar BIOS SWIs).

## Nota (rodada 1, antes da correção)

A primeira ROM (11:22) alternava entre "1 vblank (thumb)" e "4 cpuset (ARM)":
em ARM a ABI do GBA guarda o número do SWI nos bits 16-23 do imediato; os
helpers ARM usavam `swi 0x0B`/`0x80`/`0x81` (bits 0-7), então `swi 0x0B` era
lido pela BIOS como número `0x00` (SoftReset) e reiniciava o ROM. Corrigido
em `swi_handler.s` (`swi 0x0B0000`, `swi 0x800000`, `swi 0x810000`; handler
ARM extrai `(SWI >> 16) & 0xFF`).
