#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tc=${SF3000_TOOLCHAIN:-"$HOME/sf3000-work/sf3000toolchain/mipsel-buildroot-linux-gnu_sdk-buildroot"}
sys="$tc/mipsel-buildroot-linux-gnu/sysroot"
bin=$(mktemp)
trap 'rm -f "$bin"' EXIT
"$tc/opt/ext-toolchain/bin/mips-mti-linux-gnu-gcc" --sysroot="$sys" -I"$sys/usr/include" -L"$sys/usr/lib" \
    -mips32r2 -march=mips32r2 -mfp32 -mhard-float -EL -DPLATFORM_SF3000 -Wall -Wextra -Werror \
    game_display.c ge_rotate.c tests/game_display_test.c -Wl,-E,--wrap=open,--wrap=close,--wrap=ioctl,--wrap=mmap,--wrap=munmap,--wrap=fopen \
    -ldl -o "$bin"
qemu-mipsel-static -cpu 74Kf -L "$sys" "$bin"

"$tc/opt/ext-toolchain/bin/mips-mti-linux-gnu-gcc" --sysroot="$sys" -I"$sys/usr/include" -L"$sys/usr/lib" \
    -mips32r2 -march=mips32r2 -mfp32 -mhard-float -EL -D_GNU_SOURCE -DPLATFORM_SF3000 \
    -ffunction-sections -fdata-sections hwdisp.c game_display.c ge_rotate.c tests/stock_display_test.c \
    -Wl,-E,--gc-sections,--wrap=dlopen -ldl -o "$bin"
qemu-mipsel-static -cpu 74Kf -L "$sys" "$bin"

"$tc/opt/ext-toolchain/bin/mips-mti-linux-gnu-gcc" --sysroot="$sys" \
    -mips32r2 -mfp32 -mhard-float -EL -DPLATFORM_SF3000 -DUSE_C_SCALER \
    -I. -Ilibretro-common/include -ffunction-sections -fdata-sections \
    tests/integer_scaler_test.c scaler_neon.c -Wl,--gc-sections -lm -o "$bin"
qemu-mipsel-static -cpu 74Kf -L "$sys" "$bin"
