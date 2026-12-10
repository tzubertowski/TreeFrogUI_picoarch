#!/bin/sh
# Builds and runs test_content.c against the real content.c and patch.c.
#
#   tests/unzip_util/run_content.sh host   clang (or $CC) + ASAN/UBSAN
#   tests/unzip_util/run_content.sh mips   mipsel build run under qemu-mipsel-static
#                                          inside the treefrog-mips-test docker image
#
# LIBRETRO_INC points at libretro-common/include (default: the submodule).
set -u
cd "$(dirname "$0")/../.."
root=$(pwd)
mode=${1:-host}
inc=${LIBRETRO_INC:-$root/libretro-common/include}
cases="patch_empty_second patch_unreadable_second patch_scandir_fails m3u_path_290 m3u_path_500 m3u_relative m3u_one_dir m3u_root m3u_detected"
fail=0

case "$mode" in
host)
	tmp=$(mktemp -d)
	trap 'rm -rf "$tmp"' EXIT
	${CC:-clang} -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$root" -I"$inc" \
		tests/unzip_util/test_content.c patch.c -o "$tmp/test_content" || exit 1
	for c in $cases; do
		echo "== $c"
		"$tmp/test_content" "$c" || { echo "!! $c exited with status $?"; fail=1; }
	done
	;;
mips)
	docker run --rm -e CASES="$cases" -v "$root":/src:ro -v "$inc":/lrc:ro treefrog-mips-test sh -c '
		set -u
		bin=$(mktemp -d)/test_content
		# Large file support: without it readdir() fails with EOVERFLOW on the
		# container file system (64-bit inode numbers) and scandir() never
		# gets as far as listing the patch files.
		mipsel-linux-gnu-gcc -mips32r2 -mhard-float -EL -g -O1 -D_FILE_OFFSET_BITS=64 -I/src -I/lrc \
			/src/tests/unzip_util/test_content.c /src/patch.c -o "$bin" || exit 1
		fail=0
		for c in $CASES; do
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
