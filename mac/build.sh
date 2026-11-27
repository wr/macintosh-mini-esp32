#!/bin/bash
# Build the Mac OS side of the Mini (68k code) with Retro68's Docker image.
#   mac/build.sh    -> mac/build/Mini Status.bin (MacBinary)
#
# SPDX-License-Identifier: GPL-2.0-or-later
set -eo pipefail
cd "$(dirname "$0")"
mkdir -p build
docker run --rm --platform linux/amd64 -v "$PWD":/work -w /work/build ghcr.io/autc04/retro68:latest sh -ec '
	T=/Retro68-build/toolchain/bin
	$T/m68k-apple-macos-gcc -Os -Wall -Wno-pointer-sign -Wno-array-bounds -ffunction-sections \
		-c ../MiniStatus/MiniStatus.c -o MiniStatus.o
	$T/m68k-apple-macos-gcc MiniStatus.o -o MiniStatus.flt -Wl,--mac-flat -Wl,--gc-sections
	$T/Rez ../MiniStatus/MiniStatus.r -o "Mini Status.bin" -t INIT -c MMin
' 2>&1 | { grep -v "^Using multiversal" || true; }
