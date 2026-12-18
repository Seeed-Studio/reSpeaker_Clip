---
description: "Build and flash the reSpeaker Clip firmware: the NCS v3.3.0 toolchain, west build with sysbuild, flashing, the debug console, the debug and production images, the image size budget."
---

# Build and Flash

How the repository becomes a firmware image, and how that image gets onto a
device. One command builds a complete Zephyr **sysbuild** image — the signed
MCUboot bootloader, the application-core image and the network-core BLE
controller image — because the board supplies all the sysbuild glue. An
application needs no build configuration of its own.

Two variants come out of the same source:

| Variant | Build directory | Console | Use |
|---------|-----------------|---------|-----|
| **Debug** (default) | `build-clip` | UART console on; logs also written to the SD card | Development and field debugging |
| **Production** | `build-clip-prod` | Console off — about 350 µA idle at 3.7 V (170 µA steady baseline) | Battery and production builds |

> The reSpeaker Clip ships in an **enclosed housing**, so the SWD/J-Link pads
> are not reachable for end users. J-Link flashing below is the *development*
> path (bench units with the case off or a debug break-out). A device in the
> field is upgraded over USB or BLE — see
> [Firmware Upgrade](../guide/firmware-update.md).

## Prerequisites

- A Linux, macOS or Windows host with several gigabytes of free disk for the
  SDK.
