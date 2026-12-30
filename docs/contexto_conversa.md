# Contexto da conversa (handoff / memória de trabalho)

> **Instrução permanente do usuário:** sempre que o uso de tokens do chat estiver
> próximo do limite, ATUALIZAR este arquivo com o estado mais recente da conversa e
> **LER este arquivo novamente** antes de continuar. Manter o idioma da conversa:
> português (Brasil).

Última atualização: 2026-12-29

---

## 0.0 Decisão de escopo (2026-12-29): transporte Wi‑Fi via AP 2,4 GHz

O usuário considerou o IR inaceitável pela proximidade física (sensores frente
a frente durante toda a sessão) e pediu para **usar a placa wireless do 3DS**,
via **AP 2,4 GHz** (roteador ou hotspot; WPA2‑PSK/AES ou aberto), com
**todos os modelos de 3DS compatíveis** (Old 3DS, 3DS XL, 2DS, New 3DS,
New 3DS XL, New 2DS XL — mesmo Atheros AR6014/AR6014G em SDIO `0x10122000`).

Plano aprovado (W0..W6), detalhado na conversa de 29/12:
- **W0**: abstração de transporte no ARM11 (`rfu_transport`) + backend
  UDP virtual (C portátil RFU1‑sobre‑datagrama, HAL de sockets no host,
  testes no emulador com dois processos/sessões via UDP real; 3 nós).
- **W1**: extrator `tools/wifi/extract_nwm.py` (`.code` descriptografado da
  NWM `00040130/00002D02` → `stubdata/stubcode/database/main_typeN.bin` +
  manifesto) e loader no `open_agb_firm` a partir de
  `/3ds/open_agb_firm/wifi/` (blobs da Nintendo NÃO vão para o repo).
- **W2**: driver AR6014 no `libn3ds` (branch `oaf-wireless-probe`):
  completar SDIO CMD52/CMD53, power/reset, BMI (stub, main, database em
  `0x53FE18`, `HI+0x18`), HTC (control + 4 data services), `WMI_READY`/MAC.
  Primeiro gate que exige hardware (Old 3DS, 3DS XL, New 3DS XL).
- **W3**: WMI scan/conexão WPA2‑PSK (4‑way, PBKDF2/HMAC‑SHA1/AES unwrap +
  `WMI_ADD_CIPHER_KEY`) ou aberto + mini pilha IPv4 (DHCP, ARP, UDP).
- **W4**: integração (core1, boot bring‑up, config `wirelessTransport=ir|wifi`,
  `wifiSsid=`, `wifiPassword=`, `wifiSecurity=wpa2|open`,
  `wifiFirmwareType=auto`, opcional `wifiIp=`/`wifiPort=`; linha `wifi.*` no
  `ir_debug.txt`; IR mantido como fallback). Envelope UDP:
  `[magic/versão, src_node_id, dst_node_id, RFU1 payload]`, porta fixa
  (ex.: 47800), broadcast para `0xFFFF`, unicast por mapa `node_id → IP`
  aprendido dos pacotes recebidos. `rfu_model.c`/`shim/` NÃO mudam.
- **W5**: validação física `LinkWireless_demo` + 30 min + 3 consoles
  (host + 2 clientes) + FireRed/Emerald link battle.
- **W6**: Wi‑Fi como padrão validado, docs/hashes/release.
- Diretrizes: testes virtuais primeiro e ao máximo; código genérico (sem
  casuística de jogo/console); commits/push a cada progresso nas branches
  dedicadas; só chamar o usuário no hardware quando estritamente necessário;
  avisar somente com a demo testável e 100% validada.
- Limitações: Wi‑Fi 2,4 GHz b/g/n, WPA2‑PSK/AES ou aberto (sem WPA3/AES‑GCMP
  enterprise), AP com client isolation desligado; 2DS/New 2DS XL usam o mesmo
  driver/chip mas precisam de validação física nesses modelos; firmware da
  NWM é por console. GPL‑3: não copiar código GPL‑2.0‑only (AuroraOS/ath6kl
  legacy); usar só como referência factual. Libn3ds já tem esqueleto
  `WIFI_init`/`SDIO_init` (`source/arm11/drivers/wifi/{wifi,sdio}.c`).

### Progresso W0 (29/12) — transporte plugável + backend UDP virtual

- `include/arm11/rfu_udp.h` + `source/arm11/rfu_udp.c`: camada portátil
  RFU1‑sobre‑datagrama (envelope 8 B `'O','W',ver=1,len,src16,dst16` LE +
  payload RFU1 até 104 B; HAL com `init/shutdown/send_unicast/send_broadcast/
  recv/nowMs`; tabela de peers `node_id → (ip,port)` com TTL 30 s aprendida
  de todo envelope válido recebido, inclusive broadcasts/overheard; unicast
  para peer desconhecido/expirado/falha cai para broadcast mantendo o dst no
  envelope; descarta eco próprio `src==localId`; contadores de TX/RX/erros).
- `include/arm11/rfu_transport.h` + `source/arm11/rfu_transport.c`: interface
  `RfuTransportOps {init, shutdown, send, poll}` usada pelo `oaf_link.c`
  (core1); `oaf_link.c` agora encapsula o IR atual como backend
  (`g_irTransportOps`), mantendo comportamento idêntico; Wi‑Fi entrará como
  outro backend sem tocar no `LinkRfu`/`LinkChannel`/shim.
- Testes host (`tools/wifi/test_rfu_udp.c`, `tools/wifi/run_tests.sh`): gcc
  `-std=c99 -Wall -Wextra -Werror`; valida encode/decode, wrapper
  `RfuTransport`, e 3 nós em sockets UDP POSIX reais (127.0.0.10..12:47800):
  broadcast/loopback, aprendizado de endereço, unicast, fallback para peer
  desconhecido, descarte de destino alheio, datagramas malformados, validação
  de envio. Resultado: `all wifi UDP transport host tests passed`.
- Emulador (`tools/emu/oaf_link_sim.c` + `virtual_link.py` +
  `tools/emu/test_udp_wireless.py`, incluído no `run_tests.sh`): transporte
  `transport='udp'` usa o `rfu_udp.c` real sobre um meio datagrama in‑process
  (LAN simulada: broadcast alcança todos incluindo o emissor; entrega
  imediata; fila RX 32 por nó; stats `udp_stats()` expostas). Testes
  `udp_wireless_pair` (demo completa + mensagens + ACKs + 30 frames) e
  `udp_wireless_three_nodes` (host + 2 clientes, 3 total, mensagens dos dois
  clientes e broadcast do host): ambos PASS; unicast/broadcast/eco próprio
  contabilizados, zero erros/frames maus/fila cheia.
- Firmware release rebuildado: 158.208 bytes, SHA‑256
  `32B58385209D01A9F2A9CF0F5930E3B28C7C2D1FCBBB3044C4971C39D91F5BB3`;
  `shim/shim.bin` inalterado (17.312 bytes, `A1A7B5…`), embutido em
  `0x1FBFC` (corpo idêntico). Suíte completa do emulador verde (`EXIT=0`):
  test_demo 6/6, test_wireless 5/5, linkwireless 2/2, linkwireless_ir 1/1,
  **udp_wireless_pair + udp_wireless_three_nodes 2/2** (21,6 s + 40,2 s;
  host tx 70/unicast 67/broadcast 3/rx_own 3; 3 nós host+2 clientes com
  `Player #0 (3 total)`), shim_diag 1/1, perf_probe 2/2, hazards, irq_trap_lr.

### Progresso W1 (29/12) — extrator NWM + loader de firmware Wi‑Fi

- `tools/wifi/extract_nwm.py`: extrai os blobs Xtensa de um `.code` da NWM
  descriptografado parseando o **large pool** documentado pelo GBATEK, nos
  dois layouts conhecidos (`newer`: `0x524C00` em pool+0x14 / `0x3ED` em +4 /
  DB dst `0x53FE18` / stubcode dst `0x527000`; `older`: `0x524C00` em
  pool+0x18 / `0x3ED` em +0x48 / constantes em +0x0C/+0x18). Pares
  (end,start) → offset no arquivo = endereço − 0x10000; valida tamanhos
  exatos de `stubdata` (0x38), `stubcode` (0x316), `database` (0x1E8) e faixa
  dos `main_type1/4/5` (>=0x400). Gera `stubdata.bin`, `stubcode.bin`,
  `database.bin`, `main_typeN.bin` (presentes) + `manifest.txt` (hashes,
  layout, offset do pool) em `--out`.
- `tools/wifi/test_extract_nwm.py`: imagens sintéticas com ambos os layouts;
  compara cada blob byte a byte + manifesto + rejeição de arquivo inválido.
  PASS (`all NWM extractor tests passed`).
- `include/arm11/wifi_fw.h` + `source/arm11/wifi_fw.c`: loader (FatFs) de
  `sdmc:/3ds/open_agb_firm/wifi/{stubdata,stubcode,database,main_type1/4/5}.bin`
  para buffers de heap (`WifiFw`); valida tamanhos (stubs/database exatos;
  main 0x400..0x20000), libera tudo em erro com mensagem; `main_type4.bin` é
  **obrigatório** (o patch BDIFF do database da NWM é relocável só para a
  imagem type4; type1+esse database morre logo após `BMI_DONE`, conforme
  GBATEK/3dbrew/AuroraOS); `wifiFwGetMain(0)` = type4. Ainda não chamado no
  boot (entra no W4 quando `wirelessTransport=wifi` existir); compila no
  release do ARM11 sem warnings.
- Documentação de uso para o usuário: `tools/wifi/README.md` (dump do NWM
  normal `00040130/00002D02` .code via GodMode9 → `extract_nwm.py` → copiar
  `.bin` para `sdc:/3ds/open_agb_firm/wifi/`; blobs Nintendo NÃO vão para o
  repositório). Testes host: `bash tools/wifi/run_tests.sh` roda extrator +
  `test_rfu_udp.c` (PASS).

### Progresso W2 (29/12) — núcleo AR6014 no libn3ds + teste com chip virtual

- `libraries/libn3ds` (branch `oaf-wireless-probe`, commit `e17e140`):
  - `include/arm11/drivers/wifi/wifi_bus.h`: abstração SDIO (cmd52 R/W,
    cmd53 R/W byte/bloco, delayMs, nowMs).
  - `ar6014.h` + `ar6014_bmi.c`: motor BMI independente de hardware
    (target info, `BMI_WRITE_MEMORY`/`EXECUTE`/`LZ_STREAM_START`/`LZ_DATA`,
    `BMI_DONE`; stub em 0x524C00/0x527000 + execute no espelho, main type4 via
    LZ em 0x524C00, stubdata reescrito, database em 0x53FE18, `HI+0x18`,
    `HI+0x6C=0x80`, `HI+0x74=0x63`, desabilita ints antes do DONE).
  - `ar6014_htc.c`: HTC framing 6 B + padding 128, escrita estilos BYTE/BLOCK/
    CMD52 (fallback no connect de serviço), leitura por RX lookahead/FIFO,
    trailer de créditos (`HTC_REC_CREDIT`), `CONNECT_SERVICE` p/ WMI control
    (0x100) + 4 data services (0x101..0x104, flags 0x0005), `SETUP_COMPLETE`,
    espera `WMI_READY` (MAC/fwVersion, créditos). `ar6014WmiStart()` cobre
    HTC_READY→WMI_READY.
  - `sdio.c` (reescrito): host SDIO polled PIO no TMIO controller 2
    (`0x10122000`), 1-bit a 523 kHz (divisor 0x20), init estilo bare-metal
    verificado (soft reset, IRM=máscara total, OPT 0x40E9|1-bit, DATA16 FIFO
    16-bit), CMD5/CMD3/CMD7, enable func1 (CCCR 0x02/0x03), FBR 128 B
    (0x110/0x111), CCCR 0x04=0x03, CMD52/CMD53 byte/bloco por FIFO 16-bit com
    timeouts e recuperação; `wifi.c`: `WIFI_init()` (CFG11_WIFICNT bit0,
    GPIO_WIFI_IFACE_SEL=0, pulso de reset 100/400 ms, SDIO init, LED),
    `WIFI_getBus()`. Ainda NÃO chamado pelo boot/transporte (entra no W4);
    compila no firmware release ARM11 sem warnings; `arm11/Makefile` ganhou
    `-mno-unaligned-access` (ARM11 roda com SCTLR.U=0; evita halfword stores
    desalinhados gerados pelo GCC em estruturas de protocolo).
- Host test `tools/wifi/test_ar6014_boot.c`: chip AR6014 virtual atrás do
  `WifiBus` (FIFO RX/TX, BMI, HTC_READY, respostas de connect, WMI_READY,
  memória do target); valida boot completo + `ar6014WmiStart()` (versão BMI
  0x2300006F/type 2, patches em HI/DB, stubcode, LZ, MAC/fwVersion, 4 data
  services, 6 frames HTC TX, estilo BYTE) e timeout de WMI_READY
  (`lastError=23`). PASS (`all AR6014 boot/HTC host tests passed`), junto com
  extrator e `test_rfu_udp` em `tools/wifi/run_tests.sh`.
- **Gate físico W2 ainda pendente** (precisa do usuário, mas será agrupado
  com o W3/W4 num único teste de firmware quando o caminho virtual estiver
  completo): confirmar enumeração SDIO, upload BMI e `WMI_READY` no Old 3DS,
  3DS XL e New 3DS XL.

### Progresso W3 (29/12) — WMI/dados, WPA2-PSK, IPv4 mínima e estação AR6014

- `libraries/libn3ds` (branch `oaf-wireless-probe`, commit `679fdf7`) e
  superprojeto (`1ca17a5`, testes host):
  - `ar6014_wmi.c`: envio WMI com créditos (`ar6014WmiSend`, flags
    NEED_CREDITS quando restam <=2), poll/dispatch HTC (`ar6014WmiPoll`,
    `ar6014HtcDispatch`) para eventos WMI (ep controle, u16 id LE) e dados
    802.3 LLC/SNAP com prefixo NWM de 2 B convertidos para Ethernet II;
    `ar6014DataSend` (Ethernet II → prefixo NWM 00 00 + 802.3 + LLC/SNAP, BE).
    O TX HTC usa buffer estático próprio (RX fica em `htcRxBuf`).
  - `wifi_crypto.c`: SHA-1/HMAC-SHA-1/PBKDF2-HMAC-SHA1/PRF-384/AES-128
    (bloco)/RFC 3394 wrap/unwrap. `test_crypto.c` PASS (vetores FIPS/RFC2202/
    WPA, PRF conferido em Python; bug de shift UB no wrap corrigido).
  - `wifi_net.c`: cliente DHCP (DISCOVER/OFFER/REQUEST/ACK, broadcast flag,
    5 tentativas/2 s, timeout), ARP (cache 8/TTL 120 s, request 1 s, reply a
    pedidos para nosso IP, aprendizado por IP de entrada), IPv4+UDP TX/RX com
    checksums, `wifiNetUdpSend`/`Broadcast`, callback de payload UDP, stats.
    `test_wifi_net.c` PASS.
  - `wifi_wpa.c`: lado suplicante WPA2-PSK (EAPOL-Key descritor RSN v2,
    HMAC-SHA1-128): M1→PTK via PRF-384 (endereços/nonces ordenados por
    min/max) e M2 com RSN IE (variantes caps 0x0000/0x000C/omitida); M3 com
    verificação de MIC (cópia com MIC zerado), ANonce igual ao M1, unwrap
    AES da GTK (KDE 0xDD 00-0F-AC 01) e M4; `wifiWpaBuildAddKey` gera os
    45 B do `WMI_ADD_CIPHER_KEY` (pairwise/group, keyop=3). `test_wpa.c` PASS
    (vetores Python independentes, MIC inválido, senha errada após 3 M1s).
  - `wifi_station.c`: máquina de estados bloqueante no bring-up: scan 13
    canais (SET_POWER_MODE, SET_PROBED_SSID, SET_SCAN_PARAMS,
    SET_CHANNEL_PARAMS, SET_BSS_FILTER ALL, START_SCAN; BSSINFO parse de
    SSID/caps/privacidade/RSN CCMP+PSK+grupo TKIP/CCMP; drain/fallback p/ 16
    BSS), seleção pelo SSID+RSSI, connect aberto ou WPA2 com BSSID/canal
    fixos, EAPOL 4 vias, instalação das chaves (pausa 100 ms antes), DHCP;
    depois `wifiStationService` bombeia RX, e `wifiStationUdpSend/Broadcast`
    expõem a rede. `test_station.c` PASS com chip+AP virtuais para rede aberta
    e WPA2 (M2/M3/M4, PTK/GTK conferidos, DHCP, UDP RX/unicast/broadcast).
  - Arquivos de teste: `tools/wifi/test_crypto.c`, `test_wifi_net.c`,
    `test_wpa.c`, `test_station.c`; `run_tests.sh` roda todos.

### Progresso W4 (29/12) — integração no firmware + HAL Wi-Fi↔RFU/UDP

- `source/arm11/wifi_rfu.c` + `include/arm11/wifi_rfu.h` (portátil): fila RX
  de 16 datagramas UDP (`WIFI_RFU_RX_QUEUE`, overflow conta `rxDropped`),
  HAL `RfuUdpHwOps` sobre `WifiStation` (recv/nowMs/send unicast/broadcast),
  `wifiRfuPoll` chama `wifiStationService(nowMs)` e `rfuUdpPoll`; shutdown
  desliga callback da estação. `tools/wifi/test_wifi_rfu.c` PASS com duas
  estações simuladas (broadcast/fallback/unicast/eco/fila cheia).
- `source/arm11/oaf_wifi.c` + `include/arm11/oaf_wifi.h`:
  - `OAF_wifiPrepare()` roda no **core 0** depois de `LGY_prepareGbaMode` e
    antes de `OAF_linkInit`/core1 (evita travar o canal KEYCNT do GBA durante
    upload/scan/associação): valida config (`wifiSsid` 1..32; senha 8..63 se
    WPA2; `wifiSecurity=open` força senha vazia), carrega blobs via
    `wifiFwLoad`, `WIFI_init`, `ar6014Init/SetFirmware`, `ar6014Boot`
    (libera heap dos blobs em seguida), `ar6014WmiStart`, `wifiStationConnect`
    (porta 47800, callback UDP associado só no transporte), e por fim
    `wifiSdioFastClock()`. Em falha: `WIFI_deinit`, estágio/erro textual em
    `g_error`/`OafWifiDiag` (estágios 1 config, 2 fw, 3 init, 4 boot, 5 WMI,
    6 estação).
  - Backend `RfuTransportOps` (`OAF_wifiTransportOps`): init liga timer
    privado do core 1 (prescaler 134 → ~1 MHz, 1000 ticks/ms, extensão de
    wrap em 32 bits) para `nowMs`, chama `wifiRfuInit`; send → `wifiRfuSend`;
    poll → `wifiRfuPoll`; shutdown → `wifiRfuShutdown`; `OAF_wifiShutdown`
    desliga o Wi-Fi no fim do core 1.
  - `OAF_wifiGetDiag`: snapshots de AR6014 (stage/erro/busErrors/fw/credits),
    estação (stage/erro/eventos/bss/link/WPA m1/m3/mic/gtk), rede (IP/mask/gw/
    MAC/tx/rx/dhcp/arp), RFU/UDP (tx unicast/broadcast/fallback/erros/rx/own/
    bad/qdrop/polls) e SDIO (divisor/erros/timeouts).
- `include/arm11/config.h` + `source/arm11/config.c`: `[advanced]`
  `wirelessTransport=ir|wifi` (padrão ir), `wifiSsid`, `wifiPassword`,
  `wifiSecurity=auto|open|wpa2`, `wifiFirmwareType=auto|1|4|5`; parser
  `copyConfigString` com NUL garantido; defaults no `DEFAULT_CONFIG`.
- `source/arm11/oaf_link.c`/`.h`: escolhe backend Wi-Fi quando
  `wirelessShim && wirelessTransport=wifi && OAF_wifiIsPrepared()`; se
  `rfuTransportInit` falhar no Wi-Fi, refaz com `g_irTransportOps` (fallback
  IR automático). `g_oafActiveWifi` indica backend ativo no diag; shutdown do
  Wi-Fi ao sair do loop do core 1.
- `source/arm11/open_agb_firm.c`: chama `OAF_wifiPrepare()` no boot quando
  configurado; `boot_debug.txt` ganhou linha `wifi ...` (prepared/active/
  errorStage/erro/fwMainSize/ar.st/arErr/busErr/st/stErr/ip/sdclk/erros);
  `ir_debug.txt` (buffer 2048) ganhou linhas `wifi transport`, `wifi.st`,
  `wifi.net`, `wifi.udp`.
- `libraries/libn3ds`:
  - `ar6014_htc.c`: `ar6014HtcRecv(timeout < tick)` não dorme mais 10 ms em
    poll não-bloqueante (`wifiStationService` chama `ar6014WmiPoll(0)` no
    loop ocioso do core 1).
  - `sdio.c`/`sdio.h`: `wifiSdioFastClock()` testa divisores 0x01/0x02/0x04/
    0x08 (16,8..2,1 MHz) comparando CCCR revision/bus interface/card
    capability/FBR1 (0x00/0x07/0x08/0x110/0x111) com o clock lento (523 kHz),
    espera 10 ms por troca; erro/timeout de comando ou erro de dados volta
    para 0x20 (523 kHz). `WifiSdioStats.clockDiv` expõe o divisor. Chamado ao
    fim de `OAF_wifiPrepare` (boot/join ficam em 523 kHz).
