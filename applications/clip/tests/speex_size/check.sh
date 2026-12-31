#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Compare two Clip sysbuild directories, one built with
# -Dclip_CONFIG_CLIP_COMPACT_SPEEXDSP=n and the other with the default configuration.
set -eu
test "$#" -eq 2 || { echo "usage: $0 reference-build compact-build" >&2; exit 2; }
dir=$(CDPATH='' cd "$(dirname "$0")" && pwd)
cc="${ZEPHYR_SDK_INSTALL_DIR:?Set the Zephyr SDK directory}/arm-zephyr-eabi/bin/arm-zephyr-eabi-gcc"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
ulimit -c 0
grep -q '^# CONFIG_CLIP_COMPACT_SPEEXDSP is not set' "$1/clip/zephyr/.config"
grep -q '^CONFIG_CLIP_COMPACT_SPEEXDSP=y' "$2/clip/zephyr/.config"
i=0
for build in "$@"; do
    i=$((i + 1))
    "$cc" -mcpu=cortex-m33 -mfpu=fpv5-sp-d16 -mfloat-abi=hard \
        -I"${ZEPHYR_BASE:?Set ZEPHYR_BASE}/include" -I"$dir/../../../../lib/speexdsp/speexdsp/include" -flto -ffunction-sections -fdata-sections \
        -Wl,--gc-sections -nostartfiles -T "$dir/../opus_size/m.ld" -Oz "$dir/../opus_size/start.c" "$dir/pcm.c" \
        "$build/clip/modules/respeaker_clip/lib/speexdsp/libspeexdsp.a" -Wl,--defsym,end=0x38050000 --specs=nosys.specs -lm -o "$tmp/test.elf"
    timeout 120 qemu-system-arm -M mps2-an505 -nographic -semihosting \
        -kernel "$tmp/test.elf" >"$tmp/$i" 2>&1
    test "$(tail -c 4 "$tmp/$i")" = DONE || { tail -c 100 "$tmp/$i" >&2; exit 1; }
    test "$(wc -c < "$tmp/$i")" -eq 1159204  # 900 * (640 PCM bytes + 4 status bytes) in hex, plus DONE
done
cmp "$tmp/1" "$tmp/2"
echo "Matched 900 SpeexDSP frames and return values."
