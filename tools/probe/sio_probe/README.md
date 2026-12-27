# tools/probe/sio_probe — ROM de probe de SIO (Marco 2)

ROM de teste em GBA (devkitARM + libgba) para medir o comportamento do bloco SIO
real do 3DS em modo GBA (via open_agb_firm) **sem parceiro conectado**, antes de
implementar o shim ARM7.

## O que o probe mede

1. Transferencia normal 32-bit, clock interno 2 MHz, IRQ habilitada:
   - busy (`SIOCNT.7`) limpa? em quantos ciclos (Timer 2)?
   - `IF.7` e setado? qual `SIODATA32` recebido (sem parceiro)?
2. Mesmo teste em 256 kHz (comparar ciclos ~8x).
3. Normal 8-bit em 2 MHz (`SIODATA8`).
4. Normal 8-bit em 256 kHz.
5. Normal 32-bit com **clock externo** (esperado: busy fica preso; apos timeout
   o probe aborta escrevendo start=0 e registra o estado).
6. Sequencia de reset do RFU (`RCNT` 8000→80A0→80A2→80A0, `SIOCNT=5003`,
   `RCNT=0`) + primeira palavra de login `0x7FFF494E` a 2 MHz.
7. IRQ serial via handler proprio (`irqSet(IRQ_SERIAL, ...)`): conta IRQs e
   registra `IF` visto no handler.
8. Snapshot de `RCNT`/`SIOCNT` em modo GPIO (varias direcoes/dados) e em
   multi-play (`SIOCNT = SIO_MULTI | SIO_IRQ`).

Resultado completo vai para a **SRAM** (`0x0E000000`, 620 bytes) e um resumo
aparece na tela. O header usa game code `SIOS` (ultimo caractere `S` → o
open_agb_firm reconhece como homebrew SRAM 256k) e inclui a assinatura
`SRAM_V113`.

## Como compilar

O devkitARM foi instalado no WSL Ubuntu (`/opt/devkitpro`, grupos `gba-dev` e
`3ds-dev`). Para recompilar:

```powershell
wsl -d Ubuntu -u root -- bash /mnt/c/Users/santa/open_agb_firm/tools/probe/sio_probe/build_wsl.sh
```

Saida: `tools/probe/sio_probe/sio_probe.gba` (visivel tambem no Windows).

## Como rodar no 3DS

1. Copie `sio_probe.gba` para o SD (ex.: raiz ou `/3ds/`).
2. Inicie o `open_agb_firm` e abra `sio_probe.gba`.
3. Espere a tela mostrar `DONE - press POWER` e `sram=OK`.
4. Pressione o botao **POWER** uma vez: o open_agb_firm sai do loop, grava o save
   (`/3ds/open_agb_firm/saves/sio_probe.sav`) e desliga.
5. Leve o `.sav` para o PC e rode:

```powershell
py -3 tools/probe/read_sav.py CAMINHO\sio_probe.sav
```

Opcional: tire um screenshot da tela do 3DS ou envie o `.sav` para analise.

## O que fazer com os resultados

- Se os testes 1–4 completarem, com `IF.7=1` e ciclos ≈ 270 (2 MHz, 32-bit) /
  ≈ 2100 (256 kHz, 32-bit), o SIO real serve como gerador de timing/IRQ dummy.
- Se o teste 5 ficar `timeout=1` com busy preso, confirma que clock externo
  precisa ser forçado para interno no shim.
- O `rx32` dos testes sem parceiro mostra o valor de barramento/linha SI do 3DS
  (provavelmente `FFFFFFFF` ou `00000000`) — nao importa para o shim, que
  devolve os dados virtuais nos reads trapados.
- Os valores de GPIO (`RCNT` readback) e multi-play servem para documentar o
  hardware e planejar o shim.
