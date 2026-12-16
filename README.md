<img src="docs/assets/product/banner.webp" alt="reSpeaker Clip — Open Wearable AI Recorder: noise suppression with a two-microphone array, BLE 5.3 and Wi-Fi 6, 2 GB of local storage, open SDK and firmware" width="100%">

# reSpeaker Clip

[![Buy at Seeed Studio](https://img.shields.io/badge/Buy-Seeed%20Studio-43801a)](https://www.seeedstudio.com/respeaker-clip-wearable-ai-recorder.html)
[![firmware](https://github.com/Seeed-Studio/reSpeaker_Clip/actions/workflows/firmware.yml/badge.svg)](https://github.com/Seeed-Studio/reSpeaker_Clip/actions/workflows/firmware.yml)
[![firmware-images](https://github.com/Seeed-Studio/reSpeaker_Clip/actions/workflows/firmware-images.yml/badge.svg)](https://github.com/Seeed-Studio/reSpeaker_Clip/actions/workflows/firmware-images.yml)
[![python-tests](https://github.com/Seeed-Studio/reSpeaker_Clip/actions/workflows/python-tests.yml/badge.svg)](https://github.com/Seeed-Studio/reSpeaker_Clip/actions/workflows/python-tests.yml)
[![mobile-ci](https://github.com/Seeed-Studio/reSpeaker_Clip/actions/workflows/mobile-ci.yml/badge.svg)](https://github.com/Seeed-Studio/reSpeaker_Clip/actions/workflows/mobile-ci.yml)
[![Documentation](https://img.shields.io/badge/documentation-online-43801a)](https://seeed-studio.github.io/reSpeaker_Clip/)
[![Release](https://img.shields.io/github/v/release/Seeed-Studio/reSpeaker_Clip?include_prerelease)](https://github.com/Seeed-Studio/reSpeaker_Clip/releases)
[![License](https://img.shields.io/badge/license-Apache%202.0-blue.svg)](LICENSE)

**An open wearable AI recorder.** Clip it on, press one button, and it records
speech on its own — no phone has to be nearby. The companion app, or a few
lines of your own code, then turns the audio into transcripts and summaries
with the speech-to-text and language models you choose. Firmware, app, SDKs
and protocol are all open.

The device runs Zephyr RTOS on Nordic's nRF5340 and nRF7002. It syncs over
Bluetooth LE, Wi-Fi or USB, and answers to one documented set of JSON **AT
commands** on every transport — so whatever the app can do, a script of your
own can do as well.

[Documentation](https://seeed-studio.github.io/reSpeaker_Clip/) ·
[Quick Start](https://seeed-studio.github.io/reSpeaker_Clip/product/quick-start) ·
[AT Command Reference](https://seeed-studio.github.io/reSpeaker_Clip/protocol/at-commands) ·
[Product page](https://www.seeedstudio.com/respeaker-clip-wearable-ai-recorder.html) ·
[Seeed Wiki](https://wiki.seeedstudio.com/respeaker_clip_getting_started/)

## Highlights

| | |
|---|---|
| **One button, works alone** | Hold the Action Button for about a second to record; click it to mark a moment, double-click to pause. Recordings are stored on the device as Opus; the OLED and a vibration motor give feedback. |
| **Clearer speech** | Two PDM microphones. An *enhanced* mode adds noise suppression and dereverberation; *normal* mode trades it for the longest battery life. |
| **You choose the AI** | The app sends audio to the speech-to-text and language-model providers you configure — commercial cloud or a model on your own machine. |
| **Three ways in, one command set** | Bluetooth LE 5.3 · Wi-Fi 6, 2.4 and 5 GHz, as its own access point or on your router · USB serial. Every command, every answer is JSON. |
| **Open SDKs** | A Python SDK with command-line tools; Flutter, Android and iOS SDKs; the SenseCraft Voice app. |
| **Updatable in the field** | Signed firmware updates over Bluetooth or USB — no probe, no opened case. |
| **Built for battery** | About 350 µA at idle in the production image; 14–18 hours of recording per charge. |

## How it works

<img src="docs/assets/diagrams/user-workflow.svg" alt="Record on the Clip, sync to a phone or a computer over Bluetooth, Wi-Fi or USB, transcribe with a speech-to-text model, summarize with a language model, keep the audio, transcript and note" width="760">

1. **Record** — on the device, into its own storage.
2. **Sync** — the app pulls recordings over Bluetooth LE, or over Wi-Fi when
   there is a lot to transfer. A computer can do the same with the Python SDK
   or the command-line tools; over USB the storage mounts as a drive.
3. **Transcribe and summarize** — in the app, with the providers you picked.
4. **Keep** — play back, trim and export the audio, the transcript and the
   summary.

The device itself only records. Transcription and summaries run in the cloud
or on your own infrastructure, so you decide where your audio goes.

## Documentation

The full documentation is the website at
**<https://seeed-studio.github.io/reSpeaker_Clip/>**. Its source is the
[`docs/`](docs/README.md) directory of this repository.

| Section | What is in it | Start with |
|---------|---------------|------------|
| Product | What the Clip is, its hardware, what is in the box | [Quick Start](https://seeed-studio.github.io/reSpeaker_Clip/product/quick-start) |
| App | SenseCraft Voice: connect a device, sync recordings, transcribe and summarize, manage a device | [The app](https://seeed-studio.github.io/reSpeaker_Clip/app/) |
| Guide | Buttons and display, recording, Wi-Fi, USB, firmware updates, FAQ | [Firmware Update](https://seeed-studio.github.io/reSpeaker_Clip/guide/firmware-update) |
| Developers | Python SDK, Python library and tools, mobile SDKs, live audio streaming, tutorials | [For developers](https://seeed-studio.github.io/reSpeaker_Clip/developers/) |
| Protocol | AT command reference, BLE file transfer, states and events, UDP transfer, BLE OTA | [AT Command Reference](https://seeed-studio.github.io/reSpeaker_Clip/protocol/at-commands) |
| Firmware | Build and flash, architecture, power, extending and custom apps, testing, troubleshooting, release process | [Firmware](https://seeed-studio.github.io/reSpeaker_Clip/firmware/) |
| Release notes | One page per version | [Releases](https://seeed-studio.github.io/reSpeaker_Clip/release_notes/) |

Each firmware release from 1.0.0 on keeps its own copy of the documentation;
the **Version** menu of the site switches to the pages of the release a
device runs.

## Get started

### Use the device

Charge it, install the SenseCraft Voice app (Android 7.0 or iOS 15.6 and
later), add the Clip, and hold the button to record. The
[Quick Start](https://seeed-studio.github.io/reSpeaker_Clip/product/quick-start)
walks through the first ten minutes, up to the first summary.

### Control it from code

The Python SDK (`sdk/`) talks to the Clip over Bluetooth LE or Wi-Fi. The
Wi-Fi transport needs only the standard library.

```sh
cd sdk && python -m pip install -e '.[ble]'
```

```python
import asyncio
from clip import BleTransport, ClipClient

async def main() -> None:
    async with ClipClient(BleTransport(name="Clip")) as clip:
        print(await clip.status())                      # state, battery, free space
        await clip.start_recording(mode="enhanced")
        await asyncio.sleep(30)
        await clip.stop_recording()
        sessions = await clip.list_all_sessions()       # newest first
        print((await clip.download_session(sessions[0].id, "recordings")).files)

asyncio.run(main())
```

It also installs command-line tools for the everyday tasks —
`clip.terminal`, `clip.record`, `clip.sync`, `clip.sync-server`, `clip.stream`,
`clip.wifi`, `clip.web`, `clip.dfu` and the JSON-oriented `clip-sdk`. Details:
[Python SDK](https://seeed-studio.github.io/reSpeaker_Clip/developers/python-sdk).

### Build your own app

The mobile SDKs (`mobile/sdk/`) offer the same commands to Flutter, Android
and iOS apps, including Wi-Fi sync and firmware updates; `mobile/app/` is the
SenseCraft Voice app itself. See
[Mobile SDK](https://seeed-studio.github.io/reSpeaker_Clip/developers/mobile-sdk)
and [mobile/README.md](mobile/README.md).

### Build the firmware

You need an nRF Connect SDK **v3.3.0** workspace and the Zephyr SDK 0.17.0;
this repository is a Zephyr module, not a west workspace. The board's five
**MCUboot patches** go into that workspace once: they give the bootloader its
OLED status screen, its recovery rules and its erase commands.

```sh
west init -m https://github.com/nrfconnect/sdk-nrf --mr v3.3.0 ~/ncs/v3.3.0
cd ~/ncs/v3.3.0 && west update && west sdk install --sdk-version 0.17.0
pip install -r zephyr/scripts/requirements-base.txt -r nrf/scripts/requirements.txt
git clone https://github.com/Seeed-Studio/reSpeaker_Clip.git

for p in reSpeaker_Clip/patches/mcuboot/0*.patch; do
  git -C bootloader/mcuboot apply --check "$p" 2>/dev/null && git -C bootloader/mcuboot apply "$p"
done
git -C bootloader/mcuboot status --short     # eight lines: six patched files, two new ones
```

The loop skips a patch silently when its check fails, so count the lines.
**Without the patches the build still succeeds** — with a bootloader that has
no screen, enters recovery on a long press even on battery, and cannot erase
the card or the settings. Apply them again after a fresh NCS install or a
`west update` that moved `bootloader/mcuboot`.

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
cd reSpeaker_Clip
export ZEPHYR_EXTRA_MODULES=$(pwd)     # required: an env var, not a -D

# Debug image: UART console on, logs also written to the SD card
west build --build-dir build-clip --board clip/nrf5340/cpuapp applications/clip

# Production image: console off, lowest idle power
west build --build-dir build-clip-prod --board clip/nrf5340/cpuapp applications/clip \
  -- -DSNIPPET_ROOT=$(pwd)/applications/clip -DSNIPPET=production

# Flash with a J-Link probe on the SWD pads
west flash --build-dir build-clip && nrfutil device reset
```

`west flash --reset` does not work on this board. The board identifier is
`clip/nrf5340/cpuapp`. What each patch changes, and how to change one:
[Build and Flash](https://seeed-studio.github.io/reSpeaker_Clip/firmware/build#the-mcuboot-patches)
and [patches/mcuboot/README.md](patches/mcuboot/README.md).

A device in the field is updated over Bluetooth or USB instead — the Clip
ships in a closed housing:
[Firmware Update](https://seeed-studio.github.io/reSpeaker_Clip/guide/firmware-update).

## The protocol in one look

Everything the device does is an AT command, and every answer is JSON. This
is the same over the Bluetooth GATT service, the Wi-Fi UDP port and the USB
serial port.

```text
App:    AT+GSTAT
Device: {"ok":true,"data":{"state":"IDLE","recording":false,"battery":85,"charging":true,"mode":"normal",...}}

App:    AT+START
Device: {"ok":true,"data":{"session":"20240203100000",...}}
Device: {"event":"state","state":"RECORDING","session":"20240203100000"}

App:    AT+MARK
Device: {"ok":true,"data":{"offset":45}}

App:    AT+STOP
Device: {"ok":true,"data":{"duration":600,...}}

App:    AT+DOWNLOAD=20240203100000
Device: <FILE_START "0001.opus" size=2400>
Device: <DATA seq=0 len=239 payload=...>
...
```

The reference with every command, the binary file-transfer frames, the
events and the error codes is the
[Protocol section](https://seeed-studio.github.io/reSpeaker_Clip/protocol/).

## Hardware

| | |
|---|---|
| Main controller | nRF5340 — the application core runs the firmware, the network core the Bluetooth LE 5.3 controller |
| Wi-Fi | nRF7002 — Wi-Fi 6, 2.4 and 5 GHz, access point or station |
| Microphones | 2 × PDM, merged to 16 kHz mono |
| Display and feedback | CH1115 OLED, 88 × 48 pixels; vibration motor |
| Storage | microSD card inside the housing (FAT32; 2 GB in the product) and 8 MB of SPI flash for settings and firmware update slots |
| Power | nPM1300 power manager with the nRF Fuel Gauge; 240 mAh Li-Po battery |
| USB | CDC ACM serial port (AT commands) and SD-card mass storage, through the magnetic charging base |

Pins, buses and regulators:
[Architecture](https://seeed-studio.github.io/reSpeaker_Clip/firmware/architecture/)
and [Power Management](https://seeed-studio.github.io/reSpeaker_Clip/firmware/power).
Drawings and the 3D model: [Hardware](https://seeed-studio.github.io/reSpeaker_Clip/product/hardware).

## Repository layout

| Path | What it is |
|------|------------|
| `applications/clip/` | The firmware: audio, storage, file transfer, AT commands, UI, connectivity |
| `boards/seeed/clip/` | Board support: device trees, partitions, MCUboot and sysbuild configuration |
| `patches/mcuboot/` | The MCUboot patches: OLED display, recovery rules, factory commands |
| `lib/`, `drivers/` | Opus, SpeexDSP, Lua, the USB DFU trigger; the button driver |
| `sdk/` | The Python SDK (`respeaker-clip-sdk`) and its command-line tools |
| `mobile/` | The SenseCraft Voice app, and the Flutter, Android and iOS SDKs |
| `applications/clip/tests/` | The older Python library, its tools, and the host test suite |
| `samples/` | Eleven enclosed-case-ready demos (USB CDC console + `clip.dfu` flashing), from `hello_world` to Wi-Fi, BLE, Opus and Lua — see [`samples/README.md`](samples/README.md) |
| `tests/` | Hardware test images: hardware test, BLE DTM, Wi-Fi radio, Wi-Fi shell, battery cycling |
| `skills/` | Instructions for AI coding agents: `clip-dev` for the firmware, `clip-sdk` for the Python SDK |
| `docs/` | This documentation |

## Testing

```sh
# Python SDK — no device needed
cd sdk && python -m pip install -e '.[dev,ble,dfu,web]' && pytest

# Older Python library — the unit tests need no device
cd applications/clip/tests && python -m pip install -r requirements.txt pytest pytest-asyncio && pytest -m unit

# The app — analysis and widget tests
cd mobile/app && flutter analyze --no-pub && flutter test --no-pub

# A hardware test image, flashed with a probe
west build --build-dir build-test --pristine --board clip/nrf5340/cpuapp tests/clip
west flash --build-dir build-test && nrfutil device reset
```

CI runs on pull requests and on pushes to `main` and the release branches:
it compiles the application and every sample and test image, runs both Python
host suites, and analyzes and unit-tests the mobile SDKs and the app. The
device suites are not run there. What each image is for, and the audio quality
standard: [Testing](https://seeed-studio.github.io/reSpeaker_Clip/firmware/testing).

## Contributing

Code must compile with zero warnings, and documentation is updated together
with the code it describes. See [CONTRIBUTING.md](CONTRIBUTING.md) and
[CLAUDE.md](CLAUDE.md), which also lists the known pitfalls of the board.

The product name is spelled **reSpeaker** (lowercase *r*).

## License

The firmware, the SDKs and the app are licensed under the
[Apache License 2.0](LICENSE). The mobile SDKs carry the same license in
`mobile/sdk/*/LICENSE`. Third-party libraries — Opus, SpeexDSP, Lua — keep
their own licenses.

## Acknowledgements

- [Nordic Semiconductor](https://www.nordicsemi.com/) — nRF Connect SDK, nRF5340, nRF7002, nPM1300
- [Zephyr Project](https://zephyrproject.org/) — RTOS
- [Seeed Studio](https://www.seeedstudio.com/) — reSpeaker Clip hardware

## References

- [nRF Connect SDK](https://docs.nordicsemi.com/bundle/ncs-latest/page/nrf/index.html) — this firmware targets NCS v3.3.0
- [Zephyr Project](https://docs.zephyrproject.org/) — Zephyr RTOS documentation
- [nRF5340](https://www.nordicsemi.com/Products/nRF5340) · [nRF7002](https://www.nordicsemi.com/Products/nRF7002) · [nPM1300](https://www.nordicsemi.com/Products/nPM1300) — product pages
