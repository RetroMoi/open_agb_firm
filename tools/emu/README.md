# tools/emu — ambiente virtual de testes (GBA + shim RFU)

Emulador GBA mínimo em Python (Unicorn 2 + Capstone 5) para rodar ROMs reais
com o shim RFU do open_agb_firm instalado exatamente como o firmware faz
(`wirelessShim=true`), sem hardware, automatizando teclado e leitura da tela.
Serve para validar o shim (tick/IRQ/async/pilha), o modelo RFU, a comunicação
wireless entre dois "consoles" virtuais e o transporte IR real do firmware
(`rfu_ir.c`) sobre um SC16IS750 simulado.

## Dependências (WSL Ubuntu)

- `python3-unicorn` (2.1.4) e `python3-capstone` (5.0.7) — `apt-get install`.
- `tools/sio_trap/scan_c_host` (gcc host) e `shim/shim.bin` (devkitARM).
- `bash tools/emu/setup_env.sh` instala/compila o que faltar.

## Arquivos

- `gba.py` — núcleo do emulador:
  - CPU ARM7TDMI (Unicorn), memória completa: BIOS stub de 16 KiB com o
    **overlay de vetores persistente + hook SWI/IRQ** do `LGY_setGbaSwiHook`
    (0x08→0x1C→`shimSwiTrap`, 0x18→0x1C→`shimSwiTrap`), EWRAM 256 KiB,
    IWRAM 32 KiB (com alias `0x03FFFFF8..0x03FFFFFF` ↔ `0x03007FF8..`:
    IFBIOS + vetor de IRQ do usuário, e espelhos de IWRAM a cada 32 KiB em
    `0x03008000..0x03FFEFFF` sincronizados sob demanda — jogos comerciais
    indexam além de `0x03007FFF` contando com o espelho, ex.: FireRed lê
    `0x030853A8` = `0x030053A8`), I/O, paleta, VRAM, OAM, janela de ROM
    de 32 MiB (cave do shim em `0x09F00000`) com espelhos em `0x0A000000` e
    `0x0C000000` (Wait State 1/2, usados por jogos comerciais), SRAM/Flash.
    A memória de save (`0x0E000000`, janela de 64 KiB) é read-only para a CPU:
    todos os stores passam por `_hook_flash_write`, que aceita escritas
    SRAM-like e implementa o comando set AMD de Flash 128K (ID `MX29L010`
    0xC2/0x09, leitura de ID, byte program, erase de setor/chip, troca de
    banco) — sem isso o FireRed V1.1 não detecta o chip de save
    (`gFlashMemoryPresent != TRUE` → `SetMainCallback2(NULL)` → loop vazio
    antes da tela de copyright).
    BIOS e ROM são **somente leitura** para a CPU (páginas `UC_PROT_READ|EXEC`
    + hook `UC_HOOK_MEM_WRITE_PROT` que descarta a escrita, como no GBA real;
    DMA/CpuSet também ignoram destinos em ROM/BIOS). Isso é fidelidade
    necessária: o Digimon Battle Spirit escreve no vetor 0x18 da BIOS (entrada
    nula da tabela; no hardware é ignorado) e no emulador isso sobrescrevia o
    vetor IRQ e derrubava o jogo em `pc=0x1C`.
    `Gba(..., swi_hook=False)` monta o overlay de vetores original (`SWI ->
    0x140`, `IRQ -> 0x128`), sem o hook do shim, para comparar ROMs
    comerciais com/sem shim.
  - BIOS HLE no dispatcher `0x140` (hook): `RegisterRamReset`, `Halt`,
    `IntrWait`/`VBlankIntrWait` (bloqueante via estado de sleep; IFBIOS em
    `0x03007FF8`, IME forçado a 1, limpa flags ao retornar), `Div/DivArm`,
    `Sqrt`, `ArcTan/ArcTan2`, `CpuSet/CpuFastSet`, `BitUnPack`, `LZ77`,
    `RL`, `Diff8/16`, `SoundBias`, etc.; IRQ dispatcher `0x128` é o código
    real da BIOS (`stmfd/ldr pc,[0x03FFFFFC]/subs pc,lr,#4`). `RegisterRamReset`
    segue o BIOS real: seta `REG_DISPCNT = 0x0080` (forced blank) sempre e
    espelha a sombra de I/O em `0x04000000..0x0400005F` (sem isso o FireRed
    bufferiza `SetGpuReg(DISPSTAT)` esperando o flush no VBlank e trava no
    primeiro `WaitForVBlank`). `LZ77` segue o formato real do BIOS (flag byte
    com 8 itens: literal ou backref `(len-3, disp-1)`), não o formato antigo
    de bloco único. Durante o sleep
    de `IntrWait`/`VBlankIntrWait`/`Halt` o HLE modela os frames reais do
    dispatcher SWI da BIOS (`swi_vector` 0x140): 16 B em `sp_svc` (fica em
    `0x03007FD0`) e 8 B (`push {r2,lr}`) + 8 B (`push {r4,lr}` do IntrWait)
    em `sp_sys`; assim traps executados por ISRs durante o `VBlankIntrWait`
    enxergam o mesmo espaço de pilha do hardware (um frame de trap em
    `sp_svc` que invada `0x03007F98..0x03007F9F` corrompe o frame do vetor
    IRQ da BIOS e quebra o retorno da IRQ, como no 3DS real).
  - Exceções: SWI via `UC_HOOK_INTR` (modo SVC, LR_svc = retorno par,
    SPSR_svc = CPSR antigo, PC = 0x08); IRQ por bloco (modo IRQ, LR_irq =
    pc+4, SPSR_irq = CPSR, PC = 0x18) quando `IE & IF & IME` e I=0.
    Observação Unicorn: escrever `PC` com bit0=1 seleciona Thumb (bit0=0
    limpa CPSR.T), então `emu_start`/retornos usam `pc | 1` em Thumb.
  - Tempo: ciclos ≈ 1 por instrução (custo por bloco), 1232 ciclos/linha,
    228 linhas/frame, VCOUNT, flags/IRQ de VBlank e VCount match.
  - I/O: escritas passam por hook; leituras são servidas da memória mapeada
    sincronizada por `_io_dirty`/`_sync_io_mapped()`. Timers 0-3 event-driven
    (prescaler, cascade, reload, IRQ de overflow nos bits 3+ch) — usados pelo
    Timer3 do `LinkWireless_demo` (~4,6 ms); os contadores correntes são
    reescritos na página de I/O mapeada a cada 64 ciclos por
    `_sync_timer_counters()` (jogos comerciais fazem polling de contador de
    timer em loops de espera). `BitUnPack` segue o layout do GBATEK (u16
    srcLenBytes, u8 srcWidth, u8 dstWidth, u32 bias/bit31).
  - Bloco SIO real (`0x04000120..`): modo normal master com timer de
    transferência (8-bit 2 MHz ≈ 67 ciclos, 32-bit 256 kHz ≈ 2097 ciclos) e
    IF7 no término — é o gerador de IRQ usado pelo shim; acessos diretos da
    ROM aos registradores SIO (sites não trapados) passam por esse bloco.
  - `KEYINPUT` (teclado), `KEYCNT` (base para o canal de rede virtual),
    DMA imediata básica (transferências com destinos/fontes inválidos ou
    valores de init como `0xB600` são abortadas sem travar; o bit enable de
    `DMAxCNT_H` é limpo no término e sincronizado na página mapeada, então
    jogos que esperam `DMAxCNT_H & 0x8000 == 0` progridem); `screen_text()`
    decodifica o BG0 do TextStream (libgba-sprite-engine: tile = ASCII - 32)
    em 30×20.
