# Estudo: Emulação do GBA Wireless Adapter (AGB-015) no open_agb_firm

Complemento de `docs/wireless_link_estudo.md`. Objetivo: simular o **Wireless
Adapter** de forma genérica (sem patch específico de jogo para a lógica de rede),
para que qualquer jogo compatível com o adaptador funcione.

> Referências baixadas para estudo em `C:\Users\santa\references\`:
> - `gba-link-connection` (afska): documentação e implementação do protocolo RFU.
> - `gba-rfu-docs` (davidgfnet): engenharia reversa do RF/air protocol.
> - `gpsp` (libretro/gpsp): **implementação completa da emulação do Wireless
>   Adapter** (`rfu.c`, `serial.c`, `link_sio.c`) usada como referência principal.

---

## 1. Por que o Wireless Adapter é mais viável que o link cable

- O adaptador é um **periférico SPI-like** ligado à porta de link. O GBA é sempre
  mestre do clock nos comandos; o adaptador responde palavra a palavra.
- A camada de rádio é **assíncrona e orientada a polling**: o jogo envia comandos
  (`0x16 Broadcast`, `0x24 SendData`, `0x26 ReceiveData`, `0x1c/0x1d/0x1e`,
  `0x1a PollConnections`, `0x20 IsConnectionComplete`, etc.) e verifica respostas
  a cada frame. Latência de rede só atrasa a descoberta/conexão em alguns frames,
  não quebra o protocolo (o adaptador real também tem retries/timeouts).
- O handshake SPI de cada palavra (ack em ~800 µs) é local e pode ser emulado
  instantaneamente; não depende da rede.
- O gpSP já prova que dá para emular o adaptador **genuinamente** em jogos reais
  (Pokémon Emerald/FRLG etc.) trocando apenas a camada SIO + um modelo de estado do
  adaptador + troca de pacotes com os pares.

## 2. Protocolo do adaptador (resumo operacional)

Registradores SIO usados (GBATEK / `gba-link-connection`):

| Reg | Uso no RFU |
|---|---|
| `0x04000128` SIOCNT | modo normal 32-bit, clock interno 2 MHz (comandos) ou 256 kHz; bit 7 start/busy; bit 2 SI (SO do adaptador), bit 3 SO; bit 14 IRQ enable |
| `0x04000120/22` SIODATA32_L/H | palavra de 32 bits enviada/recebida em cada troca SPI |
| `0x04000134` RCNT | modo GPIO para reset do adaptador (SD alto/baixo) e estados das linhas; também usado no handshake SI/SO |
| `0x0400012A` SIODATA8 | modo normal 8-bit (não usado pelo RFU; trapear por segurança) |
| `0x04000200/202/208` | IE/IF/IME: IRQ de SIO (bit 7) gerada no fim de cada transferência |

Fluxo:

1. **Reset** via GPIO (RCNT): `8000 -> 80A0 -> 80A2 -> 80A0`, depois
   `SIOCNT=5003` (normal 32-bit, 2 MHz, IRQ) e `RCNT=0`.
2. **Login "NINTENDO"**: troca de ~10 palavras de 32 bits; o adaptador responde
   com um padrão determinístico baseado na palavra anterior (ver
   `LinkRawWireless.hpp` / GBATEK).
3. **Comandos**: `0x9966LLCC` (LL = número de palavras de parâmetro, CC = comando);
   depois LL palavras de parâmetro; o adaptador responde
   `0x9966rrAA` (AA = CC+0x80, rr = palavras de resposta) seguido de rr palavras.
   Comando inválido/estado inválido -> `0x996601EE` + código de erro.
4. **Eventos do adaptador (clock invertido)**: após `0x25 SendDataWait`, `0x27
   Wait`, `0x37 RetransmitAndWait`, o GBA passa a escutar (clock externo) e o
   adaptador envia `0x99660028` (dados disponíveis), `0x99660027` (timeout) ou
   `0x99660029` (desconectado).
5. **Camada de rádio (entre consoles)**: pacotes `RFU1` com tipos
   `BROADCAST`, `CONNECT_REQ/ACK/NACK`, `DISCONNECT`, `HOST_SEND`, `CLIENT_SEND`,
   `CLIENT_ACK` (ver `rfu.c` do gpSP). Payloads pequenos (até ~87 bytes host,
   ~16 bytes cliente).

Jogos compatíveis conhecidos (~40): Pokémon Emerald/FireRed/LeafGreen, Mario Golf
Advance Tour, Mario Tennis Power Tour, Mega Man Battle Network 5/6, Sonic Advance 3,
Classic NES Series, Hamtaro, Boktai 2/3, etc. (lista completa no GBATEK).

## 3. Como interceptar o SIO de forma genérica (sem patch por jogo da lógica)

O problema central: o GBA acessa os registradores SIO por loads/stores diretos;
o ARM7 não tem MMU para trapar isso. A solução proposta usa dois recursos do
hardware/BIOS do 3DS:

### 3.1 Overlay persistente dos vetores do ARM7

Descoberto no fork `dleicht/open_agb_firm` (branch `sleep`, submodule libn3ds
`2a9a72b8`): se o stub ARM7 **não** desligar o overlay de BIOS (`[0x4700000]=1`),
o overlay de 32 bytes em `ARM7_BOOTCODE`/`a7_vector` continua valendo, copiando
os vetores originais da BIOS (`b 0x78`, `b 0x24`, `b 0x140`, ..., `b 0x128`), e o
ARM9 pode **reescrever qualquer vetor a qualquer momento** via registradores
`LGY9 a7_vector[0..7]` (0x10018080..0x1001809C). O fork já usa isso para
redirecionar o vetor de IRQ sob demanda (sleep).

### 3.2 SWI como instrução de trap

Com o overlay persistente, o ARM9 aponta o **vetor de SWI** (slot 2, endereço
0x08) para um handler nosso:

- Slot 2 (0x08): `ldr pc, [pc, #0x0C]` (0xE59FF00C) -> carrega o ponteiro do slot
  7 (0x1C, vetor de FIQ, que jogos GBA nunca usam).
- Slot 7 (0x1C): endereço do nosso handler (em ROM cave na FCRAM / ou WRAM).

O scanner de ROM (em tempo de carregamento, no ARM11, após IPS/UPS) localiza
instruções ARM/Thumb que acessam SIO (`0x04000120..0x0400012F` e
`0x04000134..0x0400013F`) via análise de fluxo de constantes (literal pools,
`MOV/ADD/ORR` etc.), e troca **cada instrução de acesso por um `SWI`**:

- Thumb: `SWI imm8` (0xDF00|imm) — mesmo tamanho (2 bytes); imm 0x80..0xFF =
  índice do site (até 128 sites Thumb por jogo).
- ARM: `SWI imm24` (0xEF000000|imm) — mesmo tamanho (4 bytes); mantém o campo de
  condição original (execução condicional preservada).
- imm < 0x80 (SWIs reais da BIOS, 0..0x32) -> handler pula para o handler real de
  SWI da BIOS em `0x140` sem alterar registradores/SPSR/LR (custo de poucos ciclos
  em cima de cada SWI normal; VBlankIntrWait continua funcionando).
- imm >= 0x80 -> trap de SIO: salva contexto, consulta a tabela de sites
  (instrução original + endereço), emula exatamente aquela instrução
  (load/store com/sem writeback, halfword/byte/word), chamando o **modelo de
  registradores SIO**; retorna com `MOVS PC, LR` restaurando CPSR/flag.
- Nenhuma relocalização de código, nenhum trampolim por site, nenhum problema de
  alcance de branch (Thumb BL só alcança ±4 MB; o SWI não tem esse problema).
- O código do handler/tabela/modelo vai para uma **cave na FCRAM** (área de ROM
  do GBA, ex.: topo 0x09F00000.., que o ARM11 já controla ao carregar o ROM);
  o estado mutável/stack fica em uma pequena região reservada no topo da EWRAM
  (ex.: ~2–4 KiB; precisa validar contra o uso de memória dos jogos; pode ser
  configurável). `RegisterRamReset` (SWI 0x01) limpa WRAM: o handler faz
  reinit preguiçoso do estado (magia no início da área de estado).
- Limitações: acessos via DMA ou LDM/STM ao bloco SIO não são cobertos (não são
  usados pelo RFU); sites não reconhecidos pelo scanner podem ser listados em log
  para diagnóstico.

### 3.3 IRQ de SIO sem hardware externo

O modelo precisa que o jogo veja o fim da transferência (bit start/busy limpo e
IF bit 7). Como software não consegue setar IF bit 7, o shim usa o **próprio bloco
SIO real do ARM7 como gerador de temporização/IRQ**: ao interpretar uma escrita de
start no SIOCNT virtual, o shim escreve os registradores SIO *reais* (código do
shim não é instrumentado) com o mesmo modo/baud/length e clock interno, iniciando
uma transferência "dummy" sem parceiro. O hardware completa no tempo real
(16 µs @ 2 MHz, 122 µs @ 256 kHz), limpa o busy real e seta IF7. O shim espelha o
bit busy real no SIOCNT virtual (ou usa o evento de IRQ) e fornece os dados
recebidos virtuais nos reads trapados de SIODATA32. Para o caso de clock externo
(Wait/clock invertido), o shim troca o clock para interno só na transferência
dummy. **A confirmar com ROM de teste**: o SIO real do 3DS completa transferência
normal de 32 bits sem parceiro e gera IRQ (comportamento esperado, igual a um GBA
sem cabo).

## 4. Arquitetura em camadas

```
+---------------------------------------------------------------+
| ARM11 (app):                                                  |
|   - config/UI (ativar wireless link, nick etc.)               |
|   - transporte: UDP/IP (Wi-Fi) ou IR ou bridge PC             |
|   - roteamento/peer table dos pacotes RFU1                    |
+-------------------------------▲-------------------------------+
                                | PXI (ARM11 -> ARM9): instalar vetor SWI (a7_vector)
+-------------------------------▼-------------------------------+
| ARM9 (minimo): escreve a7_vector via PXI.                     |
|   NAO acessa WRAM do GBA em modo GBA (leituras=0; confirmado  |
|   em hardware; so save via gba_save_map).                     |
+---------------------------------------------------------------+
                                ^
                                | canal KEYCNT/padcnt + pad override (linkChannel)
                                v
+---------------------------------------------------------------+
| ARM7 (GBA):                                                   |
|   - vetor SWI -> handler de trap                              |
|   - emulação dos registradores SIO (SIOCNT/RCNT/SIODATA32)    |
|   - SIO real como timer/IRQ dummy                            |
|   - modelo RFU (portado de gpsp rfu.c) + filas TX/RX RFU1     |
|   - tabela de sites + cave na ROM (FCRAM)                     |
+---------------------------------------------------------------+
```

### 4.1 Onde roda o modelo RFU

Recomendação: **modelo RFU no ARM7** (dentro do shim), não no ARM11:

- Elimina round-trip por palavra SPI; `rfu_transfer()` responde na hora.
- O ARM7 tem 16,78 MHz; os comandos RFU são raros (poucos por frame) e
  payloads pequenos (até ~23 palavras) — sobra folga.
- Código portado do gpSP `rfu.c` (GPLv2-or-later, compatível com o GPLv3 do
  open_agb_firm) + adaptação de `serial.c` para o modelo de registradores:
  - `rfu_transfer(sent)` no start bit;
  - emulação dos bits de ack SI/SO;
  - `rfu_update(cycles)` chamado nos traps de SIO + tick de frame;
  - substituir callbacks `netpacket_send/poll_receive` por filas trocadas com o
    ARM11 pelo canal KEYCNT/pad (`linkChannel`, ver 4.3);
  - simplificar filas (`RFU_PKT_QUEUE_SIZE`, `MAX_RFU_PEERS`) para caber em
    ~2–4 KiB de estado.
- O código (handler + modelo) é compilado com `-mcpu=arm7tdmi -mthumb
  -fPIC`/posição fixa e embutido no FIRM como blob; o ARM11 grava o blob na
  cave da ROM (FCRAM) antes do boot; o estado mutável em WRAM é inicializado
  pelo próprio shim (lazy init na primeira trap).

Alternativa de rodar o modelo no ARM9 e deixar só o trap no ARM7 foi descartada:
além do round-trip por palavra SPI, o ARM9 não consegue ler/escrever a WRAM do
GBA em modo GBA (teste em hardware: lê 0 em 0x080FF000/0x080BFC00 e não lê nem
escrita própria; só o save funciona com `gba_save_map`).

### 4.2 Transporte (ARM11)

- Dev: **bridge em PC via UDP** (harness que fala o protocolo de pacotes RFU1 do
  gpSP, ou um segundo modelo RFU no PC) para validar sem depender de rádio.
- Local: **IR** (linha de visada, baixa latência, alcance curto; driver bit-bang
  via GPIO_DATA3 + timers) é o primeiro transporte entre dois 3DS viável de
  implementar; ideal para jogos por turnos/pokémon-like.
- **Wi-Fi**: `libn3ds` só tem power-on/SDIO_init; falta 802.11 + UDP multicast/
  broadcast. É um subprojeto; pode ser atacado depois (ou reutilizar código de
  projetos bare-metal/DS WiFi se houver).
- Endereçamento: cada console recebe um node ID (16 bits); pacotes RFU1 levam
  origem/destino; broadcast para todos. O `client_id` do gpSP (índice do peer no
  netplay) vira o node ID/entrada da tabela de peers.
- Sem necessidade de tempo real: o modelo RFU já tolera atraso (timeouts por
  frame, retries). Para `0x25/0x27/0x37` (Wait), o adaptador local segura a
  resposta até o evento chegar ou o timeout de frames expirar.

### 4.3 Canal GBA↔ARM11 já existente no fork (`wireless-link-channel`)

A branch `wireless-link-channel` do fork `RetroMoi/open_agb_firm` (commit
`6e728b0`) já traz um canal experimental GBA↔ARM11 via KEYCNT (`padcnt`) e
overrides de tecla (`pad_val`/`pad_sel`), com frames CRC16, hello/ack, retries e
testes (`gba/linktest`, `tools/link_test` com libmgba), controlado por
`linkChannel=true` (core 1; desliga colorProfile). Ele não foi testado em
hardware ainda e, durante os frames, sobrescreve o KEYINPUT do jogo.

**Decisão (após teste de hardware do probe 2b):** este canal é o transporte
GBA↔ARM11 adotado. A ideia anterior de ponte ARM7→ARM9 via janelas EWRAM do AHB
foi descartada porque o ARM9 lê zeros e não mantém escritas nessas janelas em
modo GBA (rodada 3 do probe: `armed=1`, `hb` crescendo, mas `magic=0`,
`iwram=0` e `hb40=0` mesmo para escrita própria do ARM9). O ARM9 fica só com o
papel de instalar o vetor SWI via `a7_vector` (comando PXI vindo do ARM11).
Nossa branch de trabalho `wireless-adapter` parte da `wireless-link-channel`.

## 5. Plano de implementação (marcos)

1. **Analisador estático de SIO (Python, PC)** — scanner ARM/Thumb que acha
   sites de acesso SIO (base + offset constantes) e gera relatório/tabela;
   validar com ROMs de teste sintéticas e depois com ROMs homebrew/decomp
   (ex.: compilar `afska/gba-link-connection` exemplos / pret decomp com
   devkitARM). Métrica: quantos sites, falsos positivos, cobertura.
2. **Probe de hardware**: (a) SIO real completa transferência sem parceiro e
   gera IF7/busy — **confirmado** (`sio_probe`); (b) overlay persistente +
   BIOS SWIs funcionam — **confirmado** (`swi_probe` bios1); (c) ARM9 acessar
   EWRAM do GBA em modo GBA — **refutado** (ARM9 lê zeros e não mantém escritas
   próprias; só save via `gba_save_map`). Validar agora o canal KEYCNT
   (`linkChannel`) em hardware com `gba/linktest`.
3. **Shim ARM7**: handler SWI (fast path BIOS + trap SIO), emulação de
   SIOCNT/RCNT/SIODATA32, modelo RFU (gpSP `rfu.c`), cave na FCRAM
   (`0x09F00000`) + estado em EWRAM (`0x0203E000`), tabela de sites +
   descritor `OAFLRFU1` instalados pelo ARM11. **v1 feita (polling, sem IRQ de
   SIO e sem rede)**: `shim/` + `tools/probe/rfu_probe/`; testes host passando;
   aguardando hardware. Falta: IRQ7/IF7 real + tick, transporte KEYCNT
   (`rfu_net_send`/`rfu_net_poll`), scanner de sites em C no ARM11.
4. **Transporte**: canal KEYCNT (`linkChannel`) para tráfego RFU assíncrono
   com o ARM11 (validado em hardware no `linktest`, ~22–29 KB/s); depois
   revise dev PC/UDP → IR → Wi-Fi e UI/config.
5. **Transporte dev (PC/UDP)** e harness peer; testar dois clientes (ex.: Pokémon
   Emerald/FRLG: Union Room/recursos wireless, troca/batalha direta).
6. **Transporte local (IR)** entre dois 3DS; depois Wi-Fi.
7. **Generalização**: rodar scanner+shim em toda a lista de jogos RFU; coletar
   falhas de scanner/edge cases (32 MiB ROMs sem cave -> realocar shim em EWRAM/
   espaço livre do ROM ou copiar via ARM9; jogos que usam EWRAM topo -> ajustar
   região reservada/detectar uso).

## 6. Decisões em aberto

- Tamanho/local da região reservada em EWRAM para estado+stack do shim (risco de
  colisão com heap dos jogos; medir com jogos-alvo).
- Local da cave para ROMs de 32 MiB.
- Emular também o **Wireless Multiboot** (download play: host envia ROM e o
  cliente dá boot nela) — possível, mas exige um bootloader multiboot no
  cliente; deixar para depois.
- Escopo de jogos inicial para validação (sugestão: Pokémon Emerald/FireRed/
  LeafGreen + um jogo de ação como Mario Tennis/Golf para medir tolerância a
  latência).
- Seletor automático de jogos RFU (banco de hashes/gamecodes) ou sempre ativo
  quando a opção "wireless link" estiver ligada.