- **Endurecimento para hardware (revisão factual na referência AR6014/WMI,
  sem copiar código GPL-2.0)**:
  - `ar6014_wmi.c`: RX de dados aceita 802.3+LLC/SNAP **e** Ethernet II já
    pronto; eventos grandes em endpoint de dados só são aceitos com id
    `0x1001..0x103F` e info bits 7:6 = 2.
  - `ar6014_htc.c`: limpa bits latentes de `HIF_ERROR_INT_STATUS` antes do
    HTC_READY; leitura de frame HTC usa CMD52 byte a byte quando o barramento
    está em 523 kHz (`WifiBus.slowClock`, caminho de boot/join) e CMD53 em
    bloco no clock rápido; `ar6014HtcRecv(0)` não dorme.
  - `sdio.c`: `wifiSdioFastClock()` com escada 0x01/0x02/0x04/0x08 (16,8 a
    2,1 MHz), verificação da assinatura CCCR (0x00/0x07/0x08/0x110/0x111)
    contra 523 kHz, 10 ms de settle; qualquer erro/timeout de comando ou erro
    de dados cai para 523 kHz (`clockDiv` no diag). Chamado depois do join;
    boot/associação ficam em 523 kHz.
  - `wifi_station.c`: scan 13 canais com timeout 15 s e fallback automático
    para 11 canais (US) em CMDERROR/recusa/silêncio (também aceita resultados
    parciais se SCAN_COMPLETE sumir); RSN IE: pairwise omitido = CCMP, grupo
    omitido = CCMP; `WMI_CONNECT` tenta 2× fixado (canal+BSSID+flag 0x08) e
    1× sem fixar, com `WMI_DISCONNECT` entre tentativas; WPA2 tenta até 3
    associações com variantes de RSN IE 0/1/2 (nonce novo por tentativa),
    timeout de handshake 8 s; instalação de chave com retry; grupo TKIP com
    troca das metades de MIC (`wifiWpaBuildAddKey`).
  - `wifi_wpa.c`: M4 passa a ecoar o replay counter do M3 (o AP incrementa
    1→2); teste WPA atualizado com vetor Python independente para replay 2 e
    para a troca TKIP.
  - `wifi_net.c`: aceita OFFER/ACK DHCP unicast para o `yiaddr` antes de o
    cliente ter IP (flag broadcast ignorado pelo servidor), além de broadcast.
    Teste novo em `test_wifi_net.c`.
  - `wifi_fw.c`: `wifiFwLoad(fw, requestedType, ...)` carrega sempre
    `main_type4.bin` (obrigatório) e só carrega `main_type1/5.bin` se pedido
    (`wifiFirmwareType=1|5`), reduzindo o pico de heap no boot (~42 KB em vez
    de ~127 KB com os 3 mains).
- **Ambiente virtual W4 (transporte Wi-Fi de ponta a ponta no emulador)**:
  `tools/emu/oaf_link_sim.c` ganhou o modo `transport='wifi'`: `SimLink`
  passa a carregar `WifiStation`/`WifiRfu`/`RfuTransport` reais; o backend é
  `rfu_transport.c` + `wifi_rfu.c` + `rfu_udp.c` (código ARM11 real) sobre
  uma `WifiStation` stub que roteia datagramas numa LAN virtual em processo
  (IPs 127.0.0.1..8, porta 47800; broadcast alcança todos inclusive o emissor;
  unicast por IP; `simInitWifi`/`simWifiStats`/`VirtualWifiMedium`/
  `VirtualLinkNode(transport='wifi')`/`wifi_stats()`). Novo
  `tools/emu/test_wifi_wireless.py` (no `tools/emu/run_tests.sh`) roda a demo
  `LinkWireless_demo` real com 2 e 3 consoles sobre esse caminho:
  `wifi_wireless_pair` PASS (20,35 s; host tx 70/unicast 67/broadcast 3/
  rx_own 3, cliente 157/157; `polls` 25404/24247, `sta_tx` 70/157) e
  `wifi_wireless_three_nodes` PASS (37,22 s; host 243/238/5, clientes 382/382
  e 175/175; `queue_drops=0`, `tx_errors=0`, `rx_bad=0` em todos). Contadores
  idênticos aos do teste UDP (mesma pilha `rfu_udp.c`), validando a cola
  `wifi_rfu.c` + `RfuTransport` com a demo/shim reais.
- **Estado dos testes**: `tools/wifi/run_tests.sh` verde (8 blocos: extrator,
  rfu_udp, ar6014_boot [agora pelo caminho lento CMD52], crypto, wifi_net
  [DHCP broadcast+unicast], wifi_rfu, wpa [replay M3/M4 + TKIP], station
  [aberto+WPA2 com M3 replay 2 e UDP pós-ready]); suíte completa do emulador
  verde **`EXIT=0`** na rodada W4 anterior (log
  `C:\Users\santa\AppData\Local\Temp\opencode\emu_suite_w4.log`) e
  reexecutada com o novo `test_wifi_wireless.py`: **`EXIT=0`** (log
  `...\emu_suite_w4b.log`; test_demo 6/6, test_wireless 5/5, linkwireless
  2/2, linkwireless_ir 1/1, udp_wireless 2/2, **wifi_wireless 2/2**,
  shim_diag 1/1, perf_probe 2/2, hazards, irq_trap_lr). Firmware release
  `NO_DEBUG=1` compila sem warnings — **195.072 bytes**, SHA-256
  `FD8D4720A087C3200CE320AC2A205BCAC1F059150D5EBD874742C17F2EA120E0`, shim
  `A1A7B5…` embutido em `0x28000` (corpo idêntico).
- **Gate físico W4/W5 ainda pendente** (precisa do usuário): copiar
  `open_agb_firm.firm` + blobs NWM (`sdmc:/3ds/open_agb_firm/wifi/`) +
  `config.ini` com `wirelessTransport=wifi`/`wifiSsid`/`wifiPassword`, rodar
  nos 3 consoles (Old 3DS, 3DS XL, New 3DS XL), coletar `boot_debug.txt`/
  `ir_debug.txt`. Nenhuma linha de `shim/`, `rfu_model.c`, `LinkRfu` ou
  `LinkChannel` foi alterada.

---

## 0. Diretriz atual do usuário (2026-12-28) — prioridade máxima

> "Você vai criar um ambiente virtual de testes até que essa demo funcione, não
> só essa etapa, mas o objetivo principal de criar comunicação wireless dentro
> do open_agb_firm. Comece salvando o contexto com essas diretrizes, depois
> você iniciará passo a passo. Caso haja mais de uma abordagem a ser seguida,
> tente sempre usar a melhor técnica de programação e evite códigos
> 'causuísticos'. Lembre que o projeto será usado por vários jogos e consoles.
> Em relação aos testes, tente criar um ambiente de emulação virtual, para
> evitar que eu interfira a cada etapa com o hardware original. Caso seja
> estritamente necessário, pode me chamar, mas tente ser o mais autônomo
> possível. A cada progresso, faça um commit nas branches dedicadas, e ao
> finalizar com a demo testável e rodando 100%, me avise."

Consequências práticas (seguir sempre):

1. **Ambiente virtual de testes**: construir um emulador/harness para rodar o
   `LinkRawWireless_demo.gba` (e outros ROMs) + o shim real (blob ARM7, sites
   patcheados, tabela v2, cave `0x09F00000`, estado EWRAM) SEM hardware,
   automatizando teclas e verificação da tela/log. Só chamar o usuário no 3DS
   quando estritamente necessário (ex.: validação final).
2. **Autonomia**: não parar para pedir confirmação de próximo passo; planejar,
   implementar, testar (host + emulador), documentar e commitar.
3. **Qualidade**: soluções genéricas, limpas e reutilizáveis (o projeto será
   usado por vários jogos/consoles); evitar gambiarras/código causuístico.
4. **Commits a cada progresso** nas branches dedicadas (`wireless-adapter` no
   superprojeto, `oaf-wireless-probe` no `libraries/libn3ds`), com push.
5. **Objetivo final**: demo 100% funcional no emulador e comunicação wireless
   real (RFU) no open_agb_firm pelo **transporte Wi‑Fi (AP 2,4 GHz)** em todos
   os modelos de 3DS (ver seção 0.0), validada virtualmente (dois/três
   "consoles" no emulador e backend UDP real) e depois no hardware.
6. **Idioma**: português (Brasil), conciso e técnico.

### Estado imediatamente antes desta diretriz (28/12 05:59)

- `72bac6e` (superprojeto): fix do tick do modo IRQ/async (`updateTickState`
  não exige IME — o ISR do jogo roda com `REG_IME=0` no dispatcher libugba —
  e exige start bit `SIOCNT & 0x80`). Firmware `141.312` bytes, 05:59.
- **Bug de pilha descoberto na análise (PENDENTE de correção)**: em traps SWI
  executados DENTRO do ISR do jogo (é o que o modo async faz), o handler
  `shimSwiTrap` empilha 56+8+24=88 bytes em `sp_svc=0x03007FE0` → desce até
  `0x03007F88`, invadindo a pilha de IRQ ativa (frame do BIOS em
  `0x03007F88..0x03007F9F` + frame do dispatcher libugba em
  `0x03007F7C..0x03007F87`). Destrói `lr`/`SPSR`/`IME` salvos → retorno do
  ISR corrompido (crash/tela branca/hang; "funcionar por acidente" possível).
  Além disso, o handler de IRQ em C na pilha de IRQ chega a `~0x03007F00`
  (limite da pilha do sistema, sem margem). Afeta as duas firmwares.
- Explicação dos testes do usuário: o teste com `0x25` async "que rodou" foi
  na firmware antiga (00:37), SEM `0x19 StartHost` → estado `AUTHENTICATED` →
  `LinkRawWireless::_onSerial()` retorna `-3` (`!isSessionActive()`) e o
  `while (getAsyncState()==WORKING);` do demo trava (log fica cortado; demo
  não navega mais). No demo, `0x25` async exige sessão ativa (`SERVING` ou
  `CONNECTED`) → rodar `0x19 (StartHost)` antes. "Include data? no" só manda
  o header sem payload (1 parâmetro em vez de 1+N); o caminho IRQ/slave é o
  mesmo.
- **Feito e commitado (28/12 06:20, `f429378`)**: (a) corrigido acima em
  `shim_entry.s` (`sp` → pilha EWRAM antes de C em `.Ltrap`/`.Lirq`),
  `shim_config.h` (`SHIM_STATE_SIZE=0x1800`, `SHIM_STACK_BASE=0x0203F800`,
  `SHIM_STACK_SIZE=0x800`, `SHIM_STACK_TOP=0x02040000`), asserts de tamanho
  em `sio_model.c`/`rfu_model.c`; host tests passam; firmware 141.312 bytes
  (06:20), blob 9.732 bytes.
- **AMBIENTE VIRTUAL DE TESTES criado e validado (28/12, `tools/emu/`)**:
  emulador GBA em Python com Unicorn 2.1.4 + Capstone 5 (apt:
  `python3-unicorn`, `python3-capstone`; `tools/emu/setup_env.sh`):
  - `gba.py`: CPU ARM7TDMI (Unicorn), memória completa (BIOS stub 16 KiB com
    overlay de vetores + hooks SWI/IRQ do `LGY_setGbaSwiHook`, EWRAM, IWRAM
    com alias `0x03FFFFF8..`↔`0x03007FF8..` p/ IFBIOS+vetor IRQ, I/O, paleta,
    VRAM, OAM, ROM 32 MiB c/ cave em `0x09F00000`, SRAM), BIOS HLE em 0x140
    (RegisterRamReset, Halt, IntrWait/VBlankIntrWait bloqueantes com
    sleep-state/IFBIOS, Div/Sqrt/CpuSet/CpuFastSet/LZ77/RL/Diff/BitUnPack…),
    dispatcher IRQ real em 0x128, exceções SWI/IRQ dirigidas por hooks,
    tempo por ciclos (~1 ciclo/instrução, 1232 c/linha, 228 linhas/frame,
    VCOUNT/VBlank/VCount IRQ), bloco SIO real normal-mode c/ timer
    (67/268/524/2097 ciclos, IF7), KEYINPUT/KEYCNT, DMA imediata, timers
    básicos, `screen_text()` lê o BG0 do TextStream (tile = ASCII-32).
    Pegadinha Unicorn: escrever PC com bit0=1 seleciona Thumb (bit0=0 limpa
    CPSR.T); `emu_start`/retornos usam `pc|1` em Thumb.
  - `shim_install.py`: replica o firmware (`fixRomPadding`, scanner C →
    tabela v2, blob na cave, patch SWI `0xDF80`/`(cond|0x0F800000)`).
  - `demo_driver.py` + `test_demo.py`: automação de teclas/menus do
    `LinkRawWireless_demo.gba` e 6 cenários — **todos passam** (~15 s):
    boot, reset/START→AUTHENTICATED, comandos sync (Hello/VersionStatus/
    SystemStatus/ConfigStatus/StartHost→SERVING/SlotStatus/PollConnections),
    Wait (0x27 → [notif] 28/[param0] 00000F0F)/SendData(0x24)/ReceiveData(0x26),
    e **`0x25 (SendDataAndWait)` async sem dados e com dados (3 palavras): 
    completo com `< [notif] 28`, `< [param0] 00000F0F`, `< success :)` e demo
    navegável depois (comandos sync seguintes ok)**.
  - Prova de regressão: com o shim antigo `72bac6e` (sem pilha dedicada) o
    cenário async falha no emulador com `UC_ERR_INSN_INVALID` em modo IRQ
    (retorno do ISR corrompido); com `f429378` passa. **A demo 0x25 async
    está 100% no emulador.**
  - Rodar: `wsl -d Ubuntu -u root -- bash /mnt/c/Users/santa/open_agb_firm/tools/emu/run_tests.sh`
    (ou `bash tools/emu/setup_env.sh` p/ preparar deps).
  - **REDE RFU IMPLEMENTADA E VALIDADA NO EMULADOR (28/12 ~06:50)**:
    - `include/link_proto.h`: novos comandos `LINK_CMD_RFU_SEND (0x10)` (req:
      `[dst_lo,dst_hi,len,data]`, resp vazia, status `OK`/`RFU_FAIL`) e
      `LINK_CMD_RFU_POLL (0x11)` (resp `[src_lo,src_hi,len,data]` ou vazia);
      `LINK_RFU_MAX_PKT=104`, `LINK_STATUS_RFU_FAIL=0xE3`.
    - `include/link_rfu.h` + `source/arm11/link_rfu.c`: `LinkRfu` (fila SPSC de
      16 pacotes, `linkRfuPush/Pop/SendTo`, stats), callbacks de transporte.
    - `source/arm11/link_channel.c/.h`: `LinkChannel` ganhou `LinkRfu *rfu`;
      `linkChannelInit(ch, timeout, rfu)`; handlers dos comandos RFU.
    - `source/arm11/oaf_link.c/.h`: `g_rfu` (id/hook fraco `OAF_linkRfuId`,
      TX fraco `OAF_linkRfuTransmit`, RX `OAF_linkRfuPush`), init antes do
      core1. Firmware compila: **145.408 bytes (28/12 06:45)**, shim blob
      **13.340 bytes**.
    - `source/gba/link7.c` + `include/link7.h` (movidos de gba/linktest,
      compartilhados com o shim); `shim/source/rfu_net.c`: `rfu_net_send/poll`
      sobre link7 + comandos RFU; estado em `SHIM_NET_STATE_OFFSET=0x1500`
      (assert de tamanho); handshake INFO, poll throttle ~2ms, backoff 0,5s
      sem canal; `rfu_model.c`: `rfu_net_poll()` no início de
      `rfu_process_command()`, client_id 16-bit (só !=0/!=0xFFFF) e removido
      o `break` indevido em `RFU_CMD_SEND_DATA` (0x24 agora transmite como no
      gpSP).
    - Emulador: `tools/emu/oaf_link_sim.c` + `virtual_link.py`
      (`liboaf_link.so` com o C real do ARM11 via ctypes; `VirtualMedium`
      roteia unicast/broadcast) + gancho KEYCNT/KEYINPUT/override no
      `gba.py`; `tools/emu/test_wireless.py`: **5/5 cenários passando com dois
      consoles virtuais**: broadcast/descoberta (`room0` 7FFF/LinkConnection/
      Demo), conexão (`SERVING p0/2` + `client0 F42B`; `CONNECTED p1` slot
      0), dados host→cliente (0x24 + Wait 0x27 + 0x26: bytesH 10, data0..2
      1/2/3), dados cliente→host (bytesC0 4, data0 A1), 0x25 async com peer
      conectado (cliente recebe dados; sync segue ok). `test_demo.py` 6/6
      continua passando. Host test puro `tools/link_test/rfu_link_test.c`
      (`make test-rfu`) passa.
    - Rodar tudo: `wsl ... bash tools/emu/run_tests.sh` (ou `setup_env.sh`
      p/ preparar deps). Ainda falta: transporte físico (rádio/Wi-Fi) no 3DS
      — o firmware já tem os hooks (`OAF_linkRfuTransmit` fraco descarta);
      validar `LinkWireless_demo`/outros ROMs e mais cenários multi-console.
- **MILESTONE 28/12 ~07:40 — `LinkWireless_demo.gba` 100% em dois consoles
  virtuais; tabela v3; scanner robusto; firmware 149.504 bytes (07:37)**:
  - **Tabela v3 (class-indexed traps)** implementada em
    `shim/include/shim_config.h` (`SHIM_SITE_TABLE_VERSION3=3`,
    `V3_THUMB_OFFSET=0x10`, `V3_ARM_OFFSET=0x110`, `V3_MAX_THUMB=128`),
    `shim/source/sio_model.c` (`shim_sio_site` lê a classe do opcode: Thumb
    `imm-0x80`; ARM `trapWord & 0xFFFF`), `source/arm11/open_agb_firm.c`
    (`setupRfuShimScanned` monta v3 com fallback v2 se >128 classes Thumb),
    `tools/emu/shim_install.py` (idem) e teste host `testV3Table` em
    `shim/test/test_host.c` (passa). Thumb: `0xDF00|(0x80+class)`; ARM:
    `(cond|0x0F000000|0x00800000|class)`. Sem lookup por endereço em runtime:
    isso era essencial porque o `LinkWireless_demo` copia suas ISRs/métodos
    ARM para IWRAM (`0x03000000..`) e o código trapado precisa continuar
    funcionando depois da cópia (o endereço em IWRAM não está na tabela).
  - **Bug real de scanner encontrado e corrigido** (`source/arm11/scan_sio.c`):
    o `LinkWireless_demo` falhava no host com `Accept failed (5)/(9)` porque
    o scanner perdia sites ARM em IWRAM: (a) `ldreq r3,[r3,#0x120]`
    (leitura de SIODATA32) após `moveq r3,#0x04000000; ldrhne r3,[r2,#...]`;
    (b) `streq r3,[r2,#0x120]` (escrita de SIODATA32 em `LinkSPI::setData`)
    após `moveq r2,#0x04000000; ldrne r2,=0x04000100`. Causas: merge
    tudo-ou-nada de estados pendentes, tabela de branches com 128 slots
    estourando (pad 1 MiB piorava: branches falsos além do ROM original
    enchiam a tabela e evictavam estados reais) e escritas/leituras
    condicionais sobrescrevendo/limpando o valor da outra condição. Correção
    limpa: **conjuntos de até 4 valores possíveis por registrador** (`Regs`),
    escritas condicionais fazem união (não sobrescrevem), leituras/escritas
    desconhecidas condicionais preservam os valores existentes, merge de
    pendentes é união, `PEND_SLOTS=1024`, sem evicção quando cheio, e estados
    sem constantes não são gravados. Resultado: LinkWireless_demo 1205 sites
    (97 classes Thumb, 17 ARM), idêntico em ROM original vs padded 1 MiB;
    todos os 6 ROMs de referência com contagem original==padding; Python
    continua subconjunto (missing=0). Testes sintéticos novos em
    `tools/sio_trap/test_pending.py` (base condicional e load condicional).
    Observação: o site `streq [r2,#0x120]` também era um bug real no 3DS
    (o shim não veria a escrita de SIODATA32 antes do start do SPI).
  - **Emulador** (`tools/emu/gba.py`): leituras de I/O servidas da memória
    mapeada sincronizada por `_io_dirty`/`_sync_io_mapped` (só timers têm hook
    de leitura), cache de custo por endereço, timers 0-3 event-driven
    (prescaler/cascade/reload/IRQ bit 3+ch; necessários para Timer3 do
    `LinkWireless_demo`, ~4,6 ms), `BitUnPack` corrigido (layout GBATEK),
    `KEYCNT/KEYINPUT` ligados ao `VirtualLinkNode`. ~2-4× mais rápido.
  - **`LinkWireless_demo.gba` funcionando 100% com dois consoles virtuais**
    (`tools/emu/test_linkwireless.py`, 1 teste ~19 s; consoles em lockstep de
    1 frame): menu → host `L` serve/broadcast → cliente `R` busca e lista
    servidor (`[1 online]`, gameID 32767, game LinkWireless, user Demo) →
    `START` no cliente → ambos entram no `messageLoop` (`Player #0 (2 total)`
    / `Player #1 (2 total)`, `P1:!!%`, `p0: 1`, `p1: 11`) → `A` no cliente
    (`p1` 11→12 no host), `A` no host (`p0` 1→2 no cliente), `A` no cliente
    (`p1` 12→13 no host) → ACKs/`_buffer: 0 (0i, 0f)`/`_lastAck*` assentam,
    sem erros/timeouts/drops (`host sent 71 recv 157`, `client sent 157
    recv 71`, `dropped=0`, `send_err=0`). O host alterna comandos async
    0x11/0x24/0x26 via Timer3 e o cliente 0x24/0x26; o modelo RFU/transporte
    entrega os dados corretamente.
  - **Suíte de testes passando**: `shim/test/run_host_test.sh` ok; `tools/emu/run_tests.sh`
    → `test_demo.py` 6/6, `test_wireless.py` 5/5 (LinkRawWireless_demo),
    `test_linkwireless.py` 1/1; `tools/sio_trap/run_scan_all.sh` (3 ROMs) sem
    missing; `tools/link_test/rfu_link_test` ok.
  - **Estado dos artefatos**: `shim/shim.bin` 13.556 bytes (07:07),
    `open_agb_firm.firm` **149.504 bytes (07:37)** com o scanner novo e v3.
  - **Pendente na época (07:40)**: transporte físico/real entre consoles no
    3DS; `OAF_linkRfuId()` retornava 1 e `OAF_linkRfuTransmit()` retornava
    false. (Resolvido no milestone seguinte com o transporte IR.)
