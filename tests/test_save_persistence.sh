#!/usr/bin/env bash
# MIPS regression test. Use Advance Wars 2 (GBA) and Tetris (World Rev A, GB)
# for the frame comparisons. Driver is qemu_profile_driver.c built as a MIPS .so.
set -euo pipefail
if (( $# != 6 )); then
    echo "Usage: $0 SYSROOT DRIVER.so PICOARCH_DIR CORE_DIR GAME.gba GAME.gb" >&2
    exit 2
fi
sysroot=$(realpath "$1")
work=$(mktemp -d /tmp/picoarch-save.XXXXXXXX)
trap 'rm -rf -- "$work"' EXIT
cp "$2" "$work/driver.so"
cp "$3"/{picoarch,picoarch_hi} "$4"/{gpsp,gambatte}_libretro.so "$work/"
cp "$5" "$work/Game.gba"
cp "$6" "$work/Game.gb"
cd "$work"
export LC_ALL=C LANG=C TF_DEVICE=SF3000 PICOARCH_QEMU=1 PICOARCH_DRIVER="$work/driver.so"
export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
ulimit -c 0

fixture() {
    sd="$work/$tag-$1"
    mkdir -p "$sd/roms/$tag" "$sd/frogui"
    cp "Game.$tag" "$sd/roms/$tag/"
    settings="$sd/frogui/settings.txt"
    echo autosave_autoload=on > "$settings"
    base="$sd/picoarch/$tag/Game"
}

run() (
    export PICOARCH_PROFILE_FRAMES="$1"
    if [[ $2 == failed ]]; then
        trap '' XFSZ
        ulimit -f 16
    else
        export PICOARCH_QEMU_FRAME_CAPTURE="$work/$tag-$2.bmp" PICOARCH_QEMU_FRAME_CAPTURE_N=$(( $1 - 5 ))
    fi
    timeout 40 bwrap --ro-bind / / --tmpfs /mnt --bind "$sd" /mnt/sdcard \
        --tmpfs /tmp --bind "$work" "$work" --dev /dev --proc /proc --chdir "$work" \
        qemu-mipsel-static -cpu 74Kf -L "$sysroot" "./$bin" "$work/${core}_libretro.so" \
        "/mnt/sdcard/roms/$tag/Game.$tag" > "$tag-$2.log" 2>&1
)

for tag in gba gb; do
    if [[ $tag == gba ]]; then bin=picoarch_hi; core=gpsp; else bin=picoarch; core=gambatte; fi
    fixture split
    run 90 start
    [[ -s $base.st9 && ! -e $base.st0 ]]
    files=("$base.st9")
    if [[ $tag == gba ]]; then files+=("$base.sav"); fi
    sha256sum "${files[@]}" > before
    run 11 failed
    grep -q 'PicoArch save .*st9:' "$tag-failed.log"
    sha256sum -c before
    [[ -z $(find "$sd" -name '.pa-*' -print -quit) ]]
    run 10 restored

    # A bad auto slot must survive exit for recovery with the original core.
    printf 'short' > "$base.st9"
    if [[ $tag == gba ]]; then printf 'short' > "$base.sav"; fi
    sha256sum "${files[@]}" > before
    run 10 invalid
    sha256sum -c before

    fixture uninterrupted
    run 100 continuous
    cmp "$tag-restored.bmp" "$tag-continuous.bmp"
    fixture disabled
    echo autosave_autoload=off > "$settings"
    run 10 cold
    [[ ! -e $base.st9 && -s $tag-cold.bmp ]]
    if [[ $tag == gba ]]; then [[ -s $base.sav ]]; fi
    if cmp -s "$tag-cold.bmp" "$tag-restored.bmp"; then echo "Cold and restored frames identical" >&2; exit 1; fi
    echo "$core passed"
done
