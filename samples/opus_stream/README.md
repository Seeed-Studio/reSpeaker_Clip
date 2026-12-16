# Opus Streaming Encoder

Real-time audio encoding and streaming sample: captures the dual PDM microphone array, optionally runs SpeexDSP noise suppression / dereverb, encodes 20 ms frames with Opus 1.5 (`lib/opus`), and streams compressed frames over the USB CDC serial port (or BLE / SD card).

## Peripherals Used

- **Dual PDM Microphone Array** (`dmic0` + `NPM1300 LDO1` + `P1.14`)
- **Opus 1.5 (`CONFIG_OPUS_CODEC=y`) + SpeexDSP (`CONFIG_SPEEXDSP=y`)**
- **USB CDC ACM** (`cdc_acm_uart`) — interactive control keys + Opus hex stream
- **CH1115 OLED** — boot & ready screen
- **Optional**: microSD card (`NPM1300 LDO2`) and BLE streaming

## Build

Prerequisites: an NCS v3.3.0 workspace with the board's MCUboot patches applied (see [Build the firmware](../../README.md#build-the-firmware)).

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)

west build --build-dir build-opus --pristine --board clip/nrf5340/cpuapp samples/opus_stream
```

## Flash & Run (Charging Base USB)

```sh
clip.dfu build-opus/opus_stream/zephyr/zephyr.signed.bin
```

### Interactive Keys (USB Serial Terminal)

| Key | Action |
|---|---|
| `1` / `2` / `3` | Switch audio mode: `mono` (left) / `stereo` / `merge` (L+R) |
| `p` | Toggle SpeexDSP noise suppression + dereverb |
| `u` / `d` / `b` | Toggle USB serial / microSD / BLE output targets |
| `l` | List recordings on `/SD:` |
| `s` / `e` / `q` | Start / stop / quit |

### Receive & Decode to WAV on PC

```sh
pip install pyserial opuslib

# Replace /dev/ttyACM0 with the port printed by `clip.dfu --ports`
python3 samples/opus_stream/receive_opus.py /dev/ttyACM0 115200 . --mode merge
```

Press `Ctrl+C` to stop; the script saves `recording_YYYYMMDD_HHMMSS.wav`.

## Return to Official Firmware

```sh
clip.dfu clip-v1.0.0-production-signed.bin
```
