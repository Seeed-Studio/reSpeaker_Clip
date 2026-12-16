# Clip Application

The reSpeaker Clip firmware: a wearable voice recorder on the Nordic nRF5340.
It records two PDM microphones as Opus onto the SD card, shows its state on an
OLED, and exposes everything the device can do as JSON **AT commands** over
three transports — BLE, Wi-Fi (UDP) and USB CDC serial. For the product, the
phone app and the repository as a whole, see the
[repo README](../../README.md).

## Build

The app builds as a Zephyr **sysbuild** (MCUboot + app core + network-core
radio) — no per-app sysbuild config is needed, the board provides it all.
The NCS tree must carry the board's **MCUboot patches** (`patches/mcuboot/`),
or the bootloader in that image has no OLED UI, no VBUS gate on recovery and
no erase commands — see
[Build and Flash](../../docs/firmware/build.md#the-mcuboot-patches).

```sh
# 1. Source NCS v3.3.0 (the only supported SDK)
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh

# 2. Module path (REQUIRED, must be an env var — Kconfig runs before CMake)
export ZEPHYR_EXTRA_MODULES=$(pwd)   # run from the repo root

# 3. Debug build (UART console + SD log on)
west build --build-dir build-clip --board clip/nrf5340/cpuapp applications/clip
```

**Production build** (low power, console off — about 350 µA at idle, 3.7 V) —
the snippet lives in `applications/clip/snippets/`; under sysbuild the app dir
is not on the snippet search path, so `SNIPPET_ROOT` (absolute) must point at
it:

```sh
west build --build-dir build-clip-prod --board clip/nrf5340/cpuapp applications/clip \
  -- -DSNIPPET_ROOT=$(pwd)/applications/clip -DSNIPPET=production
```

The signed image must stay at or below 950 272 bytes: the factory
serial-number page sits inside the primary slot (`linker/sn_reserve.ld`).

## Flash

```sh
west flash --build-dir build-clip && nrfutil device reset
```

> `west flash --reset` does NOT work on this board — always reset with
> `nrfutil device reset` after flashing.

A device in its housing is updated over BLE or USB instead — see
[Firmware Update](../../docs/guide/firmware-update.md).

## Serial Console

```sh
minicom -D /dev/ttyACM0 -b 921600
```

If a J-Link probe is also connected it takes `ttyACM0`; the Clip's USB serial
bridge is then `ttyACM1` — use whichever is the "USB Single Serial" port.
Logs are also written to the SD card (`/SD:/LOG`, rotating files) and can be
read after a fault; `AT+LOG=off|info|debug` sets the level.

## What is in `src/`

Event-driven, with one AT server in front of three transports:

| Area | Files |
|------|-------|
| Start-up and events | `main.c`, `clip_event.c` (the central dispatcher: async from button ISRs, sync from AT commands) |
| Audio | `audio.c` — PDM → mono merge → high-pass → AGC → Opus; SpeexDSP noise suppression and dereverberation in *enhanced* mode. `rtc_stream.c` — live Opus frames over BLE (`AT+START=RTC`) |
| Storage and transfer | `storage.c` — FAT on the SD card, sessions, bookmarks. `transfer.c` — download on its own thread; cancel, and resume from a file |
| Transports | `transport.c` over `transport_ble.c`, `transport_udp.c`, `usb_cdc.c` |
| AT commands | `at_server.c` (queue, parser, dispatch), `at_commands.c` (the handlers) |
| Connectivity | `ble.c`, `wifi.c` (access point and router modes), `wifi_udp.c`, `udp_push.c` (announcement to a sync server) |
| UI and power | `display.c`, `icons.c`, `button.c`, `haptic.c`, `battery.c` (nPM1300 + fuel gauge), `config.c`, `fault_record.c` |

The device is in `IDLE` or `RECORDING` (or `PAUSED`); a download runs beside
that and does not change the state.

- `Kconfig` — the application's options (`CONFIG_CLIP_*`)
- `prj.conf` — the enabled set
- `snippets/production/` — console and UART log backend off
- `linker/` — the bound under the serial-number page

The design is described in
[docs/firmware/architecture/index.md](../../docs/firmware/architecture/index.md).

## Connecting

All three transports carry the same commands
([docs/protocol/index.md](../../docs/protocol/index.md)):

| Transport | How to reach it |
|-----------|-----------------|
| BLE | Advertises as `Clip XXXX` (last 4 hex of the chip id); pairing is Just Works. Also the BLE OTA channel |
| Wi-Fi access point | SSID `ClipAP_XXXX`, password generated per device at first boot (read it with `AT+WIFI?`), IP `192.168.4.1`, UDP port `8089` |
| Wi-Fi router mode | `AT+WSTA=<ssid>,<psk>` joins a router; the UDP port then sits on the router-leased address. `AT+WSCAN` lists the networks in range, in pages |
| USB | CDC ACM serial AT channel (off until `AT+USB=on`) and the SD card as mass storage |

Large recordings download much faster over Wi-Fi
([docs/protocol/udp.md](../../docs/protocol/udp.md)); `AT+UDP=<ip>,<port>`
names a sync server on the LAN that the device announces itself to, so a
server can pull new recordings without a phone.

## Documentation

- [docs/firmware/index.md](../../docs/firmware/index.md) — what the firmware does
- [docs/firmware/architecture/index.md](../../docs/firmware/architecture/index.md) — system architecture
- [docs/firmware/build.md](../../docs/firmware/build.md) — toolchain, build, flash, image size budget
- [docs/firmware/power.md](../../docs/firmware/power.md) — idle power budget and regulators
- [docs/firmware/custom-app.md](../../docs/firmware/custom-app.md) — custom apps, OTA, DFU recovery
- [docs/firmware/troubleshooting.md](../../docs/firmware/troubleshooting.md) — symptom, cause, fix
- [docs/protocol/at-commands.md](../../docs/protocol/at-commands.md) — every AT command
- [CLAUDE.md](../../CLAUDE.md) — build guidance and the known pitfalls

## Python

- [`tests/`](tests/README.md) — the first Python library, its command-line
  tools and the host test suite
- [`sdk/`](../../sdk/README.md) — the newer Python SDK (`respeaker-clip-sdk`);
  prefer it for new code
