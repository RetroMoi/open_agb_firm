# cave_probe — a CPU GBA consegue escrever na cave FCRAM da área de ROM?

Testa se o GBA (rodando pelo `open_agb_firm`) consegue gravar e ler de volta
(endereços `0x09F60000`, `0x09F70000`, `0x09F80000`, `0x09FFFF00`, na janela
de ROM de 32 MiB mapeada em FCRAM) usando stores de 32, 16 e 8 bits.

Motivo: o estado + pilha do shim RFU ocupam os 8 KiB do topo da EWRAM
(`0x0203E000..0x0203FFFF`), região que alguns jogos comerciais usam como
dados fixos (ex.: Digimon Battle Spirit em `0x0203F000`, FireRed em
`0x0203F177`). Se a CPU GBA conseguir escrever na cave FCRAM, o shim pode
mover estado/pilha para lá e liberar a EWRAM.

## Como rodar

1. Copiar `cave_probe.gba` para o SD e abrir pelo `open_agb_firm` (com
   `wirelessShim=true`, `irDebugLog=false`; o ROM não tem acessos SIO, então o
   shim nem é instalado).
2. Ler o resultado na tela e/ou desligar o console (o `open_agb_firm` salva a
   SRAM em `/3ds/open_agb_firm/saves/cave_probe.sav`) e rodar:
   `py -3 tools/probe/read_cave_sav.py CAMINHO/cave_probe.sav`.

## Leitura do resultado

- `ANY WRITABLE: YES` — a cave FCRAM aceita escrita da CPU GBA (podemos mover
  o estado/pilha do shim para `0x09F2xxxx+`, eliminando a colisão de EWRAM).
- `ANY WRITABLE: NO`  — a região de ROM é somente leitura para o GBA (como em
  um cartucho real); o shim continua precisando da EWRAM (reduzir/realocar).

Status: ROM compilado (`cave_probe.gba`, 56.332 bytes, 28/12 20:00);
aguardando teste no hardware pelo usuário. No emulador (`tools/emu/gba.py`) a
região de ROM é read-only por fidelidade, então lá o resultado é `NO`.
