# tools/wifi — transporte Wi-Fi (AP 2,4 GHz) do RFU

Ferramentas e testes de host do transporte Wi-Fi do `open_agb_firm`
(`rfu_udp.c` / futuro driver AR6014). Nada aqui contém firmware da Nintendo:
os blobs da NWM são extraídos do **próprio console do usuário**.

## Testes de host (WSL/Linux)

```bash
bash tools/wifi/run_tests.sh
```

- `test_extract_nwm.py`: valida `extract_nwm.py` contra imagens `.code`
  sintéticas com os layouts de pool documentados pelo GBATEK (large pool
  "newer" e "older").
- `test_rfu_udp.c`: testa a camada portátil RFU/UDP (`rfu_udp.c`) e o wrapper
  `RfuTransport` com 3 nós em sockets UDP POSIX reais.

O ambiente virtual completo (GBA emulado + shim ARM7 + canal KEYCNT) roda com
`tools/emu/run_tests.sh`, incluindo `test_udp_wireless.py` (demo
`LinkWireless_demo` sobre o transporte UDP, 2 e 3 consoles).

## Extrair o firmware Wi-Fi da NWM (W1)

O chip Wi-Fi do 3DS (Atheros AR6014/AR6014G) não tem firmware próprio: a NWM
(título normal `00040130/00002D02`, presente em todos os modelos) carrega os
blobs Xtensa a cada boot. O `open_agb_firm` carrega esses mesmos blobs do SD
em `sdmc:/3ds/open_agb_firm/wifi/`.

1. No console, com o **GodMode9**, abra o título NWM normal:
   `SYSNAND CTRNAND:/title/00040130/00002d02/content/` e escolha o `.app`
   (normalmente `000000vv.app`).
2. Extraia o `.code` **descriptografado** do ExeFS (no GodMode9: opções de
   imagem NCCH/ExeFS → extrair `.code`). O resultado é um arquivo
   `000000vv.code` (ARM11 + blobs Xtensa). Alternativamente, use o script de
   dump que preferir, desde que o `.code` esteja descriptografado e
   descomprimido.
3. No PC (Python 3), extraia os blobs:
   ```bash
   python3 tools/wifi/extract_nwm.py 000000vv.code /caminho/saida
   ```
   São gerados `stubdata.bin` (0x38), `stubcode.bin` (0x316), `database.bin`
   (0x1E8), `main_type1.bin`, `main_type4.bin`, `main_type5.bin` (conforme a
   versão da NWM) e `manifest.txt` (hashes/tamanhos).
4. Copie os `.bin` (não precisa do `manifest.txt`, mas é útil para suporte)
   para `sdmc:/3ds/open_agb_firm/wifi/` no SD. O `main_type4.bin` é
   obrigatório: o patch BDIFF do `database.bin` da NWM é relocado para a
   imagem type4 (type1 + esse database falha logo após o `BMI_DONE`).

Repita para cada console/modelo que for usar (as versões da NWM variam entre
Old 3DS, 3DS XL, 2DS, New 3DS/XL e New 2DS XL; o extrator suporta os dois
layouts de pool conhecidos e qualquer tamanho de `main` dentro da faixa
aceita). **Não versione nem compartilhe os blobs** — eles são código da
Nintendo.
