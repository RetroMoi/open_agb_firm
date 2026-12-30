# Handoff — open_agb_firm: link cable virtual + spike AR6014 local (branch `wireless-local-link`)

Documento de passagem em português (Brasil). Estado desta iteração sobre o
branch `wireless-local-link` do fork `RetroMoi/open_agb_firm`, criado a partir
de `wireless-adapter` (W0–W4 do Wireless Adapter via Wi‑Fi + shim RFU).

## 1. Resumo executivo

- **Branch novo:** `wireless-local-link` (push em `origin`), mantendo
  `wireless-adapter` intacto. Submódulo `libraries/libn3ds` no branch
  `oaf-wireless-probe` (commit com o spike AR6014).
- **Virtual link cable (porte dos hooks de `LinkMain` do GBARunner3):**
  implementado para Pokémon Gen‑3 (Ruby/Sapphire/Emerald/FireRed/LeafGreen,
  todas as 47 revisões retail reconhecidas por fingerprint). Modo automático:
  em Emerald/FireRed/LeafGreen, `gWirelessCommType == 1` continua usando o
  adaptador RFU existente; fora disso os hooks de link cable assumem. Testado
  em host (dois processos) e no emulador GBA (dois consoles completos, com o
  shim ARM7 real, `shim.bin`, canal KEYCNT real e transporte RFU real).
- **Spike AR6014 (IBSS/softAP/P2P):** implementado como sonda opt‑in
  (`wifiLocalProbe=off|ibss|softap|p2p|all`), com teste host contra chip/AP
  simulados e registro em `boot_debug.txt` (`wifi.local ...`). **Validação
  física ainda pendente** (não há blobs da NWM no PC; precisa rodar no 3DS com
  `main_type4.bin` extraído do próprio console). Achados documentais: o
  firmware Type4 tem "Special AP Mode" (WMI 0x4A–0x52) e o conjunto custom
  UDS da NWM (WMI 0x60–0x72); P2P não é exposto pelo firmware da NWM. IBSS
  via `WMI_CONNECT` `ADHOC_CREATOR` é testável, mas sem evidência de suporte.
  O caminho prático para "local sem AP" é softAP via Type4 (se a sonda
  confirmar) ou o AP/hotspot 2,4 GHz já suportado pelo W4.
- **RFU wireless (salas wireless Pokémon):** o shim RFU existente continua
  funcionando e foi mantido (filas de 16 pacotes e 16 peers preservadas; só o
  buffer de comandos STWI caiu de 255 para 32 palavras, acima do máximo real
  de 28/24 palavras). Suíte virtual completa verde, incluindo a demo real
  `LinkWireless_demo.gba` sobre IR, UDP e Wi‑Fi. A validação física (W5)
  continua sendo o gate de hardware.

## 2. O que foi implementado

### 2.1 Spike AR6014 — IBSS / softAP / P2P

Arquivos no submódulo `libraries/libn3ds`:

- `include/arm11/drivers/wifi/wifi_local.h`, `source/.../wifi_local.c`:
  - `wifiLocalBuildApCommit()` monta o payload de 52 bytes do
    `WMI_AP_CONFIG_COMMIT` (0x4E, Type4): rede aberta (`NONE_AUTH`,
    `NONE_CRYPT`), SSID em +8, canal em +40 (MHz), BSSID zero (MAC do chip),
    `ctrl_flags=0`.
  - `wifiLocalRunProbe(chip, modo, &resultado)`:
    - **IBSS:** configura power mode, probed SSID, scan params, canal único
      2437 MHz, BSS filter e envia `WMI_CONNECT` com `networkType=0x04`
      (`ADHOC_CREATOR`), SSID `OAF-IBSS`; classifica evento de conexão,
      `WMI_CMDERROR`, timeout ou assert do firmware.
    - **softAP:** envia `WMI_AP_CONFIG_COMMIT` (0x4E) com
      `networkType=0x04` (`ADHOC_CREATOR`); se recusado com `CMDERROR`, tenta
      de novo com `networkType=0x10` (`AP_NETWORK`, enumeração ath6kl).
      SSID `OAF-3DS-LINK`, canal 2437 MHz. Evento `WMI_CONNECT` (0x1002) ou
      ausência de `CMDERROR` sem assert é registrada (`rc=1` ou `rc=3`).
    - **P2P:** envia `WMI_CONNECT` com `networkType=0x20` (`P2P`) e classifica
      a recusa; documenta que o firmware NWM não expõe P2P padrão.
  - Códigos de retorno (`WIFI_LOCAL_RC_*`): `1=OK` (evento), `2=REFUSED`
    (`WMI_CMDERROR`), `3=TIMEOUT` (aceito sem evento nem erro),
    `4=FAILED` (assert/erro de barramento), `5=NO_CREDIT`.
