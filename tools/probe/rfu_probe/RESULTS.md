# Resultados do `rfu_probe` v2 em hardware (Marco 3a — shim RFU no ARM7)

Executado em 2026-12-27 no 3DS via `open_agb_firm` (firmware de 23:39,
133.120 bytes: shim RFU em `shim/` + `setupRfuShim()` no ARM11), ROM
`rfu_probe.gba` (61.088 bytes, 15:05, 6 sites Thumb + 3 ARM).

Tela final (foto enviada pelo usuário):

```
RFU PROBE v2
flags=07FF/07FF
login=1 ver=1 stat=1 cfg=1
host=1 acc=1 wait=1 stop=1
disc=1 arm=1 sram=1
ver=00830117 host=010023D3
wait=99660128 00000F0F
disc=99660129 0000000F
err=996601EE/1 traps=775
tr=11223344 st=4D494853 t=2
tb=45544953 6/3
sc=0000 sd=11223344 rc=0000
DONE
```

Parser (`py -3 tools/probe/read_rfu_sav.py rfu_probe.sav`):

```
rfu_probe v2 - flags=0x07FF/0x07FF - checksum: OK
  [PASS] checksum
  [PASS] GPIO reset + login (10 passos) + HELLO
  [PASS] SYSVER (0x12) = 0x00830117
  [PASS] SYSSTAT (0x13) idle = 0
  [PASS] SYSCFG (0x17)
  [PASS] HOST_START (0x19) + SYSSTAT host
  [PASS] HOST_ACCEPT (0x1a) = 0 clientes
  [PASS] Wait no host (0x27) -> evento 0x99660128/0F0F/80000000
  [PASS] HOST_STOP + HOST_ACCEPT -> erro 0x996601EE/codigo 1
  [PASS] Reset + Wait em IDLE -> evento 0x99660129/0F/80000000
  [PASS] Acessos ARM ao SIODATA32 (arm_helpers.s)
  [PASS] SRAM gravada/lida
```

## Conclusões

- **Trap SWI + tabela de sites em cave na FCRAM validados em hardware**:
  handler ARM em `0x09F00020` (cave `0x09F00000`), tabela `SITE` em
  `0x09F08000`, sites Thumb (6 helpers `sio_helpers.s`) e ARM (3 helpers
  `arm_helpers.s`) patcheados pelo ARM11 (`setupRfuShim`), estado do shim em
  EWRAM (`0x0203E000`, magic `SHIM`), 775 traps executados.
- **Modelo SIO virtual + modelo RFU (porte do gpSP) validados em hardware**
  no fluxo polling (single console): reset GPIO pelo `RCNT`, login de 10
  passos + HELLO, troca para 2 Mbps, comandos SYSVER/SYSSTAT/SYSCFG,
  HOST_START/HOST_ACCEPT/HOST_STOP, resposta de erro (`0x996601EE` + código
  1), eventos de Wait (retransmissão no host `0x99660128` + `0x0F0F` e
  desconectado `0x99660129` + `0x0F`), todos iguais ao gpSP.
- **Decodificação das instruções trapadas validada** em Thumb (ldrh/strh,
  ldr/str word, RMW de SIOCNT/RCNT) e ARM (ldr/str word, ldrh), após corrigir
  o bit I (bit 22) das transferências ARM halfword/signed (`I=1` = imediato,
  `I=0` = registrador).

## LinkRawWireless_demo.gba — caminho genérico (scanner C + tabela v2)

Executado em 2026-12-28 no 3DS via `open_agb_firm` (firmware de 00:15,
141.312 bytes, com `setupRfuShimScanned()` e scanner corrigido para preservar
r4-r11 através de BL/BLX), `LinkRawWireless_demo.gba` (147.808 bytes,
afska/gba-link-connection v8.0.5) com `wirelessShim=true` no `[advanced]`
(`linkChannel=false`).

Tela do demo após pressionar START (`reset wireless adapter`):

```
state = AUTHENTICATED P0

LinkRawWireless_demo
  (v8.0.5)

...
> resetting adapter...
< success :)
```

Conclusões:

