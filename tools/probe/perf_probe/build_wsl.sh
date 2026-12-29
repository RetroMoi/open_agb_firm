#!/bin/bash
set -e
. /etc/profile.d/devkit-env.sh
export PATH="$DEVKITARM/bin:$DEVKITPRO/tools/bin:/usr/local/bin:$PATH"
cd "$(dirname "$0")"
make clean >/dev/null 2>&1 || true
make
ls -l perf_probe.gba
