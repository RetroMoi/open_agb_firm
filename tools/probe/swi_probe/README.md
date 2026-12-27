# tools/probe/swi_probe — probe de overlay persistente + vetor SWI + mailbox ARM9↔EWRAM (Marco 2b)

ROM de teste GBA (devkitARM + libgba) que roda junto com o **firmware
modificado** da branch `wireless-adapter` para validar:

1. SWIs reais da BIOS (`VBlankIntrWait`, `CpuSet`, `CpuFastSet`) antes do hook.
2. Mailbox ARM9 ↔ EWRAM do GBA (`0x0203F000` no GBA / `0x080FF000` no ARM9):
   32 PINGs com validação de dados e ciclos (Timer 2+3 32-bit, 16,78 MHz).
3. Overlay persistente + redirecionamento do vetor SWI em runtime:
   `PROBE_CMD_SET_SWI` manda o ARM9 escrever `a7_vector[2] = ldr pc,[pc,#0x0C]`
   e `a7_vector[7] = swiTrapHandler`.
4. SWIs customizados `0x80`/`0x81` chamados do Thumb e do ARM:
   - `0x80` → `r0 += 0x100`; `0x81` → `r0 += 0x200`; demais `>=0x80` → `r0 += 0x1000`.
5. SWIs reais da BIOS **depois** do hook (encaminhamento do handler para `0x140`).
6. `PROBE_CMD_CLR_SWI`: restaura o vetor SWI da BIOS (`0xEA00004C`).

Resultado completo em SRAM (`0x0E000000`, `SwiProbeResult`, 124 bytes, magic
`SWIP`, checksum FNV-1a) e resumo na tela; o open_agb_firm grava em
`/3ds/open_agb_firm/saves/swi_probe.sav` (game code `SIOS`, assinatura
`SRAM_V113`).

## Firmware modificado necessário

O firmware (`open_agb_firm.firm`) desta branch inclui:
- overlay de vetores persistente (`libraries/libn3ds/source/arm9/lgy7_code.s` e
  `lgy9.c`, estilo fork dleicht);
- serviço de mailbox no ARM9 (`source/arm9/main.c`) armado por
  `IPC_CMD9_PROBE_ARM` logo após `LGY11_switchMode()` em
  `source/arm11/open_agb_firm.c`.

**Faça backup do seu `open_agb_firm.firm` atual antes de substituir** (ex.:
`/luma/payloads/open_agb_firm.firm`).

## Como compilar (WSL/devkitARM)

```powershell
# ROM
wsl -d Ubuntu -u root -- bash /mnt/c/Users/santa/open_agb_firm/tools/probe/swi_probe/build_wsl.sh
# Firmware (na raiz do repo)
wsl -d Ubuntu -u root -- bash /mnt/c/Users/santa/AppData/Local/Temp/opencode/wsl_build_oaf.sh
```

Saídas: `tools/probe/swi_probe/swi_probe.gba` e `open_agb_firm.firm` (raiz).

## Como rodar no 3DS

1. Backup do `open_agb_firm.firm` atual no SD.
2. Copie o novo `open_agb_firm.firm` para o mesmo lugar (ex.:
   `/luma/payloads/open_agb_firm.firm`).
3. Copie `swi_probe.gba` para o SD.
4. Inicie o open_agb_firm (o boot normal do GBA deve continuar funcionando,
   com ou sem `directBoot`) e abra `swi_probe.gba`.
5. Espere a tela mostrar `SWI PROBE v1 ... sram=OK DONE`.
6. Pressione POWER uma vez para gravar o save.
7. Copie `/3ds/open_agb_firm/saves/swi_probe.sav` e rode:

```powershell
py -3 tools/probe/read_swi_sav.py CAMINHO/swi_probe.sav
```

Se travar/crashar, anote em qual etapa (tela "running..." ou ponto
específico) — o teste é sequencial: BIOS antes → PINGs → SET_SWI → SWIs
customizados → BIOS depois → CLR_SWI.