- **MILESTONE 28/12 ~08:25 — transporte IR real (NXP SC16IS750, 115200 bps
  IrDA SIR) implementado e validado em simulação; firmware 157.696 bytes
  (08:22)**:
  - **Driver/transporte** (`include/arm11/rfu_ir.h`,
    `source/arm11/rfu_ir.c`): RFU sobre o IR nativo do 3DS. Hardware:
    SC16IS750 no I2C3 (7-bit 0x4D; write 0x9A/read 0x9B) por polling direto
    na core1; IRQ ativo-baixo em GPIO3_1 (`IRQ_IR_NXP`, falling, prio 12).
    GPIO3_4 (TX remoto ROHM) fica como saída em 0 e GPIO3_5 como entrada; o
    tráfego IrDA normal sai pelo TX/RX do SC16IS750, sem togglar LED/GPIO3_4
    (confirmado em pwalkerHax/PokeStride e no módulo IR oficial; evita o modo
    remote-control/LED contínuo).
  - **Init do chip**: reset por software (`IOCTL=0x08` + 10 ms via
    `TIMER_sleepUs`) para estado conhecido (New 3DS pode vir em UART ou com
    FIFO suja); depois `IER=0`, `LCR=0xBF`, `EFR=0x10`, `LCR=0x03`,
    `MCR=0x44` (IrDA SIR + TCR/TLR), divisor 10 (18,432 MHz/16/10 = 115200),
    `EFCR=0`, `FCR=0x07`, `TLR=0x2E` (RX 8 chars, TX 56 espaços),
    `IOCTL=0x01`, `IODIR=0x01`, `IOSTATE=0x00` (transceiver ligado),
    `FCR=0x07`, `IER=0x05` (RHR+RLS; `IER[4]=0` sem sleep).
  - **Protocolo no fio**: SLIP (`0x7E`, escape `0x7D`+`0x5E`/`0x5D`) em
    torno de `version=1, src LE, dst LE, len, payload, crc16-CCITT-FALSE LE`;
    `RFU_IR_MAX_PAYLOAD=104`, `MAX_BODY=112`, `MAX_WIRE=226`; filtra
    `src==local`, `src==0/0xFFFF`, `dst!=local` exceto broadcast `0xFFFF`;
    CRC/quadro inválido é contado e descartado.
  - **TX**: fila de 8 frames; `rfuIrSend` só enfileira (não bloqueia o GBA).
    `rfuIrPoll` (core1, apenas quando `!ch->active` para não atrasar bytes do
    canal KEYCNT) aplica jitter 0..500 µs e LBT/IFG 600 µs (`RXLVL>0` ou
    `now-lastRxUs<IFG` adia). `irStartNextTx` desabilita RX (`EFCR=RXDIS`),
    reseta FIFOs e envia o 1º chunk (≤32 B) ao THR em seção crítica; a IRQ
    THR alimenta os próximos chunks (≤32 B) via TXLVL; ao terminar desabilita
    a IRQ THR, espera `LSR.TEMT` (máx. 64 leituras), faz `EFCR=0`, reabilita
    RX (`IER=0x05`) e atualiza `lastRxUs` (IFG pós-TX). RX desabilitado
    durante TX evita self-echo (o SC16IS750 pode devolver bytes TX no RX
    FIFO; PokeStride mediu isso em hardware real); colisões entre consoles
    são recuperadas pela retransmissão RFU.
  - **RX**: `rfuIrIrq` lê IIR e atende THR (0x02), RHR (0x04), RLS (0x06) e
    timeout (0x0C); lê LSR/RXLVL e até 32 B por burst do FIFO. Workaround do
    erratum: timeout com FIFO vazio lê 1 byte dummy de RHR para desligar a
    IRQ. O decoder SLIP alimenta `linkRfuPush` nos frames válidos.
  - **Integração**: `oaf_link.c`: `OAF_linkRfuId()` usa `PRNG_GetRand0()`
    (rejeita 0/0xFFFF), `OAF_linkRfuTransmit` → `rfuIrSend`, `irDeliver` →
    `linkRfuPush`, `rfuIrInit` no core1, `rfuIrPoll` no loop e
    `rfuIrShutdown` na saída. `config.c`: `wirelessShim=true` implica
    `linkChannel=true` (a rede precisa do canal KEYCNT). `rfu_model.c`:
    `rfu_net_send_data` envia `12+plen` bytes em vez de 104 fixos.
  - **Testes host**: `tools/link_test/ir_link_test.c` (`make test-ir`) com 2
    SC16IS750 simulados valida reset+registradores, unicast com escapes,
    payload máx. 104 no pior caso de escape (vários chunks), broadcast/filtro
    de dst, CRC corrompido + recuperação e overflow da fila TX → **passa**;
    `make test-rfu` ok; `shim/test/run_host_test.sh` ok.
  - **Emulador**: `oaf_link_sim.c`/`virtual_link.py` compilam o `rfu_ir.c`
    real e simulam SC16IS750 (reset por software, registradores, FIFOs 64 B,
    IRQ, 115200 bps, half-duplex, receptor desligado durante TX) com
    `VirtualIrMedium` (até 4 nós; tempo global em µs derivado dos ciclos GBA
    em `simStep`). `test_ir_wireless.py` roda o `LinkWireless_demo` completo
    sobre esse transporte em fatias de 16.384 ciclos (~0,98 ms): **PASSA
    (17,91 s)** — host `sent=61 recv=126` / IR `tx_frames=61 tx_bytes=1698
    rx_bytes=3282 rx_delivered=126 rx_bad_frame=2`; cliente `sent=130
    recv=58` / IR `tx_frames=129 tx_bytes=3382 rx_bytes=1622 rx_delivered=58
    rx_bad_frame=1`; `dropped=0`, `send_err=0`, `tx_dropped=0`,
    `tx_queue_overflow=0`, `i2c_errors=0`; contadores `p0/p1`, ACKs e
    `_buffer` sincronizados; 2–3 colisões recuperadas pelo RFU.
  - **Suíte completa** (`tools/emu/run_tests.sh`): `test_demo` 6/6,
    `test_wireless` 5/5, `test_linkwireless` 1/1, `test_ir_wireless` 1/1
    (~60 s no WSL).
  - **Artefatos**: `shim/shim.bin` **13.532 bytes (08:22)**,
    `shim/shim_blob.h` atualizado; `open_agb_firm.firm` **157.696 bytes
    (28/12 08:25)** (rebuild final sem warnings de código).
  - **CORREÇÃO CRÍTICA 28/12 ~08:45 — "Error: Out of memory" no 3DS real**:
    o primeiro teste com o firmware de 157.696 bytes mostrou `Error: Out of
    memory` ao abrir. Causa: `source/arm11/scan_sio.c` tinha `static Ctx
    g_ctx` com `Pending pend[1024]` = **233.496 bytes em `.bss`** (crescimento
    de `PEND_SLOTS` 128→1024 no commit `90328bf`; o firmware de 149.504 bytes
    também estava afetado). O código/rodata/data/bss e o heap novo dividem os
    512 KiB do AXI RAM (`0x1FF80000..0x20000000`); com `.bss` de 240.212 bytes
    sobravam só ~128 KiB de heap, mas `filebrowser.c` aloca `DirList` de
    ~204 KiB (196 KiB `entBuf` + 1000 ponteiros) → `malloc` falha →
    `RES_OUT_OF_MEM`. Correção: (a) `sioScanRom()` aloca o workspace `Ctx`
    temporariamente no heap (`calloc`/`free`); (b) `setupRfuShimScanned()`
    começa com 2048 sites (57 KiB) e só re-aloca/varre de novo até 4096 se
    `list.dropped != 0`; (c) `arm11/arm11.ld` ganhou `ASSERT(0x20000000 -
    __bss_end__ >= 0x38000)` para impedir o link se o heap ficar < 224 KiB.
    Resultado: `.bss` caiu de **240.212 → 6.716 bytes**, heap ~**361,5 KiB**;
    pico da varredura nos ROMs de referência ~291 KiB (Ctx 233,5 + sites
    57,3), sobrando ~70 KiB; saída do scanner idêntica nos 6 ROMs (53, 291,
    1169, 1205, 1259, 641 sites) e testes sintéticos ok; suíte completa do
    emulador passou de novo. Firmware recompilado: **157.696 bytes
    (28/12 08:41:38)**, SHA-256
    `68533967A5574944312F902C8485B1C8A5529D99CD7FABC0AE0A5B25A98213D4`
    (tamanho igual porque `.bss` é NOLOAD; o binário antigo não deve ser
    usado).
  - **TESTE REAL 1 (28/12 ~09:35) — IR não inicializava em nenhum 3DS
    (`ir.ready=0`, `i2cErr=1`)**:
    - Com o firmware de 08:41 (OOM corrigido em `35ad0f2`), o app abriu e o
      host entrou em `Listening...`, mas o cliente travava ao pressionar R
      (nem mostrava `Searching...`); SELECT durante o serve também parecia
      travar. `ir_debug.txt` (N3DS e 3DS XL) mostrou `ir.ready=0`,
      `i2cErrors=1`, `irq=0`, `txFrames=0`, `rxBytes=0`; no host,
      `rfu.sendErr=156` (todas as transmissões RFU falhando porque o
      transporte IR não iniciou). O link KEYCNT estava funcional
      (`link.frames` 14940/38105, sem CRC/timeout/abort).
    - Causa: o SC16IS750, ao receber o **reset por software** (`IOControl`
      bit3 / `0x08`), executa o reset mas **retorna NACK de propósito no
      I2C** (datasheet NXP, Tabela 10 nota [8]: “Device returns NACK on
      I2C-bus when this bit is written”). O `fwWrite` tratava o NACK como
      erro; `rfuIrInit()` abortava com `ok=false` e `i2cErrors=1` (os writes
      de limpeza seguintes funcionavam, por isso só 1 erro).
    - Correção (`source/arm11/rfu_ir.c: irSoftReset()`): escreve `IOCTL=0x08`
      via `hw->write` direto, **ignorando o NACK esperado e sem contar erro**,
      espera 10 ms e segue com a inicialização normal (`IER=0`, LCR/EFR,
      MCR=0x44, divisor 10, TLR, IOFIX...). `ir_link_test.c` e o mock do
      emulador agora devolvem NACK no reset (e aplicam o reset), e os testes
      verificam `ir.ready=1` e `i2cErrors=0`.
    - Observação: no demo, `SELECT` durante `serve()` chama `Common::log("Canceled!")`,
      `linkWireless->activate()` e `hang()` (espera `KEY_DOWN`) — o “travamento”
      após SELECT é comportamento intencional do demo; pressionar **DOWN**
      destrava. O travamento do cliente em R antes de `Searching...` precisa
      ser reavaliado com o IR finalmente inicializado.
    - Firmware corrigido: **157.696 bytes (28/12 09:39:16)**, SHA-256
      `31B91595B10B419DE552BB7322A951DC3E9D0F8F78A38BF20A77EF6F94915C9B`.
  - **TESTE REAL 2 (28/12 ~09:55) — IR OK (`ir.ready=1`, `i2cErr=0`), mas
    busca do cliente demorava ~50 s para mostrar `Searching.` e congelava**:
    - Logs: N3DS XL host `sent=18 txFrames=18 txBytes=828 recv=0`; 3DS XL
      cliente `irq=0 rxBytes=0 recv=0` nessa rodada (num teste anterior o
      3DS XL chegou a receber 47 broadcasts válidos do N3DS: `rxDelivered=47`,
      `badCrc=0`), `link` KEYCNT saudável. Sintoma: ao pressionar R nada
      acontecia por ~50 s; então aparecia `Searching.` e não animava.
    - Causa: `shim_sio_irq_handler()` chamava `rfu_net_poll()` em **toda IRQ
      comum** (VBlank, Timer3...). `rfu_net_poll()` faz `link7Transfer()`
      bloqueante pelo canal KEYCNT. O `LinkWireless::waitVBlanks()` do demo
      faz polling de `VCOUNT == 160` exato; com a IRQ de VBlank executando um
      link7Transfer, o loop principal só lia VCOUNT depois da linha 160 e
      perdia o VBlank quase todo frame (por isso ~50 s até um timing aleatório
      acertar uma vez; depois os pontinhos quase não mudavam). O poll em
      IRQs de Timer também roubava CPU.
    - Correção (`shim/source/sio_model.c`, `rfu_model.c/.h`, `rfu_net.c`,
      `test_host.c`): o handler de IRQ comum só chama
      `shim_sio_update_time()` (barato, mantém relógio/timeouts/frames); não
      faz mais poll de rede em IRQ. Novo `rfu_net_poll_cmd()` ignora o
      throttle de 2 ms e drena até 16 pacotes da fila `LinkRfu`; é chamado no
      início de `rfu_process_command()`, então o comando `0x1D` após a espera
      de 1 s (sem acessos SIO) processa todos os broadcasts recebidos.
      `sioPostAccess()` (traps) e o caminho WAITEVENT/tick continuam
      chamando `rfu_net_poll()` periodicamente. `shim.bin` **13.676 bytes**;
      testes host e suíte completa do emulador passam (`6/6`, `5/5`, `1/1`,
      IR `1/1`).
    - Firmware: **161.792 bytes (28/12 10:06:16)**, SHA-256
      `AADF765A8AC25EF8C622B03BC5EBF5581B3BCA43AA38CCA061D8699BB3987F9E`
      (`.bss` 6.724 bytes; heap ~357 KiB; ASSERT de heap ok).
    - Pendente no teste físico: (a) confirmar que R agora mostra
      `Searching.` animando e lista o servidor; (b) no teste mais recente o
      3DS XL cliente teve `irq=0`/`rxBytes=0` enquanto o N3DS XL host
      transmitia — verificar alinhamento/aproximação das janelas IR (costas
      voltadas uma para a outra, ~5 cm) e testar com o terceiro 3DS (Old
      pequeno) para isolar alcance/direção.
  - **TESTE REAL 3 (28/12 ~10:15) — CONEXÃO RFU REAL BEM-SUCEDIDA via
    IR entre N3DS XL (host) e 3DS XL (cliente)**:
    - Após o firmware de 10:06 (commit `8209913`), o cliente mostrou a lista
      do servidor / `Press START to connect`; ao conectar, o host mostrou
      `Connection accepted!`. Logs (`ir_debug`):
      - N3DS host: `sent=61 txFrames=61 txBytes=2666 rxDelivered=35
        rxBytes=917 recv=35 drop=0 q=1 badF=0 badCrc=0 i2cErr=0`;
      - 3DS XL cliente: `sent=35 txFrames=35 txBytes=916 rxDelivered=61
        rxBytes=2666 recv=36 drop=25 q=0 badF=0 badCrc=0 i2cErr=0`.
      - Casamento perfeito nos bytes: host TX 2666 = cliente RX 2666; cliente
        TX 916 ≈ host RX 917 (1 byte de ruído). Zero CRC/quadro ruim/erro I2C.
      - `drop=25` na fila `LinkRfu` do cliente (fila de 16 entradas enchendo
        em rajadas; o RFU retransmite e não houve sendErr). Observar se causa
        lentidão/timeout no `messageLoop`; se necessário aumentar a fila ou a
        drenagem por poll.
    - Ainda falta validar no hardware: entrada no `messageLoop` dos dois
      (`Player #0 (2 total)` / `Player #1 (2 total)`, `p0/p1`), incrementos
      com A (`p1` 11→12→13, `p0` 1→2), ACKs assentando, estabilidade por
      dezenas de segundos e teste com 3 consoles.
  - **TRAVAMENTO PÓS-CONEXÃO DIAGNOSTICADO E CORRIGIDO (28/12 ~10:40)**:
    - Sintoma real: após `START` no cliente e `Connection accepted!` no host,
      ambos congelam — host em `Connection accepted!`, cliente em
      `Connected! 1. Waiting for server...` — e não saem mais disso.
    - **Causa raiz**: o dispatcher SWI real da BIOS do GBA (`swi_vector` em
      `0x140`) roda o handler em modo SYSTEM e mantém **16 bytes ocupados em
      `sp_svc`** (`0x03007FD0..0x03007FDF`) durante todo o
      `IntrWait`/`VBlankIntrWait` (que é o ponto em que o loop principal fica
      parado esperando VBlank). O vetor IRQ real da BIOS (`0x128`) empilha
      `{r0-r3,r12,lr}` em `sp_irq` (`0x03007F88..0x03007F9F`). O handler de
      IRQ do jogo (libugba) executa traps SIO (SWI imm>=0x80) dentro da IRQ;
      no shim antigo o trap empilhava `{r0-r12,lr}` (56 B) em `sp_svc`
      partindo de `0x03007FD0` → frame em `0x03007F98..0x03007FCF` →
      **sobrescrevia os 8 bytes em `0x03007F98..0x03007F9F` do frame do vetor
      IRQ da BIOS (r12/lr salvos)**. Ao retornar da IRQ, `ldmfd ...; subs
      pc, lr, #4` pulava para um LR corrompido → CPU do GBA travava/crashava.
      - Antes da conexão isso não ocorria: no menu/servindo, o loop principal
        está em busy-wait (sem SWI de BIOS ativo durante as IRQs) ou a sessão
        ainda não gera traps dentro de IRQ; o travamento acontece exatamente
        no primeiro `VBlankIntrWait()` com sessão ativa (host em
        `messageLoop()`, cliente no `while (!isConnected())`), e por isso os
        dois congelam juntos. O emulador não pegava porque o HLE do SWI
        `0x140` não ocupava os 16 B em `sp_svc` nem os 8 B (`{r2,lr}`) em
        `sp_sys`.
    - **Correção (`shim/source/shim_entry.s`)**: o frame do trap agora é
      montado inteiro na pilha dedicada do shim em EWRAM
      (`SHIM_STACK_TOP=0x02040000`); em `sp_svc`/`sp_irq` fica apenas um par
      temporário `{r0,r1}` (8 B), restaurado antes de retornar/encaminhar
      (cabe sempre: `sp_svc` tem 64 B, a BIOS usa 16 B durante `IntrWait`).
      Os resultados do trap (inclusive mudanças em `r0`/`r1`) são copiados de
      volta para o par e restaurados; `sp_svc`/`sp_irq` voltam exatamente ao
      valor de entrada. A entrada de IRQ também salva `r2-r12,lr` na pilha do
      shim (não consome a pilha IRQ de 160 B).
    - **Emulador (`tools/emu/gba.py`)**: `_enter_sleep`/`_leave_sleep` agora
      modelam os frames reais do dispatcher SWI da BIOS durante
      `IntrWait`/`VBlankIntrWait`/`Halt` (16 B em `sp_svc`; 8 B + 8 B em
      `sp_sys` no IntrWait / 8 B no Halt). Com isso o shim antigo
      (`shim_old_before_stackfix.bin`, 13.676 B) reproduz exatamente o
      travamento real no emulador: `test_linkwireless`/`test_ir_wireless`
      param em `Connection accepted!` / `Connected! 1. Waiting for server...`
      com `UC_ERR_INSN_INVALID at pc=0x0400010C` (retorno de IRQ corrompido).
      Com o shim corrigido passam todos: host/emulador `6/6`, `5/5`, `1/1`,
      IR `1/1`; host tests do shim e `tools/link_test` (`rfu`/`ir`) ok.
    - **Artefatos**: `shim/shim.bin` **13.772 bytes**; firmware
      `open_agb_firm.firm` **161.792 bytes (28/12 10:41:50)**, SHA-256
      `137ECFADD3140A9BC026975824ED36147B13E19C2F8BA7E292CEC83E7DEFF64F`.
    - **Pendente no hardware**: repetir o teste com este firmware; o esperado
      é que, após `START` no cliente e `Connection accepted!` no host, ambos
      entrem no `messageLoop` (`Player #0 (2 total)` / `Player #1 (2 total)`,
      `p0: 1`, `p1: 11`) e os contadores sincronizem com A (`p1` 11→12→13,
      `p0` 1→2, `_buffer: 0 (0i, 0f)`), sem travar.
  - **REVISÃO GERAL / JOGOS COMERCIAIS + REGRESSÃO DO R (28/12 ~11:25)**:
    - Relato do usuário após o firmware de 10:41: (a) "voltou a dar problema
      no botão R, travou de novo"; (b) alguns jogos comerciais não rodam com
      o firmware modificado, enquanto o backup oficial roda normalmente.
    - **Bug real encontrado nos jogos comerciais (LR em site ARM)**:
      Pokémon FireRed e Pokémon Emerald têm um site ARM `ldr lr, [r4]`
      (`0xE594E000`, `r4 = 0x04000120` = SIODATA32) na rotina de
      inicialização RFU do jogo (ex.: FireRed `0x081DFD44`; Emerald
      `0x082E35D8`). No shim, `armExec` fazia `regs[rd] = valor`; com
      `rd = 14` (LR) isso escrevia em `frame[14]` (fora dos 14 words do
      frame de registradores):
      - no shim antigo (frame em `sp_svc`), escrevia em `sp_svc+56`
        (`0x03007FE0`, lixo) e **não atualizava o LR do chamador**;
      - no shim de 48c1b87 (frame no shim stack), `frame[14]` era o slot
        `old_sp_svc` → `mov sp, r0` restaurava `sp_svc = 0x80000000` (valor
        lido de SIODATA32) e o próximo store no par `{r0,r1}` estourava a
        memória (crash/travamento no boot).
      - No emulador, FireRed com shim morria em `pc=0x80000000`
        (`UC_ERR_FETCH_UNMAPPED`) ou no shim com `UC_ERR_WRITE_UNMAPPED`.
    - **Correção (`shim_entry.s`, `sio_model.c`, `shim_main.c`, `sio_model.h`)**:
      - Frame de trap agora: `[0..12]=r0..r12`, `[13]=LR do chamador (banco
        user/system)` lido com `stmdb sp!, {lr}^`, `[14]=endereço de retorno
        do SWI (LR_svc)`, `[15]=sp_svc de entrada`. Retorno: `ldmia sp,
        {r0-r12, lr}^` restaura `r0..r12` + LR user, depois carrega LR_svc de
        `[sp+56]`, restaura `sp_svc` de `[sp+60]` e faz `movs pc, lr`.
      - `sio_model.c`: `regGet`/`regSet` mapeiam `r14` (LR) para `frame[13]`
        (nunca para `[14]`/além do frame); `r13`/`r15` como dados são
        ignorados. `shimTrapC`/`shim_sio_site` usam `frame[14]` como retorno
        do SWI (decodificação da classe/SWI e PC-relative). Uso de `sp_svc`:
        12 B no trap (8 B de `{r0,r1}` + 4 B do `stmdb {lr}^`), cabendo acima
        do frame de 16 B do `swi_vector` da BIOS (64 B totais).
      - Teste host novo em `shim/test/test_host.c`: `ldr lr,[r1]` / `str
        lr,[r1]` com canários em `g_regs[14]/[15]` (não podem ser
        tocados) e verificação de `g_regs[13]`.
    - **Emulador (`tools/emu/gba.py`)**: melhorias para rodar ROMs comerciais
      e testar o shim: `Gba(..., swi_hook=False)` (vetores originais sem
      hook, para comparar com/sem shim); contadores de timer sincronizados na
      página de I/O mapeada a cada 64 ciclos (`_sync_timer_counters`, resolve
      loops que fazem polling de TMxCNT_L); DMA com destinos/fontes inválidos
      ou init `0xB600` não travam mais (try/except + limpeza do bit enable
      sincronizada em `_sync_io_mapped`); espelhos de ROM em `0x0A000000` e
      `0x0C000000`. Com isso o FireRed (16 MB) roda no emulador com e sem
      shim; com o shim corrigido ele passa da inicialização RFU e chega ao
      mesmo ponto do ROM sem shim (antes crashava em `ldr lr`). A suíte
      continua passando (`host`, `rfu`/`ir`, `6/6`, `5/5`, `1/1`, IR `1/1`).
      Ainda faltam recursos do emulador para boot completo de jogos
      comerciais (ex.: semântica fina de IRQ/SWI em modo IRQ / bancos de
      registrador em alguns handlers), mas a regressão do LR está coberta.
    - **Bug de LR também afeta Emerald** (mesmo padrão de código RFU da
      Nintendo: 1 site `E594E000` em cada). FireRed/Emerald eram provavelmente
      os "jogos que não rodaram" com o shim ativo (`wirelessShim=true` no
      config.ini global). FireRed/Emerald não têm RTC; Pokémon Ruby (sem site
      LR) e demais jogos não executam SIO no boot.
    - **Novo firmware (LR fix)**: `open_agb_firm.firm` **161.792 bytes
      (28/12 11:26:32)**, SHA-256
      `44CE9C8BA2880D737726B8BB30CD0AB9E91F9BB008FF26E9C57FBCB0048919F8`;
      `shim/shim.bin` **14.156 bytes**.
    - **Botão R**: o congelamento relatado com o firmware de 10:41 não foi
      reproduzido no emulador (todos os testes de `linkwireless_demo`/IR
      passam, inclusive o modelo de pilhas real da BIOS). O shim de 10:41 foi
      revisado e não tem diferença de comportamento para o LinkWireless_demo
      além do frame na pilha do shim. Hipóteses a confirmar com log do
      usuário: (1) foi o mesmo fluxo pós-conexão? (2) host não estava em
      `Listening...`/IR desalinhado? (3) `ir_debug.txt` mostra `link.frames`
      avançando ou congelado? Pedir: telas exatas dos dois 3DS, passo em que
      parou, e copiar `ir_debug.txt` dos dois (de preferência 2 cópias com
      ~5 s de intervalo durante o travamento). Se `link.frames` ficar
      congelado no host/cliente, o GBA travou em IRQ/loop; se avançar, o GBA
      está rodando e o problema é IR/protocolo; se `ir.rxBytes` não crescer,
      é alinhamento/IR.
    - **Logs recebidos (28/12 18:42-43) + relato "nessa nova firmware do
      open_agb, agora ele trava na tela inicial, antes mesmo de apertar A"**:
      - Host: `frame=1521 core1=1175752 link.frames=0 crc=0 to=0 ab=0 gl=0
        st=0 act=0 cmd=00 pos=0 out=0000; rfu.id=60880 sent=0 sendErr=0 recv=0
        drop=0 q=0; ir.ready=1 txFrames=0 txBytes=0 rxBytes=0 rxDel=0 irq=0`.
      - Cliente: `frame=120033 core1=92762968 link.frames=48 crc=0 to=0 ab=0
        gl=0 st=0 act=0 cmd=11 pos=4 out=031D; rfu.id=54295 sent=0
        sendErr=0 recv=28 drop=345 q=16; ir.ready=1 txFrames=0 txBytes=0
        rxBytes=17158 rxDel=373 badF=0 badCrc=0 i2cErr=0 irq=2980`.
      - Leitura: nos dois logs o contador `frame` parou (o loop de vídeo do
        ARM9 para de sinalizar `g_frameReadyEvent` quando o GBA não roda o
        handler de VBlank) → as duas CPUs do GBA travaram. No host
        `link.frames=0` e `ir.txFrames=0`: o shim nunca completou nenhum frame
        KEYCNT (`rfu_net_send`/`poll` não chegaram ao ARM11), ou seja, o host
        também travou logo após exibir `Listening...` (a tela fica congelada,
        parecendo normal). Os 373 frames IR válidos recebidos pelo cliente
        (`rxDel=373`, `badCrc=0`) e a fila cheia (`drop=345`, `q=16`) vieram
        de uma sessão anterior do host (o host atual nunca transmitiu).
      - **Causa raiz no firmware de 11:26 (dd305d6)**: `stmdb sp!, {lr}^` no
        `.Ltrap` usa **writeback (W=1) com S=1**; o datasheet ARM7TDMI
        (DDI 0029E §4.11.4) diz que writeback não deve ser usado com
        transferência de banco user ("Base write-back should not be used when
        this mechanism is employed"). Além disso, a instrução seguinte ao
        `ldmia sp, {r0-r12, lr}^` era `add sp, sp, #56`, que lê SP (registrador
        bancado em SVC) exatamente no ciclo seguinte ao LDM^ — o datasheet
        exige um dummy (`mov r0, r0`) nesse ciclo ("care must be taken not to
        read from a banked register during the following cycle"). Unicorn/QEMU
        não modelam nenhuma das duas restrições; por isso todos os testes de
        emulador passavam. Em simulação no emulador (hooks que emulam a
        ausência de writeback do STM^ ou a leitura do banco user no ciclo
        seguinte), o shim antigo derruba o `LinkWireless_demo` logo após
        pressionar A (crash dentro do trap em `0x09F0009C` ou salto para
        `0x00000000`), enquanto o shim corrigido passa normalmente. Isso é
        compatível com o sintoma "trava na tela inicial": o `LinkWireless_demo`
        não executa nenhum trap nem IRQ antes de A (só um SWI 0x10 de BIOS no
        `initTTE()`), então a tela "Press A to start" aparece; ao pressionar A,
        `activate()` faz ~225 traps e quebra no primeiro. Se o congelamento
        ocorrer sem nenhum input (nem o menu do open_agb_firm abrir/responder),
        isso não é explicado pelo shim (não há trap antes de A) — pedir log.
        **Ressalva sobre os logs de 18:42**: o log do cliente mostra
        `frame=120033` e `link.frames=48` (jogo ativo por ~33 min, ativação
        concluída), o que não seria possível se o firmware em uso tivesse o
        hazard S-bit do dd305d6 quebrando já no primeiro trap após A. Ou seja,
        esses logs provavelmente vieram de uma sessão com firmware anterior
        (10:41/10:06) — ou o hazard não se manifestou naquela execução — e o
        relato posterior "trava na tela inicial, antes mesmo de apertar A"
        corresponde ao teste do dd305d6. De todo modo, o firmware de 19:28
        corrige as duas causas conhecidas de crash no ARM7TDMI (S-bit e LR) e
        ainda não foi testado no hardware.
      - **Correção (`shim/source/shim_entry.s`)**: `.Ltrap` agora usa
        `stmdb sp, {lr}^` (sem writeback; grava LR do user em `[sp-4]=X-12`),
        `nop`, `sub sp, sp, #4` (sp_svc = X-12) e, no retorno,
        `ldmia sp, {r0-r12, lr}^` + `nop` + `add sp, sp, #56` + ... +
        `movs pc, lr`. Continua usando 12 B em `sp_svc` (8 B de `{r0,r1}` + 4 B
        do LR), cabendo nos 64 B mesmo com o frame de 16 B do `swi_vector` da
        BIOS real (confirmado no `gba_bios.bin`: 0x140 faz `push {fp,ip,lr}` +
        `stmdb sp!,{spsr}` = 16 B em sp_svc, depois muda para SYSTEM).
      - **Guardas novas**: `shim/tools/check_blob.py` roda no `make` do shim
        sobre `objdump -d shim.elf` e rejeita qualquer LDM/STM com `!`+`^` ou
        LDM/STM^ não seguido de NOP; `tools/emu/test_arm7tdmi_hazards.py`
        (adicionado ao `run_tests.sh`) repete a checagem estática e monitora
        dinamicamente os traps executados no `LinkWireless_demo` (225 STM^ e
        225 LDM^ no `activate()`, todos seguidos de NOP). `shim/shim.bin`
        **14.164 bytes**.
      - **Emulador (`tools/emu/gba.py`)**: BIOS e ROM agora são somente leitura
        para a CPU GBA (`UC_PROT_READ|EXEC` + `UC_HOOK_MEM_WRITE_PROT` que
        descarta a escrita; DMA/CpuSet ignoram destinos em ROM/BIOS), como no
        hardware. Isso corrigiu crashes de fidelidade do emulador: o Digimon
        Battle Spirit escreve no vetor 0x18 da BIOS (entrada nula da tabela;
        no hardware é ignorado) e no emulador sobrescrevia o vetor IRQ,
        derrubando o jogo em `pc=0x1C`. Mais correções de fidelidade feitas
        na sequência para rodar ROMs comerciais:
        - `RegisterRamReset` (SWI 01h) agora segue o BIOS real (confirmado no
          `gba_bios.bin` em 0x9D2-0x9D4): seta `REG_DISPCNT = 0x0080` sempre e
          espelha a sombra de I/O em `0x04000000..0x0400005F`; sem isso o
          FireRed bufferizava `SetGpuReg(DISPSTAT)` esperando flush no VBlank
          e travava no primeiro `WaitForVBlank` (`gMain.intrCheck` nunca era
          setado; `gMain.callback2` ficava NULL). Não é bug do shim (acontecia
          sem shim também).
        - `LZ77` (SWI 11h/12h) reescrito no formato real do BIOS (flag byte
          com 8 itens: literal ou backref `(len-3, disp-1)`); a versão antiga
          usava formato de bloco único e estourava `bytearray` no primeiro
          LZ77 do FireRed.
        - Memória de save (`0x0E000000`, janela 64 KiB) read-only com
          `_hook_flash_write`: aceita stores SRAM-like e implementa o command
          set AMD de Flash 128K (ID `MX29L010` = 0xC2/0x09, ID mode, byte
          program, erase setor/chip, troca de banco). Sem o ID de Flash o
          FireRed V1.1 não detecta chip de save (`gFlashMemoryPresent != TRUE`
          → `SetMainCallback2(NULL)` → loop principal vazio antes da tela de
          copyright).
        - Espelhos de IWRAM a cada 32 KiB (`0x03008000..0x03FFEFFF`) com
          sincronização sob demanda (read hook atualiza o bloco de 32 KiB a
          partir do IWRAM canônico; write hook encaminha para o canônico e
          para o alias BIOS-RAM). O FireRed lê `0x030853A8` (= `0x030053A8`)
          indexando `0xFFFF*8` a partir de `0x030053B0`; no hardware o espelho
          de IWRAM faz o wrap.
        - Resultado (120 frames, orig vs shim, sem erros): Digimon Battle
          Spirit (shim 126 traps), SMA2 (0), SMA4 (0), Pokémon FireRed (shim
          94 traps; ambos detectam Flash e chegam à tela de copyright com
          `cb2=0x080EC835`), Emerald (94 traps), Ruby (21 traps), Sonic
          Advance 2 (116 traps), Sonic Advance 3 (4 traps; PC/VRAM variam um
          pouco porque o shim responde ao probe de SIO), Sonic Battle (0). O
          FireRed com shim executa 78 traps na inicialização RFU e segue o
          boot normalmente.
        - **Risco conhecido de colisão de EWRAM**: a área de estado+stack do
          shim (`0x0203E000..0x0203FFFF`, 8 KiB) é usada por jogos
          comerciais: Digimon Battle Spirit tem variáveis fixas em
          `0x0203E000`, `0x0203F000` (2 escritas no boot) e `0x0203F800`;
          FireRed escreve ~111 vezes em `0x0203F177` em 120 frames (dentro de
          `RfuState.client.pkts[13]`); PMD (32 MiB, sem shim) referencia
          `0x0203F500`. Para jogos sem wireless é inofensivo (shim não é
          acionado), mas em sessões wireless desses jogos pode corromper
          dados. Candidato de correção definitiva: mover estado/stack para a
          cave FCRAM (ex.: `0x09F20000`) SE o GBA conseguir escrever na região
          de ROM no open_agb_firm — precisa de ROM de probe no hardware
          (escrever/ler um padrão em `0x09F20000` e mostrar PASS/FAIL na
          tela); alternativa: reduzir/realocar a área do shim.
        - **Stress do R com fila LinkRfu cheia (cenário dos logs de 18:42)**:
          no emulador (2 consoles virtuais, LinkWireless_demo), host em
          `Listening...` por 600 frames em lockstep com o cliente parado no
          menu → `client stats: recv=16, dropped=4, queued=16` (fila cheia,
          igual ao log real `recv=28 drop=345 q=16`). Ao pressionar **R** no
          cliente: os 16 pacotes enfileirados são drenados no início do
          comando RFU, a busca termina (`Press START to connect`, servidor
          listado), `START` conecta os dois (`Player #0/#1 (2 total)`) e `A`
          sincroniza `p1: 11 → 12`; sem erros de protocolo. Script:
          `tools/emu/stress_qfull_r.py` (fora da suíte padrão; ~94 s).
        - FireRed shim vs orig em 200 frames: ambos chegam ao mesmo estágio de
          boot (f=30..150 `pc=080008BE`, `cb2=080EC835`, tela de copyright;
          f=180/200 `cb2=080EC885` → `080EC9E9`, `DISPCNT=1040`); o shim
          executa 116 traps no total (78+ de RFU), sem erros.
      - **Novo firmware (ARM7TDMI fix)**: `open_agb_firm.firm` **161.792 bytes
        (28/12 19:28:39; rebuild limpo às 20:03 gerou SHA-256 idêntico)**,
        SHA-256
        `3CC1D88775191B940D44A9DFD26AF6FB93B931D9EC3B9BBE122157B74962BACA`;
        `shim/shim.bin` **14.164 bytes** (SHA-256
        `1CA85EE78A670C8E5EA1A92D2983B546DC34729B04A1AB6DBC6AD8ABB999498C`).
        O blob embutido no firmware foi conferido em `0x20A18` (header v1,
        handler `09F00020`, `blobSize=14164`, corpo idêntico ao `shim.bin`).
        Suíte completa passando (`shim` host, `link_test` rfu/ir, emulador
        `6/6`, `5/5`, `1/1`, IR `1/1`, ARM7TDMI hazards).
      - **29/12 — benchmark do scanner C (host)**: com o commit `ebb868c`
        (`scan_c_host` + `scan_sio.c`, `-O2`): Emerald (U) 16 MiB =
        **0,46 s**, `count=136`, `dropped=0`, `pendingHits=85142`; FireRed
        (U) V1.1 = **0,35 s**, `count=135`, `dropped=0`; LinkWireless_demo =
        0,00 s, `count=1205`. Saída idêntica à versão anterior (inline/debug).
        No ARM11 o scan deve custar poucos segundos (não explica tela preta
        longa no firmware 20:03, que não tinha `ebb868c` mas tinha o scanner
        antigo ~1,15 s no host). `shim/shim.bin` 15.008 bytes, SHA-256
        `F54F16077541B16E322C65ACDCE70CB17543EE88C57FECD41D48FFEA4011A3E3`.
      - **29/12 — diagnóstico de boot + shim (`boot_debug.txt`/`ir_debug.txt`)**:
        - `source/arm11/open_agb_firm.c`: `ShimBootDiag` preenchido em
          `setupRfuShimScanned` (fonte do shim 0/1/2/3, handler, ciclos/ms do
          scan via PMU `__getCcnt`, `count/dropped/pendingHits/cap/retried/v3/
          thumbCls/armCls/mallocFail`, config `wirelessShim/linkChannel/
          irDebugLog/colorProfile`) e gravado em `boot_debug.txt` (512 B) quando
          `irDebugLog=true`.
        - Novo protocolo de diagnóstico (`include/shim_diag.h`,
          `LINK_CMD_SHIM_DIAG=0x12`, `LINK_INFO_FLAG_SHIM_DIAG` no byte 5 da
          resposta `LINK_CMD_INFO`): o ARM11 anuncia o flag só com
          `irDebugLog=true`; o shim (`rfu_net_diag_tick`, chamado só em
          `shim_sio_site`/trap) envia `ShimDiag` (37 u32 = 148 B: último
          trap/LR/SPSR/imm, SIO, comstate/fila/devids RFU, `ready/sent/recv/
          sErr/pErr/link.seq/retries/reReads/ticks/diagSent`) a cada ~0,5 s.
          `LinkChannel` guarda `diag`/`diagValid`; `OafLinkDiag`/`writeIrDebugLog`
          imprimem `shim.v=...`, `shim.rfu ...` e `shim.net ...` no
          `ir_debug.txt`. Com `irDebugLog=false` (padrão) não há flag, tráfego
          nem custo extra. SioState ganhou `lastTrapLr/lastTrapSpsr/lastTrapImm`.
        - **Rede fora de IRQ comum (invariante do Goal)**: `rfu_update()` não
          chama mais `rfu_net_poll()`; `rfu_frame_update()` (roda em
          `shim_sio_update_time` dentro de IRQ) só marca `host.bcast_pending` e
          `rfu_flush_deferred()` envia o broadcast no próximo trap;
          `shim_sio_irq_handler` no tick chama `sioPostAccess(false)` (sem poll);
          `sioPostAccess(true)` (trap) faz flush + `rfu_update(0)` +
          `rfu_net_poll()` (throttle ~2 ms). Elimina `link7Transfer` bloqueante
          em VBlank/Timer/Serial IRQ (fonte potencial de perda de
          `VCOUNT==160` em `waitVBlanks`).
        - Testes: `shim/test/run_host_test.sh` (inclui snapshot de diag no
          `test_host.c`), `tools/link_test` `test-rfu` (flag INFO + SHIM_DIAG
          válido/magic errado/tamanho errado) e `test-ir` passam; emulador
          completo verde: `6/6`, `5/5`, `linkwireless_demo 1/1` (host
          sent=71/recv=157), `linkwireless_ir 1/1` (host 59/121, cliente
          125/55, `dropped=0/send_err=0/i2c_errors=0`), **novo
          `test_shim_diag.py 1/1`** (`seq=5 traps=15261 lr=03000230
          spsr=6000001F imm=80 rfu.com=2 net.sent=66 recv=145`; cliente sem
          flag com `valid=0`), ARM7TDMI hazards, `irq_trap_lr`. `virtual_link.py`
          ganhou `set_info_flags()`/`diag()` e `oaf_link_sim.c`
          `simSetInfoFlags/simDiagValid/simDiagCopy`.
      - **Firmware atual (HEAD + diagnóstico)**: `open_agb_firm.firm`
        **161.792 bytes (29/12 08:11:53)**, SHA-256
        `E182DFC205CCDA0103EE1B7C7C908A04C85F13A84C7D29B95055F8FF04FE6319`;
        `shim/shim.bin` 15.008 bytes (SHA acima), embutido em `0x20A18`
        (`blobSize=15008`, corpo idêntico). Inclui `ebb868c` (scanner rápido),
        `869d7f4` (LR_irq em trap de ISR) e os diagnósticos acima; o firmware
        20:03 no SD **não** tinha `869d7f4` nem `ebb868c`.
      - **29/12 — primeiro teste físico do firmware novo (boot_debug enviados)**:
        - N3DS XL (`boot_debug N3DSXL.txt`): `rom=16777216 wirelessShim=1
          linkChannel=1 irDebugLog=1 colorProfile=0`, `source=2 handler=09F00020
          scanCycles=574882836 scanMs=2144`, `count=135 dropped=0
          pendingHits=69454 cap=2048 retried=0 v3=1 thumbCls=36 armCls=13
          mallocFail=0` → FireRed V1.1 (16 MiB) rodou com wirelessShim=true;
          scanner OK, tabela v3 (49 classes).
        - 3DS XL (`boot_debug 3DSXL.txt`): `rom=1048576`, `scanCycles=175162399
          scanMs=653`, `count=1205 dropped=0 pendingHits=2248`, `v3=1
          thumbCls=97 armCls=17` → LinkWireless_demo (1 MiB) rodou; scanner OK.
        - Relato do usuário: **"a rom está rodando, mas demora MUITO para dar
          boot; não presenciei lentidão durante o jogo, só para inicializar"**.
          Diagnóstico: (a) o firmware testado foi compilado com `make` (debug):
          o `arm11/Makefile` em modo debug usa `-fno-inline` +
          `-fstack-protector-strong` (e sem LTO), deixando o scanner e o core1
          bem mais lentos; (b) `scanMs` antigo assumia 268 MHz fixos — em New
          3DS o clock pode ser 804 MHz (`PDN lgr_socmode`), então o valor real
          pode ser 3x menor que o mostrado; (c) o scanner ainda fazia ~72M
          iterações de probe linear no FireRed e ~88M no Emerald (Bloom
          saturava sem rebuild).
        - **Correções (29/12, commit seguinte)**: `source/arm11/scan_sio.c`
          passou a usar hash encadeado (2048 buckets, 1024 nós), Bloom
          reconstruído a cada 2048 inserções, Bloom com 1 multiply e leituras
          alinhadas diretas de words/halfwords; saída idêntica nas demos e
          difere só em 1–3 sites de dados no FireRed/Emerald (sites RFU reais
          preservados; `run_scan_all.sh` missing=0). `open_agb_firm.c`:
          `boot_debug.txt` agora loga `build` (release/debug), `cpuMhz` e
          ciclos/ms de cada fase (`load`, `patch`, `scan`, `prepare`).
          **Firmware release** (`NO_DEBUG=1`) 158.208 bytes (29/12 10:04),
          SHA-256 `FCCE8A40B665B8662D877BC998FCC3471BF9871D9A81DD1F69FC04269F0EC8D5`;
          `shim/shim.bin` 15.008 bytes (SHA `F54F...`), embutido em `0x1FC10`.
          Suítes: `run_scan_all.sh` (probes/demos, missing=0), host shim,
          `link_test` rfu/ir, emulador completo (`6/6`, `5/5`, `linkwireless
          1/1`, IR `1/1`, `shim_diag 1/1`, hazards, `irq_trap_lr`) verdes.
          Próximo passo físico: testar este firmware **release** e enviar o novo
          `boot_debug.txt` (fases/ms) + `ir_debug.txt` se o boot ainda demorar.
      - **29/12 — probe de desempenho/baseline (Fase 0)**:
        `tools/probe/perf_probe/` (`perf_probe.gba`, 56.884 bytes, libgba) +
        `tools/probe/read_perf_sav.py` + `tools/emu/test_perf_probe.py`
        (adicionado à suíte). Mede 60 VBlanks com IRQ de VBlank e Timer3
        (~1 kHz), Timer0 de frames (16384 Hz), loop de CPU em ~1 frame,
        cópia DMA3 de 16 KiB verificada, amostragem de `KEYINPUT` (fase com
        prompt para pressionar botões) e custo de 64 leituras de `SIOCNT`
        (traps do shim quando `wirelessShim=true`), salvando
        `PerfProbeResult` (20 u32, FNV-1a) na SRAM (`SRAM_V113`). No emulador:
        `perf_probe` PASS (`vb=60 t3=1023 frameTicks=16379 cpuIters=46608
        dmaTicks=0 inputChanges=4 sioTicks=6`); `perf_probe_shim` PASS
        (`sioTicks=266`, `trapCount>=64`, ~4,2x mais custo que a leitura nativa
        no modelo virtual). No hardware, rodar com `wirelessShim=false` e
        `wirelessShim=true` e ler o `.sav` com `read_perf_sav.py` para a matriz
        de baseline do Goal.
      - **29/12 — baseline Fase 0 documentada**: criado
        `docs/baseline_fase0.md` com artefatos/hashes (firmware release, shim,
        backup upstream), matriz virtual dos 4 modos (pendências de hardware
        explícitas), corpus por SHA-256 (sem ROMs no repo), evidência da suíte
        e resultados do `perf_probe` (sem/com shim).
      - **29/12 — teste físico do firmware release (`FCCE...`) + regressão do R
        diagnosticada e corrigida no shim IRQ**:
        - Relato do usuário: boot ficou um pouco mais rápido, mas o wireless
          **continua travando ao apertar R**; o **L** no outro console
          funciona. Pedido: comparar com a build em que tudo rodou (`8209913`,
          28/12 10:06).
        - Diff `8209913..HEAD` revisto: para o `LinkWireless_demo` o scanner
          gera exatamente os mesmos 1205 sites (comparado com o scanner de
          `8209913`); a rede (link7/link_channel/rfu_net) não mudou o
          comportamento do caminho R; o que mudou desde `48c1b87` foi o
          **caminho de IRQ comum** do shim (`.Lirq`): antes o frame de IRQ era
          empilhado em `sp_irq` (IWRAM rápida) e só o C rodava na pilha EWRAM;
          em `48c1b87`/`869d7f4` passou a empilhar 56 B na **EWRAM lenta** a
          cada VBlank/Timer IRQ (e `869d7f4` somou mais instruções).
        - Causa raiz do travamento do R: `LinkWireless::waitVBlanks(60)` faz
          polling exato de `VCOUNT == 160` (uma scanline = 1232 ciclos) no loop
          principal; o IRQ de VBlank (e Timer3, ~3–4 por frame) roda o shim
          antes do dispatcher da BIOS. No hardware, com o frame de IRQ na EWRAM
          + código C na FCRAM/EWRAM, o handler passava dos 1232 ciclos e o loop
          principal **perdia o VCOUNT==160 todos os frames**, ficando preso em
          `waitVBlanks` sem nem chamar `onWait` (tela congela ao apertar R). O
          host `L` fica num busy loop que não depende de VCOUNT, por isso
          "funciona". Medição no emulador (ciclos virtuais, 1 ciclo/instr):
          IRQ de VBlank completo = 153 (shim 83) no shim de 8209913, 155 (shim
          85) no atual, e **96 (shim 26)** com o fast path (o emulador não
          modela os waitstates de EWRAM/IWRAM/FCRAM, então a diferença real no
          hardware é muito maior que 2 ciclos virtuais).
        - Correção (`shim/source/shim_entry.s`): `.Lirq` ganhou **fast path em
          assembly** para IRQs comuns: se `SioState.irqMode==0`,
          `forwardOnTick==0`, `RfuState.comstate` não é WAITEVENT(8)/WAITRESP(9)
          e `(REG_IF & 0x80)==0`, restaura `{r0,r1}` e salta direto para
          `0x128` sem empilhar frame nem chamar C. O caminho lento (serial,
          tick, one-shot, espera) voltou a empilhar `r2-r12,lr` em `sp_irq`
          (IWRAM, 48 B, seguro: `0x03007F68..9F`, acima de `0x03007F00`; BIOS
          ainda não empilhou) com `sp_irq` salvo em `r4` e C na pilha EWRAM
          alinhada; retorno 0/1 igual antes. O frame do **trap SWI** continua
          no shim stack EWRAM (12 B em `sp_svc`), preservando o fix do
          `VBlankIntrWait` pós-conexão. `rfu_net.c`: intervalo do diag caiu
          para 2.097.152 ticks (~0,125 s) porque ticks agora só avançam em
          traps/IRQs lentas (com `irDebugLog=true`).
        - Testes: host shim + `link_test` rfu/ir PASS; emulador completo verde
          (6/6, 5/5, linkwireless_demo 1/1, linkwireless_ir 1/1, shim_diag 1/1
          `seq=12 traps=18483`, perf_probe 2/2, hazards, irq_trap_lr).
        - **Novo firmware release**: `open_agb_firm.firm` **158.208 bytes
          (29/12 11:31:39)**, SHA-256
          `BFE86D11AE6339F90814EEAC15518356DD2A8C5444DE7140871C7F4EBB2D8B58`;
          `shim/shim.bin` **15.076 bytes**, SHA-256
          `AF880D9D109E99DBDEDD1ECFDF53DC85393FF33022F38AE197DDAD64B4BB261B`,
          embutido em `0x1FC10`.
      - **29/12 — erro de conexão do `LinkWireless_demo` no hardware
        (fast path já OK: R anima) diagnosticado/instrumentado**:
        - Logs `ir_debug client.txt`/`ir_debug host.txt` recebidos após o
          fast path: cliente `frames=580 crc=0 to=0 ab=0`, `rfu.id=11009
          sent=10 recv=38 drop=5 q=0`, IR `txFrames=10 txBytes=260 rxBytes=1938
          rxDel=43 badF=0 badCrc=0 i2cErr=0`, `traps=3091 ticks=21297584`;
          host `frames=15289`, `rfu.id=17550 sent=62 recv=10 drop=0 q=0`, IR
          `txFrames=62 txBytes=2812 rxBytes=260 rxDel=10`, `traps=99667
          ticks=521960208` (≈31 s ativo; 60 broadcasts = ~30 s em `HOST`).
          Contagem: host enviou 60 broadcasts (46 B) + 2 comandos de 16 B
          (ACK/NACK); cliente recebeu 41 broadcasts + 2 comandos; cliente
          enviou 10 quadros de 16 B (REQ e/ou heartbeats), todos recebidos
          pelo host; sem erros CRC/I2C/IR. Cliente parou cedo (~1,27 s de
          ticks); host ficou em `SERVING`/broadcast por ~31 s sem gerar
          `HOST_SEND` (não entrou em `messageLoop`; só 60 broadcasts + 2
          comandos). O snapshot final foi resetado por `CHECK_ERRORS→activate()`
          (`com=0 st=0 cmd=17`), então não mostrava o handshake.
        - Causas prováveis atacadas (genéricas): (a) `CONNECT_REQ` era enviado
          **uma única vez** e `CONNECT_ACK` perdido no IR deixava o cliente em
          `CONNECTING` para sempre; (b) host **ignorava** `CONNECT_REQ`
          duplicado do mesmo `client_id` em vez de reenviar o ACK; (c)
          `CONNECT` só funcionava se o broadcast ainda estivesse marcado
          `valid` (cache expirado = `ISCONNECTED` devolvia `0x02000000`, que o
          `LinkRawWireless::keepConnecting` interpreta como sucesso e depois
          falha em `finishConnection` → "Connect failed 2"); (d) poll de até 16
          pacotes (`16 × link7Transfer`) e snapshot `ShimDiag` grande podiam
          rodar dentro de trap de **modo IRQ** (ISRs do jogo no `serve()`/
          `messageLoop`), somando latência no handler e podendo estourar
          `cmdTimeout` (15 scanlines) — reforçado pelo relato DS de IRQs
          atrapalhando IPC/FIFO em wireless+áudio.
        - Correções (`shim/source/rfu_model.c`, `rfu_net.c`, `sio_model.c`):
          `CONNECT_REQ` retransmitido em `ISCONNECTED` a cada 0,125 s
          (`RFU_CONNECT_RETRY_CYCLES = 16777216/8`) enquanto `CONNECTING`;
          host reenvia `CONNECT_ACK` idempotente (mesmo devid/slot) em REQ
          duplicado; `CONNECT` aceita entrada expirada do cache de peers e cai
          para probe broadcast (`dst=0xFFFF`) se não achar, aceitando ACK/NACK
          de qualquer host nesse modo; `shim_sio_trap_from_irq()` marca trap de
          modo IRQ e limita poll a 1 pacote por trap de IRQ (normal continua
          4/16). `RfuState` encolhido para caber em `[0x100,0x1500)` (assert
          contra `SHIM_NET_STATE_OFFSET`, antes só checava contra `0x1800` e
          podia invadir `RfuNetState`!); novo `RfuDiagState` em `+0x1700`
          (100 B, não é limpo por `rfu_reset`) guarda o handshake: campos
          `host0NetDevid/host0Ttl/clientReqHost/linkPwrLast/isConnLast/compLast`,
          contadores 16-bit A..J (`reqTx/Rx, ackTx/Rx, nackTx/Rx, hostTx/Rx,
          cliTx/Rx, cliAckTx/Rx, linkPwrCnt, connectCmdCnt/Found/RetryCnt,
          discTx/Rx, bcastRx, hostStartCnt`) e ring de 16 eventos 16-bit
          (CONNECT_CMD/REQ_TX/REQ_RX/ACK_TX/ACK_RX/NACK/RETRY/ISCONN_DONE/
          CONCOMPL/LINKPWR/BCAST_NEW/CLIENT_SEND_RX/TX/HOST_SEND_TX/RX, só os
          3 primeiros de cada tipo de dados entram no ring). `ShimDiag`
          redesenhado para 58 u32 (232 B ≤ `LINK_MAX_PAYLOAD`); `ir_debug.txt`
          ganhou linhas `shim.hs` e `shim.ev` (16 eventos em ordem, mais
          antigo primeiro; slots ainda não usados saem `0000`). `tools/emu/
          virtual_link.py` espelha o novo struct; `shim/test/test_host.c`
          cobre retry de `CONNECT_REQ` e ACK idempotente; `test_linkwireless.py`
          ganhou `linkwireless_handshake_loss` (dropa 1º REQ e 1º ACK e exige
          reconexão + troca de mensagens); `test_shim_diag.py` valida os novos
          contadores/eventos do host.
        - Testes: host shim PASS (`all shim host tests passed`), `link_test`
          rfu/ir PASS, `linkwireless_handshake_loss` PASS, `shim_diag` PASS
          (`seq=12 traps=17745`); suíte completa do emulador verde
          (`EXIT=0`: test_demo 6/6, test_wireless 5/5, linkwireless 2/2
          [demo + handshake_loss], linkwireless_ir 1/1, shim_diag 1/1,
          perf_probe 2/2, ARM7TDMI hazards, irq_trap_lr).
        - **Firmware release novo**: `open_agb_firm.firm` **158.208 bytes
          (29/12 13:19)**, SHA-256
          `0E1EDCCD7D86239C446358D899D3D9DFF6B9395869A7D7A64E3DD58F1FFA2230`;
          `shim/shim.bin` **17.312 bytes**, SHA-256
          `A1A7B56E0838813171B21CFC017C8CBF2A22A82FB9C7FDEB4558A3DEF509EA96`,
          embutido em `0x1FC10` (corpo idêntico).
      - **Próximo teste físico (pedir ao usuário)**: backup do firm atual no SD
        → copiar o firmware release acima; config `irDebugLog=true`; testar
        `LinkWireless_demo` (host `L` / cliente `R`/`START`/`A`) com sensores
        frente a frente; **anotar a mensagem exata de erro na tela de cada 3DS**
        (ex.: `Connect failed 2/3`, `Accept failed`, `Error`) e, após o erro,
        apertar **DOWN** nos dois (para `activate()` gerar um snapshot final
        com os contadores/eventos preservados) antes de copiar
        `ir_debug.txt` dos dois; confirmar `messageLoop` (`Player #0/#1`,
        `p0/p1`, `A`); enviar `boot_debug.txt` do FireRed/Emerald; rodar
        `perf_probe` e `cave_probe` quando possível.
      - **Probe de cave FCRAM (`tools/probe/cave_probe/cave_probe.gba`,
        56.332 bytes, commit `090720f`)**: testa escrita/leitura de 32/16/8
        bits em `0x09F60000`, `0x09F70000`, `0x09F80000`, `0x09FFFF00` e
        salva `CaveProbeResult` na SRAM (`read_cave_sav.py` lê o `.sav`).
        Resultado no hardware decide se o estado+pilha do shim pode sair da
        EWRAM para a cave FCRAM (eliminando a colisão com jogos comerciais).
        No emulador (ROM read-only por fidelidade) dá `NO`/`sram_ok=1`.
  - **Validação física pendente (requer usuário)**: copiar
    `open_agb_firm.firm` para o SD (backup do anterior), config
    `[advanced] wirelessShim=true` (implica `linkChannel=true`) e
    `LinkWireless_demo.gba` nos dois 3DS; posicionar os sensores IR frente a
    frente (~5–30 cm, linha de visão). Host `L` (Serve), cliente `R`
    (Connect) → `START` → ambos `Player #X (2 total)` → `A` alternado e
    conferir `p0/p1`. Se falhar: checar polaridade/estado do SC16IS750
    (`IODIR=1`, `IOSTATE=0`, `IER[4]=0`), init (`MCR=0x44`, divisor 10), IRQ
    GPIO3_1, taxa/trigger, colisões e distância/iluminação. Ainda não há log
    em tela do core1; se necessário, criar ROM de diagnóstico com contadores.
  - **Otimização do scanner C (`source/arm11/scan_sio.c`, 28/12)**:
    `gprof` no host (`scan_c_host` + `scan_sio.c`) mostrou que `pendingTake`
    levava 87% do tempo (1,00 s de 1,15 s; 12,58M chamadas para o FireRed de
    16 MiB) porque a tabela de 1024 slots enche de estados bogus vindos de
    dados interpretados como código e cada miss (sem Bloom) percorria os 1024
    slots, tocando linhas de cache diferentes (addr+Regs juntos, 233 KiB).
    Mudanças: (a) `pendAddr[1024]` separado de `pendRegs[1024]` (4 KiB quente);
    (b) filtro Bloom de 65536 bits (`pendBloom[2048]`, 2 hashes, nunca limpo
    no take — só em `pendingClear`): `pendingTake` rejeita em O(1) quando o
    endereço nunca foi inserido e `pendingRecord` com tabela cheia pula o
    probe quando o Bloom descarta; (c) contador `pendUsed`. Saída idêntica à
    versão antiga nos benchmarks host; suíte completa do emulador (`6/6`,
    `5/5`, `1/1`, IR `1/1`, hazards ARM7TDMI) + host shim + `link_test`
    rfu/ir passando. Correção sugerida para o boot lento (tela preta) do
    Emerald no hardware, a confirmar com o firmware de diagnóstico.
  - **Fix de trap em modo IRQ (`LR_irq`) + alinhamento de `.Lirq` (29/12,
    ainda não em firmware)**: o `.Ltrap` usava `stmdb sp, {lr}^`/`ldmia sp,
    {r0-r12, lr}^`, que acessam o banco **user** de LR mesmo quando o SWI vem
    de um ISR em **modo IRQ** (SPSR_svc = 0x12). Um trap com `r14` como
    operando (`ldr lr, [SIO]` / `str lr, [SIO]`) corrompia `LR_usr` e lia o
    endereço de retorno da BIOS em vez de `LR_irq`. Agora `.Ltrap` lê o modo
    em `SPSR_svc`: para IRQ troca brevemente via `msr cpsr_c` (CPSR.I já é 1)
    para o modo IRQ, salva/restaura `LR_irq` em `[X-12]`/frame[13] e restaura
    `r0-r12` com `ldmia sp, {r0-r12}` (r8-r12 são compartilhados entre SVC e
    IRQ no ARM7TDMI); para SYSTEM/USER segue com `STM^`/`LDM^` + NOP. O
    `.Lirq` agora reserva 56 B (4+48+4 de padding) para manter `sp` alinhado a
    8 B na chamada AAPCS a `shimIrqC()`; `add sp, sp, #4` antes do `cmp` não
    altera flags. Guardas: `check_blob.py` PASS; teste novo
    `tools/emu/test_irq_trap_lr.py` + `irq_trap_lr_rom.s` (ROM ARM mínimo com
    ISR em modo IRQ executando 4 traps SIO com `r14`; `LR_usr=0xCAFEBABE`
    intacto, `LR_irq` lido/escrito) — falha no `shim_entry.s` antigo
    (`ldr lr` lê `0x138`, o LR da BIOS) e passa no novo
    (`entry_lr=0x138 traps=12 irqs=3`). `shim/shim.bin` **14.300 bytes**,
    SHA-256 `5EAA25A131A6856E13D0E934F8BF69444C6FF0C7A9A6A2E56969F71ED80B8C46`,
    handler `0x09F00020`. Medição `-fstack-usage`: pior cadeia C ~430 B
    (folga nos 2 KiB da pilha do shim). Análise estática: `LinkWireless_demo`
    (1205 sites) e `LinkRawWireless_demo` (291) têm **0 sites com `rd`/base =
    r14** — o fix é real para jogos comerciais (FireRed/Emerald têm o site
    `E594E000`), mas não explica o freeze do R na demo. Refs literais ao topo
    da EWRAM nos ROMs das demos: 0 hits.
- **Plano técnico anterior (histórico, já concluído)**: (a) corrigir a pilha:
  pilha dedicada do shim em EWRAM (`f429378`); (b) construir ambiente virtual
  de testes `tools/emu/` (Unicorn 2.1.4 + Capstone 5; `101b1df`, depois rede
  RFU `7c53182`, v3/scanner/timers `LinkWireless_demo` no commit seguinte).

---

## 1. Objetivo do usuário

1. Clonar `https://github.com/profi200/open_agb_firm` para estudar como implementar
   a função de **wireless link** nesse app.
2. Depois, definir o alvo: **simular o GBA Wireless Adapter (AGB-015) de forma
   geral**, para dar suporte a vários jogos (não apenas um jogo específico).
3. Agora: salvar o contexto da conversa neste arquivo e, sempre que os tokens
   estiverem perto do limite, atualizar e reler este arquivo.

## 2. Ambiente e caminhos

- SO: Windows (PowerShell), working dir `C:\Users\santa`.
- Repositório clonado: `C:\Users\santa\open_agb_firm`
  - GitHub CLI autenticado como **RetroMoi**; fork do usuário:
    `https://github.com/RetroMoi/open_agb_firm` = remote **`origin`**.
  - Upstream: `https://github.com/profi200/open_agb_firm` = remote **`upstream`**.
  - Branch de trabalho atual: **`wireless-adapter`**, criada a partir da branch
    do fork **`wireless-link-channel`** (commit `6e728b0` "Add experimental GBA
    <-> ARM11 channel", base upstream `401c3df`). Publicada no fork como
    `origin/wireless-adapter` (commit inicial `4e33c1c` = docs + scanner +
    probe; tracking configurado com `git push -u`).
  - O fork também tem `master` em `401c3df` (igual ao upstream).
  - Submódulos inicializados: `libraries/libn3ds` (`ccbb6a9`), `libraries/inih`,
    `tools/lgyFbScaler/lodepng`, e `libn3ds/libraries/fatfs`.
  - Branches locais extras de referência: `dleicht-sleep` (fork dleicht branch
    sleep), `dleicht`, `fork-master`, `fork-wireless`.
- Referências clonadas em `C:\Users\santa\references\`:
  - `gba-link-connection` (afska) — docs e implementação do protocolo RFU/link.
  - `gba-rfu-docs` (davidgfnet) — engenharia reversa da camada RF do adaptador.
  - `gpsp` (libretro/gpsp) — implementação completa da emulação do Wireless
    Adapter: `rfu.c` (~1500 linhas), `serial.c`, `link_sio.c`, `link_bus.h`.
  - `roms` — ROMs homebrew pré-compiladas (v8.0.5 do gba-link-connection) usadas
    para validar o scanner (LinkRawWireless_demo, LinkWireless_demo,
    LinkWireless_prof_code_rom/_iwram, LinkCable_basic, LinkUniversal_full).
- Toolchain: **devkitARM instalado no WSL Ubuntu 26.04** (`/opt/devkitpro`,
  grupos `gba-dev` e `3ds-dev`; usar `wsl -d Ubuntu -u root -- bash script.sh`
  com script em arquivo — cuidado com aspas/`$` no PowerShell). No Windows
  nativo não há devkitPro; há `py`/`python`, git e WSL (root funciona sem senha).
  Para compilar: `. /etc/profile.d/devkit-env.sh` + PATH com
  `$DEVKITARM/bin:$DEVKITPRO/tools/bin` (ver `tools/probe/sio_probe/build_wsl.sh`).
- Probe de hardware criado em `tools/probe/sio_probe/` (ver seção 5).
- Documentos criados no repo:
  - `docs/wireless_link_estudo.md` — estudo inicial (link cable/wireless em geral).
  - `docs/wireless_adapter_estudo.md` — plano detalhado do Wireless Adapter.
  - `docs/contexto_conversa.md` — este arquivo.
- Ferramenta criada (Marco 1): `tools/sio_trap/`
  - `scan_sio.py` — scanner ARMv4T/Thumb-1 de acessos SIO (CLI: texto/JSON).
  - `test_scan_sio.py` — 14 testes sintéticos (todos passando).
  - `README.md` — uso, campos, limitações e próximos passos.
  - Executar testes: `py -3 tools/sio_trap/test_scan_sio.py`
  - Executar scanner: `py -3 tools/sio_trap/scan_sio.py ROM.gba [--format json] [--arm-only|--thumb-only]`

## 3. Resumo técnico já levantado

### 3.1 Arquitetura do open_agb_firm

- **ARM11 (2 cores)**: app (file browser, config, IPS/UPS patches, vídeo via
  LGYFB, input override, áudio CODEC, loop `oafUpdate()`).
- **ARM9**: fica em modo 3DS; `source/arm9/main.c` é só `while(1) __wfi();`;
  atende comandos PXI por IRQ (`libraries/libn3ds/source/arm9/ipc_handler.c`):
  FS, PRNG, RTC, `LGY_prepareGbaMode`, `LGY_setGbaRtc`, `LGY_getGbaRtc`,
  `LGY_backupGbaSave`. Linker em `0x08000040` (AHB RAM baixo, 1 MiB total).
- **ARM7**: executa o GBA nativamente (modo legado LGY) com BIOS de GBA em
  hardware. Boot: overlay de vetores em `ARM7_BOOTCODE` (`a7_vector`/
  `lgy9->a7_vector`, 0x10018080) + stub `_gba_boot` copiado para `0x3007E00`
  (`libraries/libn3ds/source/arm9/lgy7_code.s`). O stub original desliga o
  overlay escrevendo `[0x4700000]=1` e chama SWI 0x01 (RegisterRamReset).
- Janelas do ARM9 para a memória do GBA em modo GBA (GBATEK):
  - `0x08080000` ↔ GBA `0x0E000000` save
  - `0x080A0000` ↔ GBA `0x06000000` VRAM
  - `0x080B8000` ↔ GBA `0x03000000` IWRAM (32 KiB)
  - `0x080C0000` ↔ GBA `0x02000000` EWRAM (256 KiB)
  - AHB RAM é cacheável no MPU do ARM9 (região 1) → precisa invalidate/clean
    de cache para mailbox compartilhado. Heap do ARM9 não deve usar a metade
    superior do AHB durante modo GBA.
- Memória compartilhada ARM9↔ARM11: AXI RAM (`0x1FF80000`, 512 KiB) + PXI
  (`libraries/libn3ds/source/drivers/pxi.c`; `PXI_sendCmd` síncrono; IRQ PXI).
- `lgy11` (0x10141100): `pad_sel/pad_val` (override input), `gpio_sel/val`,
  `sleep`, etc. `CFG11_TWLMODE_HID_IRQ` (0x1014110A) é espelho do KEYCNT do GBA
  (pode ser abusado como canal ARM7→ARM11 de 16 bits).
- Sem suporte a link/SIO no código. README lista "GBA serial port (aka Link
  Cable)" como limitação de hardware.
- Maintainer (Discussion #100): link cable sobre Wi-Fi não funciona pelo timing;
  único caminho é patch pesado dos jogos; Wireless Adapter "may work but still
  requires lots of patching".
- `libn3ds` Wi-Fi: `libraries/libn3ds/source/arm11/drivers/wifi/wifi.c` só liga o
  chip e chama `SDIO_init()`; tem `// TODO: WiFi init here.` (sem stack 802.11/
  IP). Não há driver de IR no libn3ds (só GPIO/I2C/timers).

### 3.2 Descoberta importante (fork dleicht, branch `sleep`)

- Em `profi200/libn3ds@2a9a72b8` (usado pelo fork `dleicht/open_agb_firm`,
  branch `sleep`), o stub ARM7 **não desliga** o overlay de BIOS; o overlay de
  32 bytes copia os vetores originais da BIOS e o ARM9 pode **reescrever
  `a7_vector[0..7]` em runtime** (o fork redireciona o vetor de IRQ para sleep
  via `LGY_setGbaStopVector`). Isso viabiliza o mecanismo de trap por SWI.

### 3.3 Wireless Adapter (AGB-015) — pontos-chave

- Registradores SIO: `SIOCNT 0x04000128`, `SIODATA32_L/H 0x04000120/22`,
  `RCNT 0x04000134` (GPIO p/ reset e linhas SI/SO), `SIODATA8 0x0400012A`,
  IE/IF/IME em `0x04000200/202/208` (IRQ SIO bit 7).
- Reset via RCNT: `8000 -> 80A0 -> 80A2 -> 80A0`, depois `SIOCNT=5003`
  (normal 32-bit, 2 MHz, IRQ) e `RCNT=0`.
- Login "NINTENDO" (troca de ~10 palavras 32-bit com padrão determinístico).
- Comandos: `0x9966LLCC` + LL palavras de parâmetro → resposta
  `0x9966rrAA` (AA=CC+0x80) + rr palavras; erro `0x996601EE` + código.
- Eventos com clock invertido: `0x27` timeout, `0x28` dados disponíveis, `0x29`
  desconectado.
- Camada rádio (gpSP `rfu.c`): pacotes `RFU1` com tipos BROADCAST, CONNECT_REQ/
  ACK/NACK, DISCONNECT, HOST_SEND, CLIENT_SEND, CLIENT_ACK.
- Jogos compatíveis (~40): Pokémon Emerald/FireRed/LeafGreen, Mario Golf/Tennis
  Advance Tour, Mega Man Battle Network 5/6, Sonic Advance 3, Classic NES
  Series, Hamtaro, Boktai 2/3, etc.

### 3.4 Referência de implementação: gpSP (`references/gpsp`)

- `serial.c`: emulação RFU no nível dos registradores SIO:
  - `write_rcnt` reseta RFU quando `(value & 0x20) && !(oldval & 0x02)`;
  - `write_siocnt` em normal mode/RFU: se start+clock interno, chama
    `rfu_transfer(sent)` imediatamente, grava resposta em SIODATA32 e agenda
    IRQ após `CLOCK_CYC_2MHZ/256KHZ` (x4 se 32-bit); faz lógica de ack SI/SO
    (bits 2 e 3 do SIOCNT);
  - `update_serial` chama `rfu_update(cycles)`.
- `rfu.c`:
  - globais/estado: `rfu_prev_data`, `rfu_comstate`, `rfu_state`, `rfu_buf`,
    `rfu_host`, `rfu_client`, `rfu_peer_bcst`;
  - `rfu_reset()`, `rfu_process_command()`, `rfu_transfer()` (FSM de login e
    comandos), `rfu_frame_update()`, `rfu_receive()`, `rfu_update(cycles)`
    (WAITEVENT/WAITRESP e clock invertido);
  - callbacks de rede: `netpacket_send(client_id, buf, len)` e
    `netpacket_poll_receive()`; protocolo de rede `NET_RFU_*` com header
    `0x52465531` ("RFU1");
  - modelo de filas por cliente e broadcasts com TTL.
- Licença: GPLv2-or-later (compatível com GPLv3 do open_agb_firm).

### 3.5 Canal GBA↔ARM11 experimental já existente no fork (`wireless-link-channel`, commit `6e728b0`)

- Arquivos adicionados nessa branch: `include/link_proto.h`,
  `include/arm11/link_channel.h`, `source/arm11/link_channel.c`,
  `include/arm11/oaf_link.h`, `source/arm11/oaf_link.c`, `gba/linktest/*`,
  `tools/link_test/*`; config `linkChannel` (advanced, default false; desliga
  `colorProfile`; roda na core 1 via `__systemBootCore1`; integração em
  `open_agb_firm.c` em `oafInitAndRun`/`oafUpdate`/`oafFinish`).
- Fios: ARM7→ARM11 por **KEYCNT bits 0-9** vistos pelo ARM11 em
  `LGY11 padcnt` (`readKeycnt` com dupla leitura); ARM11→ARM7 por
  `pad_val` com override total (`pad_sel=LINK_WIRE_MASK`) durante frames.
  Layout: bits 0-7 data, bit 8 clock, bit 9 active; `LINK_HELLO`/`ACK` (0xA5/0x5A);
  frames request (`cmd,seq,len,payload,crc16`) e response (`status,len,payload,crc16`),
  CRC16-CCITT-FALSE (`linkCrc16`), retry idempotente por `seq` (seq 0 = sem cache),
  comandos `INFO(0x01)`, `ECHO(0x02)`, `STATS(0x03)`.
- Lado GBA: `gba/linktest/source/link7.c` (`link7Transfer`; salva/restaura KEYCNT;
  `Link7Result`: OK/NO_ANSWER/TIMEOUT/BAD_CRC/REMOTE_CRC/BAD_CMD).
- Testes: ROM `gba/linktest` (main.c mede ok/bad/bytesPerSec/maxUs, ghostKeys) e
  host `tools/link_test` (libmgba; modos clean/skew/noise/stall/late/off; faz
  `mCoreLoadFile` e roda a FSM real `linkChannelStep`). O commit diz **"Not tested
  on hardware yet"**. NÃO testamos nem compilamos essa branch ainda após o setup
  do WSL/devkitARM.
- Relação com nosso plano do Wireless Adapter: pode servir como transporte
  GBA↔ARM11 (ou inspirar handshake/CRC/frames), mas durante frames sobrescreve o
  KEYINPUT (esconde botões do jogo; o teste salva/restaura KEYCNT) e usa a core 1
  (conflita com `colorProfile`). Para o shim SIO/RFU, o caminho ARM7→ARM9 via
  EWRAM/AHB continua preferível para baixa latência; o canal KEYCNT pode ser útil
  para comandos/eventos ou para os testes de hardware (ex.: validar overlay/SWI).
- Nada desse canal foi alterado/integrado por nós ainda; apenas baseamos a branch
  `wireless-adapter` nela e adicionamos nossos docs/tools por cima.

## 4. Arquitetura/plano definido (Wireless Adapter genérico)

Objetivo: emular o adaptador de forma **agnóstica de jogo**, sem patch por jogo da
lógica de rede.

1. **Interceptação genérica via SWI (ARM7)**:
   - Manter overlay de vetores persistente (como no fork dleicht).
   - Vetor SWI (slot 2 / 0x08) = `ldr pc, [pc, #0x0C]` (0xE59FF00C) → ponteiro no
     slot 7 (0x1C, FIQ, não usado por jogos GBA) → handler nosso.
   - Scanner ARM/Thumb no carregamento do ROM (ARM11, após IPS/UPS) encontra
     acessos a `0x04000120..0x0400012F` e `0x04000134..0x0400013F` via análise
     de constantes (literal pools/MOV/ADD/ORR) e troca cada instrução de acesso
     por `SWI` do mesmo tamanho:
     - Thumb: `0xDF00|imm8`, imm 0x80..0xFF = ID do site (até 128 sites Thumb);
     - ARM: `0xEF000000|imm24`, preservando condição; imm >= 0x800000 = ID.
     - imm < 0x80 (SWIs BIOS 0..0x32) → handler encaminha para BIOS em `0x140`
       sem alterar registradores/SPSR/LR.
   - Handler consulta tabela de sites (instrução original + metadados) e emula a
     instrução (load/store com/sem writeback, halfword/byte/word), retornando com
     `MOVS PC, LR`.
   - Código/tabela do shim em **cave na FCRAM** (área de ROM do GBA, ex.: topo
     `0x09F00000..`); estado mutável/stack em pequena região reservada no topo da
     EWRAM (~2–4 KiB). `RegisterRamReset` limpa WRAM → reinit preguiçoso por
     word mágica. Riscos: colisão com heap do jogo; ROMs de 32 MiB sem cave.
   - Limitações: não cobre DMA/LDM/STM para o bloco SIO (não usados pelo RFU).
2. **IRQ/timing de SIO**: usar o bloco SIO real do ARM7 como gerador dummy:
   ao interpretar escrita de start no SIOCNT virtual, o shim inicia uma
   transferência real com mesmo modo/baud/32-bit e clock interno; o hardware
   completa (~16 µs @2 MHz / 122 µs @256 kHz), limpa busy e seta IF7; o shim
   espelha o estado virtual e devolve SIODATA32 virtual nos reads trapados.
   Para clock externo (Wait/clock invertido), forçar clock interno na dummy.
   (Confirmar com ROM de probe.)
3. **Modelo RFU roda no ARM7 (shim)**: portar `rfu.c`/`serial.c` do gpSP,
   adaptando `read_ioreg/write_ioreg`, `rfu_transfer`, `rfu_update`, `rfu_reset`,
   callbacks de rede → filas TX/RX no mailbox EWRAM. Rodar no ARM7 evita
   round-trip por palavra SPI; código compilado Thumb/PIC e embutido no FIRM.
   Filas podem ser reduzidas (~2–4 KiB de estado).
4. **ARM9**: relay EWRAM (mailbox do shim) ↔ AXI RAM (ring buffers p/ ARM11),
   tick de frames (~60 Hz) para `rfu_frame_update`, cache maintenance/MPU
   uncached, ativação/desativação do link. Continua em modo 3DS com GBA rodando.
5. **ARM11**: UI/config (ativar wireless link), tabela de peers/node IDs e
   transporte dos pacotes RFU1:
   - Dev: bridge em PC via UDP (harness com o mesmo protocolo RFU1) para validar
     sem rádio.
   - Local: IR primeiro (linha de visada, baixa latência, driver bit-bang via
     GPIO_DATA3 + timers), depois Wi-Fi (subprojeto: libn3ds só tem esqueleto do
     driver SDIO/WiFi).
   - `client_id` do gpSP vira node ID/entrada da tabela de peers.

## 5. Próximos passos (marcos) e estado atual

- **Marco 1 (scanner estático de SIO em Python) — IMPLEMENTADO e validado em
  ROMs homebrew reais** (15/15 testes passando). Feito em 2026-12-27:
  - `tools/sio_trap/scan_sio.py`: varredura linear ARM (palavras) + Thumb
    (halfwords) com rastreamento de constantes por bloco básico; reconhece
    literais PC-relativos, `MOV/MVN/ADD/SUB/AND/ORR/EOR/BIC`, índice com shift,
    writeback pré/pós, `LDRH/STRH/LDRSB/LDRSH` (corrigido bug do bit 22: 1 =
    imediato, 0 = registrador), `LDR/STR/LDRB/STRB`, SWP; ranges SIO
    `0x120..0x12F` e `0x134..0x13F` (exclui KEYINPUT/KEYCNT `0x130/0x132`);
    reset de estado em branch incondicional/BL/BX/POP {pc}/LDM {...,pc}; gera
    `SioSite` com address/mode/mnemonic/access/size/signed/cond/rd/base_reg/
    effective_addr/offset/writeback/raw_insn.
  - **Bug corrigido após validar com objdump**: `LDR Rd,[PC,#imm]` Thumb deve
    alinhar a base para baixo em 4 bytes — `((addr+4)&~3)+imm*4`; antes estava
    `&~1`, o que perdia metade dos literais (instruções em addr%4==2). Após a
    correção os sites quase dobraram nas ROMs reais e o probe passou de 14 para
    30 sites (coerente com o assembly).
  - `tools/sio_trap/test_scan_sio.py`: 15 testes (encoders ARM/Thumb próprios,
    sem toolchain).
  - `tools/sio_trap/README.md`: uso, campos, validação, limitações.
  - Contagens atuais (ARM+Thumb): LinkRawWireless_demo 260; LinkCable_basic 49;
    LinkWireless_demo 824 (49 ARM); LinkWireless_prof_code_rom 461;
    LinkWireless_prof_code_iwram 868 (48 ARM); LinkUniversal_full 836 (49 ARM);
    sio_probe.gba 30.
  - **Ainda falta no Marco 1**: validar em ROMs comerciais; gerar tabela de sites
    + ROM patchado com SWI (aguarda definição do handler SWI).
- **Marco 2 (devkitARM + probe de hardware) — EM ANDAMENTO (2026-12-27)**:
  - devkitARM instalado **dentro do WSL Ubuntu 26.04** (root via `wsl -d Ubuntu
    -u root`): `devkitpro-pacman` + grupos `gba-dev` e `3ds-dev`; toolchain em
    `/opt/devkitpro/devkitARM` (arm-none-eabi-gcc 16.1.0), `gbafix` etc em
    `/opt/devkitpro/tools/bin`. Para usar: `. /etc/profile.d/devkit-env.sh` e
    adicionar `$DEVKITARM/bin:$DEVKITPRO/tools/bin` ao PATH (ver
    `tools/probe/sio_probe/build_wsl.sh`; evitar `bash -c` com aspas duplas
    dentro do PowerShell — usar arquivos `.sh`).
  - `tools/probe/sio_probe/` criado e compilado: `sio_probe.gba` (57 KB,
    título SIOPROBE, game code `SIOS`, maker 01; contém "SRAM_V113").
    Testa: 32-bit/8-bit, 2MHz/256kHz, clock externo (timeout+abort), sequência
    de reset RFU + 1a palavra de login, leitura/escrita RCNT/GPIO, snapshot
    multi-play, IRQ serial via handler próprio. Mede ciclos com Timer 2 e salva
    `ProbeResult` (620 bytes, magic "SIOP", checksum FNV-1a) na SRAM
    `0x0E000000`; resumo na tela ("DONE - press POWER", `sram=OK`).
  - `tools/probe/read_sav.py` criado e testado com `.sav` sintético.
  - Como rodar: copiar `sio_probe.gba` para o SD, abrir no open_agb_firm atual
    (sem modificações), esperar `DONE`, pressionar POWER uma vez (dispara
    `oafFinish`→`LGY_backupGbaSave`), pegar
    `/3ds/open_agb_firm/saves/sio_probe.sav` e rodar
    `py -3 tools/probe/read_sav.py caminho/sio_probe.sav`.
  - **Probe rodou em hardware (foto da tela, 2026-12-27)** — resumo exibido:
    `1 c=5003 t=0156 OK; 2 c=5001 t=085E OK; 3 c=4003 t=00A2 OK;
    4 c=4001 t=0264 OK; 5 c=5000 t=51AB TO; 6 c=5003 t=0142 OK;
    7 c=5003 t=021B OK; irq n=1 if=0000; gpio=9 sram=OK; DONE`.
    - Confirmado: SIO real completa transferência sem parceiro (32-bit 2MHz
      = 342 ciclos ≈ 20,4 µs; 256kHz = 2142 ≈ 127,7 µs); 8-bit 2MHz = 162;
      8-bit 256kHz = 612; gera IRQ serial (handler chamado 1x); clock externo
      fica busy até timeout (forçar clock interno na transferência dummy);
      sequência de reset RFU (RCNT GPIO) + 1a palavra de login funciona.
    - `if=0000` no handler porque o dispatcher do libgba provavelmente já
      reconhece/limpa IF antes de chamar o handler; `n=1` confirma a entrega.
    - **`.sav` lido com sucesso** (`C:\Users\santa\Downloads\sio_probe.sav`,
      checksum OK; detalhes completos em `tools/probe/sio_probe/RESULTS.md`):
      - Testes 1–4/6: `rx32=0xFFFFFFFF`, `rx8=0x00FF`, `IF=0x0080`,
        `SIOCNT final` = config | 0x7 (SI=1), `cycles` 342/2142/162/612/322.
      - Teste 5 (clock externo): timeout, `SIOCNT` fica `0x5084` (start preso,
        SI=1), `IF=0`, `rx32=0xDEADBEEF` inalterado; após abortar (escrever
        `SIOCNT` sem start) fica `0x5004` (start limpo), `IF` continua 0.
      - Teste 7 (IRQ): `irq_count=1` (ISR rodou e limpou IF; por isso `iflags=0`).
      - GPIO: entradas leem `1` (pull-up); saídas leem o valor escrito;
        `SIOCNT.2` espelha o pino SI também em GPIO (`0x80F0`→SIOCNT=0,
        `0x80FF`→4); sequência de reset RFU ok.
      - Multi snapshot: `SIOCNT=0x600C` (bit2 child=1, bit3 SD ready=1),
        `RCNT=0x000F` (pinos em alto).
    - Conclusões: SIO real serve como timer/IRQ dummy (basta iniciar dummy com
      clock interno, mesmo modo/baud); clock externo precisa ser forçado para
      interno; RCNT/SIOCNT virtuais podem seguir o modelo acima; IRQ serial
      entrega de verdade.
  - **Marco 2b (probe 2: overlay persistente + vetor SWI + mailbox ARM9↔EWRAM)
    — em andamento; 2 rodadas de teste no hardware, depuração ativa (2026-12-27)**:
    - Build no WSL: `dma330as` + `ctr_firm_builder` compilados/instalados em
      `/usr/local/bin`; `wsl_build_oaf.sh` gera `open_agb_firm.firm` (~125 KB).
      Submódulo forkado em `RetroMoi/libn3ds` branch **`oaf-wireless-probe`**:
      `5dd008c` (overlay persistente + PROBE_ARM) e `be0b596` (PROBE_QUERY).
      `.gitmodules` do superprojeto aponta `libraries/libn3ds` para o fork.
      Superprojeto branch `wireless-adapter`: commits recentes `54b98fa`,
      `7ee66da`, `5b77d14`.
    - Overlay persistente (`lgy7_code.s`/`lgy9.c` estilo dleicht): **validado em
      hardware** — BIOS SWIs (`VBlankIntrWait`, `CpuSet`, `CpuFastSet`) funcionam
      com overlay ativo (bios1 vb=1 cs=1 cf=1 no teste v2; VBlank medido em
      842697 ticks ≈ 3 frames).
    - `include/probe_mb.h`: mailbox 64 bytes (linha req 0..31, resp 32..63) em
      EWRAM topo GBA `0x0203F000` / ARM9 `0x080FF000`, magic "MBP1"; heartbeat
      `0x0203F800` / `0x080FF800`; comandos PING, SET_SWI, CLR_SWI, GET_VECT, STATS.
    - `source/arm9/main.c`: armado por `IPC_CMD9_PROBE_ARM` (ARM11 envia logo
      após `LGY11_switchMode()`); remapeia MPU região 3 (antes VRAM, não usada
      pelo ARM9) para a página 0x080FF000 como uncached/non-buffered,
      descartando antes linhas de cache antigas; loop de polling + heartbeat;
      `arm9ProbeQuery(out[8])` via `IPC_CMD9_PROBE_QUERY` (recvBuf) devolve
      [armed, count, hbCount, magic, reqSeq, hb, iwramMarker, ackSeq].
      SET_SWI escreve `a7_vector[0]=0xEA000018`, `[7]=handler`,
      `[2]=0xE59FF00C` (`ldr pc,[pc,#0x0C]`); CLR_SWI restaura `[2]=0xEA00004C`
      e `[7]=0xE59FD1A0`.
    - `source/arm11/open_agb_firm.c`: `oafUpdate()` a cada 32 frames chama
      `IPC_CMD9_PROBE_QUERY` e imprime na tela de baixo (ee_printf):
      `PROBE Q f=... / armed=... cnt=... hb=... / magic=... seq=... ack=... /
      hb40=... iwram=...`.
    - `tools/probe/swi_probe/` (ROM v2, `SwiProbeResult` 132 bytes, magic
      "SWIP"): etapas com marcador na linha 5; testes BIOS antes, PINGs,
      SET_SWI, SWIs custom Thumb/ARM (helpers em `source/swi_handler.s`: handler
      ARM com imm<0x80 → salta para 0x140; 0x80 → r0+=0x100; 0x81 → r0+=0x200;
      outros >=0x80 → r0+=0x1000; retorno `movs pc, lr`), BIOS depois, CLR_SWI;
      escreve marcador IWRAM `DEADC0DE` em 0x03007C00 (ARM9 lê em 0x080BFC00).
    - `tools/probe/read_swi_sav.py`: parser v2 (v1 não é mais aceito), checks de
      heartbeat, mailbox, BIOS, vetor, SWIs, etc.
    - **Teste no hardware — rodada 1 (ROM v1 sem etapas)**: travou em
      "running..."; `.sav` mostrou VBlankIntrWait ticks=574986 (funcionou; 1a
      chamada imediata), CpuSet/CpuFastSet OK, mailbox FAIL 0/32 com
      avg≈86.026.206 ciclos/PING (timeout 2M loops; loop do ARM9 martelando o
      barramento; ~2 min até o resumo).
    - **Teste no hardware — rodada 2 (ROM v2 com etapas, MPU uncached, heartbeat,
      timeout 150k)**: `.sav` checksum OK; `bios1 vb=1 cs=1 cf=1`; mailbox FAIL
      0/32; `hb 0>0`; avg≈6.452.127 ciclos/PING (~12 s no total);
      `vblank_before_ticks=842697`; testes de SWI pulados (mb_ready=0).
      Interpretação: latência caiu 13× ao remover invalidate (algo de cache/MPU
      mudou), mas o ARM9 ainda não vê o magic e o heartbeat do ARM9 não aparece
      no GBA — ou o loop do ARM9 não está rodando, ou as janelas ARM9↔EWRAM/IWRAM
      não estão nos endereços assumidos, ou a MPU não tornou a página uncached.
    - **Estado atual (superprojeto commit `5b77d14`; libn3ds `be0b596`)**:
      adicionada consulta `IPC_CMD9_PROBE_QUERY` + prints na tela de baixo; ROM
      v2 com marcador IWRAM; artefatos recompilados em 10:58:
      `C:\Users\santa\open_agb_firm\open_agb_firm.firm` (125440 bytes) e
      `C:\Users\santa\open_agb_firm\tools\probe\swi_probe\swi_probe.gba`
      (57596 bytes). **Aguardando o usuário rodar e enviar foto da tela de baixo
      (PROBE Q) + `swi_probe.sav`.**
      O que olhar: `armed` (flag g_probeArmed), `cnt` (requests processados),
      `hb` (iterações do loop do ARM9), `magic` (leitura ARM9 em 0x080FF000;
      esperado 3142504D), `seq`/`ack`, `hb40` (leitura ARM9 em 0x080FF800),
      `iwram` (leitura ARM9 em 0x080BFC00; esperado DEADC0DE).
      Diagnóstico: armed=0 → PROBE_ARM não chega/arma; armed=1 e hb cresce mas
      magic/iwram=0 → janelas não mapeadas nesses endereços (ou MPU/cache não
      aplicou); magic=3142504D mas ack não acompanha → problema na volta.
    - **Rodada 3 (com `PROBE Q` na tela de baixo) — CONCLUSÃO do mistério**:
      `PROBE Q f=2849 / armed=1 cnt=0 hb=396992338 / magic=00000000 seq=0 ack=0 /
      hb40=00000000 iwram=00000000`.
      - `armed=1` e `hb` enorme → ARM9 armado e loop rodando.
      - `cnt=0`, `magic=0`, `iwram=0` e **`hb40=0` (o ARM9 não lê nem o
        heartbeat que ele mesmo escreve em 0x080FF800!)** → em modo GBA o ARM9
        não acessa as janelas de EWRAM/IWRAM/VRAM do GBA no AHB: leituras
        retornam 0 e escritas são ignoradas. Isso confirma a nota do GBATEK
        ("ARM9 only sees 00h's"); só o save funciona via `gba_save_map =
        LGY9_SAVE_MAP_9`.
      - **Consequência**: descartar a ponte ARM9↔EWRAM. Usar o canal
        **GBA(ARM7)↔ARM11 já existente no fork** (`linkChannel`, KEYCNT/padcnt +
        pad_val/pad_sel, core 1, `include/link_proto.h`, `gba/linktest`). O
        ARM9 continua útil só para escrever `a7_vector` via PXI (vetor SWI).
    - **Limpeza/estado após a rodada 3**: hooks de probe no ARM9/ARM11 removidos
      para o teste do linkChannel; overlay persistente mantido no libn3ds
      (commit `19ccccc`) e espelhado no superprojeto (commit `1984eb9`).
      Firmware limpo compilado em 11:06: `open_agb_firm.firm` (124928 bytes,
      11:06) = fork `wireless-link-channel` + overlay persistente. `gba/linktest`
      compilado: `C:\Users\santa\open_agb_firm\gba\linktest\linktest.gba`
      (57924 bytes, 11:06).
    - **TESTE DO `linkChannel` EM HARDWARE (2026-12-27) — PASSOU**: firmware
      limpo de 11:06 (`open_agb_firm.firm` 124928 bytes, overlay persistente +
      `linkChannel=true` no config.ini) + `gba/linktest/linktest.gba` (57924
      bytes). Tela: `Connected. Protocol v1`; teste1 16B: ok 1000 bad 0,
      22210 B/s, max 2544 us; teste2 0-255B: ok 1000 bad 0, 28979 B/s, max
      9536 us; teste3 com IRQ 3ms+DMA: ok 1000 bad 0, 23694 B/s, max 11672 us;
      `retry 0 skew 0 ghost 0`; `A11 crc 0 tmo 0 abr 0 gl 0`; `link ok`.
      Resultados em `gba/linktest/RESULTS.md`. **Canal GBA↔ARM11 validado em
      hardware** (transporte adotado para o shim RFU; ~22–29 KB/s; latência
      máx 2,5–11,7 ms/frame).
    - **Probe 3 pronto (SWI hook via PXI direto, sem mailbox; aguardando teste
      do usuário)**: `libn3ds` ganhou `IPC_CMD9_SET_GBA_SWI_HOOK = MAKE_CMD9(0,0,1)`,
      `LGY_setGbaSwiHook(handlerAddr)` em `lgy9.c` (escreve `a7_vector[0] =
      0xEA000018`, `[7] = handlerAddr`, `[2] = 0xE59FF00C`) e o case em
      `ipc_handler.c`. No ARM11 (`source/arm11/open_agb_firm.c`),
      `findSwiHookHandler()` varre o ROM carregado em `LGY_ROM_LOC` por
      `0x4C46414F, 0x31485753` ("OAFLSWH1") e retorna o u32 seguinte (endereço
      do handler); após `LGY11_switchMode()` envia `PXI_sendCmd(
      IPC_CMD9_SET_GBA_SWI_HOOK, ...)` se achou. ROMs sem o descritor não são
      afetadas.
      - **Linker GC**: a primeira tentativa com seção fixa `.swi_trap_fixed =
        0x0800F000` gerou LMA errado (0x0e01cd1c) e ROM de 100 MB (revertida);
        `__attribute__((used, retain))` não funciona (GCC do devkitARM ignora
        `retain` com warning). Solução adotada: handler em `.text.swi_trap`
        normal (endereço resolvido pelo linker, `0x08000530`) + descritor
        `g_swiHookDesc` no `.rodata` (offset `0x7c44` na ROM) mantido por uma
        referência forçada em `main()` (`const SwiHookDescriptor *volatile
        descRef = &g_swiHookDesc; (void)descRef->magic0;`). Verificado com
        `nm`/busca na ROM: `OAFLSWH1` presente, ponteiro do handler no offset
        `0x7c4c` = `0x08000530`.
      - **ROM v3** (`tools/probe/swi_probe`, `swi_probe.gba` 56748 bytes, 11:37;
        descritor em `0x7c4c`, handler `0x08000530`):
        `source/swi_handler.s` com `swiTrapHandler` ARM (push r1/r2/r3/r12;
        lê SPSR p/ detectar Thumb; Thumb: `ldrh [lr&~1 - 2] & 0xFF`; ARM: `ldr
        [lr-4]`, `lsr #16`, `& 0xFF`; `imm < 0x80` → restaura e salta para
        `0x140`; `0x80` → `r0 += 0x100`; `0x81` → `r0 += 0x200`; outros →
        `r0 += 0x1000`; retorno `movs pc, lr`) + helpers `thumbSwi80/81`,
        `armSwi80/81` (`swi 0x800000`/`0x810000`), `armCpuSet` (`swi
        0x0B0000`). `main.c` testa: 1) VBlankIntrWait Thumb (3 frames,
        700k–980k ticks), 2) CpuSet Thumb, 3) CpuFastSet Thumb, 4) CpuSet via
        ARM (`armCpuSet` SWI 0x0B), 5) custom Thumb 80/81 (in 0x1000 → out
        0x1100/0x1200) e ARM 80/81 (in 0x2000 → out 0x2100/0x2200); grava
        `SwiProbeResult` v3 (64 bytes, magic "SWIP", version 3, FNV-1a) na SRAM
        e mostra `SWI PROBE v3` com `bios vb/cs/cf/ac`, `vb ticks`, `t80/t81`,
        `a80/a81`, `sram=OK DONE`. `tools/probe/read_swi_sav.py` atualizado
        para v3. README do probe atualizado para v3 (nota: `a7_vector[7]` é o
        slot do FIQ — aceitável no probe pois libgba usa IRQ; no shim real
        preferir `a7_vector[2] = b <handler>` (branch ARM de 24 bits alcança
        0x08000000) para não sobrescrever o FIQ).
      - **BUG encontrado no 1º teste em hardware (2026-12-27, rodada 1 do
        probe 3)**: a tela alternava rapidamente entre "1 vblank (thumb)" e
        "4 cpuset (ARM)" (loop de reboot do ROM). Causa: em ARM a ABI do GBA
        guarda o número do SWI nos **bits 16-23** do imediato de 24 bits; o
        handler versão 11:22 lia os bits 0-23/0-7, e os helpers ARM usavam
        `swi 0x0B`/`swi 0x80`/`swi 0x81` (= imediato nos bits 0-7). Assim
        `swi 0x0B` virava número `0x00` = SoftReset (a BIOS lê os bits 16-23),
        reiniciando o ROM; o loop provou que o hook via PXI funciona e que o
        forwarding Thumb→0x140 funciona (stage 1 esperou ~3 frames, stages 2-3
        passaram). **Corrigido às 11:37**: handler ARM passa a fazer `lsr #16;
        and #0xFF`; helpers ARM viram `swi 0x800000`, `swi 0x810000`,
        `swi 0x0B0000` (`armSwi80 = 0xEF800000`, `armSwi81 = 0xEF810000`,
        `armCpuSet = 0xEF0B0000`). Firmware não mudou (11:23, 124928 bytes).
        **Aguardando novo teste do usuário só com o novo `swi_probe.gba`
        (56748 bytes, 11:37).**
      - **TESTE DO PROBE 3 EM HARDWARE (2026-12-27, rodada 2) — PASSOU**: tela
        `SWI PROBE v3 / bios vb=1 cs=1 cf=1 ac=1 / vb ticks=842725 / t80
        1000>1100 t81 1000>1200 / a80 2000>2100 a81 2000>2200 / sram=OK DONE`;
        parser no `swi_probe.sav` (32768 bytes): checksum OK e todos os 9 checks
        PASS; VBlank 842725 ticks (3 frames). Salvo em
        `tools/probe/swi_probe/RESULTS.md`. **Trap SWI genérico validado em
        hardware** (hook via PXI + forward BIOS Thumb/ARM + custom 0x80/0x81
        Thumb/ARM + SRAM). Próximo: **Marco 3 — shim RFU no ARM7** (usar o
        trap SWI + canal KEYCNT `linkChannel` como transporte com o ARM11).
    - **Marco 3a — shim RFU v1 implementado (2026-12-27, aguardando teste em
      hardware)**: nova pasta `shim/` com blob ARM7 fixo em `0x09F00000`
      (8.580 bytes, `.text` apenas, sem `.data`/`.bss`; handler SWI em
      `0x09F00020`):
      - `shim/source/shim_entry.s`: entrada SWI ARM (`imm<0x80` → salta para
        `0x140` preservando tudo; `imm>=0x80` → salva r0-r12 e chama
        `shimTrapC(imm, frame, spsr)`; retorna `movs pc, lr`).
      - `shim/source/sio_model.c`: shadow de SIODATA32/SIOCNT/SIODATA8/RCNT,
        `write_siocnt`/`write_rcnt` estilo gpSP (`serial.c`), transferência
        master chama `rfu_transfer()` e completa imediatamente (limpa bit7,
        seta SI bit2; sem IRQ7/IF7 real por enquanto), emulador de instruções
        trapadas Thumb+ARM (LDR/STR/LDRH/STRH/LDRB/STRB/LDRSB/LDRSH, imediato
        e registrador, writeback pré/pós, SWP/SWPB), tempo por `VCOUNT`
        (linhas × 1232 ciclos → `rfu_update`; wrap = frame →
        `rfu_frame_update`), WAITEVENT/WAITRESP entregue por polling (modo
        slave + start bit → `rfu_update` escreve SIODATA32 e limpa bit7).
      - `shim/source/rfu_model.c`: porte do `rfu.c` do gpSP (login, comandos
        0x10..0x3d, filas host/cliente de 16 pacotes, broadcasts, eventos
        Wait, `rfu_net_receive`); estado inteiro em EWRAM
        (`SioState` em `0x0203E000`, `RfuState` em `0x0203E100`, total
        ~5,2 KiB de 8 KiB), init preguiçoso por magic `"SHIM"`; rede via
        `rfu_net_send()`/`rfu_net_poll()` (stubs fracos por ora).
      - `shim/source/shim_libc.c` (memset/memcpy/memmove/memcmp),
        `shim/shim.ld` (cave `0x09F00000` len 0x8000), `shim/Makefile`
        (`make` gera `shim.bin` + `shim_blob.h`, falha se houver `.data/.bss`),
        `shim/tools/embed.py`.
      - **Testes host** (`shim/test/test_host.c`, `run_host_test.sh`): mmap em
        `0x0203E000`/`0x09F08000`, sites sintéticos Thumb/ARM com encodings
        reais; testa registradores, login (10 passos), HELLO, comandos
        (SYSVER/SYSSTAT/SYSCFG/HOST_START/BCST_DATA/LINKPWR/HOST_ACCEPT/
        HOST_STOP+erro), Wait host (0x99660128/0F0F/80000000), Wait
        desconectado (0x99660129/0F/80000000), CONNECT/BCRD_FETCH com peer
        fake, timeouts de cliente, broadcast (RFU1 36 bytes) e CONNECT_REQ→
        CONNECT_ACK no hook de rede: **todos passando**.
      - **Firmware**: `source/arm11/open_agb_firm.c` ganhou
        `setupRfuShim(rom, size)`: procura descritor `"OAFL"(0x4C46414F)
        "RFU1"(0x31554652) tableAddr countThumb countArm`; valida
        `ShimSiteTable` (`SITE`, v1), copia `g_shimBlob` para
        `0x09F00000` e a tabela para `0x09F08000`, patcheia sites (Thumb
        `0xDF00|(0x80+i)`, ARM `(orig&0xF0000000)|0x0F000000|((0x80+i)<<16)`
        preservando cond) e devolve `handlerAddr` (0x09F00020) para o
        `IPC_CMD9_SET_GBA_SWI_HOOK` (fallback `OAFLSWH1` do probe 3 mantido).
        `arm11/Makefile` inclui `../shim/include ../shim` e roda
        `make -C shim all` para gerar `shim_blob.h` antes de compilar.
        Firmware compilado: `open_agb_firm.firm` **133.120 bytes (12:19)**.
      - **Probe 4** (`tools/probe/rfu_probe/`): `main.c` (driver
        LinkSPI/LinkRawWireless-like com acessos SIO reais, guardas por
        contagem), `arm_helpers.s` (ldr/str/ldrh ARM em SIODATA32/SIOCNT),
        `append_sites.py` (roda `scan_sio.py` → 64 sites Thumb + 3 ARM,
        anexa `ShimSiteTable` + descritor `OAFLRFU1`; descritor em
        `0xED2C`, tabela em `0x0800E51C`), `build_wsl.sh`; ROM final
        `rfu_probe.gba` **60.736 bytes (12:17)**. Testa login, SYSVER,
        SYSSTAT idle/host, SYSCFG, HOST_START, HOST_ACCEPT, acessos ARM,
        Wait host (evento 0x99660128), HOST_STOP+erro (0x996601EE/1), reset +
        Wait IDLE (evento 0x99660129); grava `RfuProbeResult` (64 bytes, magic
        `RFUP`, flags bits 0..10, traps count lido de 0x0203E014 + checksum
        FNV-1a) na SRAM; parser `tools/probe/read_rfu_sav.py` (testado com
        save sintético). README do shim e do probe criados.
      - **Aguardando teste do usuário**: copiar `open_agb_firm.firm` (133.120
        bytes, 12:19) + `tools/probe/rfu_probe/rfu_probe.gba` (60.736 bytes,
        12:17) para o SD (backup do firmware anterior; `linkChannel=false`
        recomendado), rodar `rfu_probe.gba`, foto da tela
        (`flags=07FF/07FF ... DONE`) + `rfu_probe.sav` para
        `py -3 tools/probe/read_rfu_sav.py`. Se falhar: `traps=0` indica hook
        não executado; reboot/`running...` indica problema ao executar a cave
        `0x09F00000`; bits faltando + valores salvos indicam qual etapa do
        modelo falhou.
      - **BUG no 1º teste em hardware (2026-12-27, rodada 1 do probe 4)**:
        `ARM11(0) exception data abort`, `FAR=09F00008`, `DFSR=00000805` (write
        translation fault), `r0=09F00000 r1=1FF9B204 (g_shimBlob)
        r2=00002184 (SHIM_BLOB_SIZE)`. Causa: no ARM11 o FCRAM fica em
        `FCRAM_BASE = 0x20000000` (`LGY_ROM_LOC`), e não em `0x08000000`;
        `setupRfuShim()` usava os endereços GBA `0x09F00000`/`0x09F08000`
        direto como ponteiros ARM11 (região não mapeada). **Corrigido às
        12:57**: `cave = LGY_ROM_LOC + (SHIM_CAVE_BASE - 0x08000000)` e
        `siteTbl = LGY_ROM_LOC + (SHIM_SITE_TABLE_BASE - 0x08000000)`; guarda
        extra `size <= SHIM_CAVE_BASE - 0x08000000` (ROMs de 32 MiB ficam sem
        shim por enquanto). Firmware recompilado: **133.120 bytes (12:57)**;
        `rfu_probe.gba` não mudou (60.736 bytes, 12:17). **Aguardando novo
        teste do usuário só com o firmware novo.**
      - **TESTE 2 EM HARDWARE (firmware 12:57, rfu_probe 12:17) — rodou, mas
        todos os checks RFU falharam**: tela `RFU PROBE v1 / flags=0400/07FF
        / login=0 ver=0 ... sram=1 ... err=00000000/0 traps=138`; parser:
        checksum OK, só `SRAM gravada/lida` PASS, `arm=0x04000120` (valor
        literal do ponteiro, não o dado lido). O jogo NÃO crashou e a cave
        executou (nenhum data abort). Diagnóstico: (a) o scanner Python linear
        perdeu vários acessos SIO gerados pelo GCC -O2 em cabeçalhos de loop
        (ex.: em `reverseAck`, o `ldrh r2,[r1,#0]` do loop foi omitido porque
        havia um `b.n` antes e o scanner reseta constantes em branches
        incondicionais; sites 0x08000304/316/etc. ausentes) → acessos não
        patcheados iam para o SIO real; (b) possível tabela de sites não
        visível/emulação não aplicada (arm_val=literal). **Probe v2 (15:05,
        61.088 bytes)**: todos os acessos SIO passam por helpers asm
        `sio_helpers.s` (6 sites Thumb: rd/wr SIOCNT, SIODATA32, RCNT) +
        `arm_helpers.s` (3 ARM) → scanner encontra exatamente 6 Thumb + 3 ARM
        (sem falsos negativos); adiciona espera de 3 frames antes do 1º acesso
        (garante hook PXI instalado) e diagnóstico na SRAM (`state_magic`
        0x0203E000, `tbl_magic` 0x09F08000, counts, `test_rd` após
        wrSiodata32(0x11223344), `test_traps`, siocnt/siodata32/rcnt);
        `RFU_PROBE_VERSION=2`, `RfuProbeResult` 100 bytes; parser atualizado
        (v2, imprime diagnóstico e avisos). **Aguardando teste do usuário com
        o firmware de 12:57 (inalterado) + `rfu_probe.gba` novo (61.088 bytes,
        15:05).** Observação para o futuro scanner C: usar dataflow por
        blocos/CFG em vez de sweep linear com reset em branch.
      - **TESTE 3 EM HARDWARE (firmware 12:57, rfu_probe v2 15:05) — diagnóstico
        decisivo**: `flags=0400/07FF`, `traps=175`, `tr=04000120`,
        `st=4D494853` (SHIM ok), `t=2` (2 traps no estágio 0),
        `tb=45544953 6/3` (tabela SITE visível no GBA, counts certos),
        `sc=0000 sd=00000000 rc=0000` → handler rodou, tabela visível, mas a
        instrução original não foi emulada (siodata32 continuou 0 e
        rdSiodata32 devolveu o endereço literal). **CAUSA RAIZ achada no
        `shim/source/shim_entry.s`**: o handler calculava o índice do trap em
        r0, mas fazia `pop {r0, r1}` (restaurando o r0 do chamador) ANTES de
        chamar `shimTrapC(imm=r0, ...)`; assim o C recebia `imm = r0 do
        chamador` (ex.: 0x04000120 → idx 0x20 ≥ countThumb 6 → nenhum site
        executado; em `wrSiodata32(0x11223344)` idx=0x44). **Corrigido às
        15:18**: `.Ltrap` agora só faz `pop {r0,r1}; push {r0-r12,lr};
        mov r0,sp; mrs r1,spsr; bl shimTrapC` e o `shimTrapC(u32 *frame,
        u32 spsr)` (shim_main.c) extrai o imm8 do próprio SWI salvo em
        `frame[13]` (LR): Thumb `*(u16*)((lr&~1)-2) & 0xFF`, ARM
        `(*(u32*)(lr-4)>>16) & 0xFF`, e chama `shim_sio_site(imm, frame,
        spsr)`. Blob novo 8.620 bytes (header 0x21AC), host tests passando.
        Firmware recompilado: **133.120 bytes (15:18)**; `rfu_probe.gba` não
        mudou (61.088 bytes, 15:05). **Aguardando teste do usuário só com o
        firmware novo.**
      - **TESTE 4 EM HARDWARE (firmware 15:18, rfu_probe v2 15:05) — 10 de 11
        checks PASSARAM**: `flags=05FF/07FF`: login, SYSVER (00830117),
        SYSSTAT idle/host (host=010023D3), SYSCFG, HOST_START, HOST_ACCEPT,
        Wait host (99660128 0F0F), HOST_STOP+erro (996601EE/1), reset+Wait
        IDLE (99660129 0F), SRAM OK; diagnóstico `tr=11223344 st=4D494853
        t=2`, `tb=45544953 6/3`, `traps=775`, `sd=11223344`; parser mostrou
        `arm=0x87654321` (ARM ldr/str word OK). **Único FAIL: `arm` (bit 9,
        estágio 7)**. Causa: no `armExec` (shim/source/sio_model.c) a
        semântica do bit I (bit 22) das transferências ARM de halfword/byte
        com sinal estava INVERTIDA: na codificação ARM real, I=1 significa
        deslocamento imediato (immH:immL) e I=0 significa registrador (Rm).
        Assim `ldrh r0,[r0]` (`armReadSiocnt`, 0xE1D000B0, I=1) foi tratado
        como offset de registrador (base+regs[0] = 0x08000250) em vez de
        imediato 0 → v3 sem bit 12 → flag ARM_RW não setada (os testes host
        mascaram o bug porque usavam encodings sintéticos errados,
        0xE19100B0/0xE18100B0). **Corrigido às 23:39**: condição invertida
        em `armExec` (if (I) imm8 else regs[Rm]); testes host atualizados com
        encodings reais (STRH 0xE1C100B0, LDRH 0xE1D100B0, LDRSH 0xE1D100F0,
        STRH pós-indexado 0xE0C100B2) + teste novo de LDRH com offset de
        registro (0xE19100B2) — todos passando. Firmware recompilado:
        **133.120 bytes (23:39)**; blob 8.620 bytes; `rfu_probe.gba` não
        mudou (61.088 bytes, 15:05). **Aguardando teste do usuário só com o
        firmware novo (esperado flags=07FF/07FF).**
      - **TESTE FINAL EM HARDWARE (firmware 23:39, rfu_probe v2) — PASSOU
        TUDO**: tela `RFU PROBE v2 / flags=07FF/07FF / login=1 ver=1 stat=1
        cfg=1 / host=1 acc=1 wait=1 stop=1 / disc=1 arm=1 sram=1 /
        ver=00830117 host=010023D3 / wait=99660128 00000F0F /
        disc=99660129 0000000F / err=996601EE/1 traps=775 /
        tr=11223344 st=4D494853 t=2 / tb=45544953 6/3 /
        sc=0000 sd=11223344 rc=0000 / DONE`; parser: checksum OK e todos os
        11 checks PASS (`arm=0x87654321`). Resultados em
        `tools/probe/rfu_probe/RESULTS.md`. **Marco 3a validado em hardware**:
        trap SWI + tabela de sites na cave FCRAM + modelo SIO virtual + modelo
        RFU (gpSP) em polling, Thumb e ARM.
      - **Scanner C no ARM11 (2026-12-27/28, feito e validado no host)**:
        `include/arm11/scan_sio.h` + `source/arm11/scan_sio.c` (compila no
        firmware ARM11 e no host com gcc; `SioSite` com address/rawInsn/
        effectiveAddr/offset/mode/load/size/signed/cond/rd/base/writeback/
        swp; `sioScanRom(rom, size, base, SioScanList*)`). Porte fiel do
        `scan_sio.py` + **estados pendentes de branch** (`PEND_SLOTS=128`):
        em B/Bcc com alvo para frente guarda o estado de constantes
        (merge conservador) e aplica ao atingir o alvo, mas só se adicionar
        bits conhecidos e sem conflito com o estado linear (evita estados
        falsos vindos de dados saltando para dentro do código; achado no
        LinkCable_basic: branch de dado em 0x0800007A para 0x080004EE; com
        filtro, `missing=0` em todas as ROMs). Ferramentas host:
        `tools/sio_trap/scan_c_host.c` (CLI), `compare_scan.py`,
        `test_pending.py` (blob sintético: C acha 1 site, Python 0),
        `run_scan_all.sh` (compila com `-Wall -Wextra -Werror` e roda tudo).
        Resultados (`missing=0` em todas): rfu_probe 9=9; LinkCable_basic
        49→53; LinkRawWireless_demo 260→282; LinkWireless_demo 824→1186;
        prof_code_rom 461→640; prof_code_iwram 868→1239; LinkUniversal_full
        836→1149; extras conferidos por disassembly (loops de polling e código
        ARM: ex. 0x080134F4 `ldrh r2,[r3,#0x28]`). Firmware recompilou com o
        scanner incluído (133.120 bytes, 23:51; ainda não chamado pelo
        `setupRfuShim`). Commit/push feitos.
      - **Tabela v2 por endereço + integração no firmware (2026-12-27/28,
        aguardando teste em hardware)**: `shim/include/shim_config.h` ganhou
        `ShimSiteTableHeader {magic,version,countThumb,countArm}` e
        `ShimSiteV2 {addr,origInstr}` (v2: arrays thumb/arm ordenados por
        endereço). `shim/source/sio_model.c` (`shim_sio_site`) detecta
        `version==2`: calcula `insnAddr` pelo LR salvo em `frame[13]`
        (`(lr&~1)-2` Thumb / `lr-4` ARM), busca binária (`findSiteV2`) na
        tabela do modo e emula a instrução original; `version==1` (probe)
        mantido. Teste host novo `testV2Table()` (Thumb store/load e ARM
        store por LR + endereço desconhecido) passando. Firmware
        (`source/arm11/open_agb_firm.c`): `setupRfuShimScanned(rom, size)`
        roda `sioScanRom()` (malloc até 4096 sites), copia `g_shimBlob` para
        a cave, monta tabela v2 em `0x09F08000` e patcheia todos os sites
        com SWI único (Thumb `0xDF80`; ARM `(orig&0xF0000000)|0x0F800000`);
        exige `romSize <= 0x1F00000` (ROM padded ≤16 MiB, cave livre).
        Config: novo `wirelessShim` (`bool`, padrão `false`) em
        `include/arm11/config.h` / `source/arm11/config.c` (seção
        `[advanced]`; template atualizado). Em `oafInitAndRun`: descritor
        OAFLRFU1 tem prioridade; se ausente e `wirelessShim=true`, usa o
        scanner; fallback OAFLSWH1. Blob novo 9.036 bytes; firmware
        **141.312 bytes (23:54)**. Verificado no host que os 282 sites Thumb
        do `LinkRawWireless_demo.gba` batem com as instruções originais
        (patched bytes `80df`). **Próximo teste do usuário**: firmware novo
        + `C:\Users\santa\references\roms\LinkRawWireless_demo.gba` no SD +
        `wirelessShim=true` em `[advanced]` do config.ini (`linkChannel=false`);
        abrir o demo, apertar START (reset/activate do adapter) e ver os logs
        de login/HELLO e estado `AUTHENTICATED` (comandos síncronos pelo
        menu A, ex. 0x19 StartHost). Observação: modo async/IRQ do demo
        ainda não funciona (shim v1 sem IF7/tick).
      - **Teste do caminho genérico (probe clean, 28/12)**: `rfu_probe_clean.gba`
        (59.004 bytes, sem descritor OAFLRFU1) com firmware 23:54 +
        `wirelessShim=true` → **PASSOU TUDO** (`flags=07FF/07FF`,
        `tr=11223344 st=4D494853 t=2`, `tb=45544953 6/3`, `traps=775`):
        scanner C + tabela v2 por endereço + patch + hook PXI validados em
        hardware.
      - **BUG no LinkRawWireless_demo (28/12, 1º teste)**: login falhava no
        pacote 3 com `received 0xFFFFFFFF`. Diagnóstico via disassembly:
        `pingAdapter`/`activate` usam r4 (callee-saved) para o ponteiro de
        RCNT carregado ANTES de chamadas BL (logs); o scanner limpava TODOS
        os registradores em BL, perdendo os acessos 0x0800D9DA/D9DE (SO out),
        D9F8/D9FC (SD out), DA16/DA1A (SD high) e DA86/DA8C (RCNT &= ~0x8000)
        → sombra RCNT ficava em 0x8000 (modo GPIO) e writeSiocnt não
        processava os transfers (start bit preso → cancel/timeout → noData
        0xFFFFFFFF). Correção no `scan_sio.c`: `regsResetCaller()` — em
        BL/BLX (Thumb format 19 prefix e ARM BL) limpa só r0-r3/r12,
        preservando r4-r11. `LinkRawWireless_demo` passou de 282 → 290 sites
        (inclui os 8 de RCNT); compare segue com `missing=0` em todas as ROMs
        (LinkWireless_demo 1164, prof_rom 628, prof_iwram 1222,
        LinkUniversal_full 1140, LinkCable_basic 53). Firmware recompilado:
        **141.312 bytes (00:15, 28/12)**. **Aguardando novo teste do demo com
        o firmware novo.**
      - **LinkRawWireless_demo com scanner C (28/12) — PASSOU**: firmware
        00:15 + `LinkRawWireless_demo.gba` (147.808 bytes) com
        `wirelessShim=true`; ao apertar START o demo mostrou
        `state = AUTHENTICATED P0` e `> resetting adapter... < success :)`
        (login 10 pacotes + HELLO + troca 2 Mbps). **Caminho genérico
        validado em ROM de terceiros** (290 sites Thumb, tabela v2, hook
        PXI). Registrado em `tools/probe/rfu_probe/RESULTS.md`.
      - **Demo menu (28/12)**: 1ª tentativa deu `< failure :(` em `0x10 (Hello)`
        e `0x13 (SystemStatus)` logo após o reset; na tentativa seguinte
        **funcionaram** (provável estado transitório/uso, não reproduzido;
        revisitar se voltar a ocorrer). O reset/`AUTHENTICATED` continua ok.
      - **PRÓXIMO MARCO — IRQ7/IF7 real + tick (modo IRQ/assíncrono) —
        DESENHO**: (1) hook de IRQ no vetor 6 via overlay: em
        `LGY_setGbaSwiHook` (libn3ds) escrever `a7_vector[6] = 0xE51FF004`
        (`ldr pc,[pc,#-4]` → slot 0x1C = mesmo handler H do SWI). Em
        `shim_entry.s`, `shimSwiTrap` detecta modo IRQ (`mrs cpsr; and #0x1F;
        cmp #0x12`): salva r0-r12,lr na pilha IRQ, chama
        `shimIrqC()` → `shim_sio_irq_handler()` (retorna 0=forward, 1=swallow):
        0 → restaura regs e `ldr pc, =0x128` (BIOS IRQ dispatcher, IF
        intacto); 1 → restaura e `subs pc, lr, #4`. SWI path inalterado.
        (2) gerador de IRQ7: usar o bloco SIO real como dummy (RCNT=0,
        SIOCNT normal mode + bit14 IRQ + start; 8-bit 2MHz = 67 ciclos p/
        IRQ de jogo; 32-bit 256kHz = ~2097 ciclos/~125 µs p/ tick periódico).
        Estado novo no `SioState` (EWRAM): `irqMode` (0 nenhum, 1 one-shot
        jogo, 2 tick), `forwardOnTick`. `requestGameIrq()`: se nada em voo,
        arma one-shot rápido; se tick em voo, marca forwardOnTick. No
        handler IRQ: se one-shot/forwardOnTick → retorna 0 (forward ao BIOS,
        IF7 fica p/ o jogo); se tick → limpa IF7 (`REG_IF=0x80`), chama
        `shim_sio_update_time()`/`rfu_update` e `updateTickState()`: se o
        modelo entregou palavra (rfu_update retornou IRQ) `requestGameIrq()`
        arma one-shot e o handler engole o tick; senão rearma tick se
        necessário. (3) `writeSiocnt`: transferência master com bit14 setado
        → chama `requestGameIrq()` após completar virtual (IF7 real chega em
        ~4-16 µs); `sioPostAccess`/`shim_sio_update_time` passam a olhar o
        retorno de `rfu_update()` (entrega em WAITEVENT/WAITRESP) e chamar
        `requestGameIrq()`. `updateTickState()` (chamado após cada trap/IRQ):
        arma tick longo se `(comstate==WAITEVENT||WAITRESP) && (siocnt &
        0x4000) && !(siocnt & 1)` e IME/IE7 reais habilitados; polling
        (bit14=0) continua sem ticks (probes v2 intactos). Testar primeiro
        com probe de IRQ (ISR serial com `irqSet(IRQ_SERIAL,...)`): transfer
        master async e Wait em modo slave esperando IRQ sem polling; depois
        opções async do LinkRawWireless_demo.
      - **Depois**: transporte RFU pelo canal KEYCNT (`rfu_net_send/poll`) e
        testes com dois 3DS/PC harness; ROMs >16 MiB (outra cave); otimizar
        scanner no boot.
      - **IRQ7/IF7 real + tick implementado (28/12 00:37, aguardando teste
        em hardware)**: `libn3ds` `LGY_setGbaSwiHook` agora também escreve
        `a7_vector[6] = 0xE51FF004` (`ldr pc,[pc,#-4]` → slot 0x1C = mesmo
        handler do SWI). `shim_entry.s`: `shimSwiTrap` checa `CPSR & 0x1F`:
        modo IRQ (0x12) → `.Lirq` (push r2-r12,lr; `bl shimIrqC`; retorno
        0 → restaura e `ldr pc, =0x128`; 1 → restaura e
        `subs pc, lr, #4`). `shim_main.c: shimIrqC()` →
        `shim_sio_irq_handler()`; `rfu_model: rfu_is_waiting()`. Em
        `sio_model.c`: `SioState` ganhou `irqMode` (0/1 one-shot/2 tick) e
        `forwardOnTick`; bloco SIO real usado como gerador de IRQ
        (`realSioArm`: RCNT=0, SIOCNT=0, data dummy; one-shot rápido
        `0x4083` = 8-bit 2MHz + IRQ + start ~67 ciclos; tick `0x5081` =
        32-bit 256kHz ~125 µs). `requestGameIrq()` (após transferência
        master com bit14 em `writeSiocnt`, e quando `rfu_update()` retorna
        IRQ em `shim_sio_update_time`/`sioPostAccess`): se nada em voo arma
        one-shot (irqMode=1); se tick em voo marca `forwardOnTick`.
        `updateTickState()` (chamado no fim de `sioPostAccess`): se
        `rfu_is_waiting()` && SIOCNT virtual bit14 && slave (bit0=0) &&
        IME&1 && IE&0x80 reais → arma tick (irqMode=2). Handler IRQ:
        se IF7 real não setado → forward (outros IRQs); se irqMode==2:
        se forwardOnTick → forward; senão limpa IF (`REG_IF=0x80`), avança
        tempo (`shim_sio_update_time`+`sioPostAccess`), reavalia tick e
        engole (retorna 1); se irqMode==1 → zera e forward (IF7 fica para o
        jogo). Host tests (v1/v2 tabela) continuam passando; firmware
        **141.312 bytes (00:37)**; blob 9.708 bytes. **Testar**: (a)
        regressão `rfu_probe_clean.gba` (VBlank IRQ encaminhado) →
        `flags=07FF/07FF`; (b) `LinkRawWireless_demo.gba`: START →
        AUTHENTICATED; menu A → `0x25 (SendDataAndWait)` → escolher dados →
        modo **async** → ver log (deve completar via IRQ7 sem travar;
        opcional: 0x19 StartHost antes para ficar host). Se o probe clean
        travar/regredir, o encaminhamento de IRQ do `.Lirq` precisa ajuste.
      - **Teste hardware IRQ7/IF7 + tick (28/12)**: `rfu_probe_clean` ok
        (`flags=07FF/07FF`); `LinkRawWireless_demo` START ok, menu A quase
        tudo ok; `0x25 (SendDataAndWait)` async (10 bytes com dados) → tela
        branca/travado.
      - **Fix tick no ISR (28/12 05:59)**: causa raiz = o fluxo async monta o
        SPI SLAVE dentro do ISR serial do jogo; o dispatcher do libugba
        (`IRQ_GlobalInterruptHandler`) zera `REG_IME` ao chamar o handler do
        usuário e só restaura no retorno, então `updateTickState()` (que
        exigia `REG_IME & 1`) nunca armava o tick → `while
        (getAsyncState()==WORKING);` do demo girava para sempre. Correção em
        `sio_model.c: updateTickState()`: condição agora é
        `rfu_is_waiting() && (siocnt & 0x4000) && (siocnt & 0x0080 /*start*/)
        && !(siocnt & 1) && (REG_IE & 0x80)`, **sem** exigir IME (o IRQ real
        do tick fica pendente em IF e é entregue quando o ISR retorna e o IME
        é restaurado; o start bit evita tick nos acks SO/SI e prioriza o
        one-shot rápido de 67 ciclos para as palavras seguintes em WAITRESP).
        Teste host novo `testAsyncSlaveTickInsideIsr()` em
        `shim/test/test_host.c` (recebimento slave completo do 0x25 async com
        IME=0 dentro do ISR; passa). Firmware **141.312 bytes (28/12 05:59)**,
        blob 9.708 bytes. OBS: `LinkRawWireless::_onSerial()` ignora IRQs se
        `!isSessionActive()` (`state` precisa ser `SERVING`/`CONNECTED`), então
        no demo é preciso rodar `0x19 (StartHost)` antes de comando async (a
        lib trava o `while` do demo sem isso, igual no adaptador real).
        "Include data? no" é válido (envia só o header com a contagem).
        **Teste do usuário**: backup + copiar firmware → `rfu_probe_clean`
        (regressão) → demo: START → A → `0x19 (StartHost)` → A → `0x25` →
        bytes → Include data (yes/no) → modo **async** → esperado `< [notif]
        28`, `< [param0] 00000F0F`, `< success :)` após ~11 ms.
      - **Depois**: transporte RFU via canal KEYCNT (usar
        `rfu_net_send`/`rfu_net_poll`); portar scanner de sites para C no
        ARM11 (hoje tabela vem pronta do probe); testar com
        `LinkRawWireless_demo.gba`/jogos.
      - **Firmware** `open_agb_firm.firm` 124928 bytes (11:23) com overlay +
        probe 3. Depois: shim RFU no ARM7 usando o canal KEYCNT para tráfego
        assíncrono com o ARM11.
    - Obs.: `open_agb_firm.firm` experimental deve ser substituído no SD com
      backup do original; save do probe em `/3ds/open_agb_firm/saves/swi_probe.sav`
      (game code SIOS, SRAM 256k). Para pegar o `.sav`: após `DONE`, foto da tela
      de baixo ANTES de pressionar POWER; depois POWER e copiar o `.sav`.
