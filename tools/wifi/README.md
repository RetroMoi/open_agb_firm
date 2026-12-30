# tools/wifi — transporte Wi-Fi (AP 2,4 GHz) do RFU

Ferramentas, driver e testes do transporte Wi-Fi do `open_agb_firm`
(RFU1 sobre UDP/IPv4 usando o AR6014 do 3DS via SDIO). Nada aqui contém
firmware da Nintendo: os blobs da NWM são extraídos do **próprio console do
usuário**.

## Testes de host (WSL/Linux)

```bash
bash tools/wifi/run_tests.sh
```

- `test_extract_nwm.py`: valida `extract_nwm.py` contra imagens `.code`
  sintéticas com os layouts de pool documentados pelo GBATEK (large pool
  "newer" e "older").
- `test_rfu_udp.c`: testa a camada portátil RFU/UDP (`rfu_udp.c`) e o wrapper
  `RfuTransport` com 3 nós em sockets UDP POSIX reais.
- `test_ar6014_boot.c`: chip AR6014 virtual atrás do `WifiBus` — boot BMI
  (stub, main LZ, database, patches HI), HTC_READY, conexão dos serviços WMI,
  `WMI_READY` (MAC/fwVersion) e timeout.
- `test_crypto.c`: SHA-1, HMAC-SHA-1, PBKDF2, PRF-384, AES-128 (bloco) e
  RFC 3394 wrap/unwrap com vetores FIPS/RFC/WPA independentes.
- `test_wifi_net.c`: pilha IPv4 mínima (`wifi_net.c`) — DHCP
  DISCOVER/OFFER/REQUEST/ACK, retries/falha, ARP request/reply/cache, UDP
  unicast/broadcast, checksums e filtros.
- `test_wpa.c`: handshake WPA2-PSK de 4 vias (M1→M2, M3→M4, MIC, unwrap da
  GTK, RSN IE nas 3 variantes, payload `WMI_ADD_CIPHER_KEY` de 45 B) contra
  vetores gerados em Python e AP virtual; MIC inválido e senha errada/timeout.
- `test_wifi_rfu.c`: cola portátil Wi-Fi↔RFU/UDP (`wifi_rfu.c`) com duas
  estações simuladas: envelope, aprendizado de peer, unicast, fallback para
  broadcast, descarte de eco, fila RX/overflow e polling.
- `test_station.c`: estação AR6014 completa contra chip + AP virtuais (BMI,
  HTC, WMI scan/BSSINFO/RSN, connect aberto e WPA2 com EAPOL 4 vias e
  instalação de chaves, DHCP, UDP RX/TX/broadcast pós-ready).

O ambiente virtual completo (GBA emulado + shim ARM7 + canal KEYCNT) roda com
`tools/emu/run_tests.sh`, incluindo `test_udp_wireless.py` (demo
`LinkWireless_demo` sobre o transporte UDP, 2 e 3 consoles) e
`test_wifi_wireless.py` (mesma demo sobre o caminho Wi-Fi real do ARM11:
`RfuTransport` + `wifi_rfu.c` + `rfu_udp.c`, com `WifiStation` simulada sobre
uma LAN virtual; 2 e 3 consoles). O driver AR6014/estação em si é validado
pelos testes de host acima; a validação física ainda depende do hardware.

## Usar Wi-Fi no `open_agb_firm` (W4)

Depois de copiar os blobs da NWM para `sdmc:/3ds/open_agb_firm/wifi/` (seção
abaixo), edite `sdmc:/3ds/open_agb_firm/config.ini` (ou o `config.ini` do jogo):

```ini
[advanced]
wirelessShim=true
wirelessTransport=wifi
wifiSsid=NomeDoAP24GHz
wifiPassword=senhaWPA2
wifiSecurity=auto
wifiFirmwareType=auto
wifiLocalProbe=off
irDebugLog=true
```

- `wirelessTransport=ir` (padrão) mantém o IR; `wifi` tenta o Wi-Fi e, se
  qualquer etapa falhar (config, blobs ausentes, boot AR6014, scan, WPA2, DHCP),
  volta automaticamente para o IR e grava o motivo nos logs.