- `shim_install.py` — replica o que o ARM11 faz com `wirelessShim=true`:
  padding do ROM (0xFF, mínimo 1 MiB, espelhado 4× se 1 MiB), scanner C
  (`scan_sio.c`, com **propagação de constantes por conjuntos de valores**:
  instruções condicionais acumulam alternativas em vez de sobrescrever;
  tabela de branches pendentes com 1024 entradas e sem evicção) → **tabela
  v3 class-indexed** na cave (`0x09F08000`; cada instrução original única vira
  uma classe codificada no próprio opcode SWI: Thumb `0xDF80|class` até 128
  classes, ARM `imm24=0x800000|class`; fallback v2 acima de 128 classes Thumb —
  não precisa de lookup por endereço em runtime, então código copiado para
  IWRAM/EWRAM continua trapando), blob em `0x09F00000`.
- `demo_driver.py` — driver de alto nível do `LinkRawWireless_demo.gba`:
  pressões de tecla, navegação de menus (`selectOption`, `selectU32`),
  comandos (0x10, 0x13, 0x19 StartHost, 0x24, 0x25 sync/async com/sem dados,
  0x26, 0x27 Wait), leitura da tela e do `SioState` do shim.
- `test_demo.py` — cenários automáticos (6 testes): boot, reset/START,
  comandos síncronos + StartHost, Wait/ReceiveData, `0x25` async sem dados e
  `0x25` async com dados (assertam log/estado e que o demo segue navegável).

