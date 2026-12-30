#!/bin/bash
# Host tests for the Wi-Fi transport stack (W0-W3). Runs in WSL/Linux.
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
gcc -std=c99 -O2 -g -Wall -Wextra -Werror -I../../libraries/libn3ds/include \
	test_crypto.c ../../libraries/libn3ds/source/arm11/drivers/wifi/wifi_crypto.c \
	-o test_crypto
./test_crypto
gcc -std=c99 -O2 -g -Wall -Wextra -Werror -I../../libraries/libn3ds/include \
	test_wifi_net.c ../../libraries/libn3ds/source/arm11/drivers/wifi/wifi_net.c \
	-o test_wifi_net
./test_wifi_net
gcc -std=c99 -O2 -g -Wall -Wextra -Werror -I../../include -I../../libraries/libn3ds/include \
	test_wifi_rfu.c ../../source/arm11/wifi_rfu.c ../../source/arm11/rfu_udp.c \
	-o test_wifi_rfu
./test_wifi_rfu
gcc -std=c99 -O2 -g -Wall -Wextra -Werror -I../../libraries/libn3ds/include \
	test_wpa.c ../../libraries/libn3ds/source/arm11/drivers/wifi/wifi_wpa.c \
	../../libraries/libn3ds/source/arm11/drivers/wifi/wifi_crypto.c \
	-o test_wpa
./test_wpa
gcc -std=c99 -O2 -g -Wall -Wextra -Werror -Wno-unused-function \
	-I../../libraries/libn3ds/include \
	test_station.c \
	../../libraries/libn3ds/source/arm11/drivers/wifi/ar6014_bmi.c \
	../../libraries/libn3ds/source/arm11/drivers/wifi/ar6014_htc.c \
	../../libraries/libn3ds/source/arm11/drivers/wifi/ar6014_wmi.c \
	../../libraries/libn3ds/source/arm11/drivers/wifi/wifi_crypto.c \
	../../libraries/libn3ds/source/arm11/drivers/wifi/wifi_net.c \
	../../libraries/libn3ds/source/arm11/drivers/wifi/wifi_wpa.c \
	../../libraries/libn3ds/source/arm11/drivers/wifi/wifi_station.c \
	../../libraries/libn3ds/source/arm11/drivers/wifi/wifi_local.c \
	-o test_station
./test_station
