# Dual PDM Microphone VU Meter

Real-time audio capture from the reSpeaker Clip's dual PDM microphone array (`dmic0`, 16 kHz, 16-bit stereo, 20 ms frames) with two live OLED visualizers and a live ASCII level meter over USB serial.

## Peripherals Used

- **Dual PDM Microphone Array** (`dmic0` / `PDM0`) powered via `NPM1300 LDO1` (1.8 V) and `P1.14` (`PDM_EN` level shifter) using `clip_mic_power(true)` from `<clip_board.h>`
- **CH1115 OLED** — ~25 fps live animation:
  - **Mode 0 (`MIC WAVE`)**: scrolling 14-bar voice level wave
  - **Mode 1 (`MIC L/R`)**: stereo Left / Right VU bars with falling peak-hold markers
- **User Button** — single-click toggles between Mode 0 and Mode 1
- **USB CDC console** — prints `L:xx% R:xx% [####......]` four times per second

## Build

Prerequisites: an NCS v3.3.0 workspace with the board's MCUboot patches applied (see [Build the firmware](../../README.md#build-the-firmware)).

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)

west build --build-dir build-vu --pristine --board clip/nrf5340/cpuapp samples/mic_vu_meter
```

## Flash & Try (Charging Base USB)

```sh
clip.dfu build-vu/mic_vu_meter/zephyr/zephyr.signed.bin
```

Speak, clap, or tap near the Clip microphones and watch the OLED bars react immediately. Single-click the button to switch between the 14-bar voice wave and the L/R stereo VU meter.

## Return to Official Firmware

```sh
clip.dfu clip-v1.0.0-production-signed.bin
```
