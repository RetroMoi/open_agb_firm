# tools/probe/rfu_probe — probe do shim RFU no ARM7 (Marco 3a)

ROM de teste GBA (devkitARM + libgba) para validar em hardware o **shim RFU**
(`shim/`): trap SWI + modelo SIO virtual + modelo RFU (porte do gpSP).

O build (`build_wsl.sh`) compila a ROM, roda o scanner Python
(`tools/sio_trap/scan_sio.py`), anexa a tabela de sites + descritor
`OAFLRFU1` no fim do arquivo e gera `rfu_probe.gba`.

## Firmware necessário

`open_agb_firm.firm` desta branch com `setupRfuShim()`: ao carregar um ROM com
o descritor `OAFLRFU1`, copia o shim para a cave (`0x09F00000`), a tabela para
`0x09F08000`, patcheia os acessos SIO para SWI, e instala o vetor SWI via PXI
(`LGY_setGbaSwiHook`). ROMs sem o descritor não são afetadas.
**Faça backup do firmware atual no SD antes de substituir.**

## O que a ROM testa (via acessos SIO reais, trapados)

1. Sequência de reset GPIO (`RCNT`), login de 10 passos, comando HELLO (0x10)
   e troca para 2 Mbps.
2. `SYSVER` (0x12) → `0x00830117`.
3. `SYSSTAT` (0x13) em idle → `0`.
4. `SYSCFG` (0x17): timeout=1 frame, rtx_max=1.
5. `HOST_START` (0x19) + `SYSSTAT` host (topo `1`, device id ≠ 0).
6. `HOST_ACCEPT` (0x1a) → 0 clientes.
7. Acessos ARM (`arm_helpers.s`: `ldr/str/ldrh` em 0x04000120/0x128) →
   exercita os sites ARM.
8. `Wait` (0x27, clock invertido) em modo host → evento de retransmissão
   `0x99660128`, `0x00000F0F`, `0x80000000` (espera ~2,8 ms via VCOUNT).
9. `HOST_STOP` (0x1b) e `HOST_ACCEPT` → erro `0x996601EE` + código `1`.
10. Reset GPIO + login de novo + `Wait` em IDLE → evento desconectado
    `0x99660129`, `0x0000000F`, `0x80000000`.

Resultado na SRAM (`RfuProbeResult`, 64 bytes, magic `RFUP`, checksum FNV-1a)
e resumo na tela (`flags=07FF/07FF`, `login=1 ver=1 ...`, `DONE`).

## Como rodar no 3DS

1. Backup do firmware atual no SD; copie `open_agb_firm.firm` (build novo) e
   `tools/probe/rfu_probe/rfu_probe.gba`.
2. (Recomendado) `linkChannel=false` no `config.ini` — o probe não usa o canal.
3. Abra `rfu_probe.gba` pelo open_agb_firm.
4. A tela deve mostrar no fim:
   ```
   RFU PROBE v1
   flags=07FF/07FF
   login=1 ver=1 stat=1 cfg=1
   host=1 acc=1 wait=1 stop=1
   disc=1 arm=1 sram=1
   ver=00830117 host=01xxxxxx
   wait=99660128 00000F0F 80000000
   disc=99660129 0000000F 80000000
   err=996601EE/1 traps=...
   DONE
   ```
5. Pressione POWER uma vez e me envie `rfu_probe.sav` + foto da tela.
   Conferir com:
   ```powershell
   py -3 tools/probe/read_rfu_sav.py CAMINHO/rfu_probe.sav
   ```
Se travar/crashar, anote a etapa mostrada na linha 2 (`stage("...")` durante a
execução).

## Diagnóstico de falhas comuns

- Tela não muda / ficou em `running...` ou reboot: provável problema ao
  executar a cave (0x09F00000) ou o hook SWI; anotar se a tela reinicia.
- `flags` com bits faltando: `read_rfu_sav.py` mostra cada check e os valores
  salvos (`ver`, `host`, `wait`, `disc`, `err`, `arm`, `traps`).
- `traps=0`: o SWI hook não está sendo executado (nenhum trap chegou ao shim).
- `sram=0`: falha ao gravar/ler a SRAM (save type).
