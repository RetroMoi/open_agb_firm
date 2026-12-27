# shim — shim RFU do ARM7 (Wireless Adapter emulado via trap SWI)

Blob de código ARM7 (`arm7tdmi`) colocado na cave da FCRAM (`0x09F00000`) pelo
firmware (`source/arm11/open_agb_firm.c`) quando o ROM tem o descritor
`OAFLRFU1` + tabela de sites. Implementa:

- **Entrada SWI** (`source/shim_entry.s`, ARM em `0x09F00020`):
  - `imm < 0x80`: chamada de BIOS → salta para `0x140` sem tocar regs/LR/SPSR.
  - `imm >= 0x80`: site de trap (`idx = imm & 0x7F`); salva `r0-r12` e chama
    `shimTrapC(imm, frame, spsr)`; restaura e retorna com `movs pc, lr`.
- **Modelo SIO virtual** (`source/sio_model.c`):
  - Shadow de `SIODATA32` (0x120), `SIOCNT` (0x128), `SIODATA8` (0x12A),
    `RCNT` (0x134); reads/writes word/half/byte.
  - Lógica de `write_siocnt`/`write_rcnt` compatível com o gpSP `serial.c`
    (reset do RFU via GPIO em `RCNT`, ack SI/SO, transferência master chama
    `rfu_transfer()` e completa imediatamente: limpa start, seta SI bit 2).
  - Emulação das instruções originais trapadas (Thumb e ARM: LDR/STR word,
    LDRH/STRH, LDRB/STRB, LDRSB/LDRSH, offsets imediato/registrador, writeback
    pré/pós, SWP/SWPB).
  - Tempo via leitura de `VCOUNT` (0x04000006) a cada trap: acumula linhas
    (~1232 ciclos) → `rfu_update(cycles)`; detecção de wrap = 1 frame →
    `rfu_frame_update()`.
  - WAITEVENT/WAITRESP (clock invertido / escravidão) entregue por polling:
    quando o jogo está em modo slave (SIOCNT bit0=0) e arma o bit start, o
    `rfu_update` do trap escreve `SIODATA32` da resposta virtual e limpa o
    start. (IRQ7/IF7 e modo assíncrono por IRQ ainda não implementados.)
- **Modelo RFU** (`source/rfu_model.c`): porte do `rfu.c` do gpSP (GPLv2+),
  sem link_bus/netplay/savestate; login, todos os comandos 0x10..0x3d,
  filas de host/cliente (16 pacotes), broadcasts, eventos de Wait.
  Rede via hooks `rfu_net_send()`/`rfu_net_poll()` (stubs fracos por ora;
  depois canal KEYCNT).
- **Estado mutável**: tudo em EWRAM, base `0x0203E000` (8 KiB; `SioState` em
  `+0x000`, `RfuState` em `+0x100`), inicializado preguiçosamente pelo magic
  `"SHIM"` (re-inicializa se algum `RegisterRamReset` limpar a EWRAM). O blob
  não tem `.data`/`.bss` (o Makefile falha se aparecer algum).
- **Cave**: blob em `0x09F00000` (máx 0x8000 bytes; atual ~8,6 KiB), tabela
  de sites em `0x09F08000` (`ShimSiteTable`: magic `SITE`, version 1,
  countThumb, countArm, thumb[128], arm[128]; cada site = `origInstr, addr`).
- **Descritor no ROM** (probes): `"OAFL"(0x4C46414F) "RFU1"(0x31554652)
  tableAddr countThumb countArm` (little-endian, buscado em palavras pelo
  firmware). O firmware copia o blob e a tabela para a cave, patcheia cada
  site: Thumb `0xDF00 | (0x80+i)` (preserva nada; Thumb não tem cond);
  ARM `(orig & 0xF0000000) | 0x0F000000 | ((0x80+i) << 16)` (preserva cond),
  e instala o hook SWI via PXI (`LGY_setGbaSwiHook`).

## Build e testes

```powershell
# Blob (gera shim.bin + shim_blob.h; também é chamado pelo build do arm11)
wsl -d Ubuntu -u root -- bash /mnt/c/Users/santa/AppData/Local/Temp/opencode/wsl_build_shim.sh
# Testes no host (Linux/WSL): modelo SIO+RFU, entrada de login, comandos,
# Wait/eventos e rede (broadcast/CONNECT) — tudo verde
wsl -d Ubuntu -u root -- bash /mnt/c/Users/santa/open_agb_firm/shim/test/run_host_test.sh
```

## Limitações conhecidas (v1)

- Sem IRQ de SIO real (IF7) e sem tick periódico: jogos/lib que usam
  `transferAsync`/ISR serial ou esperam eventos em Wait com IRQ habilitado
  ainda não funcionam; o alvo atual é o fluxo polling (`LinkRawWireless`
  síncrono / `sendCommand`+`receiveCommandFromAdapter`).
- Modelo RFU sem tráfego de rede real (hooks vazios): works single-console
  (login, comandos, host sem clientes, eventos de timeout/desconexão).
- Tabela de sites gerada offline (descritor `OAFLRFU1`); o scanner C no
  firmware (genérico para qualquer ROM) ainda não foi portado.
- Cobertura de instruções trapadas: só loads/stores (sem LDM/STM/DMA).
