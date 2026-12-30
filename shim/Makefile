# ARM7 RFU shim blob build (devkitARM).
# Produces shim.bin (linked at 0x09F00000) and shim_blob.h for the firmware.

ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM in your environment. export DEVKITARM=<path to>devkitARM")
endif

PREFIX  := $(DEVKITARM)/bin/arm-none-eabi-
ARCH    := -mcpu=arm7tdmi -marm -mthumb-interwork
CFLAGS  := $(ARCH) -std=c99 -O2 -Wall -Wextra -Wno-missing-field-initializers \
           -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie \
           -Iinclude -I../include
ASFLAGS := $(ARCH) -g -x assembler-with-cpp
LDFLAGS := -nostdlib -Wl,-T,shim.ld -Wl,--gc-sections -Wl,-Map,shim.map
SRCS    := source/shim_main.c source/sio_model.c source/rfu_model.c source/rfu_net.c source/link_cable.c source/shim_libc.c
OBJS    := $(patsubst source/%.c,build/%.o,$(SRCS)) build/link7.o build/shim_entry.o

.PHONY: all clean
all: shim_blob.h

build:
	mkdir -p build

build/%.o: source/%.c | build
	$(PREFIX)gcc $(CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

build/link7.o: ../source/gba/link7.c ../include/link7.h ../include/link_proto.h | build
	$(PREFIX)gcc $(CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

build/shim_entry.o: source/shim_entry.s | build
	$(PREFIX)gcc $(ASFLAGS) -c $< -o $@

shim.elf: $(OBJS) shim.ld
	$(PREFIX)gcc $(ARCH) $(LDFLAGS) $(OBJS) -o $@
	@if $(PREFIX)nm $@ | grep -Eq ' [bBdD] '; then \
		echo "ERROR: shim blob has .data/.bss (must live in EWRAM)"; \
		$(PREFIX)nm $@ | grep -E ' [bBdD] '; exit 1; fi
	@$(PREFIX)objdump -d $@ | python3 tools/check_blob.py

shim.bin: shim.elf
	$(PREFIX)objcopy -O binary $< $@

shim_blob.h: shim.bin tools/embed.py
	python3 tools/embed.py shim.bin shim_blob.h

clean:
	rm -rf build shim.elf shim.bin shim_blob.h shim.map
