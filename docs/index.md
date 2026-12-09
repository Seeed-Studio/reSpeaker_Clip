---
layout: home

hero:
  name: reSpeaker Clip
  text: Firmware Documentation
  tagline: Open-source Zephyr firmware for a wearable voice recorder — BLE, Wi-Fi and USB, one documented AT-command protocol, CRC-verified file transfer.
  actions:
    - theme: brand
      text: Get Started
      link: /getting-started
    - theme: alt
      text: AT Protocol
      link: /protocol
    - theme: alt
      text: GitHub
      link: https://github.com/Seeed-Studio/reSpeaker_Clip

features:
  - title: Getting Started
    details: Use the device, upgrade the firmware over USB, or build and flash it yourself.
    link: /getting-started
  - title: AT Command Protocol
    details: The JSON command set shared by BLE, USB CDC and UDP — recording, sessions, downloads, configuration and diagnostics.
    link: /protocol
  - title: UDP File Transfer
    details: Wi-Fi file transfer with per-file CRC32, ACK and retransmission — the same protocol in AP and STA mode.
    link: /udp_protocol
  - title: Firmware Upgrade
    details: USB serial DFU without opening the case, BLE OTA, or a programmer when you have one.
    link: /usb_dfu
  - title: Custom Apps
    details: Build your own Zephyr app on the board — sysbuild defaults, signing, OTA and recovery.
    link: /custom_app_guide
  - title: Troubleshooting
    details: Symptom, cause and fix for build, console, runtime, storage and recovery problems.
    link: /troubleshooting
---

## Where do I start?

| I want to... | Go to |
|--------------|-------|
| Use the device for the first time | [Getting Started](./getting-started.md) |
| Upgrade a device in the field | [Firmware Upgrade](./usb_dfu.md) |
| Build a phone or desktop client | [AT Protocol](./protocol.md), [UDP Protocol](./udp_protocol.md), [mobile SDKs](https://github.com/Seeed-Studio/reSpeaker_Clip/tree/main/mobile) |
| Script the device from Python | [Python SDK quick start](./getting-started.md#python-sdk) |
| Start firmware development | [Build from source](./getting-started.md#build-from-source), [application guide](https://github.com/Seeed-Studio/reSpeaker_Clip/tree/main/applications/clip), [Architecture](./architecture.md) |
| Build my own app on the Clip board | [Custom App Guide](./custom_app_guide.md) |
| Understand the hardware and the board | [Architecture §10](./architecture.md#10-hardware-interfaces), [hardware test firmware](https://github.com/Seeed-Studio/reSpeaker_Clip/tree/main/tests/clip) |
| Publish a release | [Release Process](./release_process.md) |
| Debug power draw | [Power Management](./power.md) |
| Fix a stuck device or a common error | [Troubleshooting](./troubleshooting.md) |
| See what changed in a version | [Release Notes](./release_notes/) |

## Two things worth knowing up front

- **The device is closed.** The reSpeaker Clip ships in an enclosed housing, so
  the SWD pads are not reachable for end users. Firmware upgrades go over USB
  or BLE — no probe, no opening the case.
- **The same commands everywhere.** BLE, the USB CDC serial port and Wi-Fi UDP
  all speak the same JSON AT commands; a client written for one transport works
  on the others. See the [AT protocol](./protocol.md).
