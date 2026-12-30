# shim — shim RFU do ARM7 (Wireless Adapter emulado via trap SWI)

Blob de código ARM7 (`arm7tdmi`) colocado na cave da FCRAM (`0x09F00000`) pelo
firmware (`source/arm11/open_agb_firm.c`) quando o ROM tem o descritor
`OAFLRFU1` + tabela de sites. Implementa:

- **Entrada SWI** (`source/shim_entry.s`, ARM em `0x09F00020`):
  - `imm < 0x80`: chamada de BIOS → salta para `0x140` sem tocar regs/LR/SPSR
    (só um par temporário `{r0,r1}` de 8 B na pilha SVC, logo restaurado).
  - `imm >= 0x80`: site de trap; monta o frame na pilha dedicada do shim
    (EWRAM) e chama `shimTrapC(frame, spsr)` (que extrai a classe/original da
    tabela). Layout do frame: `[0..12]=r0..r12`, `[13]=LR do chamador (banco
    do modo chamador)`, `[14]=endereço de retorno do SWI (LR_svc)`. O modo do
    chamador vem do `SPSR_svc`: para SYSTEM/USER lê/restaura o `LR` user com
    `stmdb sp, {lr}^` (sem writeback) + `sub sp, sp, #4` e `ldmia sp,
    {r0-r12, lr}^`; para chamador em **modo IRQ** (ISR do jogo executando SIO
    trapado) troca brevemente para o modo IRQ (CPSR.I já está 1) para
    salvar/restaurar `LR_irq` (`r0-r12` são compartilhados entre SVC e IRQ no
    ARM7TDMI), sem tocar em `LR_usr` nem `LR_svc`. Retorna por `LR_svc`
    (`movs pc, lr`). Um `nop` segue cada LDM/STM com S=1 (restrições do
    ARM7TDMI, ver abaixo). Isso permite instruções ARM trapadas que usam
    `r14`/LR como operando de dados (ex.: `ldr lr, [r4]` com `r4=base SIO`,
    presente em Pokémon FireRed/Emerald) sem escrever fora do frame nem
    confundir LR do chamador com o endereço de retorno, inclusive dentro de
    ISRs em modo IRQ.
    - **ARM7TDMI e S-bit (LDM/STM com `^`)**: o datasheet (DDI 0029E §4.11.4)
      proíbe writeback (`!`) junto com `^` ("Base write-back should not be
      used") e exige um dummy (ex.: `mov r0, r0`) no ciclo seguinte a um LDM
      com `^`, pois a leitura de registrador bancado (SP/LR em SVC/IRQ) nesse
      ciclo pode usar o banco errado. Unicorn/QEMU não modelam nenhuma das
      duas coisas; `shim/tools/check_blob.py` roda no `make` do shim (sobre o
      `objdump -d shim.elf`) e rejeita `!`+`^` ou LDM/STM^ não seguido de NOP.
      `tools/emu/test_arm7tdmi_hazards.py` repete a checagem e monitora os
      traps executados no emulador.
  - A entrada de IRQ (`.Lirq`) tem **caminho rápido em assembly** para IRQs
    comuns (VBlank/Timer/DMA): se `SioState.irqMode == 0`,
    `forwardOnTick == 0`, `RfuState.comstate` não é WAITEVENT(8)/WAITRESP(9) e
    `REG_IF & 0x80 == 0` (sem IRQ serial pendente), restaura `{r0,r1}` e salta
    direto para o dispatcher da BIOS (`0x128`) sem empilhar frame nem chamar
    C. O caminho lento (serial/tick/espera) empilha `r2-r12, lr` (48 B) em
    `sp_irq` (IWRAM, rápido, descendo até `0x03007F68`, acima do limite
    `0x03007F00`), guarda `sp_irq` em `r4`, roda `shimIrqC()` na pilha EWRAM
    (8 B alinhada) e restaura tudo; retorno 0 encaminha para `0x128`, 1 engole
    o tick. O motivo do caminho rápido: `waitVBlanks()` do `LinkWireless`
    amostra `VCOUNT == 160` exato; o handler antigo (C + frame de 56 B na
    EWRAM lenta a cada IRQ comum) podia passar de uma scanline (1232 ciclos)
    no hardware e perder o VBlank todos os frames ao apertar R. O handler C
    também entrega IF7 one-shot e mantém o relógio RFU vivo em IRQs lentas,
    mas **não faz rede em IRQ** (ver modelo RFU abaixo).
- **Modelo SIO virtual** (`source/sio_model.c`):
  - Shadow de `SIODATA32` (0x120), `SIOCNT` (0x128), `SIODATA8` (0x12A),
    `RCNT` (0x134); reads/writes word/half/byte.
  - Lógica de `write_siocnt`/`write_rcnt` compatível com o gpSP `serial.c`
    (reset do RFU via GPIO em `RCNT`, ack SI/SO, transferência master chama
    `rfu_transfer()` e completa imediatamente: limpa start, seta SI bit 2).
  - Emulação das instruções originais trapadas (Thumb e ARM: LDR/STR word,
    LDRH/STRH, LDRB/STRB, LDRSB/LDRSH, offsets imediato/registrador, writeback
    pré/pós, SWP/SWPB). Acessos a registrador usam `regGet`/`regSet`: `r14`
    (LR) mapeia para `frame[13]` (nunca para `frame[14]`/retorno ou além do
    frame); `r13`/`r15` como operando de dados são ignorados (não ocorrem em
    acessos SIO reais).
  - Tempo via leitura de `VCOUNT` (0x04000006) a cada trap: acumula linhas
    (~1232 ciclos) → `rfu_update(cycles)`; detecção de wrap = 1 frame →
    `rfu_frame_update()`.
  - WAITEVENT/WAITRESP (clock invertido / escravidão) entregue por IRQ real:
    `requestGameIrq()` arma um transfer curto do bloco SIO real (IF7) e
    `updateTickState()` arma um tick de ~125 µs enquanto o jogo espera em modo
    slave (sem exigir IME dentro do ISR; exige start bit). O handler de IRQ
    encaminha IF7 ao jogo ou engole o tick e avança o modelo
    (`shim_sio_update_time` + `sioPostAccess`).
- **Modelo RFU** (`source/rfu_model.c`): porte do `rfu.c` do gpSP (GPLv2+),
  sem link_bus/netplay/savestate; login, todos os comandos 0x10..0x3d,
  filas de host/cliente (16 pacotes), broadcasts, eventos de Wait.
  Handshake de conexão: `0x1F CONNECT` procura o host no cache de broadcasts
  (inclusive entrada expirada, que ainda guarda `client_id`/`device_id`) e cai
  para probe broadcast (`dst=0xFFFF`) se não achar; enquanto `0x20 ISCONNECTED`
  responde INPROGRESS, o cliente retransmite `CONNECT_REQ` a cada 0,125 s de
  ticks (`RFU_CONNECT_RETRY_CYCLES`); o host responde `CONNECT_ACK` idempotente
  (mesmo devid/slot) a cada `CONNECT_REQ` duplicado do mesmo `client_id`; o
  cliente aceita ACK/NACK do host de `host_id` ou de qualquer nó após probe
  broadcast. Assim perda de REQ/ACK no IR se recupera sem reiniciar a conexão.
  Rede via `source/rfu_net.c` (`rfu_net_send/poll` sobre `source/gba/link7.c`
  e os comandos `LINK_CMD_RFU_SEND/POLL` do canal KEYCNT; estado em
  `SHIM_NET_STATE_OFFSET=0x1500`, handshake `INFO`, throttle de poll ~2 ms e
  backoff de 0,5 s sem canal). `rfu_process_command()` chama
  `rfu_net_poll_cmd()` no início (ignora o throttle e drena até 16 pacotes da
  fila em trap de modo normal, para comandos como `0x1D` enxergarem broadcasts
  recebidos durante esperas sem acesso a SIO). **Nenhuma operação de rede roda
  em IRQ comum**: `shim_sio_irq_handler()` só atualiza o relógio e o caminho de
  tick chama `sioPostAccess(false)`; `rfu_update()` não chama mais
  `rfu_net_poll()`; `rfu_frame_update()` apenas marca `host.bcast_pending`, e
  o broadcast é enviado por `rfu_flush_deferred()` no próximo trap. O poll
  periódico e os envios só ocorrem em `sioPostAccess(true)` (trap, com throttle
  de ~2 ms) e em `rfu_process_command()`/`rfu_net_poll_cmd()`. `link7Transfer`
  bloqueante em IRQ atrasava `waitVBlanks()` (`VCOUNT == 160` exato) e violava
  o invariante de desempenho do Goal; além disso, traps originados de **modo
  IRQ** (ISRs do jogo, ex. LinkSPI async/SERIAL em `serve()`/`messageLoop`)
  drenam no máximo **1 pacote** por trap (`shim_sio_trap_from_irq()`), para
  não prolongar ISR/handler de interrupção nem estourar `cmdTimeout` do jogo
  (um trap de modo normal continua drenando até 4/16).
- **Diagnóstico do shim** (`include/shim_diag.h`, `LINK_CMD_SHIM_DIAG=0x12`):
  o estado do shim fica em EWRAM (invisível ao ARM11), então o ARM11 anuncia
  `LINK_INFO_FLAG_SHIM_DIAG` no byte 5 da resposta `LINK_CMD_INFO` quando
  `irDebugLog=true`. Só nesse modo o shim envia `ShimDiag` (58 u32 = 232 B,
  cabe em `LINK_MAX_PAYLOAD=255`: último trap/LR/SPSR/imm, contadores
  SIO/RFU/rede/Link7, `comstate`, fila, devids, bloco de handshake com
  `host0NetDevid/host0Ttl/clientReqHost/linkPwrLast/isConnLast/compLast`,
  contadores de 16 bits empacotados `rfuCntA..J` e ring de 16 eventos de 16
  bits `rfuEvPack[8]` sobrevivem a `rfu_reset()` em `RfuDiagState` no offset
  `+0x1700`) a cada ~0,125 s de ticks (contexto de trap) via
  `rfu_net_diag_tick()`. O ARM11 guarda o último snapshot em
  `LinkChannel.diag` e `writeIrDebugLog()` o imprime nas linhas `shim.v=`,
  `shim.rfu`, `shim.hs`, `shim.ev` e `shim.net` do `ir_debug.txt`. Eventos:
  tipo em bits 15..12 (0=CONNECT_CMD(found), 1=REQ_TX, 2=REQ_RX(slot/0xFF),
  3=ACK_TX(slot), 4=ACK_RX(slot), 5=NACK_TX, 6=NACK_RX, 7=CONNECT_RETRY,
  8=ISCONN_DONE(1=fail,2=ok), 9=CONCOMPL(1=ok), 10=LINKPWR(nonzero),
  11=BCAST_RX_NEW, 12=CLIENT_SEND_RX(slot/0xF=inválido), 13=CLIENT_SEND_TX,
  14=HOST_SEND_TX, 15=HOST_SEND_RX(blen)); os primeiros 3 de eventos de dados
  entram no ring, os demais só incrementam contadores. Com `irDebugLog=false`
  (padrão) o flag é 0 e não há custo/tráfego extra.
- **Estado mutável**: tudo em EWRAM, base `0x0203E000` (6 KiB de estado:
  `SioState` em `+0x000`, `RfuState` em `+0x100` até `+0x1500`,
  `RfuNetState` em `+0x1500` até `+0x1700`, `RfuDiagState` em `+0x1700`),
  inicializado preguiçosamente pelo magic `"SHIM"` (re-inicializa se algum
  `RegisterRamReset` limpar a EWRAM). Os 2 KiB seguintes
  (`0x0203F800..0x0203FFFF`, topo `0x02040000`) são a **pilha dedicada do
  shim**: `shim_entry.s` guarda apenas o par `{r0,r1}` (8 B) na pilha de
  exceção corrente (o `.Ltrap` usa mais 4 B para guardar o LR do chamador via
  `stmdb sp, {lr}^` + `sub sp, sp, #4`; total 12 B) e passa `sp` para a pilha do shim antes de
  salvar o resto em `.Ltrap`/`.Lirq`, restaurando `sp_svc`/`sp_irq`
  exatamente ao valor de entrada antes de retornar/encaminhar. Isso é
  essencial porque o dispatcher
  SWI real da BIOS (`0x140`) fica em modo SYSTEM com **16 B ocupados em
  `sp_svc`** (`0x03007FD0..0x03007FDF`) durante `IntrWait`/`VBlankIntrWait`
  (e `Halt`), e o vetor IRQ da BIOS (`0x128`) empilha 24 B em `sp_irq`
  (`0x03007F88..0x03007F9F`) em volta do handler do jogo. Um frame de trap
  de 56 B em `sp_svc` desceria até `0x03007F98` e sobrescreveria `r12`/`lr`
  salvos pelo vetor IRQ da BIOS, corrompendo o retorno da IRQ (era a causa do
  travamento pós-conexão no 3DS real quando o jogo fica em `VBlankIntrWait`
  com a sessão ativa). O blob não tem `.data`/`.bss` (o Makefile falha se
  aparecer algum).
- **Cave**: blob em `0x09F00000` (máx 0x8000 bytes; atual ~17 KiB), tabela
  de sites em `0x09F08000`. O firmware gera **v3 (class-indexed)**: header
  `SITE` version=3, countThumb, countArm; `u16 thumbOrig[128]` em `+0x10` e
  `u32 armOrig[countArm]` em `+0x110`. Cada instrução original única vira uma
  classe codificada no próprio opcode SWI (Thumb `0xDF00|(0x80+class)`, até
  128 classes; ARM `(cond|0x0F000000|0x00800000|class)`); assim não há lookup
  por endereço em runtime e código copiado para IWRAM/EWRAM continua trapando.
  ROMs com >128 classes Thumb usam fallback v2 (tabela por endereço).
- **Descritor no ROM** (probes): `"OAFL"(0x4C46414F) "RFU1"(0x31554652)
  tableAddr countThumb countArm` (little-endian, buscado em palavras pelo
  firmware). O firmware copia o blob e a tabela para a cave, patcheia cada
  site: Thumb `0xDF00 | (0x80+i)` (preserva nada; Thumb não tem cond);
  ARM `(orig & 0xF0000000) | 0x0F000000 | ((0x80+i) << 16)` (preserva cond),
  e instala o hook SWI via PXI (`LGY_setGbaSwiHook`).
- **Tabela v2 (genérica, sem limite de 128/modo)**: `ShimSiteTableHeader
  {magic 'SITE', version=2, countThumb, countArm}` seguido de
  `ShimSiteV2 {addr, origInstr} thumb[countThumb]` e `arm[countArm]`, ambos
  ordenados por endereço. Todos os sites são patcheados com o mesmo SWI:
  Thumb `0xDF80` (`SWI #0x80`), ARM `(cond | 0x0F800000)` (`SWI 0x80` nos
  bits 16-23). O handler calcula o endereço da instrução trapada pelo LR
  (`(LR&~1)-2` Thumb / `LR-4` ARM) e faz busca binária na tabela do modo
  (custo ~log2(N) leituras na FCRAM por trap). O firmware monta essa tabela
  com o scanner C (`source/arm11/scan_sio.c`) quando `wirelessShim=true`
  no `[advanced]` do config.ini; a tabela v1 (índice) continua suportada
  para os probes (`OAFLRFU1`). Guarda atual do caminho genérico: ROM
  padded ≤ 16 MiB (cave em `0x09F00000` precisa ficar fora do ROM), máx
  4096 sites (cave comporta ~126k).

## Virtual link cable (Gen‑3 Pokémon)

- `source/link_cable.c` implementa o porte dos hooks `LinkMain1` do
  GBARunner3 no ARM7 nativo: traps SWI `0x60` (DisableSerial), `0x61`
  (EnableSerial), `0x62` (LinkMain1) e `0x63` (GetMultiplayerId, com tail-call
  para a função RFU do jogo quando `*gWirelessCommType == 1` em Emerald/FRLG).
  O handler retorna ao LR do chamador (`frame[13]`) porque substitui a função
  inteira, não uma instrução.
- Estado separado do RFU: `SHIM_CABLE_STATE_OFFSET=0x1180`
  (`0x0203F180..0x0203F428`, `0x2A8` bytes); `RfuState` tem `0x1078` bytes
  (`0x0203E100..0x0203F178`; `rfu_buf[32]`, filas de 16 peers/pacotes
  preservadas) e a rede/diag continuam em `0x1500`/`0x1700`. A rede compartilha `shim_net_send/poll_cmd`
  e o envelope `CABL` (16–56 B) sobre `LINK_CMD_RFU_SEND/POLL`; o id do nó
  local chega no `LINK_CMD_INFO` (bytes 6–7, `LINK_INFO_FLAG_LOCAL_ID`).
- Testes: `test/test_cable.c` (host, dois processos, layouts transposto e
  linear, perda 1/7) e `tools/emu/test_link_cable.py` (dois GBA virtuais).

## Build e testes

```powershell
# Blob (gera shim.bin + shim_blob.h; também é chamado pelo build do arm11)
wsl -d Ubuntu -u root -- bash /mnt/c/Users/santa/AppData/Local/Temp/opencode/wsl_build_shim.sh
# Testes no host (Linux/WSL): modelo SIO+RFU, entrada de login, comandos,
# Wait/eventos e rede (broadcast/CONNECT) — tudo verde
wsl -d Ubuntu -u root -- bash /mnt/c/Users/santa/open_agb_firm/shim/test/run_host_test.sh
```

## Limitações conhecidas

- Cobertura de instruções trapadas: só loads/stores (sem LDM/STM/DMA acessando
  SIO diretamente). O scanner genérico (`wirelessShim=true`) cobre ARM/Thumb
  com tabela v3 class-indexed e fallback v2; ROM padded ≤ 16 MiB e até 4096
  sites.
- O modelo RFU usa a rede RFU1 (`rfu_net.c`) sobre o canal KEYCNT; os pacotes
  de rede são `12 + plen` bytes (header de 12 + payload real, sem padding).
  Desempenho/temporização do IR físico (colisões, ruído, latência I2C real)
  só podem ser avaliados em dois 3DS reais.
- `rfu_net_poll_cmd()` é chamado no início dos comandos RFU e o poll periódico
  em `sioPostAccess(true)` (somente traps); o handler de IRQ comum só atualiza
  o relógio e adia broadcasts/rede para o próximo trap. Jogos que nunca acessam
  SIO/RFU não geram tráfego de rede (só o probe inicial de INFO, com backoff de
  0,5 s se o canal não responder).
