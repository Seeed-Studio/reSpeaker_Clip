#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Compare two Clip sysbuild directories, one built with
# -Dclip_CONFIG_CLIP_COMPACT_OPUS=n and the other with the default configuration.
set -eu
test "$#" -eq 2 || { echo "usage: $0 reference-build compact-build" >&2; exit 2; }
dir=$(CDPATH='' cd "$(dirname "$0")" && pwd)
cc="${ZEPHYR_SDK_INSTALL_DIR:?Set the Zephyr SDK directory}/arm-zephyr-eabi/bin/arm-zephyr-eabi-gcc"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
ulimit -c 0
grep -q '^# CONFIG_CLIP_COMPACT_OPUS is not set' "$1/clip/zephyr/.config"
grep -q '^CONFIG_CLIP_COMPACT_OPUS=y' "$2/clip/zephyr/.config"
i=0
for build in "$@"; do
    i=$((i + 1))
    "$cc" -DTEST_COMPACT=$((i - 1)) -mcpu=cortex-m33 -mfpu=fpv5-sp-d16 -mfloat-abi=hard \
        -I"$dir/../../../../lib/opus/opus/include" -flto -ffunction-sections -fdata-sections \
        -Wl,--gc-sections -nostartfiles -T "$dir/m.ld" -Oz "$dir/start.c" "$dir/enc.c" \
        "$build/clip/modules/respeaker_clip/lib/opus/libopus_codec.a" -lm -o "$tmp/test.elf"
    timeout 120 qemu-system-arm -M mps2-an505 -nographic -semihosting \
        -kernel "$tmp/test.elf" >"$tmp/$i" 2>&1
    test "$(tail -c 4 "$tmp/$i")" = DONE || { tail -c 100 "$tmp/$i" >&2; exit 1; }
done
cmp "$tmp/1" "$tmp/2"
echo "Matched 964 Opus frames (mono/stereo, complexity 0/1, 20 ms)."
