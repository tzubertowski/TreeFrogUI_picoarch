#!/bin/sh
# Host test for atomic_file.h, no device or SDK needed.
#   1. native build with AddressSanitizer + UndefinedBehaviorSanitizer
#   2. optional: the same source as a mipsel binary under qemu-user (74Kf), run
#      in the treefrog-mips-test Docker image (set TF_TEST_MIPS=1; needs docker)
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT INT TERM

CC_HOST=${CC_HOST:-cc}
WARN="-std=gnu99 -Wall -Wextra -Werror -O1 -g"

echo "== host: $CC_HOST + ASan/UBSan =="
$CC_HOST $WARN -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    tests/atomic_file_test.c -o "$tmp/atomic_file_test"
TMPDIR=$tmp "$tmp/atomic_file_test"

if [ "${TF_TEST_MIPS:-0}" = 1 ]; then
    image=${TF_MIPS_IMAGE:-treefrog-mips-test}
    echo "== mipsel (qemu-mipsel-static -cpu 74Kf) in $image =="
    docker run --rm -v "$PWD:/src:ro" "$image" sh -c '
        set -eu
        mipsel-linux-gnu-gcc -std=gnu99 -Wall -Wextra -Werror -O2 -mips32r2 -EL \
            /src/tests/atomic_file_test.c -o /tmp/atomic_file_test_mips
        TMPDIR=/tmp qemu-mipsel-static -cpu 74Kf -L /usr/mipsel-linux-gnu /tmp/atomic_file_test_mips'
fi
