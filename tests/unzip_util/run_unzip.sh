#!/bin/sh
# Builds and runs test_unzip.c against the real unzip.c.
#
#   tests/unzip_util/run_unzip.sh host   clang (or $CC) + ASAN/UBSAN, system zlib
#   tests/unzip_util/run_unzip.sh mips   mipsel build run under qemu-mipsel-static
#                                        inside the treefrog-mips-test docker image
#
# LIBRETRO_INC points at libretro-common/include (default: the submodule).
set -u
cd "$(dirname "$0")/../.."
root=$(pwd)
mode=${1:-host}
inc=${LIBRETRO_INC:-$root/libretro-common/include}
fail=0

run_cases() { # $1 = command prefix (may be empty), $2 = binary, rest = cases
	pre=$1; bin=$2; shift 2
	for c in "$@"; do
		echo "== $c"
		$pre "$bin" "$c" || { echo "!! $c exited with status $?"; fail=1; }
	done
}

case "$mode" in
host)
	tmp=$(mktemp -d)
	trap 'rm -rf "$tmp"' EXIT
	${CC:-clang} -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all \
		-include libgen.h -I"$root" -I"$inc" \
		tests/unzip_util/test_unzip.c unzip.c -lz -o "$tmp/test_unzip" || exit 1
	run_cases "" "$tmp/test_unzip" deflate stored_small stored_large unsupported_method huge_skip
	;;
mips)
	docker run --rm -v "$root":/src:ro -v "$inc":/lrc:ro treefrog-mips-test sh -c '
		set -u
		bin=$(mktemp -d)/test_unzip
		mipsel-linux-gnu-gcc -mips32r2 -mhard-float -EL -g -O1 -include libgen.h \
			-DUNZIP_TEST_NO_DEFLATE -I/src -I/lrc -I/src/tests/unzip_util/zlib_stub \
			/src/tests/unzip_util/test_unzip.c /src/unzip.c -o "$bin" || exit 1
		fail=0
		for c in stored_small stored_large unsupported_method huge_skip; do
			echo "== $c"
			qemu-mipsel-static -cpu 74Kf -L /usr/mipsel-linux-gnu "$bin" "$c" \
				|| { echo "!! $c exited with status $?"; fail=1; }
		done
		exit $fail' || fail=1
	;;
*)
	echo "usage: $0 host|mips" >&2
	exit 2
	;;
esac

if [ $fail -ne 0 ]; then echo "FAILED"; exit 1; fi
echo "all passed"
