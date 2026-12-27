# tools/probe/swi_probe — probe de overlay persistente + vetor SWI via PXI (Marco 2c / probe 3)

ROM de teste GBA (devkitARM + libgba) que roda junto com o **firmware
modificado** da branch `wireless-adapter` para validar a instalação do vetor
SWI **via PXI direto (ARM11 → ARM9, sem mailbox)** e o trap de SWI:

1. O firmware varre o ROM carregado (`LGY_ROM_LOC`, FCRAM) procurando o
   descritor `"OAFLSWH1"` (2 words `0x4C46414F`, `0x31485753`) seguido do
   endereço do handler. Se achar, logo após `LGY11_switchMode()` envia
   `IPC_CMD9_SET_GBA_SWI_HOOK` ao ARM9, que escreve:
   - `a7_vector[0] = 0xEA000018` (restaura o vetor de reset da BIOS);
   - `a7_vector[7] = handlerAddr` (slot 0x1C);
   - `a7_vector[2] = 0xE59FF00C` (`ldr pc, [pc, #0x0C]` → slot 0x1C).
2. A ROM v3 (`main.c`) contém o descritor `g_swiHookDesc` + `swiTrapHandler`
   (seção `.text.swi_trap` em ARM, `source/swi_handler.s`), referenciados de
   forma forçada (`volatile`) para não serem descartados pelo
   `--gc-sections`. A ROM é montada em `.text` normal; **não há endereço fixo**
   (o linker coloca o handler em ~`0x080005x0` e o firmware usa o valor do
   descritor).
3. Testes (sequenciais, com resumo na tela e resultado na SRAM):
   - BIOS SWIs com o hook ativo (encaminhamento do handler para `0x140`):
     `VBlankIntrWait` (Thumb, 3 frames), `CpuSet` (Thumb), `CpuFastSet`
     (Thumb), `CpuSet` chamado de código ARM (`armCpuSet`, SWI `0x0B`).
   - SWIs customizados do Thumb e do ARM:
     `0x80` → `r0 += 0x100`; `0x81` → `r0 += 0x200`; demais `>= 0x80` →
     `r0 += 0x1000`.
   - Codificação do número do SWI (ABI ARM/GBA): no Thumb são os bits 0-7 do
     opcode (`swi #0x80` → `0xDF80`); no ARM são os bits **16-23** do imediato
     de 24 bits (`swi 0x800000` → `0xEF800000`). Cuidado: `swi 0x0B` em ARM
     gera `0xEF00000B`, cujo número é `0x00` (SoftReset), não `0x0B`! O
     `swiTrapHandler` extrai o número conforme o estado do chamador (SPSR.T):
     Thumb `(SWI >> 0) & 0xFF`; ARM `(SWI >> 16) & 0xFF`; e os helpers
     `armSwi80/armSwi81/armCpuSet` usam `swi 0x800000/0x810000/0x0B0000`.

Resultado em SRAM (`0x0E000000`, `SwiProbeResult`, 64 bytes, magic `SWIP`
`0x50495753`, version 3, checksum FNV-1a) e resumo na tela; o open_agb_firm
grava em `/3ds/open_agb_firm/saves/swi_probe.sav` (game code `SIOS`, assinatura
`SRAM_V113`, save type SRAM 256k).

## Firmware modificado necessário

O firmware (`open_agb_firm.firm`) desta branch inclui:
- overlay de vetores persistente (`libraries/libn3ds/source/arm9/lgy7_code.s` e
  `lgy9.c`, estilo fork dleicht);
- comando IPC `IPC_CMD9_SET_GBA_SWI_HOOK` (ARM11→ARM9) e `LGY_setGbaSwiHook()`;
- em `source/arm11/open_agb_firm.c`: `findSwiHookHandler()` (varredura do ROM
  por `OAFLSWH1`) e envio do comando após `LGY11_switchMode()`. ROMs sem o
  descritor não são afetados (hook não é instalado).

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
Conferência rápida do descritor na ROM:

```powershell
py -3 -c "import struct;d=open('tools/probe/swi_probe/swi_probe.gba','rb').read();i=d.find(b'OAFLSWH1');print(hex(i), hex(struct.unpack_from('<I',d,i+8)[0]) if i>=0 else 'AUSENTE')"
```

## Como rodar no 3DS

1. Backup do `open_agb_firm.firm` atual no SD.
2. Copie o novo `open_agb_firm.firm` para o mesmo lugar (ex.:
   `/luma/payloads/open_agb_firm.firm`).
3. Copie `swi_probe.gba` para o SD.
4. Inicie o open_agb_firm (o boot normal do GBA deve continuar funcionando,
   com ou sem `directBoot`; `linkChannel` pode ficar `true` ou `false` — o
   probe 3 não depende do canal).
5. Espere a tela mostrar `SWI PROBE v3 ... sram=OK DONE` e confira o resumo:
   `bios vb=1 cs=1 cf=1 ac=1`, `t80 1000>1100`, `t81 1000>1200`,
   `a80 2000>2100`, `a81 2000>2200`.
6. Pressione POWER uma vez para gravar o save.
7. Copie `/3ds/open_agb_firm/saves/swi_probe.sav` e rode:

```powershell
py -3 tools/probe/read_swi_sav.py CAMINHO/swi_probe.sav
```

Se travar/crashar, anote em qual etapa (tela `running...` ou ponto específico)
— o teste é sequencial: BIOS SWIs → SWIs custom Thumb/ARM → gravação SRAM.

## Histórico

- v1/v2 (legado): usavam mailbox ARM9↔EWRAM (descartado; ARM9 não acessa WRAM
  do GBA em modo GBA). Não usar com o firmware atual.
- v3 (atual): hook SWI via PXI direto + descritor `OAFLSWH1`; resultado
  64 bytes (`SwiProbeResult`, version 3).
  - Correção (build de 11:37, 56748 bytes): a primeira versão v3 codificava
    os SWIs ARM como `swi 0x0B`/`swi 0x80`/`swi 0x81`, colocando o número nos
    bits 0-7; a BIOS lê os bits 16-23 em modo ARM, então `swi 0x0B` virava
    SWI `0x00` (SoftReset) e o teste entrava em loop de reboot (tela
    alternando entre "1 vblank (thumb)" e "4 cpuset (ARM)"). Corrigido no
    `swi_handler.s` (`swi 0x0B0000`, `swi 0x800000`, `swi 0x810000` e
    decodificação ARM por `lsr #16`).