- `ar6014.h`: constantes dos comandos AP (0x4A..0x52), `NETTYPE_*`.
- `source/arm11/config.c` / `include/arm11/config.h`: opção
  `[advanced] wifiLocalProbe=off|ibss|softap|p2p|all` (padrão `off`).
- `source/arm11/oaf_wifi.c` / `include/arm11/oaf_wifi.h`: roda a sonda após
  `ar6014WmiStart()` e antes do `wifiStationConnect()` quando habilitada;
  guarda o resultado em `OafWifiDiag`; se o firmware der assert, aborta com
  `err=7` (`OAF_WIFI_ERR_LOCAL`). `open_agb_firm.c` grava a linha
  `wifi.local mode=... ibss rc=... ev=... err=... ap rc=... v=... ev=...
  err=... p2p rc=... err=... assert=...` no `boot_debug.txt`.
- Testes host em `tools/wifi/test_station.c` (bloco `testLocalProbe`):
  payload do AP commit, IBSS aceito/recusado, softAP variante 4 aceita,
  fallback 4→0x10, P2P recusado, modo ALL e OFF. `tools/wifi/run_tests.sh`
  inclui `wifi_local.c`.

**Achados documentais (fontes: GBATEK, ath6kl/Linux, 3dbrew, AuroraOS docs):**

- Firmware Type1 é o padrão "internet" (sem AP); Type4 ("Special AP Mode")
  tem os comandos 0x4A–0x52 e é o único usado pela NWM para UDS/local
  wireless; Type5 é MacFilter/GameID (não acessa internet).
- O UDS da NWM não usa `WMI_CONNECT`/WPA2: usa comandos custom 0x60..0x72
  (`0x60` parâmetros de rede, `0x62` commit, `0x72` TX de quadros) e o modo
  AP do firmware. O payload exato de vários comandos custom ainda tem campos
  não confirmados em hardware (AuroraOS não chegou a rodar UDS no console).
- P2P: o firmware AR6014/NWM não expõe comandos P2P padrão; os campos
  `nw_subtype` do ath6kl existem no header, mas o conjunto WMI documentado da
  NWM não os usa. O spike mede a recusa.
- Sem AP externo, a alternativa realista é **softAP**: um 3DS em AP (Type4)
  e o outro como estação normal no mesmo SSID/canal. Se a sonda confirmar
  `softap rc=1` ou `rc=3` sem assert, o próximo passo é um transporte
  `WifiLocalAp` com IPv4 estático (sem DHCP) e o mesmo `RfuUdp` sobre
  broadcast/unicast na subrede local; se confirmar apenas `UDS` custom, o
  caminho é implementar 0x60/0x62/0x72 via engenharia reversa da NWM.
- Enquanto a sonda não for validada em hardware, o transporte Wi‑Fi do
  `open_agb_firm` continua sendo o W4 (AP 2,4 GHz + UDP), com fallback IR.

### 2.2 Virtual link cable (hooks de `LinkMain` do GBARunner3)

Origem: `save/code/core/arm9/source/Peripherals/Rfu.cpp` do GBARunner3
(GPL‑3; fingerprints adaptados de Shinygati/GBARunner‑3‑Celio). O porte roda
no shim nativo ARM7 do `open_agb_firm` (sem emulador).

**ARM11 — `include/arm11/link_cable.h`, `source/arm11/link_cable.c`:**

- Tabela de 9 fingerprints com relocações (FNV‑1a) cobrindo as 47 revisões
  retail de Ruby/Sapphire/Emerald/FireRed/LeafGreen; `linkCableLocate()` roda
  sobre a ROM **pristine** (antes do scanner SIO patchá-la) e devolve as seis
  funções: `DisableSerial`, `EnableSerial`, `LinkMain1`, `GetMultiplayerId`,
  `LinkMain2`, `GetSioMultiSi`, além de `gLink`, `gWirelessCommType` e
  `rfuGetMultiplayerId` (alvo do BL em `GetMultiplayerId`).
- `linkCableApply()` (chamado depois de o blob do shim estar na cave):
  - entradas Thumb trocadas por `SWI 0x60/0x61/0x62/0x63` (`DF60..DF63`);
  - `LinkMain2+0x3C`: `LDR/BLX` do ponteiro de `GetMultiplayerId` trocado
    por `BL` direto + dois NOPs (`46C046C0`);
  - `GetSioMultiSi` (Emerald/FRLG) vira `movs r0,#0; bx lr`;
  - escreve `ShimCableConfig` em `SHIM_CABLE_CFG_ADDR = 0x09F07F00` (topo
    da cave; o blob tem ~22 KiB e a cave 32 KiB).
