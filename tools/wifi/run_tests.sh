#!/bin/bash
# Host tests for the Wi-Fi transport stack (W0/W1). Runs in WSL/Linux.
set -e
cd "$(dirname "$0")"
python3 test_extract_nwm.py
gcc -std=c99 -O2 -g -Wall -Wextra -Werror -I../../include \
	test_rfu_udp.c ../../source/arm11/rfu_udp.c ../../source/arm11/rfu_transport.c \
	-o test_rfu_udp
./test_rfu_udp
