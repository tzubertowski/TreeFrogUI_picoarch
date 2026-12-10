#!/bin/sh
# Builds and runs options_test.c.
#
#   run_options.sh [host|mips|all]      (default: host)
#
# host  clang with AddressSanitizer and UndefinedBehaviorSanitizer.
# mips  mipsel-linux-gnu-gcc inside the treefrog-mips-test docker image, run
#       under qemu-mipsel-static. The worktree is mounted read-only.
#
# LIBRETRO_INC must point at a directory that holds libretro.h when the
# libretro-common submodule is not checked out in the worktree.
#
# options.c includes overrides.h, which includes libpicofe/menu.h, which
# includes pill_animation.h. That header is not in the tree, so an empty one
# is generated in a temporary directory and put on the include path.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
inc=${LIBRETRO_INC:-"$root/libretro-common/include"}
mode=${1:-host}

run_host() {
	bin=$(mktemp)
	stub=$(mktemp -d)
	trap 'rm -rf "$bin" "$stub"' EXIT
	: > "$stub/pill_animation.h"
	clang -g -O1 -Wall -fsanitize=address,undefined -fno-sanitize-recover=undefined \
		-fno-omit-frame-pointer -I"$root" -I"$inc" -I"$stub" \
		"$here/options_test.c" "$root/util.c" -o "$bin"
	"$bin"
}

run_mips() {
	docker run --rm -v "$root":/src:ro -v "$inc":/libretro:ro treefrog-mips-test sh -c '
		set -e
		mkdir /tmp/stub
		: > /tmp/stub/pill_animation.h
		mipsel-linux-gnu-gcc -mips32r2 -mhard-float -EL -Wall \
			-I/src -I/libretro -I/tmp/stub /src/tests/cheat_options/options_test.c /src/util.c -o /tmp/options_test
		qemu-mipsel-static -cpu 74Kf -L /usr/mipsel-linux-gnu /tmp/options_test
	'
}

case "$mode" in
host) run_host ;;
mips) run_mips ;;
all) run_host; run_mips ;;
*) echo "usage: $0 [host|mips|all]" >&2; exit 2 ;;
esac
