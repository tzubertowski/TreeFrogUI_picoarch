#!/bin/sh
# Build and run the string_wrap test on the host (no cross toolchain, no device).
# SAN=1 builds with AddressSanitizer and UndefinedBehaviorSanitizer.
set -e
cd "$(dirname "$0")/../.."
CC=${CC:-cc}
SANFLAGS=
[ "${SAN:-0}" = 1 ] && SANFLAGS="-g -fsanitize=address,undefined -fno-sanitize-recover=undefined"
OUT=${TMPDIR:-/tmp}/picoarch-util-wrap-test
mkdir -p "$OUT"
$CC -Wall $SANFLAGS -I. -o "$OUT/test_string_wrap" tests/util_wrap/test_string_wrap.c util.c
"$OUT/test_string_wrap"
