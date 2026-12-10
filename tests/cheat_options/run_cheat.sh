#!/bin/sh
# Builds and runs cheat_test.c.
#
#   run_cheat.sh [host|mips|all]      (default: host)
#
# host  clang with AddressSanitizer and UndefinedBehaviorSanitizer.
# mips  mipsel-linux-gnu-gcc inside the treefrog-mips-test docker image, run
#       under qemu-mipsel-static. The worktree is mounted read-only.
#
# LIBRETRO_INC must point at a directory that holds libretro.h when the
# libretro-common submodule is not checked out in the worktree.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
inc=${LIBRETRO_INC:-"$root/libretro-common/include"}
mode=${1:-host}

run_host() {
	bin=$(mktemp)
	trap 'rm -f "$bin"' EXIT
	clang -g -O1 -Wall -fsanitize=address,undefined -fno-sanitize-recover=undefined \
		-fno-omit-frame-pointer -I"$root" -I"$inc" \
		"$here/cheat_test.c" "$root/util.c" -o "$bin"
	"$bin"
}

run_mips() {
	docker run --rm -v "$root":/src:ro -v "$inc":/libretro:ro treefrog-mips-test sh -c '
		set -e
		mipsel-linux-gnu-gcc -mips32r2 -mhard-float -EL -Wall \
			-I/src -I/libretro /src/tests/cheat_options/cheat_test.c /src/util.c -o /tmp/cheat_test
		qemu-mipsel-static -cpu 74Kf -L /usr/mipsel-linux-gnu /tmp/cheat_test
	'
}

case "$mode" in
host) run_host ;;
mips) run_mips ;;
all) run_host; run_mips ;;
*) echo "usage: $0 [host|mips|all]" >&2; exit 2 ;;
esac