- Marco 3: shim ARM7 mínimo (handler SWI, shadow SIOCNT/RCNT/SIODATA32, SIO dummy,
  instalação pelo ARM9/ARM11 + cave).
- Marco 4: porte do modelo RFU do gpSP + mailbox/relay ARM9/ARM11 + UI.
- Marco 5: transporte dev PC/UDP; depois IR entre dois 3DS; depois Wi-Fi.
- Marco 6: generalização para a lista de jogos RFU (casos de 32 MiB, EWRAM topo,
  sites não reconhecidos).

Próximo passo prático (aguardando usuário): **teste genérico com
LinkRawWireless_demo.gba**. Copiar o firmware novo
`open_agb_firm.firm` (141.312 bytes, 23:54) para o SD (backup do anterior) e
`C:\Users\santa\references\roms\LinkRawWireless_demo.gba` (147.808 bytes).
No `/3ds/open_agb_firm/config.ini`, em `[advanced]`, adicionar/ajustar
`wirelessShim=true` (e `linkChannel=false`). Abrir o ROM pelo open_agb_firm
(o load deve demorar um pouco mais: scanner C roda sobre o ROM de 1 MiB) e
apertar START na tela do demo ("reset wireless adapter"); logs devem mostrar
login/HELLO funcionando e o estado mudar para `AUTHENTICATED`. Depois testar
comandos síncronos pelo menu (A → ex. `0x19 StartHost`, `0x13 SystemStatus`,
`0x27 Wait`); evitar por ora os modos async/IRQ. Enviar fotos da tela/logs
(ou descrever onde parou). Em seguida: IRQ7/IF7 real + tick, transporte RFU
pelo canal KEYCNT e testes com jogos.

