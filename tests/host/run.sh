#!/bin/sh
# Build and run the host-side unit tests (no cross toolchain, no device).
set -e
cd "$(dirname "$0")/../.."
CC=${CC:-cc}
[ -f libretro-common/include/libretro.h ] || git submodule update --init --depth 1 libretro-common
OUT=${TMPDIR:-/tmp}/picoarch-host-tests
mkdir -p "$OUT"
status=0
for t in tests/host/test_*.c; do
	name=$(basename "$t" .c)
	$CC -Wall -Wno-unused-function -I. -Ilibretro-common/include \
		-o "$OUT/$name" "$t" config.c
	"$OUT/$name" || status=1
done
exit $status