- `open_agb_firm.c`: com `wirelessShim=true`, localiza antes do scanner e
  aplica depois; `boot_debug.txt` ganhou `cable=1 fp=2|1 lo=... hi=...`.
- Verificação local com ROMs do usuário (não versionadas): FireRed U V1.1,
  Emerald U, Ruby U, Sapphire U e LeafGreen encontraram as seis funções e
  aplicaram os patches; `boot` de 120 frames com os hooks ficou estável.

**ARM7 — `shim/include/link_cable.h`, `shim/source/link_cable.c`:**

- SWI `0x60..0x63` são interceptados em `shim_entry.s`/`shim_main.c`
  (limiar `cmp r0,#0x60`; SWIs da BIOS vão até 0x33; sites SIO continuam
  `0x80..0xFF`).
- Como os hooks substituem a função inteira (não uma instrução), o handler
  copia `frame[13]` (LR do chamador) para `frame[14]` e retorna para o
  chamador; `GetMultiplayerId` em modo RFU (`*gWirelessCommType == 1`) é um
  **tail call** para `rfuGetMultiplayerId | 1` (o assembly substitui o alvo
  de retorno e ajusta o bit T; `frame[13]` permanece o LR do chamador).
- Estado separado do RFU em EWRAM:
  - `SioState` `0x0203E000` (`0x100` B);
  - `RfuState` `0x0203E100` (`0x1078` B; `rfu_buf[32]`, filas de 16 clientes e
    16 peers preservadas; termina em `0x0203F178`);
  - `CableState` `0x0203F180` (`0x2A8` B; `SHIM_CABLE_STATE_OFFSET=0x1180`);
  - `RfuNetState` `0x0203F500`; `RfuDiagState` `0x0203F700`; pilha do shim
    `0x0203F800..0x02040000`. Assertivas de compilação impedem sobreposição
    (`RfuState` antes de `CableState`, ambos antes de `RfuNetState`).
- Protocolo local (janela 2, anéis de 8 slots, fila de 16 comandos):
  Advertisement/Join/Joined/Payload/Leave, mesma lógica de rodadas
  (`rs_linkMain1`, `rs_fillWindow`, retransmissão por tick) do GBARunner3.
  Pacotes de rede usam o mesmo canal RFU (`LINK_CMD_RFU_SEND/POLL`), com
  envelope compacto de 16 B + palavras (magic `CABL`, sender, recipient,
  type/len, até 10 palavras = 56 B), emitidos em `shim_net_send()` e
  recebidos por `cable_net_receive()`.
- `LINK_CMD_INFO` agora devolve o id de nó local nos bytes 6–7 com
  `LINK_INFO_FLAG_LOCAL_ID`; o shim usa esse id para compor `state.id =
  (node_id << 4) | generation`.
- Tick de VBlank: `shim_sio_update_time()` chama `cable_frame_update()`, que
  apenas marca `pendingTick`; o trabalho de rede (`rsVblank`) roda no próximo
  trap de `LinkMain1` (nunca em IRQ). O `cable_trap` drena a fila de rede via
  `shim_net_poll_cmd()` antes de rodar a rodada.
- Modo automático: `cableMode()` é verdadeiro quando o hook está ativo e
  `*gWirelessCommType != 1` (ou o ponteiro é nulo, caso de Ruby/Sapphire).
  Em modo RFU não há envio de Advertisement/Join; `GetMultiplayerId` desvia
  para a função RFU do jogo e o `rfu_model.c` continua dono da sessão.

**Testes automatizados do link cable:**

- `shim/test/test_cable.c` (host, `bash shim/test/run_host_test.sh`):
  - testes unitários dos traps (EnableSerial zera `gLink`, GetMultiplayerId
    normal e tail call, LinkMain1 sem peer, DisableSerial);
  - dois processos `fork()` com `socketpair` AF_UNIX simulando dois GBAs em
    lockstep: 85 rodadas completas em ambos os layouts de recepção
    (Emerald/FRLG linear e RS transposto, como `rsRecvTransposed =
    !emeraldFrlg` no GBARunner3), com verificação de todos os
    comandos nas posições próprias/do peer e ordem estrita; também com
    descarte de 1 em cada 7 pacotes (`dropEvery=7`) para exercitar
    retransmissão.
