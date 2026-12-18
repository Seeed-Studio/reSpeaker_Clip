---
description: "Build with the reSpeaker Clip: the AT command protocol over Bluetooth LE, Wi-Fi and USB, the Python SDK, the mobile SDKs, live audio streaming, and the repository map."
---

# For Developers

Everything the reSpeaker Clip can do is exposed as JSON **AT commands** over
Bluetooth LE, Wi-Fi and USB, and every layer built on top of that is open:
the phone app, the mobile SDKs, the Python SDK and tools, and the firmware
itself. This section is about using and changing those layers.

## Pick your path

| You want to… | Use | Written in |
|--------------|-----|------------|
| Control a Clip from a script, a notebook or a server | [Python SDK](python-sdk.md) | Python |
| Use the command-line tools: `clip-cli`, terminals, sync scripts, a browser panel | [Python library and tools](python-lib.md) | Python |
| Receive live audio while it is recorded | [RTC live streaming](rtc-streaming.md) | Python |
| Build your own phone app | [Mobile SDK](mobile-sdk.md) — Flutter, Android, iOS | Dart, Kotlin, Swift |
| Write a client for another platform | [AT command protocol](../protocol/index.md) | any language |
| Change what the device itself does | [Firmware](../firmware/build.md) | C on Zephyr RTOS |
| Let an AI coding agent do the firmware work | the `skills/clip-dev` skill in this repository | — |

## How the pieces fit

<figure>
  <img src="../assets/diagrams/transports.svg" alt="Three clients over BLE GATT, Wi-Fi UDP and USB CDC feed one AT server, whose handlers post to the event system; answers return on the same transport">
  <figcaption>One command set, three transports. Every client — the app, an SDK, a script — ends up in the same AT server.</figcaption>
</figure>

A client sends a command such as `AT+GSTAT`; the device answers with JSON. A
download is a stream of binary frames after an `AT+DOWNLOAD`. Nothing else is
needed to build a client, which is why the same device works with the phone
app, the Python tools and anything you write yourself.

## The repository

| Directory | What it is |
|-----------|------------|
| `applications/clip/` | The firmware of the device: application, Kconfig, board linker scripts |
| `boards/seeed/clip/` | Board support: device trees, partitions, MCUboot and sysbuild configuration |
| `sdk/` | The Python SDK (`respeaker-clip-sdk`) with its command-line tools |
| `mobile/` | The SenseCraft Voice app and the Flutter, Android and iOS SDKs |
| `applications/clip/tests/` | The older Python library, its command-line tools, and the host test suite |
| `lib/`, `drivers/` | Opus, SpeexDSP, Lua and the USB DFU trigger; the button and OLED drivers |
| `samples/` | Eleven enclosed-case-ready demos with a USB CDC console and `clip.dfu` flashing — see [`samples/README.md`](https://github.com/Seeed-Studio/reSpeaker_Clip/blob/main/samples/README.md) |
| `tests/` | Ten firmware test images: the hardware test, BLE DTM, Wi-Fi radio test, Wi-Fi shell, two throughput tests, Wi-Fi/BLE coexistence, battery cycling, suspend-to-RAM, the reference board |
| `patches/mcuboot/` | The MCUboot patches: OLED display, recovery rules, factory commands |
| `skills/` | Instructions for AI coding agents: `clip-dev` for firmware, `clip-sdk` for the Python SDK |
| `docs/` | This documentation |

## Ground rules

- **The firmware is the contract.** These pages describe the code in this
  repository. When a page and the source disagree, the source wins — and the
  page should be fixed.
- **Do not break the response shape.** Success is `{"ok":true,"data":{...}}`,
  failure is `{"ok":false,"msg":"..."}`. Every client depends on it.
- **Version matters.** Commands are added release by release — router mode
  (`AT+WSTA`) and the sync-server setting (`AT+UDP`) exist since firmware
  1.0.0, as experimental features. Check `AT+VERSION` and read the notes of the version you target — or
  switch this documentation to that release with the **Version** menu; every
  release from 1.0.0 on keeps its own copy of these pages.

## Tutorials and examples

- [RTC live streaming](rtc-streaming.md) — from a minimal receiver to a live
  spectrum.
- [Add a custom AT command](../firmware/extend-at.md) — the firmware side.
- [Tutorials and showcase](tutorials.md) — what other people built with the
  Clip, and where to find their guides.
