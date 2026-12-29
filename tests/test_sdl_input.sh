#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tc=${SF3000_TOOLCHAIN:-"$HOME/sf3000-work/sf3000toolchain/mipsel-buildroot-linux-gnu_sdk-buildroot"}
sys="$tc/mipsel-buildroot-linux-gnu/sysroot"
bin=$(mktemp)
trap 'rm -f "$bin"' EXIT
"$tc/opt/ext-toolchain/bin/mips-mti-linux-gnu-gcc" --sysroot="$sys" -I"$sys/usr/include" -I"$sys/usr/include/SDL" -L"$sys/usr/lib" \
    -mips32r2 -march=mips32r2 -mfp32 -mhard-float -EL -D_GNU_SOURCE -DPLATFORM_SF3000 \
    -I. -Ilibretro-common/include -I../FrogUI/common -ffunction-sections -fdata-sections \
    tests/sdl_input_test.c -Wl,--gc-sections,--wrap=usleep -lSDL -ldl -lm -lpthread -o "$bin"
SDL_VIDEODRIVER=dummy qemu-mipsel-static -cpu 74Kf -L "$sys" "$bin"
