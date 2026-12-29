# Baseline Fase 0 — open_agb_firm wireless (virtual + artefatos)

Data: 2026-12-29  
Branch: `wireless-adapter` (superprojeto) / `oaf-wireless-probe` (libn3ds)  
Estado virtual: **suíte verde**; gate físico ainda pendente (ver §5).

## 1. Build reproduzível e artefatos

- Firmware release de teste (W4: transporte plugável `RfuTransport`,
  camada RFU/UDP + driver Wi-Fi AR6014/WMI/WPA2/IPv4 mínimo + backend Wi-Fi
  `wifi_rfu`/`oaf_wifi` e IR como fallback; `NO_DEBUG=1`):
  - `open_agb_firm.firm` — **195.072 bytes**
  - SHA-256: `FD8D4720A087C3200CE320AC2A205BCAC1F059150D5EBD874742C17F2EA120E0`
  - Build: `make clean && make -j NO_DEBUG=1` (release: `-O2 -flto`, sem
    `-fno-inline`/stack protector). O firmware de teste anterior (debug)
    explicava boa parte da lentidão do boot; ver `docs/contexto_conversa.md`.
  - Estado anterior (W0): 158.208 bytes, SHA-256
    `32B58385209D01A9F2A9CF0F5930E3B28C7C2D1FCBBB3044C4971C39D91F5BB3`.
- Blob do shim: `shim/shim.bin` — **17.312 bytes**, SHA-256
  `A1A7B56E0838813171B21CFC017C8CBF2A22A82FB9C7FDEB4558A3DEF509EA96`;
  embutido no firmware em `0x28000` (header `OAFS` v1, handler `0x09F00020`,
  `blobSize=17312`, corpo idêntico).
- Backup do firmware oficial/upstream no SD do usuário (referência):
  `open_agb_firm.firm` 112.128 bytes, SHA-256
  `640C00A727413801433EC38E31DF5779E50555DF4AD9E609D52021A83C1EDCF5`.
- `libn3ds`: `82f4670` (`oaf-wireless-probe`).

## 2. Matriz de validação

| Modo | Ambiente virtual (emulador) | Hardware |
|---|---|---|
| Upstream / backup oficial | Não executado no emulador (firmware ARM11 não emulado); usado como referência de boot de ROMs comerciais na análise anterior | Backup disponível; usuário relata boot rápido |
| Branch, `wirelessShim=false` | `perf_probe` sem shim PASS; boot FireRed sem shim = mesmo estágio do shim em 200 frames (comparação anterior) | Pendente rodar `perf_probe.gba` com `wirelessShim=false` |
| Branch, `wirelessShim=true` sem sessão | `perf_probe_shim` PASS (`trapCount>=64`); `test_demo`/`test_wireless` (single/2 consoles sem sessão), `shim_diag` PASS | FireRed/Emerald + `perf_probe` no firmware release (enviar `boot_debug.txt`) |
| Branch, `wirelessShim=true` com sessão | `linkwireless_demo 1/1`, `linkwireless_ir 1/1` (dois consoles virtuais, mensagens `p0/p1`, ACKs), `shim_diag 1/1` | Pendente: `LinkWireless_demo` host `L` + cliente `R`/`START`/`A` no firmware release |

## 3. Corpus de referência (sem ROMs no repositório)

Hashes SHA-256 dos arquivos usados nos testes (não versionar as ROMs):

| ROM | Bytes | SHA-256 | Observação |
|---|---:|---|---|
| LinkWireless_demo.gba | 87.424 | `238625e85c6998b9112d5caa50abe80958e5f18465cbec2ece4bccb20983e510` | demo principal dois consoles |
| LinkRawWireless_demo.gba | 147.808 | `765d88efe9058ebaa1f3e51fe94581f618faf113d060aa45dc640369a81bad15` | RFU raw single/2 consoles |
| LinkUniversal_full.gba | 143.200 | `eef94f3c717de04b14253f69d4f526c7c0edfd07bd78603996ef12df3ba9790d` | homebrew |
| LinkWireless_prof_code_rom.gba | 81.024 | `a8ac8fbac67e3eed1c030afdd428a1617e83dabb7613029bcdf37cb7b939914a` | homebrew |
| LinkWireless_prof_code_iwram.gba | 89.132 | `82d012a27d3b8ab75963eea5edf3eab4bd5712465db5e64280ccb21e0441b838` | homebrew |
| LinkCable_basic.gba | 39.832 | `5bf4d103898ac37105787973aaea4e2b5a62973875bcd0edba4658785cd5525b` | não-RFU (regressão) |
| Pokemon - Fire Red Version (U) (V1.1).gba | 16.777.216 | `729041b940afe031302d630fdbe57c0c145f3f7b6d9b8eca5e98678d0ca4d059` | comercial; site LR `E594E000` |
| Pokemon Emerald (U).gba | 16.777.216 | `482baae087bafc8f60e3d4ad73b54fa9d940d1981e21829914cd72d1192b5ef0` | comercial; site LR `E594E000` |
| Pokemon Mystery Dungeon - Red Rescue Team (U).gba | 33.554.432 | `ad316814c77ed083734d816ebcde2ece390efae8d15bcb6c66d7c2862d82eb68` | 32 MiB: fallback sem shim |
| Digimon - Battle Spirit (USA).gba | 4.194.304 | `996de33330ac729d10d761d1901e7a335191c9503b0470569e8f294acf6618ed` | colisão EWRAM topo (conhecida) |
| Super Mario Advance 2 - Super Mario World (U) [!].gba | 4.194.304 | `63d9fff04c635990a5c205a99ea64bfa698aa5cb9ec1333360063bbee949a4f3` | não-RFU |
| Super Mario Advance 4 - Super Mario Bros. 3 (U) (V1.1).gba | 4.194.304 | `53ec98fc672d94e3962ba854805ce5005e07e10a4c7ed4e7dbec7a2ca7846562` | não-RFU |
| Sonic Battle (EUR)(SP).gba | 16.777.216 | `df7167fb4af2268af0bd14cf7ec99882e853b8bb222de3cb3253e60257450c72` | não-RFU |

