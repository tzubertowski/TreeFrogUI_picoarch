#!/bin/sh
# Build and run the Reset Game hotkey test. Needs a C compiler and the
# libretro headers (git submodule update --init libretro-common). No SDL.
#
#   tests/reset_hotkey/run.sh           host build with ASan and UBSan
#   tests/reset_hotkey/run.sh mipsel    mipsel build, run under qemu-user
#                                       (Debian: gcc-mipsel-linux-gnu qemu-user-static)
#
# Environment:
#   LIBRETRO_INC  directory that holds libretro.h   (default: libretro-common/include)
#   MENU_C        menu.c to take the action tables from (default: menu.c); point it at
#                 an older copy to see the round trip fail without the new action
#   CC            host compiler                     (default: cc)
set -eu

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
mode=${1:-host}
libretro_inc=${LIBRETRO_INC:-$repo/libretro-common/include}
menu_c=${MENU_C:-$repo/menu.c}

[ -f "$libretro_inc/libretro.h" ] || {
	echo "libretro.h not found in $libretro_inc (set LIBRETRO_INC or init the submodule)" >&2
	exit 2
}

build=$(mktemp -d "${TMPDIR:-/tmp}/reset_hotkey.XXXXXX")
trap 'rm -rf "$build"' EXIT

# The real tables, cut out of menu.c, so the test sees the names and masks
# that ship. The body starts after the "me_bind_action name[] =" line.
cut_table() {
	awk -v name="$1" '
		$0 ~ "^me_bind_action " name "\\[\\] =" { in_tbl = 1; next }
		in_tbl { print }
		in_tbl && /^};/ { exit }
	' "$menu_c" > "$build/$1.inc"
	[ -s "$build/$1.inc" ] || { echo "no $1 table in $menu_c" >&2; exit 2; }
}
cut_table me_ctrl_actions
cut_table emuctrl_actions

# libpicofe/menu.h only includes this for a type the test does not use.
: > "$build/pill_animation.h"

incs="-I$build -I$repo -I$libretro_inc"
out="$build/reset_hotkey_test"

case "$mode" in
host)
	cc=${CC:-cc}
	flags="-std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined"
	runner=""
	;;
mipsel)
	cc=mipsel-linux-gnu-gcc
	flags="-std=gnu11 -g -O2 -mips32r2 -mhard-float -EL"
	runner="qemu-mipsel-static -cpu 74Kf -L /usr/mipsel-linux-gnu"
	;;
*)
	echo "usage: $0 [host|mipsel]" >&2
	exit 2
	;;
esac

# The test is built with warnings on; the two libpicofe files are unchanged
# upstream code and are built as they are, without warnings.
$cc $flags -Wall -Wextra -Wno-unused-parameter $incs -c "$here/reset_hotkey_test.c" -o "$build/test.o"
$cc $flags -w $incs -c "$repo/libpicofe/input.c" -o "$build/input.o"
$cc $flags -w $incs -c "$repo/libpicofe/config_file.c" -o "$build/config_file.o"
$cc $flags "$build/test.o" "$build/input.o" "$build/config_file.o" -o "$out"
$runner "$out"
