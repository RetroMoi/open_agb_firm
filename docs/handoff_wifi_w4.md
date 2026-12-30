# Handoff — open_agb_firm: Wireless Adapter via Wi‑Fi 2,4 GHz (estado em 2026‑12‑30)

> **Atualização:** o trabalho seguinte está no branch `wireless-local-link` e
> em `docs/handoff_wireless_local_link.md` (spike AR6014 IBSS/softAP/P2P +
> virtual link cable Gen‑3 + testes de emulador). Este documento permanece
> como referência da etapa W0–W4.

Documento de passagem para outro agente. Consolida objetivo, arquitetura, estado
real do código, evidências de teste, limitações e o próximo gate (físico).
Idioma do projeto/usuário: **português (Brasil)**.

---

## 1. Resumo executivo

- Objetivo: emular o **GBA Wireless Adapter (AGB‑015)** de forma genérica no
  `open_agb_firm`, usando a **placa Wi‑Fi do 3DS (Atheros AR6014/AR6014G) via
  AP 2,4 GHz**, mantendo o **IR como fallback**. Alvo: todos os modelos de 3DS
  (Old 3DS, 3DS XL, 2DS, New 3DS/XL, New 2DS XL), sem recursos exclusivos do
  New.
- Estratégia: transporte RFU1 sobre **UDP/IPv4**; o shim ARM7, o `rfu_model.c`,
  o `LinkRfu` e o canal KEYCNT **não foram alterados** — o transporte é
  plugável no ARM11.
- Estado virtual: **W0–W4 concluídos e verdes** (host tests + suíte completa do
  emulador com `EXIT=0`, incluindo a demo `LinkWireless_demo` real sobre o
  caminho Wi‑Fi).
- **Gate físico (W5) ainda NÃO realizado**: nada do AR6014/SDIO/HTC/WMI/scan/
  WPA2/DHCP reais foi executado em hardware. Esse é o único passo pendente
  antes de considerar a demo validada em 3DS real.
- W6 (Wi‑Fi como padrão, release final) não iniciado.

---

## 2. Repositórios, branches e commits

| Repo | Caminho local | Branch | HEAD atual | Observação |
|---|---|---|---|---|
| Superprojeto `open_agb_firm` | `C:\Users\santa\open_agb_firm` | `wireless-adapter` | `0118d23` | push para `origin` |
| Submódulo `libraries/libn3ds` | `C:\Users\santa\open_agb_firm\libraries\libn3ds` | `oaf-wireless-probe` | `4fe0ee8` | fork `RetroMoi/libn3ds`, push para `origin` |

Commits relevantes (superprojeto):
- `0118d23` docs: registro da suíte W4 `EXIT=0` com `wifi_wireless` 2/2.
- `70e75e3` W4 virtual: `transport='wifi'` no emulador + `test_wifi_wireless.py`.
- `23a8b05` W4: integração no firmware (`oaf_wifi`, `wifi_rfu`, config, logs,
  fallback IR) + endurecimento (`libn3ds 4fe0ee8`).
- `1ca17a5` W3: testes host de crypto/IPv4/WPA2/station (`libn3ds 679fdf7`).
- `ba32e67` / `daece7f` W2: núcleo AR6014 + `test_ar6014_boot` (`libn3ds e17e140`).
- `4e8e90a` / `907da42` W1: extrator NWM + loader `wifi_fw`.
- `108ce61` W0: `RfuTransport` + `rfu_udp` + UDP virtual no emulador.

Commits relevantes no submódulo `libn3ds`:
- `4fe0ee8` endurecimento W4 (RX 802.3/Ethernet II, replay M3→M4, retries de
  scan/connect/RSN, TKIP, DHCP unicast, clock SDIO rápido, HTC não bloqueante).
- `679fdf7` W3 (WMI/dados, crypto, WPA2 4 vias, IPv4 mínima, estação AR6014).
- `e17e140` W2 (BMI/HTC/WMI_READY + SDIO/TMIO polled).
- `82f4670` base anterior (`LGY_setGbaSwiHook`).

Repositório limpo nos dois repos no momento deste handoff. Firmware e binários
de teste são artefatos locais ignorados pelo git.

---

## 3. Artefatos e hashes (2026‑12‑30)

- **Firmware release de teste**: `C:\Users\santa\open_agb_firm\open_agb_firm.firm`
  - Tamanho: **195.072 bytes** (build `make clean && make -j NO_DEBUG=1`, 29/12 14:20)
  - SHA‑256: `FD8D4720A087C3200CE320AC2A205BCAC1F059150D5EBD874742C17F2EA120E0`
  - `arm11/open_agb_firm11.bin`: 159.632 bytes
  - Estado anterior W0 (referência): 158.208 bytes, SHA‑256
    `32B58385209D01A9F2A9CF0F5930E3B28C7C2D1FCBBB3044C4971C39D91F5BB3`.
- **Shim** (INALTERADO): `shim/shim.bin`
  - Tamanho: **17.312 bytes**
  - SHA‑256: `A1A7B56E0838813171B21CFC017C8CBF2A22A82FB9C7FDEB4558A3DEF509EA96`
  - Embutido no firmware em `0x28000` (corpo idêntico; header `OAFS` v1,
    handler `0x09F00020`).
