# tools/link_cable — scanner/patcher de ROMs Gen‑3 (teste)

Ferramenta host (C) para validar `source/arm11/link_cable.c` contra ROMs
locais do usuário. **Nenhuma ROM é distribuída aqui**; o teste só lê o arquivo
passado por argumento.

```bash
gcc -std=c99 -O2 -Wall -Wextra -Werror -Iinclude -Ilibraries/libn3ds/include \
    -Ishim/include tools/link_cable/test_locate.c source/arm11/link_cable.c \
    -o /tmp/test_locate
/tmp/test_locate --apply "/caminho/Pokemon Emerald (U).gba" ...
```

Saída esperada para uma revisão retail suportada (47 revisões Gen‑3):
`MATCH fp=EF|RS ...` e, com `--apply`, `trunc=DF60/DF61/DF62/DF63` e o
`ShimCableConfig` (`cfg=4C424143/...`). Expansões/hacks modificados não casam
(os fingerprints foram calculados para as ROMs retail).

O porte Python equivalente usado pelo emulador está em
`tools/emu/link_cable.py`.
