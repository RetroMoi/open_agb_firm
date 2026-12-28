#!/bin/bash
# Compila o cave_probe usando o devkitARM instalado no WSL Ubuntu.
# Uso (do Windows):  wsl -d Ubuntu -u root -- bash /mnt/c/Users/santa/open_agb_firm/tools/probe/cave_probe/build_wsl.sh
set -e

. /etc/profile.d/devkit-env.sh
export PATH="$DEVKITARM/bin:$DEVKITPRO/tools/bin:$PATH"

cd "$(dirname "$0")"
make clean
make
ls -l cave_probe.gba
