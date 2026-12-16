# reSpeaker Clip Firmware Samples

Eleven standalone, progressive Zephyr applications built for the **Seeed reSpeaker Clip** (`clip/nrf5340/cpuapp`, NCS v3.3.0).

Every sample in this directory is designed for **enclosed-case development** — you do **not** need a J-Link debugger or internal UART wires:

- **One-command USB flashing**: every sample boots through the board's MCUboot bootloader with the 1200-baud USB DFU trigger enabled (`CONFIG_CLIP_USB_DFU=y`). Flash any sample — or return to the official firmware — over the charging base USB cable with `clip.dfu`.
- **USB CDC console out of the box**: every sample routes its console (and shell, where enabled) to the USB CDC ACM serial port (`2886:0069`) via `boards/clip_nrf5340_cpuapp.overlay`.
- **Board helpers included**: all apps automatically have access to `<clip_oled.h>` (88x48 CH1115 OLED framebuffer + 5x7 font) and `<clip_board.h>` (haptic motor, mic LDO1, SD LDO2 power-gating, USB console helpers, FICR chip ID).

> Looking for RF/throughput/power measurement harnesses (`wifi_ap_iperf`, `wifi_sta_iperf`, `wifi_ble_coex`, `suspend_to_ram`)? Those live under [`tests/`](../tests/) alongside the hardware test suite.

## Sample Catalog

### Getting Started & Hardware Basics

| Sample | What it demonstrates | Peripherals | Signed size |
|---|---|---|---|
| [`hello_world`](hello_world/) | Minimal starter template (`cp -r` this to start a new app): USB CDC greeting & heartbeat | USB CDC | ~61 KB |
| [`oled_button_haptic`](oled_button_haptic/) | 3-page OLED UI, button gestures (1x/2x/1s/3s), haptic pulses, NPM1300 battery/charging sensors | OLED, Button, Haptic, PMIC | ~92 KB |
| [`sd_card_storage`](sd_card_storage/) | microSD FAT filesystem with clean NPM1300 LDO2 + SPI4 power-gating and interactive USB menu | microSD (SPI4), LDO2, OLED | ~103 KB |
| [`usb_mass_storage`](usb_mass_storage/) | The Clip as a USB card reader for its microSD card (USB MSC LUN `Seeed Clip SD`) with a CDC console beside it; click to eject / re-enable | USB MSC + CDC, microSD, OLED, Button, Haptic | ~107 KB |

### Audio & DSP

| Sample | What it demonstrates | Peripherals | Signed size |
|---|---|---|---|
| [`mic_vu_meter`](mic_vu_meter/) | Dual PDM microphone live capture with animated 14-bar OLED wave & stereo L/R VU meter | Dual PDM mic, LDO1, OLED, Button | ~86 KB |
| [`opus_stream`](opus_stream/) | PDM mic + Opus 1.5 (+ SpeexDSP) real-time streaming to PC (`receive_opus.py` -> WAV) | Dual PDM mic, Opus, SpeexDSP, OLED | ~319 KB |
| [`voice_recorder`](voice_recorder/) | Standalone Opus voice recorder: click to record `/SD:/DEMO_REC/rec_NNN.opus` (`decode_rec.py` -> WAV) | PDM mic, Opus, SD card, OLED, Button, Haptic | ~225 KB |

### Wireless (BLE & Wi-Fi)

| Sample | What it demonstrates | Peripherals | Signed size |
|---|---|---|---|
| [`ble_peripheral`](ble_peripheral/) | Custom 128-bit BLE GATT service: Read JSON status, Write OLED/haptic commands, Notify button events (`ble_client.py`) | BLE (nRF5340 netcore), OLED, Button, Haptic, PMIC | ~160 KB |
| [`wifi_sta_scanner`](wifi_sta_scanner/) | Dual-band (2.4 GHz + 5 GHz) Wi-Fi scanner & DHCP station client with USB CDC shell and OLED IP display | nRF7002 Wi-Fi, OLED, Haptic | ~584 KB |
| [`wifi_http_files`](wifi_http_files/) | Wi-Fi AP (`ClipHTTP_XXXX`) + HTTP REST API & SD card Web file browser; SSID/password/IP shown on OLED | nRF7002 Wi-Fi, microSD, OLED | ~759 KB |

### Embedded Scripting

| Sample | What it demonstrates | Peripherals | Signed size |
|---|---|---|---|
| [`lua_repl`](lua_repl/) | Interactive Lua 5.5.0 REPL over USB CDC with built-in `clip.*` bindings (`oled_*`, `buzz`, `battery`, `uptime`) | Lua 5.5, OLED, Haptic, PMIC | ~230 KB |

## Quick Start (No J-Link Required)

### 1. Set up the NCS v3.3.0 environment

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)
```

Once per machine: the NCS v3.3.0 workspace **with the board's MCUboot patches
applied** — the samples boot under that bootloader and use its recovery rules;
see [Build the firmware](../README.md#build-the-firmware).

Install the Clip SDK with the serial DFU extra (once):

```sh
pip install -e "./sdk[dfu]"
```

### 2. Build any sample

```sh
west build --build-dir build-demo --pristine --board clip/nrf5340/cpuapp samples/oled_button_haptic
```

### 3. Flash over the charging base USB cable

Seat the Clip on its charging base, connect USB to your computer, and run:

```sh
clip.dfu build-demo/oled_button_haptic/zephyr/zephyr.signed.bin
```

If you are flashing **from the official Clip firmware** for the first time, enable USB on the device first (`AT+USB=on` via the SenseCraft Voice app or `clip.terminal`) — or enter bootloader recovery manually by holding the button while seating the Clip on USB power.

### 4. Open the USB serial console

```sh
# Linux (adjust ttyACM number — check with `clip.dfu --ports`)
minicom -D /dev/ttyACM0 -b 115200

# macOS
screen /dev/cu.usbmodem* 115200
```

### 5. Return to the official firmware anytime

```sh
clip.dfu clip-v1.0.0-production-signed.bin
```

## Optional: Using the `usb-console` Snippet in Your Own App

This module registers a board-scoped Zephyr snippet (`snippets/usb-console`) via `zephyr/module.yml`. Any app that normally logs to internal `uart0` can be switched to USB CDC at build time without editing its source:

```sh
west build -b clip/nrf5340/cpuapp -S usb-console <app_dir>
```

See [`docs/firmware/custom-app.md`](../docs/firmware/custom-app.md) for the complete custom-application guide (image size budget, signing keys, BLE OTA, and recovery).
