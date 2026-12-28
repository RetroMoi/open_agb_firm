# tools/emu — ambiente virtual de testes (GBA + shim RFU)

Emulador GBA mínimo em Python (Unicorn 2 + Capstone 5) para rodar ROMs reais
com o shim RFU do open_agb_firm instalado exatamente como o firmware faz
(`wirelessShim=true`), sem hardware, automatizando teclado e leitura da tela.
Serve para validar o shim (tick/IRQ/async/pilha), o modelo RFU e, adiante, a
comunicação wireless entre dois "consoles" virtuais.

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
    IFBIOS + vetor de IRQ do usuário), I/O, paleta, VRAM, OAM, janela de ROM
    de 32 MiB (cave do shim em `0x09F00000`), SRAM.
  - BIOS HLE no dispatcher `0x140` (hook): `RegisterRamReset`, `Halt`,
    `IntrWait`/`VBlankIntrWait` (bloqueante via estado de sleep; IFBIOS em
    `0x03007FF8`, IME forçado a 1, limpa flags ao retornar), `Div/DivArm`,
    `Sqrt`, `ArcTan/ArcTan2`, `CpuSet/CpuFastSet`, `BitUnPack`, `LZ77`,
    `RL`, `Diff8/16`, `SoundBias`, etc.; IRQ dispatcher `0x128` é o código
    real da BIOS (`stmfd/inr pc,[0x03FFFFFC]/subs pc,lr,#4`).
  - Exceções: SWI via `UC_HOOK_INTR` (modo SVC, LR_svc = retorno par,
    SPSR_svc = CPSR antigo, PC = 0x08); IRQ por bloco (modo IRQ, LR_irq =
    pc+4, SPSR_irq = CPSR, PC = 0x18) quando `IE & IF & IME` e I=0.
    Observação Unicorn: escrever `PC` com bit0=1 seleciona Thumb (bit0=0
    limpa CPSR.T), então `emu_start`/retornos usam `pc | 1` em Thumb.
  - Tempo: ciclos ≈ 1 por instrução (custo por bloco), 1232 ciclos/linha,
    228 linhas/frame, VCOUNT, flags/IRQ de VBlank e VCount match.
  - Bloco SIO real (`0x04000120..`): modo normal master com timer de
    transferência (8-bit 2 MHz ≈ 67 ciclos, 32-bit 256 kHz ≈ 2097 ciclos) e
    IF7 no término — é o gerador de IRQ usado pelo shim; acessos diretos da
    ROM aos registradores SIO (sites não trapados) passam por esse bloco.
  - `KEYINPUT` (teclado), `KEYCNT` (base para o canal de rede virtual),
    DMA imediata básica, timers básicos; `screen_text()` decodifica o BG0
    do TextStream (libgba-sprite-engine: tile = ASCII - 32) em 30×20.
- `shim_install.py` — replica o que o ARM11 faz com `wirelessShim=true`:
  padding do ROM (0xFF, mínimo 1 MiB, espelhado 4× se 1 MiB), scanner C
  (`scan_sio.c`) → tabela v2 na cave (`0x09F08000`), blob em `0x09F00000`,
  patch dos sites para `SWI 0x80` (Thumb `0xDF80`, ARM `(cond|0x0F800000)`).
- `demo_driver.py` — driver de alto nível do `LinkRawWireless_demo.gba`:
  pressões de tecla, navegação de menus (`selectOption`, `selectU32`),
  comandos (0x10, 0x13, 0x19 StartHost, 0x24, 0x25 sync/async com/sem dados,
  0x26, 0x27 Wait), leitura da tela e do `SioState` do shim.
- `test_demo.py` — cenários automáticos (6 testes): boot, reset/START,
  comandos síncronos + StartHost, Wait/ReceiveData, `0x25` async sem dados e
  `0x25` async com dados (assertam log/estado e que o demo segue navegável).

## Uso

```bash
bash tools/emu/run_tests.sh            # todos os cenários (~15 s no WSL)
bash tools/emu/run_tests.sh -k async   # filtra por nome
```

Validação de regressão do fix de pilha: com o shim de `72bac6e` (sem pilha
dedicada) o cenário `async_025_no_data` falha no emulador com
`UC_ERR_INSN_INVALID` em modo IRQ (retorno do ISR corrompido); com o shim
atual (`f429378`) passa. O shim de `6e07384` (sem tick no ISR) trava o demo
no `while (getAsyncState()==WORKING)` antes de completar o 0x25 async.

## Limitações / próximos passos

- Renderização de vídeo não é desenhada (só leitura do tilemap BG0 do
  TextStream); HBlank IRQ/áudio não implementados (não usados pelo demo).
- Timers: modelo básico sem IRQ de overflow; DMA síncrona imediata
  (VBlank/HBlank deferidos rodam na hora).
- Próximo: emular o canal KEYCNT (link channel) para testar o transporte RFU
  com dois "consoles" virtuais / peer virtual e implementar a rede.