- [nRF Connect SDK (NCS) v3.3.0](https://docs.nordicsemi.com/bundle/ncs-latest/page/nrf/index.html)
  and the Zephyr SDK 0.17.0 toolchain — installed below with `west`. NCS
  v3.2.1 is **not** supported: the tree uses v3.3.0-only Kconfig.
- Python 3.10 or newer.
- [`nrfutil`](https://www.nordicsemi.com/products/development-tools/nrf-util)
  (8.x or later, with the `device` and `mcu-manager` subcommands) to reset the
  device after flashing and for USB serial DFU.

This repository is a Zephyr **module**, not a west workspace: you need an NCS
v3.3.0 workspace next to it, and the module has to be registered through the
`ZEPHYR_EXTRA_MODULES` environment variable so that Kconfig finds the board,
drivers and libraries.

## Install the toolchain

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
pip install -r zephyr/scripts/requirements-base.txt -r nrf/scripts/requirements.txt

# 5. This repository
git clone https://github.com/Seeed-Studio/reSpeaker_Clip.git

# 6. Apply the board's MCUboot patches (OLED UI, VBUS recovery gate, progress hooks, custom mcumgr cmds)
for p in reSpeaker_Clip/patches/mcuboot/0*.patch; do
  git -C ~/ncs/v3.3.0/bootloader/mcuboot apply --check "$p" 2>/dev/null \
    && git -C ~/ncs/v3.3.0/bootloader/mcuboot apply "$p"
done
```

If `west init` is not your thing, install NCS with
[nRF Connect for Desktop](https://docs.nordicsemi.com/bundle/ncs-latest/page/nrf/installation.html)
instead; any NCS v3.3.0 installation works.

## The MCUboot patches

Step 6 is not optional. NCS's stock bootloader does not know this board: the
five patches in `patches/mcuboot/` give it what the product needs, and the
board's own bootloader configuration (`boards/seeed/clip/sysbuild/mcuboot.conf`)
switches their features on.

| Patch | What the bootloader gains |
|-------|----------------------------|
| `0001` — VBUS for serial recovery | The button enters recovery only with USB power present; a long press on battery boots normally |
| `0002` — OLED display | The boot animation, *Recovery Mode*, the progress of an update on the screen |
| `0003` — serial upload progress hook | The progress while an image arrives over USB |
| `0004` — custom mcumgr commands | Erasing the SD card and the settings area from recovery — what the factory reset uses |
| `0005` — swap progress hook | The progress while the new image is copied into place |

**Without them the build still succeeds.** It just produces a bootloader
without a screen, without the VBUS gate and without the erase commands, and
the build log carries a Kconfig warning about the undefined `MCUBOOT_DISPLAY`.
So count the lines once after step 6:

```sh
git -C ~/ncs/v3.3.0/bootloader/mcuboot status --short
#  M boot/boot_serial/src/boot_serial.c
#  M boot/bootutil/src/loader.c
#  M boot/zephyr/CMakeLists.txt
#  M boot/zephyr/Kconfig
#  M boot/zephyr/io.c
#  M boot/zephyr/main.c
# ?? boot/zephyr/boot_serial_extension_clip.c
# ?? boot/zephyr/io_display.c
```

Eight lines: six patched files and two new ones. Fewer means a patch did not
apply — the loop in step 6 skips a patch silently whenever its check fails.

- **Apply them again** after a fresh NCS install, or after a `west update`
  that moved `bootloader/mcuboot`. The loop is idempotent: a patch that is
  already in the tree is skipped.
- **The patches are against NCS v3.3.0.** With another version a patch may
  stop applying, and the loop would skip it — hence the count above.
- **What each patch changes, and how to change a patch**, is in
  [`patches/mcuboot/README.md`](https://github.com/Seeed-Studio/reSpeaker_Clip/blob/main/patches/mcuboot/README.md).
  CI applies the same five before every build and fails when one is missing.

## Build

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
cd reSpeaker_Clip
export ZEPHYR_EXTRA_MODULES=$(pwd)     # required: an env var, not a CMake -D

# Debug image: UART console on, logs to the SD card
west build --build-dir build-clip --board clip/nrf5340/cpuapp applications/clip

# Production image: console off, lowest idle power
west build --build-dir build-clip-prod --board clip/nrf5340/cpuapp applications/clip \
  -- -DSNIPPET_ROOT=$(pwd)/applications/clip -DSNIPPET=production
```

Things that trip people up:

- **Board identifier**: `clip/nrf5340/cpuapp` (not `respeaker/...`).
- **`ZEPHYR_EXTRA_MODULES` must be an environment variable.** Kconfig module
  discovery runs before CMake configures, so a `-D` arrives too late and the
  board, drivers and libraries of this repository are never found.
- **`SNIPPET_ROOT` must be an absolute path.** Under sysbuild the app's own
  `snippets/` directory is not searched, so a plain `-DSNIPPET=production`
  fails with "snippets not found: production". The snippet itself lives in
  `applications/clip/snippets/production/`.
- **`--pristine`** gives a fully clean rebuild — required after MCUboot patch,
  devicetree or partition changes.
- **Zero warnings.** The project builds with no compiler warning; fix every
  warning before committing.

<figure>
  <img src="../assets/diagrams/build-images.svg" alt="One west build produces three images: MCUboot, the signed application core and the network-core controller image; from them the two merged hex files for a programmer, the OTA zip with both cores, and the signed app binary for the USB DFU tool">
  <figcaption>One build, three images — and the four files a programmer, an OTA client or the USB DFU tool receives.</figcaption>
</figure>

The build directory then holds the images. For a programmer there are two,
because the nRF5340 has two cores: `merged_CPUNET.hex` (the network core —
its own bootloader and the radio image) and `merged.hex` (MCUboot + the
application core). A blank device needs **both**, network core first, which is
the order `west flash` uses. Then `dfu_application.zip` (the OTA package, app
+ network core) and `clip/zephyr/zephyr.signed.bin` (the signed app image) —
the last two boxes of the picture carry their release names. The full
artifact table is in [Release Process](release.md).

## Flash

**Enclosed device (charging base USB, no probe):** install the Python SDK DFU extra (`pip install -e "./sdk[dfu]"`) and run `clip.dfu`:

```sh
# Enable USB first on official firmware (`AT+USB=on` via app or `clip.terminal`),
# or hold the button while seating the Clip on USB power.
clip.dfu build-clip/clip/zephyr/zephyr.signed.bin
```

**Bench unit with a J-Link probe connected to the SWD pads:**

```sh
west flash --build-dir build-clip && nrfutil device reset
```

- `west flash --reset` does **not** work on this board — reset separately with
  `nrfutil device reset`.
- With several probes attached, target one with
  `nrfutil device reset --serial-number <JLINK-SN>`.
- `--recover` erases both cores (it clears the network-core access-port lock).
  Use it only when the net-core access port is `b0n`-locked after a prior
  secure boot, never as a routine flag.

## Serial console

The debug image prints its log to the UART console at 921600 baud:

```sh
minicom -D /dev/ttyACM0 -b 921600
```

When a J-Link probe is connected as well, the probe usually takes the first
serial device and the Clip's own port is the second one (`/dev/ttyACM1`); use
whichever is the "USB Single Serial" (non-J-Link) port. The production image
has no console — there, logs go to the SD card instead.

Logs can also be written to the SD card (`/SD:/LOG`, rotating files) and read
post-mortem; `AT+LOG=off|info|debug` controls the level. Details are in
[Troubleshooting](troubleshooting.md).

## Image size budget

The factory serial-number page sits at `0xFE000`, inside the application's
primary slot, so the signed app image must stay **at or below 950 272 bytes**
in every variant. The link fails with `app image overruns the SN backup page`
otherwise. Neither the page nor the partition may move — the serial-number
layout and MCUboot are frozen in the field. When the budget is hit, cut
logging first.

## Where to go next

- [Firmware overview](index.md) — what the firmware does and what limits it.
- [Architecture](architecture/index.md) — how the firmware is put together: an
  overview and four pages (modules, data flow and state machines, threads and
  memory, hardware interfaces and configuration).
- [Custom Apps](custom-app.md) — build your own application on this board.
- [Power Management](power.md) — what the idle budget is made of.
- [Troubleshooting](troubleshooting.md) — build, console and recovery problems.