## Uso

```bash
bash tools/emu/run_tests.sh            # todos os cenários (~60 s no WSL)
bash tools/emu/run_tests.sh -k async   # filtra por nome
```

Regressão de trap em modo IRQ (`test_irq_trap_lr.py`): monta com devkitARM um
ROM ARM mínimo (`irq_trap_lr_rom.s`) cujo ISR em modo IRQ executa traps SIO
com `r14`/LR como operando (`ldr lr, [SIODATA32]`, `str lr, [SIODATA32]`). Com
o `shim_entry.s` anterior ao fix de banco de LR, o teste falha (`ldr lr` lê o
endereço de retorno da BIOS em vez do valor do SIO e corrompe `LR_usr`); com o
shim atual passa (`LR_irq` é lido/escrito e `LR_usr` permanece `0xCAFEBABE`).

Validação de regressão do fix de pilha: com o shim de `72bac6e` (sem pilha
dedicada) o cenário `async_025_no_data` falha no emulador com
`UC_ERR_INSN_INVALID` em modo IRQ (retorno do ISR corrompido); com o shim
atual passa. O shim de `6e07384` (sem tick no ISR) trava o demo no
`while (getAsyncState()==WORKING)` antes de completar o 0x25 async. Com o
modelo de pilhas do BIOS acima, o shim anterior ao fix de frame de trap na
pilha do shim (commit que moveu o frame para EWRAM) falha
`linkwireless_demo` e `linkwireless_ir` exatamente no ponto do 3DS real:
host congela em `Connection accepted!`, cliente em `Connected! 1. Waiting for
server...` e o Unicorn acusa `UC_ERR_INSN_INVALID` em `pc=0x0400010C`
(retorno de IRQ corrompido pelo frame do trap sobre `0x03007F98..9F`).

Regressão do bug de LR em jogos comerciais (Pokémon FireRed/Emerald):
o shim que tratava `frame[13]` como LR do chamador e retorno ao mesmo tempo
escrevia `regs[14]` fora do frame em `ldr lr, [r4]` (base SIO); em Unicorn
o FireRed com shim morre em `pc=0x80000000`/`UC_ERR_FETCH_UNMAPPED` (ou
`UC_ERR_WRITE_UNMAPPED` no shim, ao usar o valor carregado como `sp_svc`).
Com o frame novo (`[13]=LR user via STM^/LDM^`, `[14]=retorno do SWI`) o
FireRed com shim passa da inicialização RFU (78 traps) e chega ao mesmo ponto
do ROM sem shim. `tools/emu/gba.py` também foi endurecido para rodar ROMs
comerciais (timers, DMA, espelhos de ROM/IWRAM, BIOS/ROM read-only, Flash
128K, RegisterRamReset/LZ77 fiéis); com isso Digimon Battle Spirit, Super
Mario Advance 2/4, Sonic Advance 2/3, Sonic Battle e Pokémon
Ruby/Emerald/FireRed rodam 120+ frames no emulador com e sem shim (FireRed
passa do boot, detecta o Flash e entra na tela de copyright; Emerald/Ruby
também executam seus traps de RFU e seguem o boot). `test_arm7tdmi_hazards.py`
cobre as restrições de S-bit do ARM7TDMI que o Unicorn não modela (ver
`shim/README.md`). `stress_qfull_r.py` (opcional, ~90 s, fora da suíte padrão)
reproduz o cliente com a fila LinkRfu cheia (`recv=16, queued=16,
dropped>0`) antes de pressionar R e valida busca, conexão e sincronização do
contador.

**Risco conhecido de colisão de EWRAM**: o estado+stack do shim ocupam os
8 KiB do topo da EWRAM (`0x0203E000..0x0203FFFF`). Nesta amostra de ROMs
comerciais, o Digimon Battle Spirit usa variáveis fixas em `0x0203E000`,
`0x0203F000` e `0x0203F800`, e o FireRed escreve repetidamente em
`0x0203F177` (dentro de `RfuState.client.pkts[13]`); Pokémon Mystery Dungeon
referencia `0x0203F500` (mas ROM de 32 MiB não recebe o shim). Para jogos que
não usam o wireless isso é inofensivo (o shim não é acionado); em sessões
wireless desses jogos pode corromper estado/dados. Solução definitiva
(candidata): mover estado/stack para a cave FCRAM (`0x09F1xxxx`) SE o GBA
conseguir escrever na região de ROM no open_agb_firm — precisa de ROM de
probe no hardware; alternativa: reduzir/realocar a área do shim.

