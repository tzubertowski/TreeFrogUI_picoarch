#!/bin/sh
# Build and run the host-side unit tests (no cross toolchain, no device).
# The tests are built with AddressSanitizer and UndefinedBehaviorSanitizer when
# the compiler has them, because some checks fail only through a sanitizer
# report (a read past a buffer, a shift that overflows). SAN=0 turns that off;
# SAN=1 makes a compiler without them an error.
set -e
cd "$(dirname "$0")/../.."
CC=${CC:-cc}
[ -f libretro-common/include/libretro.h ] || git submodule update --init --depth 1 libretro-common
OUT=${TMPDIR:-/tmp}/picoarch-host-tests
mkdir -p "$OUT"
SANFLAGS=
if [ "${SAN:-auto}" != 0 ]; then
	SANON="-g -fsanitize=address,undefined -fno-sanitize-recover=undefined"
	echo 'int main(void) { return 0; }' > "$OUT/san-probe.c"
	if $CC $SANON -o "$OUT/san-probe" "$OUT/san-probe.c" >/dev/null 2>&1 && "$OUT/san-probe"; then
		SANFLAGS=$SANON
	elif [ "${SAN:-auto}" = 1 ]; then
		echo "SAN=1, but $CC cannot build with ASAN and UBSAN" >&2
		exit 1
	fi
fi
if [ -n "$SANFLAGS" ]; then echo "sanitizers: ASAN+UBSAN"; else echo "sanitizers: off"; fi
status=0
for t in tests/host/test_*.c; do
	name=$(basename "$t" .c)
	$CC -Wall -Wno-unused-function $SANFLAGS -I. -Ilibretro-common/include \
		-o "$OUT/$name" "$t" tests/host/stubs.c config.c patch.c
	"$OUT/$name" || status=1
done
exit $status
