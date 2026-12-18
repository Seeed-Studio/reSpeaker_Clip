---
description: "The reSpeaker Clip firmware: a Zephyr RTOS application for the nRF5340 with a nRF7002 Wi-Fi radio. What it does, its layers, its limits, where to read more."
---

# Firmware

The reSpeaker Clip runs a Zephyr RTOS application on the nRF5340 — the
application core for everything the device does, the network core as its
Bluetooth controller — with an nRF7002 for Wi-Fi. The firmware is in this
repository, builds with the nRF Connect SDK, and is organised so that the
device can be changed at every level: the audio path, the user interface, the
protocol, the power behaviour.

<figure>
  <img src="../assets/diagrams/firmware-layers.svg" alt="Five layers: application, service, processing, drivers, Zephyr and NCS, each with its modules">
  <figcaption>Five layers, each depending only on the one below. A button press or an AT command becomes an event; only the application layer changes the state.</figcaption>
</figure>

## What the firmware does

| Capability | How it is used | Main source |
|------------|----------------|-------------|
| **Recording** | Action Button or `AT+START` / `AT+STOP`, pause and resume, bookmarks with `AT+MARK`; two modes, *normal* and *enhanced* | `clip_event.c`, `audio.c`, `button.c` |
| **Audio** | PDM microphones → delay-aligned merge → high-pass → integer AGC → limiter → noise suppression and dereverberation in enhanced mode → Opus, 32 kbps mono at 16 kHz | `audio.c` |
| **Storage** | One session per recording on the microSD card: five-minute files, `session.json`, `marks.bin`; the card is powered down when idle | `storage.c` |
| **Transfer** | Download over Bluetooth LE or Wi-Fi UDP, with CRC32 checks, resume from a file and, on UDP, repair of lost frames | `transfer.c`, `transport*.c` |
| **Wi-Fi** | Its own access point `ClipAP_XXXX`, or router mode with `AT+WSTA` (the networks in range with `AT+WSCAN`); a sync server can be told with `AT+UDP` — router mode and the sync server are experimental in 1.0.0 | `wifi.c`, `wifi_udp.c`, `udp_push.c` |
| **Commands** | 36 AT commands with JSON answers, the same on BLE, UDP and USB | `at_server.c`, `at_commands.c` |
| **Display and haptics** | OLED status bar, recording animation, pairing guide, power-off screen, error text, update progress; vibration patterns | `display.c`, `haptic.c` |
| **Live stream** | RTC: encoded audio goes straight to BLE instead of the card (`AT+START=rtc`) | `rtc_stream.c` |
| **Power** | DCDC regulators, idle gating, a production image without the console: about 350 µA idle at 3.7 V; fuel gauge and automatic power-off | `battery.c`, `config.c` |
| **Updates** | MCUboot in overwrite-only mode; BLE OTA and USB serial recovery; progress on the OLED | `boards/seeed/clip/`, `patches/mcuboot/` |
| **Settings** | LittleFS on the external SPI flash: 18 keys of its own, the Bluetooth bond, the serial-number mirror | `config.c` |

## Two images from one source

| Variant | Console | Use |
|---------|---------|-----|
| **Debug** | UART console on; logs also written to the SD card | Development, field debugging |
| **Production** | Console off | Battery life, the shipped firmware |

Both are sysbuild images — bootloader, application core and network-core
controller — produced by one `west build`; see [Build and Flash](build.md).

## Limits to keep in mind

- **Image size.** The signed app image must stay at or below 950 272 bytes,
  because the factory serial-number page sits at `0xFE000` inside the primary
  slot. The link fails otherwise. At 1.0.0 the debug image is 928 012 bytes —
  21.7 KB below the limit, a room the Wi-Fi supplicant's own debug output gave
  up (it is compiled out; the application's logs and the firmware's Wi-Fi
  diagnostics stay). When the budget is hit again, cut logging first: the
  remaining log lines are worth about 80 bytes each, string included.
- **Memory.** 440 KB of SRAM, about 2.5 KB of it free at link time, with a
  70 912-byte heap that the Opus encoder and the Wi-Fi bring-up share — the
  codec state is released at every recording stop for that reason.
- **One bond.** One Bluetooth connection, one bond; the production image does
  not let a second phone take a paired device over. The debug image does, and
  stores its bonds in a different record: an update that switches between the
  two images drops the bond (pair again), one within an image keeps it.
- **Wi-Fi excludes recording.** `AT+START` is refused while Wi-Fi is up, in
  both modes, and Wi-Fi cannot be started while a recording runs or is paused.
  The heap would hold a normal-mode recording beside a Wi-Fi session, but not
  one in enhanced mode (the numbers are in the architecture page, §9.1).
- **Nothing is recognised on the device.** The firmware records and streams;
  speech-to-text runs elsewhere.

## In this section

- [Build and Flash](build.md) — toolchain, build, flash, console, image budget.
- [Architecture](architecture/index.md) — the overview, with links to its
  pages: modules, data flow and state machines, threads and memory, hardware
  interfaces and configuration.
- [Power Management](power.md) — the idle budget and the regulator map.
- [Add a Custom AT Command](extend-at.md) — the protocol from the firmware side.
- [Custom App Guide](custom-app.md) — your own application on this board:
  sysbuild defaults, signing, OTA, recovery.
- [Testing](testing.md) — host test suites, the hardware test images, audio
  quality.
- [Release Process](release.md) — versions, artifacts, tagging and CI.
- [Troubleshooting](troubleshooting.md) — build, console, runtime, storage,
  recovery.

For the device in the field, start with the
[Firmware Upgrade guide](../guide/firmware-update.md) instead.
