# Clip Opus size and packet regression check

Build the same application twice with the same NCS release, board and
snippet. From an NCS v3.3.0 shell at the repository root, run

```sh
export ZEPHYR_EXTRA_MODULES="$PWD"
export ZEPHYR_SDK_INSTALL_DIR="$HOME/.local/zephyr-sdk-0.16.5"
for variant in ref compact; do
    setting=y
    if [ "$variant" = ref ]; then setting=n; fi
    west build --sysbuild -b clip/nrf5340/cpuapp -d "build-opus-$variant" applications/clip -- \
        -DSNIPPET_ROOT="$PWD/applications/clip" -DSNIPPET=production \
        -Dclip_CONFIG_CLIP_COMPACT_OPUS="$setting"
    wc -c "build-opus-$variant/clip/zephyr/zephyr.signed.bin"
done
sh applications/clip/tests/opus_size/check.sh build-opus-ref build-opus-compact
```

The factory SN page starts at 0xFE000. The signed image begins at 0x16000
and must fit in 950272 bytes. Compare signed images, not archive sizes.

The check links the two ARM Opus libraries into separate Cortex-M33
semihosting programs and runs them with qemu-system-arm. It compares
packet lengths and bytes for silence, a square wave, impulses, noise
and a ramp at 16 kHz, 20 ms, mono/stereo, complexity 0 and 1.
It also checks the one-byte packet fallback and verifies that only the
compact build rejects disabling VBR.
The stereo cases exercise the codec independently of Clip's mono presets.
This test does not exercise the microphone, SpeexDSP, radio or real-time
deadlines. Also run both normal and enhanced modes on a board.

The production Clip encoder always requests 20 ms frames. If either preset
uses complexity 2 or higher the full NSQ path is compiled automatically.
Disable CONFIG_CLIP_COMPACT_OPUS when experimenting with longer frames.
Other applications using the same library retain its original paths.
