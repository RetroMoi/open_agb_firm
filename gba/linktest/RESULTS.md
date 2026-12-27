# Resultados do `linktest` em hardware (canal GBA↔ARM11 via KEYCNT)

Executado em 2026-12-27 no 3DS via `open_agb_firm` (firmware com overlay
persistente + `linkChannel=true`), ROM `linktest.gba` (57.924 bytes, compilada
de `gba/linktest` com devkitARM 16.1.0 + libgba).

Tela exibida:

```
oaf link channel test
Don't press buttons!

Connected. Protocol v1

1: 16 byte frames
  ok 1000 bad 0
  22210 B/s max 2544 us
2: 0-255 byte frames
  ok 1000 bad 0
  28979 B/s max 9536 us
3: same with 3 ms IRQs+DMA
  ok 1000 bad 0
  23694 B/s max 11672 us
retry 0 skew 0 ghost 0
A11 crc 0 tmo 0 abr 0 gl 0

Try buttons: 000 link ok
```

Conclusões:

- O canal GBA(ARM7)↔ARM11 via KEYCNT (`padcnt`) + overrides de tecla
  (`pad_val`/`pad_sel`) funciona em hardware: hello/ack, frames com CRC16,
  payloads de 0–255 bytes, 3 ms de IRQ+DMA no VBlank, sem retries, sem skew,
  sem ghost keys e sem erros de CRC/timeout/abort/glitch do lado ARM11.
- Throughput medido: ~22–29 KB/s; latência máxima de um frame de echo
  2,5–11,7 ms (incluindo payloads de 255 bytes e IRQ pesada).
- É transporte suficiente para o tráfego assíncrono do Wireless Adapter
  (comandos/pacotes RFU pequenos por frame), e confirma o canal como substituto
  definitivo da ponte ARM9↔EWRAM (que não funciona em modo GBA).
