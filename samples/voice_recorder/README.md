# Standalone Opus Voice Recorder

A clean, self-contained (~300 lines) voice recorder built on the reSpeaker Clip hardware — a hackable starting point if you want to build your own custom audio recorder, wake-word logger, or field sensor without modifying the full production firmware.

## What It Does

- **Single click** (or press `r` over USB serial): starts recording
  - Powers on `NPM1300 LDO2` and mounts `/SD:`
  - Creates the next file `/SD:/DEMO_REC/rec_001.opus`, `rec_002.opus`, ...
  - Powers on `NPM1300 LDO1` + `P1.14`, captures 16 kHz stereo PDM audio, merges L+R to mono
  - Encodes 20 ms frames with Opus 1.5 at 32 kbps and writes length-prefixed frames (`[uint16 LE len][opus payload]`) via a 4 KB write buffer
  - Displays live `REC MM:SS`, KB written, and an audio level bar on the OLED
- **Single click again** (or press `s` / `r` / space over USB): stops cleanly, flushes and closes the file, powers down both mic LDO1 and SD LDO2, and plays a double haptic buzz.

## Build

Prerequisites: an NCS v3.3.0 workspace with the board's MCUboot patches applied (see [Build the firmware](../../README.md#build-the-firmware)).

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)

west build --build-dir build-rec --pristine --board clip/nrf5340/cpuapp samples/voice_recorder
```

## Flash & Try (Charging Base USB)

```sh
clip.dfu build-rec/voice_recorder/zephyr/zephyr.signed.bin
```

Click the button to record for a few seconds, click again to save.

### Decode Recorded `.opus` Files to WAV

Copy `/DEMO_REC/rec_001.opus` off the microSD card (for example by flashing back to official firmware and enabling USB Mass Storage `AT+USB=on`, or via `samples/wifi_http_files`), then run:

```sh
pip install opuslib
python3 samples/voice_recorder/decode_rec.py rec_001.opus rec_001.wav
```

## Return to Official Firmware

```sh
clip.dfu clip-v1.0.0-production-signed.bin
```