- O caminho genérico funciona em uma ROM real de terceiros (282 → 290 sites
  Thumb detectados pelo scanner C, tabela v2 por endereço na cave, sites
  patcheados para SWI `0xDF80`, hook via PXI): `pingAdapter` (GPIO/RCNT),
  login de 10 pacotes, comando HELLO, troca para 2 Mbps e estado
  `AUTHENTICATED`.
- O bug anterior (`received 0xFFFFFFFF` no login) era o scanner limpando
  registradores callee-saved (r4-r7) em chamadas BL, perdendo os acessos de
  RCNT em `pingAdapter`/`activate` no demo (corrigido com
  `regsResetCaller()`).
- Limitações atuais do shim v1 (polling only): ainda sem IRQ7/IF7 real/tick
  (modo async do demo não funciona), sem transporte de rede (peers) e sem
  suporte a ROMs > 16 MiB no caminho genérico (cave em `0x09F00000`).
- Menu do demo (`0x10 Hello`, `0x13 SystemStatus`): falhou na 1ª tentativa
  logo após o reset e funcionou na tentativa seguinte (comportamento
  transitório não reproduzido; observar se retorna).

## Limitações da v1 (próximos passos)

- Sem IRQ7/IF7 real (SIO dummy) nem tick periódico: modo IRQ/assíncrono
  (`transferAsync`, ISR serial) e WAITEVENT com IRQ habilitado ainda não
  funcionam.
- Sem tráfego de rede real: `rfu_net_send()`/`rfu_net_poll()` são stubs;
  filas/funcionamento com peers (canal KEYCNT) ainda não testados.
- Tabela de sites vem pronta (descritor `OAFLRFU1`); falta o scanner genérico
  em C no ARM11 (com dataflow por CFG — o scanner linear atual perde acessos
  SIO em cabeçalhos de loop gerados pelo GCC -O2) e o teste com
  `LinkRawWireless_demo.gba`/jogos.

## IRQ7/IF7 real + tick — modo assíncrono (2026-12-28)

Firmware de 00:37 (141.312 bytes, libn3ds `82f4670`, superprojeto `6e07384`):

- `rfu_probe_clean.gba`: passou (`flags=07FF/07FF`, VBlank encaminhado pelo
  novo `.Lirq` → BIOS 0x128) — regressão OK.
- `LinkRawWireless_demo.gba`: START ok (`state = AUTHENTICATED P0`); menu A
  quase tudo ok; `0x25 (SendDataAndWait)` em modo **async** (10 bytes com
  dados) → **tela branca/travado**.

Causa raiz (corrigida em 28/12 05:59, 141.312 bytes):

- O fluxo async monta o SPI em SLAVE dentro do ISR serial do jogo
  (`receiveResponseOrFinish` → `transferAsync`). O dispatcher do libugba
  (`IRQ_GlobalInterruptHandler`) zera `REG_IME` antes de chamar o handler do
  usuário e só restaura no retorno; `updateTickState()` exigia
  `REG_IME & 1`, então o tick nunca era armado (irqMode ficava 0) e o
  `while (getAsyncState() == WORKING);` do demo girava para sempre.
- `LinkRawWireless::_onSerial()` também ignora IRQs quando `!isSessionActive()`
  (`state` precisa ser `SERVING`/`CONNECTED`): no demo é obrigatório rodar
  `0x19 (StartHost)` antes de qualquer comando async (sem isso trava igual;
  comportamento da lib, não do shim). "Include data? no" é válido (envia só o
  header com a contagem de bytes, sem palavras de payload); não era a causa.
- Correção em `sio_model.c: updateTickState()`: não exige mais IME (o IRQ
  real do tick fica pendente em IF e é entregue quando o ISR retorna e o IME
  é restaurado) e passa a exigir o start bit (`siocnt & 0x80`) — evita tick
  no meio dos acks SO/SI (`reverseAcknowledge`) e faz as palavras seguintes
  em WAITRESP serem entregues pelo one-shot rápido (67 ciclos) em vez do tick
  (125 µs). Teste host novo `testAsyncSlaveTickInsideIsr()` em
  `shim/test/test_host.c` cobre o recebimento slave completo do 0x25 async com
  IME=0 dentro do ISR.
