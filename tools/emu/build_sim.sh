#!/bin/bash
# Builds the host shared library wrapping the real ARM11 link channel + RFU
# relay + IR transport C code (used by tools/emu/virtual_link.py via ctypes).
set -e
cd "$(dirname "$0")"
gcc -shared -fPIC -O2 -Wall -Wextra -DRFU_IR_HOST_TEST \
	-I../../include -I../../libraries/libn3ds/include \
	oaf_link_sim.c ../../source/arm11/rfu_ir.c ../../source/arm11/rfu_udp.c \
	../../source/arm11/rfu_transport.c ../../source/arm11/wifi_rfu.c \
	../../source/arm11/link_channel.c ../../source/arm11/link_rfu.c \
	-o liboaf_link.so
ls -l liboaf_link.so
