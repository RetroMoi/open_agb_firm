# Estudo: Wireless Link no open_agb_firm

Documento de estudo gerado a partir do clone do repositório
`https://github.com/profi200/open_agb_firm` (commit `401c3df`, submodules inicializados).
Objetivo: entender onde e como uma funcionalidade de link sem fio (link cable / wireless
adapter emulados) poderia ser encaixada no app.

---

## 1. Resumo executivo

- O 3DS executa GBA **nativamente** no modo legado (LGY): o código GBA roda em um
  núcleo ARM7 real, com BIOS de GBA implementada em hardware, enquanto o ARM9 continua
  em modo 3DS (ocioso no open_agb_firm) e o ARM11 toca o app (vídeo, input, áudio, UI).
- O 3DS **não tem porta de link** e não existe nenhum registrador de override de SIO
  documentado no hardware legado. O bloco SIO do ARM7 (0x04000120..0x0400015A)
  provavelmente existe, mas não está ligado a nada (precisa ser confirmado com ROM de
  teste). O README do projeto lista "GBA serial port (aka Link Cable)" como limitação
  de hardware.
- O próprio mantenedor (Discussion #100) já descartou link cable direto sobre Wi-Fi:
  o protocolo é síncrono e tem requisitos de timing de microssegundos; Wi-Fi tem
  latência alta demais. O único caminho que ele vê é **patch pesado nos jogos** para
  tolerar a latência (e, para o Wireless Adapter, emulá-lo também exigiria bastante
  patch).
- Caminho tecnicamente viável para estudo:
  1. **Shim de SIO no lado GBA (ARM7)**: redirecionar os acessos do jogo aos
     registradores SIO para uma implementação de SIO virtual (via patch de ROM por
     jogo, ou instrumentação binária genérica).
  2. **Ponte ARM9**: o ARM9 enxerga a RAM do GBA (IWRAM/EWRAM) pelo barramento AHB
     durante o modo GBA, então pode fazer a ponte em tempo real entre o shim no ARM7
     e o ARM11 (via AXI RAM/PXI).
  3. **Transporte sem fio no ARM11**: Wi-Fi (driver só esboçado no libn3ds) ou IR
     (linha de visada, baixa latência, sem driver pronto), com framing e
     sincronização/lockstep.
- Alternativa muito mais simples se o objetivo for só "jogar multiplayer no 3DS":
  emulador com suporte a link (ex.: mGBA no 3DS/PC), sem usar o hardware GBA nativo.

---

## 2. Arquitetura atual do open_agb_firm

### 2.1 Divisão de núcleos

| Núcleo | Papel |
|---|---|
| ARM11 (2 cores) | App principal: file browser, config, patches, vídeo (captura LGYFB + escalonamento/GPU), input (overrides), áudio (CODEC), update loop. |
| ARM9 | Fica em modo 3DS. Em `source/arm9/main.c` só faz `while(1) __wfi();`. Atende comandos PXI por IRQ (FS, PRNG, RTC, preparar modo GBA, backup de save). |
| ARM7 | Executa o jogo GBA (código do ROM) e a BIOS de GBA em hardware. |

### 2.2 Fluxo de boot do jogo (`source/arm11/open_agb_firm.c`)

1. Carrega o ROM para a FCRAM (`LGY_ROM_LOC = 0x20000000`, visível ao GBA como
   0x08000000) e faz padding/mirror em `fixRomPadding()`.
2. Aplica IPS/UPS (`patchRom()`).
3. Chama `LGY_prepareGbaMode(directBoot, saveType, savePath)` (PXI cmd para o ARM9):
   - ARM9 (`libraries/libn3ds/source/arm9/drivers/lgy9.c`):
     - `getLgy9Regs()->mode = LGY_MODE_AGB`
     - copia o overlay de vetores para `a7_vector` (`ARM7_BOOTCODE`, 0x10018080)
     - copia o stub ARM7 para 0x3007E00 (GBA IWRAM final)
     - configura tipo/timing de save e carrega o save em `LGY9_SAVE_LOC`
       (0x08080000 = espelho ARM9 da área de save do GBA).
   - ARM11: RTC, modo de FCRAM para legacy, handlers de sleep.
4. `OAF_videoInit()` (captura de frames LGYFB -> FCRAM), overrides de botões.
5. `LGY11_switchMode()`: escreve `mode = LGY_MODE_START` em 0x10141100 e o hardware
   solta o ARM7 no vetor de reset (overlay).
6. Stub ARM7 (`libraries/libn3ds/source/arm9/lgy7_code.s`): seta POSTFLG, desliga o
   overlay de BIOS (`[0x4700000]=1`), chama SWI 0x01 (RegisterRamReset), pula para a
   BIOS em 0xBC e segue o boot normal do GBA.
7. Loop do ARM11 (`oafUpdate()`): envia input via `LGY11_setInputState()` (override de
   KEYINPUT), cuida de brilho e espera o próximo frame capturado.

### 2.3 O que o ARM11 já controla no hardware legado (`Lgy11`, 0x10141100)

- `pad_sel` / `pad_val`: override dos botões do GBA.
- `gpio_sel` / `gpio_val`: override de GPIOs (cartucho/DSi).
- `sleep`: sleep/wake do ARM7.
- `CFG11_TWLMODE_HID_IRQ` (0x1014110A) é um espelho somente-leitura do KEYCNT
  (0x04000132) do GBA; a documentação do GBATEK nota que dá para "abusar" dele como
  canal ARM7 -> ARM11 de 16 bits. Não serve para tráfego de link, mas é um canal de
  sinalização interessante.

### 2.4 Mapa de memória relevante no modo GBA (GBATEK)

Enquanto o modo GBA está ativo, o ARM9 (e não o ARM11) vê a memória do GBA em janelas
do AHB RAM (base 0x08000000, 1 MiB):

| Endereço ARM9 | Endereço GBA | Conteúdo |
|---|---|---|
| 0x08080000 | 0x0E000000 | save (SRAM/Flash/EEPROM, até 128 KiB) |
| 0x080A0000 | 0x06000000 | VRAM (96 KiB) |
| 0x080B8000 | 0x03000000 | IWRAM (32 KiB) |
| 0x080C0000 | 0x02000000 | EWRAM (256 KiB) |

Observações:
- O código/dados do próprio ARM9 ficam nos primeiros 512 KiB do AHB
  (`arm9.ld` liga em 0x08000040); a metade superior vira as janelas do GBA. O heap do
  ARM9 (que por padrão iria até 0x08100000) **não deve ser usado** nessa faixa durante
  o modo GBA.
- A região AHB é cacheável no MPU do ARM9 (região 1, 2 MiB, data cacheable +
  bufferable). Qualquer mailbox compartilhado com o ARM7/ARM9 exige manutenção de
  cache (`invalidateDCacheRange` antes de ler o que o ARM7 escreveu,
  `clean/flushDCacheRange` depois de escrever).
- O armazenamento compartilhado natural entre ARM9 e ARM11 é a AXI RAM
  (0x1FF80000, 512 KiB; os stacks e vetores do ARM11 ficam no topo). O PXI (FIFO de
  32 bits + IRQs) serve para comandos/notificações; para fluxo contínuo é melhor um
  ring buffer em AXI RAM com doorbell via PXI.

### 2.5 Estado atual de comunicações sem fio no código

- `libraries/libn3ds/source/arm11/drivers/wifi/wifi.c`: `WIFI_init()` só liga o chip e
  chama `SDIO_init()`; tem literalmente `// TODO: WiFi init here.`. Existe um driver
  SDIO de baixo nível (`wifi/sdio.c`), mas não há stack 802.11/IP.
- IR: não existe driver no libn3ds; há apenas GPIO/I2C/timers. O hardware de IR do
  3DS aparece no GPIO_DATA3 (IRQ, RXD, TX-RC) e é controlado por software via
  bit-bang/timers.
- Nada de link/SIO no código: nenhuma referência a 0x04000120..0x0400015A.

---

## 3. Por que link cable/Wireless não funciona "de graça"

1. **Não há porta física**: o 3DS não tem conector de link; o modo GBA é o mesmo
   esquema do DS em modo GBA (o DS também não tem porta serial). Não há evidência de
   pinos acessíveis no SoC.
2. **Timing**: o SIO do GBA é síncrono. Em multi-play, o pai fornece o clock e os
   filhos respondem dentro do mesmo frame (dezenas a centenas de microssegundos).
   Wi-Fi tem RTT de vários milissegundos (mesmo em rede local); IR tem latência menor,
   mas ainda assim não é síncrono com o clock do GBA.
3. **Sem MMU no ARM7/GBA**: não dá para "trapar" acessos a 0x04000120..0x0400015A
   por exceção de página como em emuladores. O jogo lê/escreve os registradores SIO
   diretamente; para interpor, é preciso alterar o código do jogo (patch) ou ter
   suporte de hardware (que não foi encontrado).
4. **Sem savestates**: não dá para fazer rollback/reescrita de estado como em
   emuladores; o máximo é estagnar o jogo (parar de responder ao SIO/segurar IRQs)
   até o dado do parceiro chegar, o que mexe com timeouts do jogo.

Citação do mantenedor (Discussion #100, "Could we use wireless to replace link
cable?"): *"The link cable protocol has very tight timing requirements. WiFi has way
too high latency to make it work reliably. The only way i can see this ever working is
by heavily patching the game to be more forgiving about timings. The wireless adapter
on the other hand may work but it still requires lots of patching."*

---

## 4. Caminhos possíveis

### A. SIO virtual + ponte ARM7/ARM9/ARM11 + transporte sem fio (proposta principal)

Componentes:

1. **Shim no lado GBA (ARM7)**
   - Substitui a implementação dos registradores SIO (SIOCNT, SIODATA/SIOMULTI,
     SIOMLT_SEND, RCNT, JOYCNT/JOY*, ou o subconjunto usado) por software.
   - Estado do SIO virtual e fila de eventos em uma mailbox em EWRAM/IWRAM.
   - Pode ser instalado de duas formas:
     - **Patch de ROM por jogo** (mais realista para começar): reescrever os pontos
       que acessam SIO no ROM (LDR/STR/LDRH/STRH etc.) para chamar o shim; colocar o
       shim em espaço livre (padding do ROM/FCRAM ou região não usada de EWRAM/IWRAM;
       o ARM9 pode injetar em WRAM depois do boot do jogo, ou o stub ARM7 pode
       copiar no boot).
     - **Instrumentação binária genérica** (mais ambiciosa): scanner ARM/Thumb que
       encontra acessos ao range SIO (via constantes em literal pools e
       deslocamentos) e reescreve para trampolins. Frágil (pools compartilhados,
       código/dados misturados, auto-modificação), mas poderia cobrir vários jogos.
   - Sempre que o jogo inicia/completa uma transferência, o shim:
     - grava o evento na mailbox;
     - para o jogo (loop) ou sinaliza via IRQ própria até a resposta chegar; ou
     - mantém semântica assíncrona (IRQ de SIO virtual).
   - Necessário suprimir/ajustar timeouts do jogo (patch adicional ou segurar
     VBlank/timers durante a espera).

2. **Ponte no ARM9**
   - Hoje o ARM9 fica em `wfi`. Trocá-lo por um loop de serviço (ou IRQ de timer)
     que:
     - invalida o cache e lê a mailbox do GBA em EWRAM/IWRAM (janelas 0x080B8000 /
       0x080C0000);
     - empacota os dados e coloca em ring buffers na AXI RAM;
     - notifica o ARM11 via IRQ PXI e devolve respostas para a mailbox do GBA
       (com clean de cache).
   - Vantagem: não depende de interromper o jogo nem de Wi-Fi no ARM11 para os
     primeiros testes (dá para testar o shim contra um "peer" simulado pelo ARM11).

3. **Camada de link no ARM11**
   - Implementa a máquina de estados do protocolo escolhido:
     - **Link cable**: normal 8/16/32-bit, multi-play (até 4), UART e/ou GPIO.
     - **Wireless Adapter (AGB-015)**: emular o MCU do adaptador no lado do SIO
       (comandos, slots, retries) e tunelar os pacotes; os jogos compatíveis
       (Pokémon Emerald/FRLG, Mario Golf/Tennis, etc.) usam o adaptador via
       SIO/GPIO.
   - Sincronização/lockstep: cada "frame" de link só completa quando os dados dos
     parceiros chegam; buffer/atraso para absorver jitter.
   - Transporte:
     - **IR**: baixa latência, linha de visada, curto alcance; precisa implementar
       driver (bit-bang via GPIO_DATA3 + timers/IRQ).
     - **Wi-Fi**: mais alcance; requer implementar stack 802.11/UDP no bare metal
       em cima do SDIO (o `libn3ds` só tem o esqueleto de power-on; é um projeto à
       parte).
     - **PC/emulador como peer** é o melhor caminho de desenvolvimento: o lado PC
       pode ser um emulador/harness que fala o mesmo protocolo via UDP/serial.

4. **UI/config no ARM11**
   - Ativar "link mode" antes de iniciar o jogo (sala/host/join, canal, etc.).
   - Durante o jogo, o `oafUpdate()` já roda a 60 Hz e serve de base para polling;
     para latência menor, usar o segundo core do ARM11 (a lib tem `createTask`)
     para a stack de link sem competir com o pipeline de vídeo (que já usa o core 1
     quando há color profile).

### B. Emulador no 3DS/PC (fallback)

Se o objetivo for apenas usufruir de multiplayer, rodar o jogo em um emulador com
suporte a link (mGBA com link/netplay no PC, ou núcleo mGBA no 3DS) resolve sem
tocar no hardware GBA nativo. Não usa o open_agb_firm para isso.

### C. Single-Pak / Multiboot

Muito mais complexo: o cartucho mestre envia uma imagem multiboot pelo cabo para os
GBAs filhos, que dão boot nela. Exigiria o peer 3DS aceitar boot por multiboot (o
que o boot nativo do 3DS não faz), além do shim de link.

### D. Hardmod

Instalar um conector de link nos pinos do SIO do ARM7/SoC. Não há documentação de
pinos acessíveis; inviável na prática.

---

## 5. Onde cada mudança entraria no código

| Área | Arquivos |
|---|---|
| Boot ARM7 / stub / injetar shim | `libraries/libn3ds/source/arm9/lgy7_code.s`, `libraries/libn3ds/source/arm9/drivers/lgy9.c` |
| Serviço/ponte no ARM9 | `source/arm9/main.c`, `libraries/libn3ds/source/arm9/ipc_handler.c`, `libraries/libn3ds/include/ipc_handler.h` |
| Acesso às janelas GBA (AHB) | novo módulo; constantes em `libraries/libn3ds/include/mem_map.h` (só ARM9) |
| IPC / buffers compartilhados | `libraries/libn3ds/source/drivers/pxi.c`, ring buffer em AXI RAM (`AXI_RAM_BASE` = 0x1FF80000) |
| Loop/jogo no ARM11 | `source/arm11/open_agb_firm.c` (`oafInitAndRun`, `oafUpdate`, `oafFinish`) |
| Patch de ROM | `source/arm11/patch.c` (estágio depois de IPS/UPS) ou novo módulo de link-patch |
| Config/UI | `source/arm11/config.c`, `include/arm11/config.h`, `source/arm11/filebrowser.c` |
| Transporte sem fio | `libraries/libn3ds/source/arm11/drivers/wifi/*` (Wi-Fi) ou novo driver IR (GPIO_DATA3 + timer) |

---

## 6. Roteiro de experimentos sugerido

1. **Sonda de hardware SIO**: ROM de teste GBA (ex.: usando `afska/gba-link-connection`
   ou libgba) que imprime o valor de SIOCNT/RCNT/SIOMULTI* em cada modo e testa se
   uma transferência dispara IRQ de SIO no 3DS. Confirma se o bloco SIO existe e o
   que retorna sem parceiro (ex.: bit SD/SI, dados 0xFFFF etc.).
2. **Prova de acesso ARM9 <-> RAM GBA**: com o jogo rodando, um comando PXI de teste
   faz o ARM9 ler/escrever EWRAM/IWRAM (0x080B8000/0x080C0000) com cache
   maintenance e mostra o resultado na tela do ARM11. Mede também a latência de
   ida e volta.
3. **SIO virtual em ROM de teste**: test ROM cooperativo cujo SIO é 100% shim
   (mailbox em EWRAM + loop de espera). ARM9 faz ponte para o ARM11; ARM11
   responde como um peer simulado (loopback ou segundo "GBA" fake). Validar
   multi-play/normal/UART do ponto de vista do jogo.
4. **Transporte real**: começar com PC (UDP/serial) como peer; depois IR (mais
   simples que Wi-Fi, baixa latência) entre dois 3DS; Wi-Fi fica para depois
   (implementação de 802.11 no libn3ds é um subprojeto).
5. **Patch de jogos específicos**: escolher um alvo (ex.: Pokémon Emerald/FRLG
   trade/battle por link cable, ou um jogo com Wireless Adapter) e escrever o patch
   de SIO + ajuste de timeouts. Medir viabilidade caso a caso.
6. **Wireless Adapter emulado**: se o alvo for esse, implementar a máquina de
   estados do AGB-015 no ARM11 e o shim no lado SIO (o protocolo está documentado
   no GBATEK e no repositório `afska/gba-link-connection`).

---

## 7. Riscos e pontos em aberto

- Confirmar empiricamente o comportamento do SIO no modo GBA do 3DS (item 1 do
  roteiro).
- **Patching**: não existe solução genérica trivial; jogos comerciais grandes podem
  ter acessos a SIO espalhados/dinâmicos. Começar por jogos-alvo cooperativos.
- **Tempo real**: mesmo com lockstep, jogos de ação (Mario Kart, Four Swords) podem
  ficar injogáveis com latência de rede; jogos por turnos (Pokémon) são muito mais
  tolerantes.
- **Timeouts internos do jogo**: podem exigir patches adicionais ou congelamento de
  IRQs/timers durante a espera.
- **Espaço**: ROMs de 32 MiB não têm padding; shim pode precisar de EWRAM/IWRAM
  (nem sempre livre) ou compressão/realocação.
- **Transporte**: o libn3ds não tem stack Wi-Fi nem IR prontos; IR é o caminho de
  menor esforço para o primeiro protótipo entre dois 3DS.
- **Single-Pak/multiboot**: fora de escopo no curto prazo.
- **Sem savestates**: sem rollback; sincronização é por bloqueio/lockstep.

---

## 8. Referências

- Código: `source/arm11/open_agb_firm.c`, `libraries/libn3ds/source/arm11/drivers/lgy11.c`,
  `libraries/libn3ds/source/arm9/drivers/lgy9.c`,
  `libraries/libn3ds/source/arm9/lgy7_code.s`, `libraries/libn3ds/include/arm9/drivers/lgy9.h`,
  `libraries/libn3ds/include/arm11/drivers/lgy11.h`, `libraries/libn3ds/include/mem_map.h`.
- README do open_agb_firm (limitações de hardware).
- GitHub Discussion #100 do open_agb_firm.
- GBATEK: seção 3DS ("ARM7 Registers", "Memory map in GBA Mode", `CFG11_TWLMODE_*`,
  LGYFB) e seção GBA Communication Ports (SIO, normal/multi-play/UART/GPIO/JOY).
- `afska/gba-link-connection` (bibliotecas e documentação de link cable, UART, GPIO e
  Wireless Adapter).
