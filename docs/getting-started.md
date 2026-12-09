# Getting Started

The reSpeaker Clip is a wearable voice recorder built on the Nordic nRF5340
dual-core MCU with an nRF7002 Wi-Fi companion chip. This page gets you from a
device on the desk to a working setup, whichever of the three things you came
for:

| You want to... | Read |
|----------------|------|
| Use the device with the companion SDKs | [Use the device](#use-the-device) |
| Update the firmware | [Upgrade the firmware](#upgrade-the-firmware) |
| Build and flash the firmware yourself | [Build from source](#build-from-source) |
| Send commands from a computer | [Talk to it from a computer](#talk-to-it-from-a-computer) |

If you are writing a client, the [AT command protocol](./protocol.md) is the
reference; for firmware work continue with the
[System Architecture](./architecture.md).

## What you need

- A reSpeaker Clip. The housing is closed — you do not need to open it for
  anything on this page except J-Link flashing.
- A USB data cable. The same port charges the battery, exposes the serial
  AT channel and mounts the SD card as a mass-storage drive.
- Optional, for development: a J-Link probe wired to the SWD pads, and
  `nrfutil` (Nordic's command-line tool — see the
  [upgrade guide](./usb_dfu.md) for where to get it).
- Optional, for the Python tools: Python 3.10 or newer.

## Use the device

**The button.** Hold it for about a second and release to start a recording
(the device vibrates to confirm). While recording, hold it for a second to
stop, or click it to drop a bookmark at the current position. Holding longer
walks into the power-off screen; release before that to cancel.

**Three ways to reach the device, one command set.** BLE, the USB serial port
and Wi-Fi all speak the same JSON [AT commands](./protocol.md), so anything a
client can do over BLE it can also do over USB or UDP.

- **BLE** — the device advertises as `Clip XXXX`, where `XXXX` is the last four
  hex digits of the chip id (the same suffix as the Wi-Fi network name below).
  Recording control, session listing, configuration, diagnostics and OTA live
  here. A companion app uses BLE to switch Wi-Fi on and read the network name
  and password.
- **Wi-Fi** — two modes:
  - *AP mode* (the default): the Clip is its own access point, `ClipAP_XXXX`.
    Join it from the phone or computer; the device is at `192.168.4.1`, UDP
    port `8089`. The password is generated per device at first boot and shown
    by `AT+WIFI?` (the app displays it). Recordings are pulled with the
    [UDP file transfer protocol](./udp_protocol.md).
  - *STA mode* (firmware 1.0.0 and later): the Clip joins your router instead,
    so the phone keeps its normal network. Configure it once with
    `AT+WSTA=<ssid>,<psk>`; the device then sits on the address leased by the
    router (same port, same protocol). Prefer a 5 GHz network — see
    [the STA notes](./protocol.md#atwsta---wifi-sta-join-a-router).
- **USB** — a CDC ACM serial port (a third AT channel) and an MSD drive with the
  SD card. The app keeps USB off until you ask for it: send `AT+USB=on` over
  BLE. USB switches itself off again when the cable is unplugged. While mass
  storage is on, the SD card belongs to the computer: commands that need it
  (`AT+LIST`, `AT+DOWNLOAD`, ...) are refused until `AT+USB=off`.

Wi-Fi and recording are mutually exclusive: the radio is a heavy load and the
device refuses `AT+START` while Wi-Fi is up (and `AT+WIFI=on` while recording).
An AP that nobody joined switches itself off after three minutes.

**Companion SDKs.** The Flutter, Android and iOS SDKs, with example apps, are in
the [`mobile/`](https://github.com/Seeed-Studio/reSpeaker_Clip/tree/main/mobile)
directory of the repository. They talk to the Clip over BLE and the device Wi-Fi
and need no account or backend.

## Upgrade the firmware

The Clip ships in an enclosed housing, so upgrades go over **USB** (or BLE)
with MCUboot's serial recovery — no probe needed.

1. Get the latest `clip-<version>-production-signed.bin` from the
   [Releases page](https://github.com/Seeed-Studio/reSpeaker_Clip/releases).
2. Switch the device to bootloader mode: open its USB serial port at **1200
   baud** and close it again — the app reboots into serial recovery. (Holding
   the button while plugging in the cable works too.)
   ```sh
   python3 -c "import serial; s=serial.Serial('/dev/ttyACM0',1200); s.close()"
   ```
   If the port does not exist, USB is off: enable it with `AT+USB=on` over BLE.
3. A new serial port appears (USB product id `0x8069` instead of `0x0069`).
   Upload and reset:
   ```sh
   nrfutil mcu-manager serial image-upload --firmware clip-<version>-production-signed.bin --serial-port /dev/ttyACM0
   nrfutil mcu-manager serial reset --serial-port /dev/ttyACM0
   ```

MCUboot verifies the signature and swaps in the new app on the next reboot.
The step-by-step guide with all the alternatives (BLE OTA, `mcumgr`, nRF
Connect, what to do when it does not start) is [Firmware Upgrade](./usb_dfu.md).

## Build from source

### Prerequisites

- A Linux, macOS or Windows host with several gigabytes of free disk for the
  SDK.
- [nRF Connect SDK (NCS) v3.3.0](https://docs.nordicsemi.com/bundle/ncs-latest/page/nrf/index.html)
  and the Zephyr SDK 0.17.0 toolchain — installed below with `west`.
- Python 3.10+.

This repository is a Zephyr **module**, not a west workspace: you need an NCS
v3.3.0 workspace next to it, and the module has to be registered through the
`ZEPHYR_EXTRA_MODULES` environment variable so that Kconfig finds the board,
drivers and libraries.

### Install the toolchain

```sh
# 1. west, Zephyr's meta-tool
pip install west

# 2. An NCS v3.3.0 workspace
west init -m https://github.com/nrfconnect/sdk-nrf --mr v3.3.0 ~/ncs/v3.3.0
cd ~/ncs/v3.3.0
west update

# 3. Zephyr SDK 0.17.0
west sdk install --sdk-version 0.17.0

# 4. Python requirements (the nrf list carries the image-signing dependencies)
pip install zephyr/scripts/requirements-base.txt nrf/scripts/requirements.txt

# 5. This repository
git clone https://github.com/Seeed-Studio/reSpeaker_Clip.git
```

If `west init` is not your thing, install NCS with
[nRF Connect for Desktop](https://docs.nordicsemi.com/bundle/ncs-latest/page/nrf/installation.html)
instead; any NCS v3.3.0 installation works.

### Build

Every app for this board builds as a Zephyr **sysbuild** image: a bootloader
(MCUboot), the application core image and the network-core radio image. The
board supplies that configuration, so a build is one command:

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
cd reSpeaker_Clip
export ZEPHYR_EXTRA_MODULES=$(pwd)     # required: an env var, not a CMake -D

# Debug image: UART console on, logs to the SD card
west build --build-dir build-clip --board clip/nrf5340/cpuapp applications/clip

# Production image: console off, ~170 µA idle
west build --build-dir build-clip-prod --board clip/nrf5340/cpuapp applications/clip \
  -- -DSNIPPET_ROOT=$(pwd)/applications/clip -DSNIPPET=production
```

The board identifier is `clip/nrf5340/cpuapp`. For a clean rebuild add
`--pristine`. `SNIPPET_ROOT` is required for the production image: under
sysbuild the app's own `snippets/` directory is not searched, so a plain
`-DSNIPPET=production` fails with "snippets not found". It must be an absolute
path.

### Flash

With a J-Link probe connected to the SWD pads:

```sh
west flash --build-dir build-clip && nrfutil device reset
```

`west flash --reset` does not work on this board — reset with `nrfutil device
reset` after flashing. If the network-core access port is locked by a previous
boot, add `--recover`.

### Serial console

The debug image prints a log to the UART console at 921600 baud:

```sh
minicom -D /dev/ttyACM0 -b 921600
```

When a J-Link probe is connected as well, the Clip's own port is usually the
second serial device (`/dev/ttyACM1`); the probe takes the first. The
production image has no console.

## Talk to it from a computer

### Interactive terminals

The Python tools under `applications/clip/tests/tools/` need the requirements
installed once:

```sh
cd applications/clip/tests
pip install -r requirements.txt
```

```sh
python tools/ble_terminal.py                 # BLE: finds the device automatically
python tools/udp_terminal.py --host 192.168.4.1   # UDP: join ClipAP_XXXX first
python tools/udp_sync.py --all-sessions      # pull every recording over Wi-Fi
```

### Python SDK

The same tools are built on a small SDK. Over BLE:

```python
import asyncio
from clip import ClipDevice, ClipCommands

async def main():
    async with ClipDevice() as device:          # discovers "Clip XXXX"
        cmds = ClipCommands(device)
        state = await cmds.get_state()
        print(state.state, state.battery)       # e.g. IDLE 96

        await cmds.start_recording("normal")
        await asyncio.sleep(10)
        await cmds.stop_recording()

asyncio.run(main())
```

Over Wi-Fi, once the computer is on the device's network (AP or STA mode):

```python
from pathlib import Path
from clip.wifi import WiFiSync

sync = WiFiSync("192.168.4.1", 8089)    # the device's address and UDP port
sync.connect()
sessions = sync.list_sessions()        # newest first
sync.download_session(sessions[0]["id"], Path("recordings"), convert_ogg=True)
sync.disconnect()
```

More examples (configuration, bookmarks, pause/resume, progress callbacks) are
in the SDK's
[usage examples](https://github.com/Seeed-Studio/reSpeaker_Clip/tree/main/applications/clip/tests/EXAMPLES.md).

## Where to go next

- Writing an app — [AT command protocol](./protocol.md) and
  [UDP protocol](./udp_protocol.md).
- Building your own firmware on this board —
  [Custom App Guide](./custom_app_guide.md).
- Something does not work — [Troubleshooting](./troubleshooting.md).
- How the pieces fit together — [System Architecture](./architecture.md).