- `wifiSecurity=auto` usa senha vazia = rede aberta e senha 8..63 = WPA2-PSK;
  `open`/`wpa2` forçam o modo. O AP precisa ser 2,4 GHz (b/g/n), WPA2-PSK/AES
  (CCMP) ou aberto, e sem client isolation entre os consoles.
- `wifiFirmwareType=auto` usa `main_type4.bin` (obrigatório pelo patch BDIFF do
  `database.bin`); `wifiFirmwareType=1|4|5` seleciona outro `main_typeN.bin` se
  presente.
- Bring-up: os blobs são lidos do SD e enviados ao AR6014 no boot (core 0,
  antes do core 1/GBA), depois o chip faz scan dos 13 canais, associação, WPA2
  (se aplicável) e DHCP. Só então o core 1 inicia o transporte RFU/UDP. A
  primeira validação física ainda está pendente (gate W5).
- Diagnóstico: com `irDebugLog=true`, `boot_debug.txt` (linha `wifi ...`) e
  `ir_debug.txt` (linhas `wifi transport`, `wifi.st`, `wifi.net`, `wifi.udp`)
  mostram estágio/erro do AR6014, clock SDIO, contadores da estação, DHCP/IP,
  WPA2 e do transporte RFU/UDP.
- **Spike local (IBSS/softAP/P2P):** `wifiLocalProbe=off|ibss|softap|p2p|all`
  (padrão `off`). Roda depois do `ar6014WmiStart()` e antes da estação conectar,
  com firmware Type4 (`main_type4.bin`). O resultado sai no `boot_debug.txt`
  na linha `wifi.local mode=... ibss rc=... ev=... err=... ap rc=... v=... ev=...
  err=... p2p rc=... err=... assert=...`: `rc=1` evento de conexão/start,
  `rc=2` `WMI_CMDERROR` (recusado), `rc=3` sem erro e sem evento em 3 s
  (para softAP, conferir com scanner de celular se `OAF-3DS-LINK` apareceu),
  `rc=4` assert/erro, `rc=5` sem crédito HTC. `ap v=04` é `ADHOC_CREATOR`,
  `v=10` é `AP_NETWORK`. A sonda é só diagnóstico; o transporte Wi‑Fi de dados
  continua sendo a estação W4 (`wirelessTransport=wifi`).

## Extrair o firmware Wi-Fi da NWM (W1)

O chip Wi-Fi do 3DS (Atheros AR6014/AR6014G) não tem firmware próprio: a NWM
(título normal `00040130/00002D02`, presente em todos os modelos) carrega os
blobs Xtensa a cada boot. O `open_agb_firm` carrega esses mesmos blobs do SD
em `sdmc:/3ds/open_agb_firm/wifi/`.

1. No console, com o **GodMode9**, abra o título NWM normal:
   `SYSNAND CTRNAND:/title/00040130/00002d02/content/` e escolha o `.app`
   (normalmente `000000vv.app`).
2. Extraia o `.code` **descriptografado** do ExeFS (no GodMode9: opções de
   imagem NCCH/ExeFS → extrair `.code`). O resultado é um arquivo
   `000000vv.code` (ARM11 + blobs Xtensa). Alternativamente, use o script de
   dump que preferir, desde que o `.code` esteja descriptografado e
   descomprimido.
3. No PC (Python 3), extraia os blobs:
   ```bash
   python3 tools/wifi/extract_nwm.py 000000vv.code /caminho/saida
   ```
   São gerados `stubdata.bin` (0x38), `stubcode.bin` (0x316), `database.bin`
   (0x1E8), `main_type1.bin`, `main_type4.bin`, `main_type5.bin` (conforme a
   versão da NWM) e `manifest.txt` (hashes/tamanhos).
4. Copie os `.bin` (não precisa do `manifest.txt`, mas é útil para suporte)
   para `sdmc:/3ds/open_agb_firm/wifi/` no SD. O `main_type4.bin` é
   obrigatório: o patch BDIFF do `database.bin` da NWM é relocado para a
   imagem type4 (type1 + esse database falha logo após o `BMI_DONE`).

Repita para cada console/modelo que for usar (as versões da NWM variam entre
Old 3DS, 3DS XL, 2DS, New 3DS/XL e New 2DS XL; o extrator suporta os dois
layouts de pool conhecidos e qualquer tamanho de `main` dentro da faixa
aceita). **Não versione nem compartilhe os blobs** — eles são código da
Nintendo.