- `tools/emu/test_link_cable.py` + `tools/emu/link_cable_rom.s`:
  - monta uma ROM Thumb mínima com seis stubs e uma tabela fixa; aplica
    `link_cable.patch_cable_image()` com o mesmo layout de patches do ARM11;
  - roda **dois GBA virtuais completos** em lockstep sobre o `shim.bin` real,
    `liboaf_link.so` (canal KEYCNT/link channel + relay) e `VirtualMedium`;
    valida `0x77` do tail call RFU, limpeza de `gLink`, `gLink[1]==4`,
    `playerCount==2`, `localId` 0/1, 85 rodadas e todos os comandos nos dois
    layouts;
  - está em `tools/emu/run_tests.sh`.

### 2.3 RFU wireless rooms / transporte

- `shim/source/rfu_model.c`: filas de 16 pacotes/16 peers mantidas; apenas
  `rfu_buf` foi reduzido para 32 palavras (máximo real: 28 palavras de
  parâmetro em comandos STWI e 24 palavras em respostas de dados). Testes de
  host RFU e suíte do emulador (`test_demo`, `test_wireless`,
  `test_linkwireless`, `test_ir_wireless`, `test_udp_wireless`,
  `test_wifi_wireless`) continuam verdes.
- `shim/source/rfu_net.c`: `shim_net_send/local_id/poll_cmd` compartilhados
  entre RFU e link cable; `rfu_net_poll_cmd` delega para `shim_net_poll_cmd`;
  o poll de RX entrega cada pacote a `cable_net_receive` e
  `rfu_net_receive` (cada um valida seu próprio magic).
- O modelo RFU do open_agb_firm já cobre os comandos STWI usados por
  FireRed/Emerald/Ruby/Sapphire (0x10..0x3d), com ACK idempotente, retry de
  CONNECT_REQ e reconexão; a demo `LinkWireless_demo` (librfu real) passa em
  dois consoles virtuais. Limitação conhecida: não há o "empty reply" de 1
  VBlank que o GBARunner3 v1.5.4 adicionou para reduzir latência do pai em
  modo local; se o teste físico de Pokémon mostrar espera perceptível, é o
  primeiro ajuste a portar.

## 3. Evidências desta iteração

- Host Wi‑Fi (`bash tools/wifi/run_tests.sh`): 8 blocos verdes, incluindo
  `testLocalProbe`.
- Host shim (`bash shim/test/run_host_test.sh`): `test_host` + `test_cable`
  verdes (single-side, pares transposto/linear e com perda).
- Emulador (`bash tools/emu/run_tests.sh`): todos os testes verdes, incluindo
  `test_link_cable.py` (2 layouts, ~85 rodadas).
- Fingerprints em ROMs locais (não versionadas): MATCH em FireRed U V1.1
  (`fp=EF`, `gLink=03003FB0`, RFU fn `080FA540`), Emerald U (`fp=EF`),
  Ruby/Sapphire (`fp=RS`, sem wireless comm type) e LeafGreen; ROMs
  modificadas/expansões não casam (esperado).
- Boot de 120 frames com hooks de link cable em FireRed/Emerald/Ruby no
  emulador sem crash.
- Artefatos de firmware: preencher na seção 4 após o build final.

## 4. Artefatos e hashes

Build release (`make clean && make -j NO_DEBUG=1`, WSL/devkitARM em
2026-12-30) a partir do commit de código `29f7c67` (branch
`wireless-local-link`; submodulo `libraries/libn3ds` em `a56271f`):

| Artefato | Tamanho | SHA-256 |
|---|---|---|
| `open_agb_firm.firm` | 207.360 B | `D31BAC5D670015137A0E560D26188E90F8118E9BAABA3C540DF6DCA9DC55E419` |
| `arm11/open_agb_firm11.bin` | 171.920 B | `F5F96780F5771DBC7E73D5F3D8366F1B7C7FE39ACF67885857CC442BABBD7C39` |
| `arm9/open_agb_firm9.bin` | 34.600 B | `8660C256CABB601D8228DF7D6D6609DDD40C4A94D3CB13F24E58FE6550A4D7DF` |
| `shim/shim.bin` | 22.132 B | `EC293BBE33D0E65B7941C67F7CCBC5D18E57224E3DBFBB187DDF567610D163A1` |

O `shim_blob.h` embutido no ARM11 foi verificado com
`check_firm_blob.py` (`embedded at 0x2a0f4`, `embedded matches shim.bin: True`).
`shim/README.md`, `tools/wifi/README.md` e `tools/emu/README.md` foram
atualizados com o spike, o link cable e os novos testes.

## 5. Validação física necessária (roteiro)

### 5.1 Spike AR6014 (primeiro, porque decide o transporte local)

