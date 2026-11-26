#!/bin/sh
# Generate the 68k interpreter (cpudefs.cpp, cpuemu.cpp, cpustbl.cpp, cputbl.h)
# from upstream's table68k with upstream's build68k and gencpu, compiled for
# this computer. Run by the build; output goes to $2.
#
# SPDX-License-Identifier: GPL-2.0-or-later
set -e
UAE="$1"
OUT="$2"
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$OUT"
if [ -f "$OUT/cpuemu.cpp" ] && [ "$OUT/cpuemu.cpp" -nt "$UAE/table68k" ] && [ "$OUT/cpuemu.cpp" -nt "$UAE/gencpu.c" ]; then
	exit 0
fi
CC="${HOST_CC:-cc}"
CXX="${HOST_CXX:-c++}"
INC="-I$HERE/gencpu -I$UAE"
$CC -w $INC -o "$OUT/build68k" "$UAE/build68k.c"
"$OUT/build68k" < "$UAE/table68k" > "$OUT/cpudefs.cpp"
$CC -w -c $INC -o "$OUT/gencpu.o" "$UAE/gencpu.c"
$CXX -w -c $INC -o "$OUT/readcpu.o" "$UAE/readcpu.cpp"
$CXX -w -c $INC -o "$OUT/cpudefs.o" "$OUT/cpudefs.cpp"
$CXX -o "$OUT/gencpu" "$OUT/gencpu.o" "$OUT/readcpu.o" "$OUT/cpudefs.o"
(cd "$OUT" && ./gencpu)
# The opcode tables (74 KB) are only read once, to fill the dispatch table at
# start-up: keep them in flash rather than on-chip RAM.
sed -i.bak -E 's/^struct cputbl CPUFUNC\(op_smalltbl_([0-9])\)\[\] = \{/struct cputbl CPUFUNC(op_smalltbl_\1)[] __attribute__((section(".rodata.op_smalltbl_\1"))) = {/' "$OUT/cpustbl.cpp"
rm -f "$OUT/cpustbl.cpp.bak"
rm -f "$OUT"/*.o "$OUT/build68k" "$OUT/gencpu"