## Rede wireless (RFU sobre o canal KEYCNT) e dois consoles virtuais

- `virtual_link.py` + `oaf_link_sim.c` (→ `liboaf_link.so`, `build_sim.sh`):
  cada "console" virtual tem um `VirtualLinkNode` que roda o **código C real
  do ARM11** (`source/arm11/link_channel.c` + `source/arm11/link_rfu.c` +
  `source/arm11/rfu_ir.c`) via ctypes. `transport='direct'` usa o
  `VirtualMedium` (roteia pacotes RFU1 por id/broadcast); `transport='ir'`
  usa o `VirtualIrMedium`: um SC16IS750 simulado por nó (reset por software,
  registradores, FIFOs de 64 bytes, IRQ GPIO3_1, serialização IrDA de 87
  µs/byte a 115200 bps, receptor desabilitado durante TX) e um meio IR
  half-duplex compartilhado (até 4 nós). O tempo do meio IR avança pelo
  contador de ciclos GBA em `simStep()`; `ir_stats()`/`now_us()` expõem
  contadores (frames TX, RX entregues, CRC/quadro ruim, erros I2C, overflow).
- `gba.py`: quando `link=` é passado, escritas em `KEYCNT` (0x132) alimentam
  `linkChannelStep` (com o valor atual de `KEYCNT` como `in`) e leituras de
  `KEYINPUT` (0x130) retornam a override `pad_val` enquanto o frame do canal
  está ativo (igual ao `OAF_link` no hardware); tick periódico a cada 2048
  ciclos para timeouts.
- Lado GBA (shim): `shim/source/rfu_net.c` implementa `rfu_net_send()` /
  `rfu_net_poll()` sobre `source/gba/link7.c` (compartilhado com o
  `gba/linktest`) usando os comandos `LINK_CMD_RFU_SEND` (0x10) e
  `LINK_CMD_RFU_POLL` (0x11) de `include/link_proto.h`; estado em EWRAM em
  `SHIM_NET_STATE_OFFSET` (0x1500), handshake `LINK_CMD_INFO`, throttle de
  poll (~2 ms) e backoff de 0,5 s quando o canal não responde. O
  `rfu_model.c` chama `rfu_net_poll()` no início de `rfu_process_command()`
  (além do WAITEVENT do gpSP) para receber broadcasts/pacotes durante
  comandos de scan/status.
- `test_wireless.py` — cenários com dois consoles virtuais (host + cliente)
  usando o `LinkRawWireless_demo.gba`, 5 testes (~17 s): descoberta por
  broadcast (0x16/0x19/0x1C/0x1D/0x1E → `< [room0.*]`), conexão
  (0x1F/0x20/0x21 + host 0x1A → `SERVING p0/2` / `CONNECTED p1` slot 0),
  dados host→cliente (0x24 + Wait 0x27 + 0x26 → `[bytesH] 10`,
  `[data0..2]`), dados cliente→host (`[bytesC0] 4`, `[data0] 000000A1`) e
  `0x25` async com peer conectado (cliente recebe os 10 bytes e ambos seguem
  respondendo a comandos sync).
- `test_linkwireless.py` — **`LinkWireless_demo.gba` completo com dois
  consoles virtuais** (~19 s): menu → host `L` (serve/broadcast) e cliente
  `R` (search, lista `[1 online]`/gameID 32767/LinkWireless/Demo) → cliente
  `START` → ambos entram no `messageLoop` (`Player #0 (2 total)` /
  `Player #1 (2 total)`, `P1:!!%`, contadores iniciais `p0: 1`/`p1: 11`) →
  `A` no cliente (`p1` 11→12 no host), `A` no host (`p0` 1→2 no cliente),
  `A` de novo no cliente (`p1` 12→13 no host) → ACKs/`_buffer: 0 (0i, 0f)` e
  campos `_lastAck*`/`_lastPkgId*` assentam, sem erros/timeouts nem drops.
  Os consoles avançam em **lockstep de 1 frame** (`run_both`), como dois GBAs
  reais rodando em paralelo.
- `test_ir_wireless.py` — **`LinkWireless_demo.gba` completo sobre o
  transporte IR real** (`source/arm11/rfu_ir.c`) + SC16IS750 simulado + meio
  IR de 115200 bps (~18 s): mesmos passos do teste anterior (menu → serve/search
  → connect → contadores `p1` 11→12→13 e `p0` 1→2 → ACKs assentados → 20
  frames extras). Os dois GBAs avançam em fatias de 16.384 ciclos (~0,98 ms)
  para que o tempo IR global (`g_irTimeUs`) veja os dois consoles concorrendo.
  Resultado típico: host 61 TX/126 RX, cliente 129 TX/58 RX, 2–3 quadros
  corrompidos por colisão recuperados pelo RFU, `dropped=0`, `send_err=0`,
  `tx_queue_overflow=0`, `i2c_errors=0`; `tx_frames`/`rx_delivered` provam que
  o tráfego passou pelo SLIP/CRC/FIFO/IRQ do `rfu_ir.c`.
