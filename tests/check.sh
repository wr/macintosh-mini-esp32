#!/bin/sh
# Quick checks of everything that isn't compiled by the tests: the web pages'
# scripts and the tools parse, every source file names its licence, and the
# version is one a release can be made from.
#
#     tests/check.sh
#
# SPDX-License-Identifier: GPL-2.0-or-later
cd "$(dirname "$0")/.."
failed=0
fail() { echo "FAILED: $*" >&2; failed=1; }

for f in main/*.js; do
	node --check "$f" || fail "$f doesn't parse"
done

for f in tools/*.py hardware/p4-spacer/*.py; do
	python3 -c 'import ast, sys; ast.parse(open(sys.argv[1]).read(), sys.argv[1])' "$f" || fail "$f doesn't parse"
done

for f in tools/*.sh tests/*.sh hardware/p4-spacer/*.sh; do
	sh -n "$f" || fail "$f doesn't parse"
done

python3 -c 'import json; json.load(open("web/manifest.json"))' || fail "web/manifest.json isn't JSON"

# Every file of ours that can carry a licence line does (tz_zones.h is
# generated from the tz database, which is public domain)
for f in $(git ls-files '*.c' '*.cpp' '*.h' '*.js' '*.css' '*.html' '*.py' '*.sh' '*.yml' ':!third_party' ':!main/tz_zones.h'); do
	grep -q 'SPDX-License-Identifier: ' "$f" || fail "$f has no SPDX line"
done

# A release is the tag v + this
grep -Eqx '[0-9]+\.[0-9]+\.[0-9]+' version.txt || fail "version.txt isn't a version like 1.2.3"

[ "$failed" = 0 ] && echo "all checks passed" || exit 1
