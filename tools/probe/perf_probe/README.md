# perf_probe — baseline de desempenho (CPU, IRQ, DMA, VBlank, input, SIO)

ROM GBA mínima (`perf_probe.gba`, libgba) para medir o comportamento nativo do
ARM7 no `open_agb_firm` e comparar os modos da matriz do Goal:

- `wirelessShim=false` (baseline nativo);
- `wirelessShim=true` sem sessão (`linkChannel` ativo, shim instalado);
- `wirelessShim=true` com sessão (dois consoles / demo).

O que é medido e gravado em `PerfProbeResult` (SRAM em `0x0E000000`, mesma
assinatura `"SRAM_V113"` do `cave_probe`):

| Campo | Medição |
|---|---|
| `frames`, `vblank_irqs`, `timer_irqs`, `frame_ticks` | 60 `VBlankIntrWait` com Timer0 a 16384 Hz; contagem de IRQs de VBlank e de Timer3 (~1 kHz) |
| `cpu_iters`, `cpu_ticks` | iterações de loop e ticks do Timer2 (262 kHz) durante ~1 frame (entre `VCOUNT==160`) |
| `dma_words`, `dma_ticks`, `dma_ok` | cópia imediata DMA3 de 16 KiB (32 bits) + verificação; ticks do Timer2 a 16.78 MHz |
| `input_polls`, `input_changes`, `input_last` | amostragem de `KEYINPUT` por frame numa fase com prompt "Press buttons" (até 4 mudanças ou 2 s) |
| `sio_reads`, `sio_ticks`, `sio_sum`, `sio_ok` | 64 leituras de `SIOCNT` (com `wirelessShim=true` viram traps SWI do shim; sem shim são leituras reais), Timer2 a 262 kHz |

## Como rodar no hardware

1. Copiar `perf_probe.gba` para o SD e abrir pelo `open_agb_firm`.
2. Quando aparecer "Press buttons / D-pad", pressionar alguns botões.
3. Após "DONE - press POWER", desligar o console; o `.sav` fica em
   `/3ds/open_agb_firm/saves/perf_probe.sav`.
4. Ler com:
   ```powershell
   py -3 tools/probe/read_perf_sav.py CAMINHO/perf_probe.sav
   ```
Repetir com `wirelessShim=false` e `wirelessShim=true` (e, se possível, com
`LinkWireless_demo` em sessão no outro console) para a matriz de baseline.

## Emulador

`tools/emu/test_perf_probe.py` roda a ROM no GBA virtual (com injeção de teclas)
e valida o resultado; incluído em `tools/emu/run_tests.sh`.