## 6. Validação em ROMs reais (homebrew, 2026-12-27)

- ROMs pré-compiladas de `afska/gba-link-connection` v8.0.5 baixadas para
  `C:\Users\santa\references\roms\`: `LinkRawWireless_demo.gba`,
  `LinkWireless_demo.gba`, `LinkWireless_prof_code_rom.gba`,
  `LinkWireless_prof_code_iwram.gba`, `LinkCable_basic.gba`,
  `LinkUniversal_full.gba`.
- Resultado do scanner (ARM+Thumb, após correção do alinhamento do literal
  Thumb; números finais no `tools/sio_trap/README.md`):
  - LinkRawWireless_demo: 260 (Thumb) — `0x128` 192, `0x12A` 22, `0x120` 22,
    `0x134` 24.
  - LinkCable_basic: 49 — `0x128` 24, `0x134` 12, `0x12A` 9, `0x120/122/124/126`
    1 cada.
  - LinkWireless_demo: 824 (49 ARM / 775 Thumb) — `0x128` 635, `0x12A` 75,
    `0x120` 74, `0x134` 40.
  - LinkWireless_prof_code_rom: 461 Thumb; `_iwram`: 868 (48 ARM / 820 Thumb);
    LinkUniversal_full: 836 (49 ARM / 787 Thumb); sio_probe.gba: 30.
- Distribuição de registradores/larguras coerente com a biblioteca; instruções ARM
  reais e repetidas (ex.: `0xE1D322B8` = `LDRH r2,[r3,#0x28]`). Muitos sites por
  causa de inlining (biblioteca header-only).
- Conclusão: Marco 1 validado em ROMs homebrew reais. Falta validar em ROMs
  comerciais e casos de base callee-saved através de `BL`.

## 7. Instrução de continuidade

- Ao retomar (ou ao aproximar do limite de tokens): atualizar este arquivo com o
  que mudou (decisões, arquivos criados/editados, resultados, próximos passos) e
  relê-lo antes de responder/continuar.
- Responder sempre em português (Brasil), conciso e técnico.

## 8. 2026-12-30 — branch `wireless-local-link` (link cable virtual + spike AR6014)

- Criado o branch `wireless-local-link` no fork `RetroMoi/open_agb_firm` a
  partir de `wireless-adapter` (W0–W4 preservados). Documento consolidado
  desta etapa: `docs/handoff_wireless_local_link.md`.
- **Spike AR6014 (IBSS/softAP/P2P):** `wifi_local.[ch]` no submódulo
  `libraries/libn3ds`; opção `wifiLocalProbe=off|ibss|softap|p2p|all` no
  `[advanced]`; roda após `ar6014WmiStart`, grava `wifi.local ...` no
  `boot_debug.txt`; teste host em `test_station.c` (payload AP commit 52 B,
  IBSS/softAP/P2P aceitos/recusados, fallback AP `0x04`→`0x10`, ALL/OFF).
  Achado documental: Type4 tem AP mode (WMI 0x4A–0x52) e UDS custom
  (0x60–0x72); P2P não exposto; validação física pendente (não há blobs da
  NWM no PC).
- **Virtual link cable (porte de `LinkMain` do GBARunner3):**
  `source/arm11/link_cable.c` localiza por fingerprints as seis funções
  Gen‑3 (47 revisões) na ROM pristine e patcheia SWIs `0x60..0x63`,
  `LinkMain2+0x3C` (BL+NOPs) e `GetSioMultiSi`; `shim/source/link_cable.c`
  implementa o protocolo de rodadas no ARM7 (estado EWRAM em
  `0x0203F180`, separado do RFU; envelope `CABL` de 16–56 B sobre o canal
  RFU). `shim_entry.s` ganhou retorno ao LR do chamador e tail-call
  (`GetMultiplayerId` → função RFU do jogo quando `*gWirelessCommType==1`);
  `LINK_CMD_INFO` devolve o id do nó local (bytes 6–7 + flag bit1).
  `rfu_buf` do RFU caiu de 255 para 32 palavras (filas de 16/16 mantidas).
- **Testes:** `shim/test/test_cable.c` (dois processos, ambos os layouts,
  perda 1/7) verde; `tools/emu/test_link_cable.py` (dois GBA virtuais com
  `shim.bin` real + `liboaf_link.so` + `VirtualMedium`, ~85 rodadas) verde;
  fingerprints batem em FireRed U V1.1 (`fp=EF`, `gLink=03003FB0`, RFU
  `080FA540`), Emerald U, Ruby, Sapphire e LeafGreen locais; boot 120 frames
  estável. Suíte completa W0–W4 + `test_link_cable` reexecutada sem
  regressões.
- **Pendências:** rodar `wifiLocalProbe=all` no 3DS com blobs NWM e link
  cable/salas wireless em hardware real; se softAP for aceito, implementar
  transporte local sem AP; `wifi_rfu`/`rfu_model` RFU continua com o gate
  físico W5 e sem o "empty reply" do GBARunner3 v1.5.4.