Pré-requisitos: `sdmc:/3ds/open_agb_firm/wifi/` com os blobs da NWM do próprio
console (`stubdata.bin`, `stubcode.bin`, `database.bin`, `main_type4.bin` —
ver `tools/wifi/README.md`), e um AP 2,4 GHz configurado (a sonda roda antes
do connect da estação, mas a validação de config exige `wifiSsid`).

`config.ini` (ou config do jogo):

```ini
[advanced]
wirelessShim=true
wirelessTransport=wifi
wifiSsid=NomeDoAP24GHz
wifiPassword=senhaWPA2
wifiSecurity=auto
wifiFirmwareType=4
wifiLocalProbe=all
irDebugLog=true
```

Abrir qualquer ROM (ex.: `LinkWireless_demo.gba` ou um Pokémon) pelo
`open_agb_firm`, esperar o boot e copiar `sdmc:/3ds/open_agb_firm/boot_debug.txt`.
Ler as linhas:

- `wifi ... err=... '...'` — se `err=2`, faltam blobs/tamanho errado; `err=4`
  boot BMI; `err=5` WMI start; `err=7` a sonda derrubou o firmware (assert).
- `wifi.local mode=4 ibss rc=... ev=... err=... ap rc=... v=... ev=... err=...
  p2p rc=... err=... assert=...`

Interpretação: `rc=1` = evento de conexão/start; `rc=2` = `WMI_CMDERROR`
(recusado); `rc=3` = sem erro e sem evento em 3 s (para softAP, verificar
com scanner de celular se o SSID `OAF-3DS-LINK` apareceu no ar);
`rc=4` = assert/erro; `rc=5` = sem crédito HTC. `ap v=04` ou `10` indica qual
`networkType` foi aceito. Reportar os valores ou o arquivo.

Se `softap rc=1` (ou `rc=3` + SSID visível): validar softAP e implementar o
transporte local sem AP (próximo passo). Se `softap rc=2` e `ibss rc=2`:
o firmware não aceita AP/IBSS pelos comandos testados; manter AP/hotspot 2,4
GHz (W4) ou investigar os comandos custom UDS 0x60..0x72.

### 5.2 Link cable (IR primeiro, depois Wi‑Fi AP)

```ini
[advanced]
wirelessShim=true
# linkChannel é forçado para true pelo parser quando wirelessShim=true
wirelessTransport=ir
wifiLocalProbe=off
irDebugLog=true
```

Copiar `open_agb_firm.firm` desta build para `sd:/luma/payloads/` (backup do
anterior). Colocar o **mesmo jogo** nos dois 3DS (ex.: FireRed U V1.1 nos
dois, ou Emerald nos dois), entrar no Cable Club (balcão da direita no Centro
Pokémon em FireRed/LeafGreen/Emerald; Ruby/Sapphire têm Cable Club próprio),
posicionar os dois 3DS com os sensores IR frente a frente (~5–30 cm, linha de
visão) e tentar troca/batalha. `boot_debug.txt` deve mostrar `cable=1 fp=2`
(EF) ou `fp=1` (RS), `lo=... hi=...`. Em `ir_debug.txt`, `shim.rfu` deve
mostrar `com=...` do modelo RFU quando em modo wireless; para o link cable, os
contadores de rede (`shim.net sent/recv`, `link.frames`) devem subir.

Com AP 2,4 GHz (`wirelessTransport=wifi` + blobs NWM), o mesmo teste de link
cable funciona pelo transporte Wi‑Fi; se o join da estação falhar, o firmware
faz fallback automático para IR.

### 5.3 Salas wireless (RFU)

Mesmo build, `wirelessShim=true`; em Emerald/FireRed/LeafGreen entrar no
Wireless Club (balcão da esquerda) e abrir uma sala Union Room / Trade; o
`GetMultiplayerId` desvia automaticamente para a função RFU do jogo
(`*gWirelessCommType == 1`) e o `rfu_model.c` atende os comandos STWI. Testar
com os dois 3DS via IR ou AP. Reportar `ir_debug.txt`/`boot_debug.txt` e a
tela em caso de falha.

## 6. Próximos passos

1. Rodar o spike AR6014 no 3DS com os blobs NWM e reportar `boot_debug.txt`.
2. Em paralelo, testar o link cable e as salas wireless em hardware real
   (seção 5); se houver regressão de RFU em Pokémon, coletar `shim.rfu` e
   `shim.ev`.
3. Se softAP for aceito: implementar `WifiLocalAp` (estático IPv4 + UDP)
   sobre o mesmo `RfuUdp`/`RfuTransport`, sem depender de AP externo.
4. Se validado em hardware, promover `wirelessTransport=wifi`/local para
   padrão e atualizar release/docs.