Resultados de boot no emulador (120–200 frames, shim vs orig; ver
`docs/contexto_conversa.md`): FireRed/Emerald/Digimon/SMA2/SMA4/Ruby/Sonic
Advance 2/3/Sonic Battle chegam ao mesmo estágio com/sem shim; FireRed/Emerald
executam o site RFU `ldr lr,[r4]` sem crash; PMD 32 MiB não instala shim.

## 4. Suíte automatizada (evidência)

Executada em WSL Ubuntu (tempos de parede podem variar com a carga do host):

- `shim/test/run_host_test.sh`: `all shim host tests passed`
- `tools/link_test`: `all rfu link host tests passed`, `all IR RFU transport host tests passed`
- `tools/wifi/run_tests.sh`: 8 blocos PASS (extrator NWM, RFU/UDP, boot
  AR6014/HTC virtual, crypto, IPv4 DHCP/ARP/UDP, cola Wi-Fi↔RFU/UDP, WPA2
  4 vias, estação AR6014+AP virtual com scan/connect/chaves/DHCP/UDP).
- `tools/sio_trap/run_scan_all.sh` (test_pending + compare_scan nas demos/probes):
  `missing=0` em todas; C superset do Python
- `tools/emu/run_tests.sh` (`EXIT=0`):
  - `test_demo.py` 6/6
  - `test_wireless.py` 5/5
  - `test_linkwireless.py` 1/1 (host sent=71/recv=157, cliente 157/71, `dropped=0`, `send_err=0`)
  - `test_ir_wireless.py` 1/1 (host 59 TX/121 RX, cliente 125/55, `dropped=0`, `send_err=0`, `i2c_errors=0`)
  - `test_udp_wireless.py` 2/2 (pair + 3 nós, transporte RFU/UDP)
  - `test_wifi_wireless.py` 2/2 (W4: `RfuTransport` + `wifi_rfu.c` +
    `rfu_udp.c` + `WifiStation` simulada/LAN virtual; pair 20,35 s, 3 nós
    37,22 s; `queue_drops=0`, `tx_errors=0`, `rx_bad=0`)
  - `test_shim_diag.py` 1/1 (`seq=5 traps=15261 lr=03000230 spsr=6000001F imm=80 rfu.com=2 net.sent=66 recv=145`)
  - `test_perf_probe.py` 2/2:
    - sem shim: `vb=60 t3=1023 frameTicks=16379 cpuIters=46608 dmaTicks=0 inputChanges=4 sioTicks=6`
    - com shim: `sioTicks=266`, `trapCount>=64` (leitura SIO via trap ~44x mais custosa que nativa no modelo virtual)
  - `test_arm7tdmi_hazards.py`: estático + dinâmico PASS (`sbit=450`, `stm=225`, `ldm=225`)
  - `test_irq_trap_lr.py`: PASS (`entry_lr=0x138 traps=12 irqs=3`)

## 5. Pendências para fechar o gate físico

1. Copiar o firmware release (hash acima) para o SD e gerar novo
   `boot_debug.txt` (agora com `build=1`, `cpuMhz` e tempos de
   `load/patch/scan/prepare`) no FireRed/Emerald e na demo.
2. Rodar `perf_probe.gba` com `wirelessShim=false` e `wirelessShim=true`,
   pressionar botões na fase de input, ler o `.sav` com
   `tools/probe/read_perf_sav.py`.
3. `LinkWireless_demo`: host `L`, cliente `R`/`START`, `messageLoop` e `A`;
   coletar `ir_debug.txt` se travar (contém `shim.v/traps/lr/spsr/imm`,
   `shim.rfu`, `shim.net`).
4. `cave_probe.gba` para decidir a realocação do estado/pilha do shim
   (EWRAM topo → cave FCRAM).
