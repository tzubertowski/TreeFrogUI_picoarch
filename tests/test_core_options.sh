#!/bin/sh
set -eu
ulimit -c 0
cd "$(dirname "$0")/.."
tc=${SF3000_TOOLCHAIN:-"$HOME/sf3000-work/sf3000toolchain/mipsel-buildroot-linux-gnu_sdk-buildroot"}
sys="$tc/mipsel-buildroot-linux-gnu/sysroot"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
menu=${1:-menu.c}
sed -n '/^#define MENU_ITEMS_PER_PAGE /p; /^#define CORE_OPTION_LABEL_CHARS /,/^static const char h_rm_config/{ /^static const char h_rm_config/d; p; }' "$menu" > "$tmp/pagination.inc"
"$tc/opt/ext-toolchain/bin/mips-mti-linux-gnu-gcc" --sysroot="$sys" \
    -mips32r2 -mfp32 -mhard-float -EL -I. -I"$tmp" -Ilibretro-common/include -I../FrogUI/common \
    tests/core_options_test.c -o "$tmp/test"
qemu-mipsel-static -cpu 74Kf -L "$sys" "$tmp/test"