- **Firmware oficial/upstream de referência** (não é o artefato de teste):
  112.128 bytes, SHA‑256
  `640C00A727413801433EC38E31DF5779E50555DF4AD9E609D52021A83C1EDCF5`.
- Build/verificação auxiliares (fora do repo, em
  `C:\Users\santa\AppData\Local\Temp\opencode\`):
  `build_oaf_release.sh`, `check_firm_blob.py`, `emu_suite_w4.log`,
  `emu_suite_w4b.log`.
- **Blobs da NWM não existem no repositório** (copyright Nintendo): precisam
  ser extraídos do próprio console pelo usuário.

---

## 4. Arquitetura

### 4.1 Caminho de dados (GBA → rede → GBA)

```
Jogo GBA (ROM/EWRAM/IWRAM)
  │ acesso SIO normal (trap SWI do shim, código ARM7 real)
  ▼
shim/source/rfu_model.c + rfu_net.c + source/gba/link7.c   (NÃO ALTERADOS)
  │ protocolo KEYCNT/LinkChannel (LinkChannel, link_proto.h)
  ▼
LinkRfu (source/arm11/link_rfu.c) — relay de pacotes RFU1 por node id
  │ callbacks OAF_linkRfuTransmit / OAF_linkRfuPush (oaf_link.c)
  ▼
RfuTransport (include/arm11/rfu_transport.h, source/arm11/rfu_transport.c)
  │ backend plugável: IR (rfu_ir.c, fallback) OU Wi‑Fi
  ▼
[backend Wi‑Fi]
  oaf_wifi.c (OAF_wifiTransportOps)        — escolhe prepared station, timer core1
    ▼
  wifi_rfu.c (WifiRfu)                     — fila RX 16 datagramas + HAL RfuUdpHwOps
    ▼
  rfu_udp.c (RfuUdp)                       — envelope RFU1/UDP, tabela de peers, fallback broadcast
    ▼
  libn3ds wifi_station.c (WifiStation)     — estação 2,4 GHz: scan/connect/WPA2/DHCP/RX-TX
    ├── wifi_net.c    — IPv4 mínima: DHCP client, ARP, UDP, checksums
    ├── wifi_wpa.c    — EAPOL‑Key 4 vias WPA2‑PSK (CCMP pairwise)
    ├── wifi_crypto.c — SHA‑1/HMAC/PBKDF2/PRF‑384/AES‑128/RFC 3394
    └── ar6014_wmi.c  — comandos/eventos WMI e conversão de frames 802.3/Ethernet
          ▼
        ar6014_htc.c / ar6014_bmi.c — HTC (mailbox/créditos/serviços) e BMI (upload)
          ▼
        sdio.c / wifi.c — SDIO/TMIO controller 2 (0x10122000), PIO polled, FIFO 16‑bit
          ▼
        AR6014/AR6014G → 802.11 b/g/n 2,4 GHz → AP → outros 3DS (ou peer UDP)
```

O lado IR continua sendo `source/arm11/rfu_ir.c` encapsulado em `oaf_link.c`;
não houve mudança de protocolo/shim e a suíte de IR segue verde.

### 4.2 Envelope RFU/UDP (`rfu_udp.h/c`)

- Cabeçalho de 8 bytes little endian: `'O'`, `'W'`, `version=1`, `len` (1..104),
  `src` (u16), `dst` (u16; `0xFFFF` = broadcast), seguido do payload RFU1
  (até `LINK_RFU_MAX_PKT=104` bytes).
- Porta UDP fixa: **47800** (`RFU_UDP_PORT`). Datagrama máximo: 112 bytes.
- Tabela de peers: 8 slots, `node_id → (ip,port)`, TTL 30 s, aprendida de todo
  envelope válido recebido (inclusive broadcast/overheard).
- Unicast para peer desconhecido/expirado ou com falha de envio cai para
  broadcast mantendo o `dst` no envelope; eco próprio (`src == localId`) é
  descartado; destino diferente é ignorado; malformados contabilizados.
- `localPort` é 47800; o HAL é responsável por enviar broadcast na subrede
  (`192.168.x.255`) quando configurado ou `255.255.255.255`.
- **Não há hello/discovery extra**: o aprendizado vem do próprio tráfego.

### 4.3 Bring‑up Wi‑Fi (core 0) — `oaf_wifi.c`

Chamado em `source/arm11/open_agb_firm.c`, após `LGY_prepareGbaMode()` e antes
de `OAF_linkInit()` (portanto antes de o core 1/GBA iniciar), somente quando
`wirelessShim=true && wirelessTransport=wifi`:

1. Valida config (`wifiSsid` 1..32; senha 0 ou 8..63; `wifiSecurity=open` força
   senha vazia; `wpa2` exige senha).
2. `wifiFwLoad()` lê de `sdmc:/3ds/open_agb_firm/wifi/`:
   `stubdata.bin` (0x38), `stubcode.bin` (0x316), `database.bin` (0x1E8),
   `main_type4.bin` (obrigatório, 0x400..0x20000); `main_type1/5.bin` só são
   carregados se `wifiFirmwareType` pedir 1/5.
3. `WIFI_init()` (CFG11_WIFICNT bit 0, seleção de interface, reset GPIO_3_12,
   SDIO CMD5/3/7, enable func1, FBR 128 B, CCCR).
4. `ar6014Init()` + `ar6014SetFirmware()` + `ar6014Boot()`:
   BMI target info → stub (0x524C00/0x527000 + execute espelhado) → main LZ em
   0x524C00 → regrava stubdata → database em 0x53FE18 → `HI+0x18=0x53FE18`,
   `HI+0x6C=0x80`, `HI+0x74=0x63` → desabilita ints → `BMI_DONE`.
5. `wifiFwFree()` imediatamente após o boot (RAM do target já tem o firmware).
6. `ar6014WmiStart()`: limpa `HIF_ERROR_INT_STATUS`, espera HTC_READY (10
   créditos iniciais de 1544 B), conecta WMI control (0x0100) + 4 data
   services (0x0101..0x0104, flags 0x0005), `SETUP_COMPLETE`, espera
   `WMI_READY` (MAC/fwVersion).
7. `wifiStationConnect()`: scan 13 canais (fallback 11), escolha do BSS por
   SSID+RSSI, connect aberto ou WPA2 (até 3 tentativas: fixado 2× + sem fixar;
   variantes RSN 0/1/2), handshake EAPOL 4 vias, `WMI_ADD_CIPHER_KEY`
   pairwise/group (pausa 100 ms após M4), DHCP.
8. Marca `g_prepared=true` e chama `wifiSdioFastClock()` (16,8→2,1 MHz com
   verificação de assinatura CCCR; boot/join rodam a 523 kHz).
9. Em qualquer falha: `WIFI_deinit()`, guarda `errorStage`/texto em
   `OafWifiDiag` e **retorna false**; `oaf_link.c` então usa IR automaticamente.

Códigos de erro de `OAF_wifiPrepare` (`OafWifiDiag.errorStage`):
`0` nenhum, `1` config, `2` firmware/blobs, `3` `WIFI_init`, `4` `ar6014Boot`,
`5` `ar6014WmiStart`, `6` `wifiStationConnect`.
`WifiStation.lastError`: `1` validação, `2` scan, `3` alvo não encontrado ou
segurança incompatível, `4` connect (aberto), `5` handshake WPA2, `6`
instalação de chaves, `7` DHCP. `WifiStation.stage`: `0` idle, `1` scan,
`2` connect, `3` WPA, `4` DHCP, `5` READY, `6` FAILED.

### 4.4 Core 1 e transporte ativo (`oaf_link.c`, `wifi_rfu.c`)

- `OAF_linkInit()` decide `g_useWifiTransport = wirelessShim &&
  wirelessTransport==wifi && OAF_wifiIsPrepared()` e sobe o core 1
  (`__systemBootCore1(linkCore1Main)`).
- No core 1: `rfuTransportInit()` com `OAF_wifiTransportOps()`. Se o init Wi‑Fi
  falhar, refaz com `g_irTransportOps` (fallback IR).
- O backend Wi‑Fi usa `wifiRfuInit()`:
  - timer privado do MPCore do core 1, prescaler 134
    (~1.000.417 Hz, 1000 ticks/ms, erro 0,04%), extensão de wrap 32 bits;
  - `rfuUdpInit()` com HAL `WifiRfu` (porta 47800);
  - instala `station->udpRx = wifiRfuUdpRx` e `udpRxCtx = &WifiRfu`.
- `wifiRfu.c` tem fila RX de 16 datagramas (`WIFI_RFU_RX_QUEUE`), overflow em
  `rxDropped`, `wifiRfuPoll()` chama `wifiStationService(nowMs)` (lê HTC/WMI,
  entrega UDP e roda `wifiNetTick`) e em seguida `rfuUdpPoll()`.
- No loop do core 1 (`linkCore1Main`), `rfuTransportPoll()` só roda quando
  `!ch->active` (entre frames do canal KEYCNT), preservando o timing dos bytes
  do GBA; após o loop, shutdown do transporte e `OAF_wifiShutdown()`.
- `OAF_linkGetDiag()` agrega `OafWifiDiag` e `wirelessTransport` (0 IR / 1 Wi‑Fi).
- Coerência entre cores: o `setupMmu()` do libn3ds habilita SCU/SMP
  (coerência de caches ARM11 MPCore); a estação preparada no core 0 é visível
  ao core 1 sem flush manual. (Depende do hardware real confirmar; ver §8.)

### 4.5 Configuração (`[advanced]` em `config.ini` / config por jogo)

```ini
[advanced]
wirelessShim=true
wirelessTransport=wifi     ; ir (padrão) | wifi
wifiSsid=NomeDoAP24GHz     ; 1..32 bytes
wifiPassword=senha         ; vazia para aberto; 8..63 bytes para WPA2-PSK
wifiSecurity=auto          ; auto | open | wpa2
wifiFirmwareType=auto      ; auto (type4) | 1 | 4 | 5
irDebugLog=true            ; grava boot_debug.txt e ir_debug.txt
```

- Defaults no `DEFAULT_CONFIG`: `wirelessTransport=ir`, SSID/senha vazios,
  `wifiSecurity=auto`, `wifiFirmwareType=auto`. Config antiga sem as chaves
  continua funcionando com os defaults em `g_oafConfig`.
- `wirelessShim=true` continua forçando `linkChannel=true` no parser.
- `wifiSecurity=open` ignora a senha; `wpa2` exige senha; `auto` usa senha
  vazia = aberto e preenchida = WPA2.
- **Não implementados** (apesar de citados em plano inicial): `wifiIp` estático,
  `wifiPort` configurável (porta fixa 47800), 64 hex PSK.

### 4.6 Diagnóstico (`boot_debug.txt` / `ir_debug.txt`)

Arquivos em `/3ds/open_agb_firm/` (cwd do FatFs). `boot_debug.txt` (768 B)
ganhou a linha:
`wifi transport=... prepared=... active=... err=... '<texto>' fw=... ar.st=...
arErr=... busErr=... st=... stErr=... ip=... sdclk=... sdCErr=... sdDErr=... sdTO=...`

`ir_debug.txt` (2.048 B, gravado a cada 16 frames) ganhou:
- `wifi transport`: transport/prepared/active/errorStage, AR6014 stage/erro/
  busErrors/fwVersion/créditos HTC/TX frames/assert, divisor SDIO e erros/timeouts;
- `wifi.st`: stage/erro/events/scanEvents/bssCount/linkUp/
  disconnectReason/cmdErrors/lastCmdError/canal/RSSI/sec/useWpa e contadores WPA
  (m1/m3/micErrors/haveGtk/complete);
- `wifi.net`: IP/máscara/gateway/MAC/txFrames/rxFrames/rxBad/txDrops/ARP/dhcp;
- `wifi.udp`: txPackets/unicast/broadcast/fallback/errors/rxPackets/delivered/
  ignored/own/bad/errors/fila dropped/polls.

`OafWifiDiag` (`include/arm11/oaf_wifi.h`) expõe também `fwMainSize`, `ssidLen`.
O diag do core 0 lê contadores atualizados pelo core 1 sem lock (aceitável para
debug; valores podem estar momentaneamente inconsistentes).

### 4.7 Fatos AR6014/WMI usados (fontes: GBATEK/3dbrew/notas bare‑metal)

- SDIO no TMIO controller 2 (`0x10122000`); função 1 vendor `0x0271` device
  `0x0201`; power `CFG11_WIFICNT` (`0x10140180`) bit 0; reset GPIO_3_12
  (`0x10147028`, 0=reset, 1=on); FIFO 16‑bit em `+0x30`.
- Boot: stub_data `0x524C00`, stub_code `0x527000` (execute em `+0x400000`),
  main LZ `0x524C00`, database `0x53FE18`, `HI+0x18=0x53FE18`, `HI+0x6C=0x80`,
  `HI+0x74=0x63`; HTC_READY 10 créditos ×1544 B; WMI short header (u16 id LE
  bare, sem `info1` do ath6kl).
- Eventos WMI: BSSINFO `0x1004`, SCAN_COMPLETE `0x100A`, CONNECT `0x1002`,
  DISCONNECT `0x1003`, CMDERROR `0x1005`. Endpoint de dados usa prefixo NWM de
  2 B (`RSSI, info`; info bits 7:6: 0=dados 802.3/Ethernet, 2=evento WMI
  grande, id `0x1001..0x103F`).
- RX de dados: aceita 802.3+LLC/SNAP (`len<0x600`, `AA AA 03 00 00 00`,
  ethertype em +20, payload em +22) **e** Ethernet II pronto (`>=0x600`).
- WMI_CONNECT 52 B: auth WPA2_PSK=5/NONE=1, pairwise AES=4/NONE=1, group
  TKIP=3/AES=4/NONE=1, SSID em +8, canal em +40, BSSID em +42, ctrl_flags
  `CONNECT_PROFILE_MATCH_DONE=0x08` em +48.
- WMI_ADD_CIPHER_KEY 45 B: index, cipher (TKIP=3/AES=4), usage 0=pairwise/
  1=group, len, RSC8, chave 32 B em +12, keyop=3 em +44. Para grupo TKIP, as
  duas metades de 8 B do MIC são trocadas antes de enviar.
- WPA2: PBKDF2‑HMAC‑SHA1(senha, SSID, 4096, 32); PRF‑384; MIC HMAC‑SHA1‑128;
  KCK=PTK[0..15], KEK=PTK[16..31]; GTK KDE `DD 00 0F AC 01` (keyid+reserved+
  gtk) com unwrap AES‑RFC3394 usando KEK; M4 ecoa o replay counter do M3.
- SDIO: boot/join em 523 kHz; após join escada 0x01/0x02/0x04/0x08
  (16,8/8,4/4,2/2,1 MHz) validando CCCR 0x00/0x07/0x08/0x110/0x111 contra o
  clock lento (10 ms settle); erro/timeout de comando ou dados cai para 523 kHz.
  Leituras de frame HTC: CMD52 byte a byte em 523 kHz; CMD53 em bloco no clock
  rápido; escritas HTC estilo BYTE (CMD53 byte mode em blocos de até 512 B
  endereçados no fim da mailbox, como no bare‑metal verificado).
- Firmware da NWM deve ser `main_type4.bin`; `main_type1.bin` com esse
  `database.bin` morre logo após `BMI_DONE` (patch BDIFF relocado para type4).

---

## 5. Mapa de arquivos

### 5.1 Superprojeto

| Arquivo | Função |
|---|---|
| `include/arm11/rfu_transport.h`, `source/arm11/rfu_transport.c` | interface `RfuTransportOps {init, shutdown, send, poll}` e wrapper |
| `include/arm11/rfu_udp.h`, `source/arm11/rfu_udp.c` | envelope RFU/UDP, peers, fallback broadcast, HAL `RfuUdpHwOps` |
| `include/arm11/wifi_rfu.h`, `source/arm11/wifi_rfu.c` | cola portátil `WifiStation ↔ RfuUdp`: fila RX 16, HAL, poll, shutdown |
| `include/arm11/oaf_wifi.h`, `source/arm11/oaf_wifi.c` | bring‑up Wi‑Fi no core 0, backend `RfuTransportOps`, timer core 1, diag |
| `include/arm11/wifi_fw.h`, `source/arm11/wifi_fw.c` | loader FatFs dos blobs NWM (`wifiFwLoad(fw, requestedType, err, cap)`, type4 obrigatório, alternativos sob demanda) |
| `include/arm11/config.h`, `source/arm11/config.c` | novas opções `[advanced]` e parser (`copyConfigString`) |
| `include/arm11/oaf_link.h`, `source/arm11/oaf_link.c` | seleção Wi‑Fi/IR, fallback, diag `OafLinkDiag` + `OafWifiDiag` |
| `source/arm11/open_agb_firm.c` | chama `OAF_wifiPrepare()` no boot; logs `boot_debug.txt` (768 B, linha wifi) e `ir_debug.txt` (2048 B, 4 linhas wifi) |
| `source/arm11/rfu_ir.c`, `rfu_ir.h` | transporte IR existente (fallback; não alterado) |
| `source/arm11/link_channel.c`, `link_rfu.c` | canal KEYCNT e relay RFU (inalterados) |
| `shim/**`, `rfu_model.c` | shim ARM7 e modelo RFU do GBA (INALTERADOS neste trabalho) |

### 5.2 Submódulo `libraries/libn3ds` (branch `oaf-wireless-probe`)

| Arquivo | Função |
|---|---|
| `include/arm11/drivers/wifi/wifi_bus.h` | abstração `WifiBus` (cmd52/53, delay, now, `slowClock`; buffers de cmd53 alinhados a 4 bytes) |
| `include/arm11/drivers/wifi/sdio.h`, `source/.../sdio.c` | TMIO2 polled PIO, CMD5/3/7/52/53, FIFO16, `wifiSdioFastClock()`, `WifiSdioStats` (inclui `clockDiv`) |
| `include/arm11/drivers/wifi/wifi.h`, `source/.../wifi.c` | `WIFI_init/deinit/getBus` (power/reset/SDIO/LED) |
| `include/arm11/drivers/wifi/ar6014.h` + `ar6014_bmi.c` + `ar6014_htc.c` + `ar6014_wmi.c` | BMI, HTC (estilos BYTE/BLOCK/CMD52, créditos, serviços), WMI TX/RX, dados 802.3/Ethernet |
| `include/arm11/drivers/wifi/wifi_crypto.h`, `wifi_crypto.c` | SHA‑1, HMAC, PBKDF2, PRF‑384, AES‑128, RFC3394 |
| `include/arm11/drivers/wifi/wifi_net.h`, `wifi_net.c` | DHCP client, ARP, IPv4+UDP, checksums, TX/RX |
| `include/arm11/drivers/wifi/wifi_wpa.h`, `wifi_wpa.c` | suplicante WPA2‑PSK 4 vias, RSN IE, GTK, `WMI_ADD_CIPHER_KEY` |
| `include/arm11/drivers/wifi/wifi_station.h`, `wifi_station.c` | máquina de estados da estação (scan/connect/WPA/chaves/DHCP/service/UDP) |
| `arm11/Makefile` | `-mno-unaligned-access` para ARM11 (SCTLR.U=0) |
| `libn3ds11.mk` | inclui `source/arm11/drivers/wifi` |

### 5.3 Ferramentas e testes

| Arquivo | Função |
|---|---|
| `tools/wifi/extract_nwm.py` | extrai `.code` descriptografado da NWM (layouts GBATEK newer/older) → `stubdata/stubcode/database/main_typeN.bin` + `manifest.txt` |
| `tools/wifi/test_extract_nwm.py` | teste sintético do extrator |
| `tools/wifi/test_rfu_udp.c` | hospeda `rfu_udp`/`RfuTransport` com 3 nós UDP POSIX reais |
| `tools/wifi/test_ar6014_boot.c` | chip AR6014 virtual: BMI, HTC, serviços, WMI_READY; agora usa `slowClock` (CMD52) |
| `tools/wifi/test_crypto.c` | vetores FIPS/RFC2202/WPA de crypto |
| `tools/wifi/test_wifi_net.c` | DHCP broadcast/unicast, ARP, UDP, checksums, filtros |
| `tools/wifi/test_wifi_rfu.c` | cola `wifi_rfu.c` com 2 estações simuladas (LAN virtual) |
| `tools/wifi/test_wpa.c` | handshake WPA2 com vetores Python, M4 replay 2, TKIP swap, MIC inválido, timeout |
| `tools/wifi/test_station.c` | estação completa contra chip+AP virtuais (aberto e WPA2, DHCP, UDP pós‑ready) |
| `tools/wifi/run_tests.sh` | roda os 8 blocos host (WSL/Linux) |
| `tools/wifi/README.md` | instruções de dump/extrator/config/diagnóstico |
| `tools/emu/test_wifi_wireless.py` | demo `LinkWireless_demo` real sobre `RfuTransport+wifi_rfu+rfu_udp` com `WifiStation` stub em LAN virtual (2 e 3 nós) |
| `tools/emu/oaf_link_sim.c`, `virtual_link.py`, `build_sim.sh` | harness ARM11/GBA virtual; `transport='wifi'`, `simInitWifi`, `simWifiStats`, `VirtualWifiMedium` |
| `tools/emu/run_tests.sh` | suíte completa do emulador (inclui `test_wifi_wireless.py`) |
| `docs/contexto_conversa.md` | handoff histórico completo (detalhes de W0–W4 e fases anteriores) |
| `docs/baseline_fase0.md` | baseline, hashes, matriz de validação e evidências |
| `docs/handoff_wifi_w4.md` | este documento |

---

## 6. Evidências de teste (estado atual)

### 6.1 Testes host (`bash tools/wifi/run_tests.sh`)

Todos verdes (gcc `-std=c99 -O2 -Wall -Wextra -Werror`):
1. `test_extract_nwm.py` — `all NWM extractor tests passed`
2. `test_rfu_udp` — `all wifi UDP transport host tests passed`
3. `test_ar6014_boot` — `all AR6014 boot/HTC host tests passed` (caminho lento
   CMD52 habilitado no fake)
4. `test_crypto` — `all Wi-Fi crypto host tests passed`
5. `test_wifi_net` — `all Wi-Fi net (DHCP/ARP/UDP) host tests passed`
6. `test_wifi_rfu` — `all Wi-Fi RFU/UDP glue host tests passed`
7. `test_wpa` — `all WPA2 handshake host tests passed`
8. `test_station` — `all Wi-Fi station (scan/WPA2/DHCP) host tests passed`

### 6.2 Suíte completa do emulador (`bash tools/emu/run_tests.sh`)

Última execução em `C:\Users\santa\AppData\Local\Temp\opencode\emu_suite_w4b.log`:
**`EXIT=0`**:
- `test_demo` 6/6, `test_wireless` 5/5
- `linkwireless` 2/2 (`linkwireless_demo` 21,79 s e
  `linkwireless_handshake_loss` 22,56 s), `linkwireless_ir` 1/1 (20,18 s)
- `udp_wireless_pair` 20,90 s e `udp_wireless_three_nodes` 38,11 s (2/2)
- **`wifi_wireless_pair` 20,49 s e `wifi_wireless_three_nodes` 37,44 s (2/2)**
  — transporte Wi‑Fi do ARM11 (RfuTransport + wifi_rfu + rfu_udp) com a demo
  real; contadores idênticos aos do UDP: host 70 tx (67 unicast/3 broadcast/
  rx_own 3), cliente 157/157; 3 nós host 243/238/5, clientes 382/382 e
  175/175; `queue_drops=0`, `tx_errors=0`, `rx_bad=0`; `polls` > 24k por nó.
- `shim_diag` 1/1 (`seq=12 traps=17745`), `perf_probe` 2/2, hazards
  ARM7TDMI, `irq_trap_lr` PASS.

### 6.3 Build do firmware

- `make clean && make -j NO_DEBUG=1` (WSL, devkitARM) sem warnings/erros.
- Linker `arm11/arm11.ld` tem assert de heap: `0x20000000 - __bss_end__ >=
  0x38000` (224 KiB) — passou; firmware 195.072 B; shim embutido idêntico em
  `0x28000`.

### 6.4 O que o virtual NÃO cobre

- O emulador usa `WifiStation` **stub** (não executa `ar6014_*`, `sdio.c`,
  `wifi_net`, `wifi_wpa` reais). Estes são cobertos apenas pelos testes host
  com chip/AP virtuais.
- Nada foi executado no chip AR6014 real, SDIO/TMIO real, AP real ou 3DS real.
- O emulador GBA não executa o firmware ARM11/ARM9 real; apenas as C sources
  do canal/RFU/transporte via `liboaf_link.so`.

---

## 7. Limitações de arquitetura e riscos conhecidos

### 7.1 Validação física pendente (risco principal)
- **Todo o caminho AR6014/SDIO/HTC/WMI/scan/WPA2/DHCP real é não validado em
  hardware.** Fatos de protocolo vieram de GBATEK/3dbrew/notas bare‑metal e da
  referência AuroraOS/ath6kl (somente fatos, sem copiar código GPL‑2.0).
  Ajustes prováveis no gate W5: formato de algum comando WMI, timing de
  créditos HTC, clock SDIO, comportamento de eventos BSSINFO/CMDERROR.
- 2DS e New 2DS XL usam o mesmo chip/driver esperado, mas não há unidade para
  validação física; 3DS XL e New 3DS XL têm gate pendente.

### 7.2 Bring‑up bloqueante e tempo de boot
- `OAF_wifiPrepare()` roda no **core 0 antes de iniciar o core 1/GBA**;
  firmware upload + scan + associação + WPA2 (PBKDF2 4096) + DHCP são
  bloqueantes. O usuário verá o boot parado por alguns segundos (sem barra de
  progresso). Pior caso configurado: scan 15 s × 2 (13→11 canais) + connect
  3×10 s + WPA 3×8 s + DHCP 12 s, podendo passar de 1 min até cair no IR.
- Trade‑off escolhido para não atrasar/stalls o canal KEYCNT do GBA durante o
  upload/associação. Alternativa futura: state machine não bloqueante no core 1
  ou bring‑up assíncrono com UI de progresso.
- `ar6014HtcRecv(0)` no core 1 foi corrigido para não dormir 10 ms, mas o
  polling SDIO continua sendo PIO síncrono; com clock lento (fallback) cada
  `htcPending` lê 12 bytes por CMD52 (≈2 ms a 523 kHz), podendo prejudicar a
  resposta ao canal KEYCNT. O clock rápido pós‑join mitiga (≈70 µs).

### 7.3 SDIO/TMIO
- Barramento **1‑bit**, PIO polled (sem IRQ/DMA), FIFO de 16 bits; não usa o
  modo 4‑bit nem 32‑bit/DMA. Throughput é limitado (adequado a RFU 104 B, mas
  não a cargas altas); o boot/join fica em 523 kHz; só depois do join sobe para
  até 16,8 MHz (se a assinatura CCCR bater; senão desce até 523 kHz).
- `controllerInit()` é chamado em erro de dados e reseta o controller/clock
  para 523 kHz; frames em andamento podem ser perdidos (o RFU reenvia).
- Leituras de frame HTC em 523 kHz usam CMD52 byte a byte; em clock rápido usam
  CMD53 em blocos de até 512 B. Se `WifiBus.slowClock` não for fornecido por um
  barramento (testes fake), assume caminho CMD53.
- `wifiSdioFastClock()` não faz step‑down automático em mismatch de header
  HTC (só em erro/timeout de comando e erro de dados); pior caso cai para 523
  kHz e continua funcional.

### 7.4 Escopo de rede/segurança
- **WPA2‑PSK/AES (CCMP) ou aberto apenas.** Não suporta WPA3/SAE, EAP/802.1X,
  WPA1, WEP, 64 hex PSK (somente senha ASCII 8..63). Pairwise CCMP; group
  aceito CCMP ou TKIP (TKIP implementado com troca de metades do MIC, embora o
  requisito do usuário seja AES).
- AP deve ser **2,4 GHz (b/g/n)**; 5 GHz não é suportado pelo AR6014/alvo.
  Client isolation deve estar desligado. Scan cobre 13 canais com fallback
  para 11 (US) em recusa/silêncio.
- Sem reconnect automático após `WMI_DISCONNECT` (a estação fica `READY`, mas
  `linkUp=false`; tráfego falha até reiniciar). Sem renovação de DHCP/lease,
  sem DNS, sem ICMP, sem TCP, sem IPv6; ARP cache de 8 entradas com TTL 120 s;
  DHCP 5 tentativas a cada 2 s (≈10–12 s); sem IP estático; porta fixa 47800.
- Peers limitados a 8 entradas com TTL 30 s; o peer map é aprendido apenas de
  envelopes recebidos. Não há descoberta ativa além do tráfego RFU/broadcast.
- `wifiSecurity=auto` com senha em rede aberta (ou sem senha em WPA2) gera
  falha de seleção (erro 3) e fallback IR; o usuário deve usar `open`/`wpa2`
  quando necessário.

### 7.5 Firmware da Nintendo / licença / distribuição
- Os blobs da NWM (`stubdata.bin`, `stubcode.bin`, `database.bin`,
  `main_type4.bin`) são **código da Nintendo**, não podem ir para o
  repositório. O usuário extrai do `.code` descriptografado da NWM normal
  (`00040130/00002D02`) do próprio console via `tools/wifi/extract_nwm.py` e
  copia para `/3ds/open_agb_firm/wifi/`. As versões variam por console/modelo;
  repetir o dump por console.
- `main_type4.bin` é obrigatório; `main_type1/5.bin` opcional apenas quando
  `wifiFirmwareType` pede (type1 com esse database tende a falhar após
  `BMI_DONE`; type5 não tem modo station normal).
- Projeto é GPL‑3; AuroraOS/ath6kl são GPL‑2.0‑only: **não copiar código**
  deles — só fatos/registradores/layouts documentados. Qualquer contribuição
  nova deve continuar genérica, sem casuística de jogo/console.

### 7.6 Memória e build ARM11
- ARM11 usa AXI RAM de 512 KiB compartilhada entre código/dados/bss/heap; o
  linker falha se sobrar <224 KiB de heap (`0x38000`). O firmware cresceu de
  158.208 → 195.072 bytes; `wifiFwLoad()` carrega só `main_type4` por padrão
  (~42 KB de pico, liberado após `ar6014Boot`) para não estourar o heap com os
  três mains (~127 KB). Cuidado ao adicionar buffers estáticos grandes
  (`WifiRfu` tem fila de 16×112 B; `Ar6014` tem `htcRxBuf` de 1664 B).
- `-mno-unaligned-access` é obrigatório no ARM11 (`SCTLR.U=0`); não remover.
- O diag lê structs compartilhadas entre core 0/core 1 sem sincronização
  (contadores podem parecer inconsistentes por um instante). A coerência de
  cache depende do modo SMP/SCU do `setupMmu()` do libn3ds; confirmar em
  hardware se houver leitura estranha.

### 7.7 Emulador virtual
- `transport='wifi'` no emulador valida apenas a cola `wifi_rfu.c` +
  `RfuTransport` + `rfu_udp.c` com uma `WifiStation` stub; não substitui o
  gate físico. O stub entrega broadcast a todos (incluindo emissor), unicast
  por IP e não modela perda/atraso Wi‑Fi real.
- `test_station` usa chip AR6014 e AP virtuais; os payloads WMI são validados
  contra o fake e fatos documentados, não contra o firmware Xtensa real.

---

## 8. Gate físico W5 — o que falta e como conduzir

Precisa do usuário (não há como validar sem os 3DS e os dumps da NWM):

1. **Backup obrigatório** do `open_agb_firm.firm` atual no SD antes de
   substituir.
2. Copiar `C:\Users\santa\open_agb_firm\open_agb_firm.firm` (195.072 B, SHA
   `FD8D…20E0`) para `/luma/payloads/open_agb_firm.firm` (ou caminho do
   fastboot3DS).
3. Em cada console, com GodMode9, abrir o título NWM normal
   `SYSNAND CTRNAND:/title/00040130/00002d02/content/`, extrair o `.code`
   descriptografado e, no PC/WSL, rodar:
   `python3 tools/wifi/extract_nwm.py 000000vv.code <saida>`
   Copiar `stubdata.bin`, `stubcode.bin`, `database.bin`, `main_type4.bin` para
   `sdmc:/3ds/open_agb_firm/wifi/`.
4. Editar `/3ds/open_agb_firm/config.ini`, `[advanced]`, com os valores da §4.5
   (`wirelessTransport=wifi`, SSID/senha do AP 2,4 GHz, `irDebugLog=true`).
5. Testar primeiro no **Old 3DS** com `LinkWireless_demo.gba`: host `L`,
   cliente `R`/`START`, depois `A` para mensagens. AP 2,4 GHz, WPA2‑PSK/AES ou
   aberto, client isolation desligado.
6. Se falhar, o firmware cai para IR automaticamente; coletar e enviar:
   - `/3ds/open_agb_firm/boot_debug.txt` (linha `wifi ...`: `prepared`,
     `active`, `err`/texto, `ar.st/arErr/busErr`, `st/stErr`, `ip`, `sdclk`,
     `sdCErr/sdDErr/sdTO`);
   - `/3ds/open_agb_firm/ir_debug.txt` (linhas `wifi transport`, `wifi.st`,
     `wifi.net`, `wifi.udp`), de preferência 2 cópias espaçadas;
   - telas exatas e passo em que parou.
7. Depois repetir no 3DS XL e New 3DS XL; depois validar 30 min + 3 consoles
   (host + 2 clientes) e FireRed/Emerald link battle (W5 completo).
8. Decisões de diagnóstico: `err=1` config; `err=2` blobs/main_type4 ausente ou
   tamanho inválido; `err=3` `WIFI_init`/SDIO enumeração; `err=4` BMI/boot
   (ver `ar.st/arErr/busErr/sd*`); `err=5` HTC/WMI_READY (`arErr=20..23`);
   `err=6` scan/connect/WPA/DHCP (`st/stErr/cmdErr` e `wifi.st`).
   Também verificar `sdclk` (esperado `0x01` ou próximo se o clock rápido
   funcionou; `0x20` = 523 kHz) e `wifi.st` (`link`, `m1/m3/mic`, `gtk`, `cmp`).

Depois do gate físico: W6 (Wi‑Fi como padrão se validado, docs/release final,
talvez reconexão/DHCP renew/IP estático/porta configurável e bring‑up não
bloqueante conforme feedback do hardware).

---

## 9. Observações operacionais

- Ferramentas de build/teste em WSL (Ubuntu) com devkitARM; scripts auxiliares
  em `C:\Users\santa\AppData\Local\Temp\opencode\` (`build_oaf_release.sh`,
  `check_firm_blob.py`, logs `emu_suite_w4*.log`).
- O usuário tem 3 consoles: Old 3DS pequeno vermelho, 3DS XL preto, New 3DS XL
  vermelho.
- O Goal da sessão não pôde ser editado pelo assistente (sem ferramenta de
  Goal); sugestão de texto para colar/substituir, se necessário:
  *“Validar virtualmente e no hardware (3DS Old/XL/New XL) a comunicação
  Wireless Adapter via Wi‑Fi 2,4 GHz no open_agb_firm, mantendo IR como fallback,
  com commits/push por progresso e testes virtuais antes do hardware.”*
- Regra permanente do usuário: manter `docs/contexto_conversa.md` atualizado e
  relê‑lo antes de continuar quando o contexto estiver longo; responder em
  português (Brasil), técnico e conciso; não commitar ROMs comerciais nem
  binários de teste/blobs Nintendo.
