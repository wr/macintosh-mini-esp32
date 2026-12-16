#!/bin/sh
# Build and run the tests of the firmware's own logic on this computer:
#
#     tests/run.sh [BUILD_DIR]        (default build/tests)
#
# They compile files from main/ as they are, against stand-ins for the board
# (tests/stubs/), with the compiler's address and undefined-behaviour checkers
# on. The P4's ROM has an unzipper built in; here the same one comes from
# miniz's release, downloaded once into BUILD_DIR and checked.
#
# SPDX-License-Identifier: GPL-2.0-or-later
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
OUT="${1:-$ROOT/build/tests}"
CC="${CC:-cc}"
MINIZ_URL=https://github.com/richgel999/miniz/releases/download/3.0.2/miniz-3.0.2.zip
MINIZ_SHA256=ada38db0b703a56d3dd6d57bf84a9c5d664921d870d8fea4db153979fb5332c5

mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
if [ ! -f "$OUT/miniz/miniz.c" ]; then
	echo "downloading miniz"
	curl -fsSL --retry 5 --retry-all-errors -o "$OUT/miniz.zip" "$MINIZ_URL"
	if command -v sha256sum >/dev/null; then got="$(sha256sum "$OUT/miniz.zip")"; else got="$(shasum -a 256 "$OUT/miniz.zip")"; fi
	[ "${got%% *}" = "$MINIZ_SHA256" ] || { echo "miniz.zip isn't the file expected" >&2; exit 1; }
	mkdir -p "$OUT/miniz"
	unzip -q -o "$OUT/miniz.zip" miniz.c miniz.h -d "$OUT/miniz"
fi

CHECKERS="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"
# The firmware's files are built for the board's compiler, not this one: its
# warnings about them that the board's doesn't give are left off
FLAGS="-std=gnu11 -g -O1 -Wall -Werror -Wno-deprecated-declarations -Wno-unused-but-set-variable -Wno-unused-function $CHECKERS"
INCLUDES="-I$HERE -I$HERE/stubs -I$OUT/miniz -I$ROOT/main"
[ "$OUT/miniz.o" -nt "$OUT/miniz/miniz.c" ] || $CC -std=gnu11 -O1 -w -c -o "$OUT/miniz.o" "$OUT/miniz/miniz.c"

failed=0
for test in "$HERE"/test_*.c; do
	name="$(basename "$test" .c)"
	$CC $FLAGS -DBOARD_CARD_DIR='"card"' $INCLUDES -o "$OUT/$name" \
		"$test" "$ROOT/main/disks.c" "$ROOT/main/downloads.c" "$ROOT/main/controls_logic.c" \
		"$HERE/stubs/stubs.c" "$OUT/miniz.o"
	# The card is a folder named "card", in a new folder the test runs in
	run="$(mktemp -d "$OUT/$name.XXXXXX")"
	mkdir "$run/card"
	echo "== $name"
	(cd "$run" && "$OUT/$name") || failed=1
	rm -r "${run:?}"
done
[ "$failed" = 0 ] && echo "all tests passed" || { echo "TESTS FAILED" >&2; exit 1; }
