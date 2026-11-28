#!/bin/bash
# Build the Mac OS side of the Mini (68k code) with Retro68's Docker image.
#   mac/build.sh    -> mac/build/Mini Status.bin      the extension (MacBinary)
#                      mac/build/Macintosh Mini.bin   the control panel (MacBinary)
#
# SPDX-License-Identifier: GPL-2.0-or-later
set -eo pipefail
cd "$(dirname "$0")"
mkdir -p build
docker run --rm --platform linux/amd64 -v "$PWD":/work -w /work/build ghcr.io/autc04/retro68:latest sh -ec '
	T=/Retro68-build/toolchain/bin
	R=/Retro68-build/toolchain/m68k-apple-macos/RIncludes
	CFLAGS="-Os -Wall -Wno-pointer-sign -Wno-array-bounds -Wno-multichar -ffunction-sections"
	$T/m68k-apple-macos-gcc $CFLAGS -c ../MiniStatus/MiniStatus.c -o MiniStatus.o
	$T/m68k-apple-macos-gcc MiniStatus.o -o MiniStatus.flt -Wl,--mac-flat -Wl,--gc-sections
	$T/Rez ../MiniStatus/MiniStatus.r -o "Mini Status.bin" -t INIT -c MMin
	$T/m68k-apple-macos-gcc $CFLAGS ../MiniPanel/MiniPanel.c -o MiniPanel.code.bin -Wl,--gc-sections
	$T/Rez -I$R ../MiniPanel/MiniPanel.r --copy MiniPanel.code.bin -o "Macintosh Mini.bin" -t APPC -c MMcp
' 2>&1 | { grep -v "^Using multiversal" || true; }
