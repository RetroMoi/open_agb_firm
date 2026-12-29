#!/bin/bash
# Host tests for the Wi-Fi transport stack (W0/W1). Runs in WSL/Linux.
set -e
cd "$(dirname "$0")"
python3 test_extract_nwm.py
gcc -std=c99 -O2 -g -Wall -Wextra -Werror -I../../include \
	test_rfu_udp.c ../../source/arm11/rfu_udp.c ../../source/arm11/rfu_transport.c \
	-o test_rfu_udp
./test_rfu_udp
gcc -std=c99 -O2 -g -Wall -Wextra -Werror -Wno-unused-function \
	-I../../libraries/libn3ds/include \
	test_ar6014_boot.c \
	../../libraries/libn3ds/source/arm11/drivers/wifi/ar6014_bmi.c \
	../../libraries/libn3ds/source/arm11/drivers/wifi/ar6014_htc.c \
	-o test_ar6014_boot
./test_ar6014_boot