- `test_link_cable.py` + `link_cable_rom.s` — **virtual link cable** em dois
  GBA virtuais completos com o `shim.bin` real, `liboaf_link.so` e
  `VirtualMedium`: uma ROM Thumb mínima tem seis stubs patcheados por
  `link_cable.patch_cable_image()` (mesmos SWIs `0x60..0x63`, BL do
  `LinkMain2` e stub `GetSioMultiSi` do ARM11); valida o tail-call RFU do
  `GetMultiplayerId` (`*gWirelessCommType==1`), a limpeza de `gLink` pelo
  `EnableSerial`, `gLink[1]==4`/2 jogadores e ~85 rodadas de comandos nos dois
  layouts de recepção (Emerald/FRLG linear e RS transposto, como no GBARunner3:
  `rsRecvTransposed = !emeraldFrlg`). Roda em ~34 s.
- `link_cable.py` — porte Python dos fingerprints/patches Gen‑3 (47 revisões)
  usado pelo `shim_install.py` para instalar os hooks nas ROMs de teste.
- `test_shim_diag.py` — valida o caminho de diagnóstico do firmware
  (`irDebugLog=true`): `VirtualLinkNode.set_info_flags(LINK_INFO_FLAG_SHIM_DIAG)`
  anuncia o flag na resposta `LINK_CMD_INFO`; o shim passa a enviar snapshots
  `LINK_CMD_SHIM_DIAG` em contexto de trap a cada ~0,5 s; o node guarda o
  último `ShimDiag` e `node.diag()` devolve os campos (trap/último LR/SPSR,
  SIO, RFU comstate/fila, rede/Link7). O teste completo host+cliente verifica
  snapshot válido e `seq` avançando no host, e que o cliente sem flag não
  envia nada.
- `test_perf_probe.py` — roda `tools/probe/perf_probe/perf_probe.gba` no GBA
  virtual com injeção de teclas e valida o `PerfProbeResult` na SRAM: 60
  VBlanks/IRQs, IRQs de Timer3 (~1 kHz), Timer0 de frames, loop de CPU, DMA3
  de 16 KiB, mudanças de `KEYINPUT` e leituras de `SIOCNT`. Roda duas vezes:
  sem shim (leitura SIO nativa, ~6 ticks para 64 leituras) e com o shim
  instalado/patcheado (traps SWI, ~266 ticks); confirma `trapCount>=64` no
  estado EWRAM do shim.
- `tools/link_test/rfu_link_test.c` (`make test-rfu`): teste host puro dos
  comandos RFU no `LinkChannel`/`LinkRfu` (unicast, broadcast, retry cache,
  erros, overflow de fila, flag `LINK_INFO_FLAG_SHIM_DIAG` e armazenamento de
  `LINK_CMD_SHIM_DIAG` com validação de magic/tamanho).
- `tools/link_test/ir_link_test.c` (`make test-ir`): teste host do
  `rfu_ir.c` com dois SC16IS750 simulados (115200 bps, IRQ, FIFOs, reset por
  software): valida registradores de init, reset, escape SLIP (`0x7E`/`0x7D`),
  payload máximo de 104 bytes no pior caso, broadcast/filtro de destino, CRC
  corrompido com recuperação e overflow da fila TX.

## Limitações / próximos passos

- Renderização de vídeo não é desenhada (só leitura do tilemap BG0 do
  TextStream); HBlank IRQ/áudio não implementados (não usados pelo demo).
- DMA síncrona imediata (VBlank/HBlank deferidos rodam na hora).
- O transporte IR do 3DS está implementado no firmware (`rfu_ir.c`) e
  validado no host e no emulador com SC16IS750 simulado. Falta a validação
  física em dois 3DS reais (o simulador não reproduz ruído óptico, echo
  analógico, latência real do barramento I2C nem colisões de hardware).
- Próximo: teste real com dois 3DS (`LinkWireless_demo.gba`), depois
  `LinkUniversal_full`/outros ROMs e, se necessário, ajuste de temporização
  (IFG/jitter/chunks) ou fallback para outro meio físico.
