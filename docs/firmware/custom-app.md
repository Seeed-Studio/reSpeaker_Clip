---
description: "Build your own Zephyr application for the reSpeaker Clip board: sysbuild with MCUboot and the network core, signing, OTA, and USB serial DFU recovery."
---

# Custom App Development Guide for reSpeaker Clip

This guide explains how to build your own Zephyr RTOS applications for the
reSpeaker Clip — and have them **automatically boot under the platform's custom
MCUboot bootloader**, with no bootloader boilerplate of your own.

> **Audience**: developers building custom firmware for the reSpeaker Clip
> platform. The official clip app (`applications/clip/`) is one such app;
> yours can be any Zephyr application targeting `clip/nrf5340/cpuapp`.

## Overview

The reSpeaker Clip is a **platform**: it ships with a full-featured voice
recorder app, but you can write your own. The board itself provides the entire
boot/upgrade infrastructure, so a custom app is just three files:

```
my_app/
├── CMakeLists.txt
├── prj.conf
└── src/main.c
```

Build it, and you get a complete signed image that boots under the custom
MCUboot — no `sysbuild.conf`, no `sysbuild/` folder, no signing-key setup.
Everything the bootloader needs is defaulted by the board.

### What the board provides automatically

| Concern | Provided by | Where |
|---------|-------------|-------|
| Bootloader (custom MCUboot, RSA-signed, OLED, USB serial recovery) | board sysbuild Kconfig | `boards/seeed/clip/Kconfig.sysbuild` |
| Dual-image OTA (app core + network core) | board sysbuild Kconfig | same |
| Network-core BLE controller image | board sysbuild Kconfig | same |
| MCUboot config (OLED, CDC, SD erase, PMIC) + device-tree overlay | board sysbuild glue | `boards/seeed/clip/sysbuild/{mcuboot.conf,mcuboot.overlay}` |
| Network-core radio config | board sysbuild glue | `boards/seeed/clip/sysbuild/ipc_radio/prj.conf` |
| Fixed flash partition layout | board (auto-discovered) | `boards/seeed/clip/pm_static_clip_nrf5340_cpuapp.yml` |
| RSA-2048 signing key | board sysbuild Kconfig | `boards/seeed/clip/sysbuild/root-rsa-2048.pem` |
| Console UART baud (921600) | board device tree | `clip_nrf5340_cpuapp.dts` `&uart0` |

The mechanism: `boards/seeed/clip/Kconfig.sysbuild` sets every `SB_CONFIG_*`
default for the board (Zephyr auto-sources it), and the module's
`sysbuild/CMakeLists.txt` (registered via `sysbuild-cmake:` in
`zephyr/module.yml`) points the mcuboot and ipc_radio images at the board's
shared config. An app inherits all of this for free.

## Dual-core architecture (what you just flashed)

The nRF5340 has two cores, and Zephyr splits Bluetooth across them: the BLE
**controller** (Link Layer) runs on the **network core** as the `ipc_radio`
image, while your app on the **app core** contains only the BLE **host** stack,
talking to the controller over IPC (`CONFIG_BT_HCI_IPC`). The board's sysbuild
builds and flashes both images automatically, so a plain `west build` + `west
flash` gives you a working BLE device. If your app doesn't use BLE, set
`SB_CONFIG_NETCORE_NONE=y` in its `sysbuild.conf` (see
[§7](#7-deviating-from-the-board-defaults)); conversely, dropping or breaking
the `ipc_radio` image silently breaks BT — the host starts but never sees a
controller.

```
┌─ App core ───────────────┐        ┌─ Net core ──────────────┐
│ your app + BLE host      │  IPC   │ ipc_radio:              │
│ (Zephyr, mcuboot-signed) │ ◄────► │ BLE controller (LL)     │──► 2.4 GHz radio
└──────────────────────────┘        └─────────────────────────┘
```

### Firmware Upgrade Paths

| Path | When to use | Requires |
|------|------------|----------|
| **BLE OTA** | Production wireless upgrades | Your app includes mcumgr (see [§5](#5-ble-ota-optional-recommended)) |
| **USB Serial DFU** | App won't boot, BLE is dead, recovery | USB cable + `nrfutil` (see [§6](#6-usb-serial-dfu-the-safety-net)) |
| **J-Link** | First-time flash, MCUboot update | J-Link probe + `west` (see [§4](#4-first-time-flash-j-link)) |

### Boot Flow

```
Power On
  │
  ▼
MCUboot (88KB @ 0x00000000)        ← custom, RSA-signed, OLED boot animation
  │  Verify signature of slot0 image (RSA-2048, project key)
  ▼
Application (slot0 @ 0x00016000)
```

If the image fails signature verification (or no valid image exists), MCUboot
enters **serial recovery mode** — the OLED shows "Recovery Mode" and the device
accepts firmware upload over USB.

## 1. Prerequisites

- [nRF Connect SDK (NCS) v3.3.0](https://docs.nordicsemi.com/bundle/ncs-latest/page/nrf/index.html)
- Zephyr SDK (toolchain)
- The board's **MCUboot patches** applied to the NCS tree (`patches/mcuboot/`) —
  the bootloader's OLED UI, its VBUS-gated recovery and its erase commands come
  from them: [Build and Flash](build.md#the-mcuboot-patches)
- `west` (Zephyr's meta-tool)
- A serial-DFU tool: the Python SDK's `clip.dfu` (`pip install -e "sdk[dfu]"`, recommended — pure Python, no nrfutil needed) or [`nrfutil`](https://www.nordicsemi.com/products/development-tools/nrf-util) with the `mcu-manager` plugin — see [§6](#6-usb-serial-dfu-the-safety-net)
- J-Link probe (only for a brand-new board or a MCUboot update; never needed for app updates)

```bash
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)
```

> `ZEPHYR_EXTRA_MODULES` must be an **environment variable** (not `-D`),
> because Kconfig module discovery runs before CMake configuration.

## 2. Create a Custom App

The easiest way to start is to copy a sample:

```bash
cp -r samples/hello_world samples/my_app   # or any of the 11 samples, see samples/README.md
```

A custom app needs only:

| File | Purpose |
|------|---------|
| `CMakeLists.txt` | Standard Zephyr app CMake (`find_package(Zephyr)`) |
| `prj.conf` | Your app's Kconfig |
| `src/main.c` | Your code |
| `boards/clip_nrf5340_cpuapp.overlay` | *(optional)* app-specific device-tree tweaks |

That's it — **no `sysbuild.conf`, no `sysbuild/` folder, no symlinks.** The
board supplies the bootloader, signing key, network-core image, and flash
layout automatically.

### Build

```bash
west build --build-dir build-myapp --pristine \
    --board clip/nrf5340/cpuapp samples/my_app
```

The build produces three images (sysbuild):

| Output file | Description |
|-------------|-------------|
| `build-myapp/merged_CPUNET.hex` | Network core: its bootloader and the radio image — a blank device needs this one first |
| `build-myapp/merged.hex` | MCUboot + app core (the application-core full image) |
| `build-myapp/dfu_application.zip` | BLE OTA package (app + net core) |
| `build-myapp/my_app/zephyr/zephyr.signed.bin` | Signed app image (for USB serial DFU) |

### Flash without a probe (charging base USB)

Every app built for this board carries the 1200-baud USB DFU trigger, so
`clip.dfu` can flash it over the charging base with one command — it opens the
app's CDC port at 1200 baud, waits for MCUboot's recovery port (PID `0x8069`),
uploads, and resets:

```sh
pip install -e "./sdk[dfu]"          # once, from the repository root
clip.dfu build-myapp/my_app/zephyr/zephyr.signed.bin
```

Later, from a running app that has its CDC port up (any sample, or the clip app
after `AT+USB=on`), the same command re-flashes; `clip.dfu --ports` lists the
Clip ports it sees, `clip.dfu --list` shows what is installed, and
`clip.dfu --erase-settings --confirm` / `--erase-sd --confirm` run MCUboot's
recovery commands (see [§6](#6-usb-serial-dfu-the-safety-net)).

### Board helpers every app can include

The module root is on the include path, so two header-only helpers are
available to any app (`ZEPHYR_EXTRA_MODULES` set):

| Header | Gives you |
|--------|-----------|
| `<clip_oled.h>` | A frame buffer + 5x7 font for the 88x48 CH1115 OLED: `clip_oled_init/clear/text/printf/row/header/vbar/flush` |
| `<clip_board.h>` | `clip_haptic_init/pulse`, `clip_mic_power(on)` (LDO1 + P1.14), `clip_sd_power_up/down()` (LDO2 + SPI4 + CS, the firmware's power-gating sequence), `clip_console_wait_for_host/arm_rx/read_key` (USB CDC), `clip_chip_id_hex` |

`clip_console_arm_rx()` matters: Zephyr 4.3's `usbd_cdc_acm` only arms the USB
OUT endpoint once RX interrupts are enabled, so a `uart_poll_in()` loop never
sees host input without it.

## 3. Signing Keys

Every app is signed automatically at build time with the project's RSA-2048 key:

```
boards/seeed/clip/sysbuild/root-rsa-2048.pem
```

MCUboot verifies the signature at boot — images signed with a different key are
rejected. The board's `Kconfig.sysbuild` sets this as the default
(`BOOT_SIGNATURE_KEY_FILE`), so you do not configure it.

> **WARNING — this default key is public.** `root-rsa-2048.pem` is a copy of
> MCUboot's publicly-available **sample key**. It is fine for development, but
> **NOT for production**: anyone can download the sample key and sign images
> your device will accept. Ship production devices with your own key.

### Generating your own key

`imgtool` (ships with mcuboot; `pip install imgtool`) or `nrfutil`:

```bash
imgtool keygen -k my-root.pem -t rsa-2048
# or
nrfutil keys generate my-root.pem
```

### Using your key

Set the sysbuild Kconfig symbol in **your app's `sysbuild.conf`** (the board
default in `Kconfig.sysbuild` is only a fallback):

```kconfig
# my_app/sysbuild.conf
BOOT_SIGNATURE_KEY_FILE="/absolute/path/to/my-root.pem"
```

Don't put the key in `sysbuild/mcuboot.conf` — providing that file makes sysbuild
**skip the board's whole `mcuboot.conf`** (OLED, CDC recovery, SD-erase, PMIC),
which you almost certainly don't want.

Note the network core is separate: `ipc_radio`/b0n secure boot signs with an
ECDSA-P256 key (`SECURE_BOOT_SIGNING_KEY_FILE`, default
`boards/seeed/clip/sysbuild/b0-ecdsa-p256.pem`), independent of the app-core
RSA key.

> **Fielded devices.** Changing the key on a device already in the field
> requires J-Link reflashing of MCUboot itself (a development-stage operation,
> [§4](#4-first-time-flash-j-link)). Devices flashed with the sample key keep
> accepting sample-key images until then. And keep private keys out of public
> repos.

## 4. First-Time Flash (J-Link)

For a brand-new device or when updating MCUboot itself:

```bash
west flash --build-dir build-myapp && nrfutil device reset
```

> `west flash --reset` does NOT work on this board — always use
> `nrfutil device reset` after flashing.

This installs MCUboot + your app + the network core in one shot. Only needed
once — subsequent upgrades are wireless.

> If flashing fails with "debug port unavailable" / "access port protected",
> the core is asleep or locked. Recover with
> `west flash --build-dir build-myapp --recover && nrfutil device reset`.

## 5. BLE OTA (optional, recommended)

If your app needs wireless upgrade capability, add these Kconfig flags to your
`prj.conf`:

```kconfig
# BLE
CONFIG_BT=y
CONFIG_BT_PERIPHERAL=y

# MCUmgr OTA over BLE (NCS sample)
CONFIG_NCS_SAMPLE_MCUMGR_BT_OTA_DFU=y
CONFIG_MCUMGR_GRP_IMG_UPDATABLE_IMAGE_NUMBER=2
CONFIG_MCUMGR_MGMT_NOTIFICATION_HOOKS=y
CONFIG_MCUMGR_GRP_IMG_STATUS_HOOKS=y
CONFIG_MCUMGR_GRP_IMG_UPLOAD_CHECK_HOOK=y
```

Build and upload the multi-image OTA package over BLE (`--address` takes the
device's BLE MAC; with `MCUMGR_GRP_IMG_UPDATABLE_IMAGE_NUMBER=2` the package
carries both the app and the network-core image):

```sh
nrfutil install mcu-manager
nrfutil mcu-manager ble image-upload \
    --firmware build-myapp/dfu_application.zip \
    --address <BLE_ADDRESS>
```

(`zephyr.signed.bin` is the app-only image — reserve it for USB serial DFU and
other app-only upgrades; see [§6](#6-usb-serial-dfu-the-safety-net)).

After upload, reset the device. MCUboot verifies the new image's signature and
swaps it into the primary slot on the next boot. The OLED shows an OTA progress
bar during the swap.

## 6. USB Serial DFU (the safety net)

**This always works** — even if your custom app won't boot, BLE is dead, or the
device is in a boot loop. MCUboot's serial recovery mode runs from the
bootloader partition, independent of the application.

### When to use

- Your app crashed / boot loops / won't start
- BLE OTA is not available (app doesn't include mcumgr, or BLE is broken)
- You need to flash a different app over USB without opening the device

### How to enter recovery mode

Two ways (USB connected):

- **1200 baud** (easiest — every app has it, no button): open the app's USB CDC-ACM
  port at **1200 baud** and the app reboots into recovery automatically. The clip app
  needs `AT+USB=on` over BLE first (its USB is BLE-gated); samples and custom apps
  with the default CDC (`CONFIG_CLIP_USB_DFU_DEFAULT_CDC=y`) auto-enable USB, so no
  BLE step. See [Firmware update: the 1200-baud auto-trigger](../guide/firmware-update.md#1200-baud-auto-trigger-app-update).
- **Button**: hold the **user button** while connecting USB. The OLED shows
  "Recovery Mode" and the device enumerates as a USB CDC serial port.

In either case the recovery CDC-ACM port has PID `0x8069` (the `0x8000` bit marks
bootloader mode; the running app uses PID `0x0069`, both Seeed VID `0x2886`).

> The VBUS gating patch ensures the **button** path only enters when USB power is
> present — a long-press reset on battery does **not** trigger DFU. The 1200-baud
> path is not VBUS-gated (VBUS is present anyway — the trigger arrives over USB).

### Reflash

With the Python SDK (one command: finds the port, triggers 1200 baud itself
when the app is running, uploads, resets):

```sh
pip install -e "./sdk[dfu]"
clip.dfu build-myapp/my_app/zephyr/zephyr.signed.bin
clip.dfu --list                       # image, slot, version and hash afterwards
```

Or with nrfutil (you trigger recovery and pick the port yourself):

```sh
nrfutil install mcu-manager
nrfutil mcu-manager serial image-upload \
    --firmware build-myapp/my_app/zephyr/zephyr.signed.bin \
    --serial-port /dev/ttyACM1
nrfutil mcu-manager serial reset --serial-port /dev/ttyACM1
```

> Replace `/dev/ttyACM1` with your device's port. ACM numbering is host- and
> setup-specific (a J-Link probe takes one ACM, the Clip's USB serial bridge
> another) — identify the port by USB PID instead of by number: the running
> app enumerates with Seeed VID `0x2886` / PID `0x0069`, and MCUboot
> serial-recovery uses PID `0x8069` (`lsusb`, `nrfutil device list`, or
> Windows Device Manager → Ports). In MCUboot serial-recovery mode the DFU
> CDC port is the same ACM device as the app console.
>
> **nrfutil docs**: <https://docs.nordicsemi.com/bundle/nrfutil/latest/page/guides/device_tools/mcu_manager_serial.html>

### MCUboot recovery features

While in recovery mode, MCUboot also exposes custom mcumgr commands:

| Command | Purpose |
|---------|---------|
| Erase SD card | Destroys the FAT filesystem (factory reset / privacy) |
| Erase settings | Destroys the LittleFS superblock (clears BLE bonds + app settings) |

These are accessible via mcumgr SMP over the same USB CDC serial port:

```sh
clip.dfu --erase-settings --confirm   # clears BLE bonds + app settings
clip.dfu --erase-sd --confirm         # destroys the FAT filesystem on the card
```

## 7. Deviating from the board defaults

The board defaults are a fallback — your app can override any of them:

### Building WITHOUT MCUboot (factory / RF-cert / direct-flash image)

By default every clip app boots under MCUboot. For a **factory, RF-certification,
or power-measurement image** that you flash directly over J-Link (no bootloader,
no OTA, no USB serial recovery), add a `sysbuild.conf` to the app:

```kconfig
# sysbuild.conf — build without the MCUboot bootloader
SB_CONFIG_BOOTLOADER_NONE=y            # no MCUboot (app core)
SB_CONFIG_SECURE_BOOT_NETCORE=n        # also skip b0n (network-core secure boot)
# SB_CONFIG_NETCORE_NONE=y             # optional: also drop the BLE network-core image
                                       #           (set this if the app doesn't use BLE)
```

This is exactly what most `tests/` targets do (`tests/clip`, `tests/dtm`,
`tests/wifi_radio`, `tests/wifi_shell`, `tests/battery_cycle`; `tests/re` keeps
MCUboot). The result is a direct-flash image — flash it
with `west flash` and `nrfutil device reset`. There is no signature check and no
recovery mode, so keep a J-Link available.

### Other deviations

- **Different MCUboot config**: provide `my_app/sysbuild/mcuboot.conf` and/or
  `my_app/sysbuild/mcuboot.overlay`. The board's versions are skipped when your
  app supplies its own.
- **Wi-Fi (nRF7002)**: just enable `CONFIG_WIFI=y` (+ the nRF70 driver flags) in
  your `prj.conf`. NCS adds the Wi-Fi firmware image automatically — no
  `sysbuild.conf` change needed (see `samples/wifi_http_files`).
- **Low-power production variant**: build with a snippet — add
  `-DSNIPPET_ROOT=<abs path to app dir> -DSNIPPET=production` to the `west build`
  command (under sysbuild the app dir is not on the snippet search path, so
  `SNIPPET_ROOT` must point at it, absolute). See
  `applications/clip/snippets/production` (disables the UART console/log
  backend for a much lower idle current) as the reference example.
- **Console baud / other device-tree**: use a `boards/clip_nrf5340_cpuapp.overlay`.
- **USB CDC console without touching the app**: the module ships a
  board-scoped snippet (`snippets/usb-console`, registered through
  `snippet_root` in `zephyr/module.yml`). Any app that logs to `uart0` can be
  switched to the USB CDC port at build time — handy for an enclosed unit with
  no probe: `west build -b clip/nrf5340/cpuapp -S usb-console <app_dir>`. The
  snippet moves `zephyr,console` and `zephyr,shell-uart` to `cdc_acm_uart`; it
  is scoped to `clip/nrf5340/cpuapp`, so the network-core image is untouched.

## Board services available to your app

### Free — just work via the board device tree

| Service | Node / alias | Notes |
|---------|--------------|-------|
| PDM microphone array | `dmic0` (PDM0) | enable `CONFIG_AUDIO_DMIC=y`; power it with `clip_mic_power()` from `<clip_board.h>`; example: `samples/mic_vu_meter` |
| OLED display (CH1115, I2C2 @ 0x3c) | `ch1115` | `CONFIG_DISPLAY=y` + `<clip_oled.h>` (frame buffer + font); example: `samples/oled_button_haptic` |
| SD card (SPI4, SDHC-SPI) | `spi4` / sd slot | `CONFIG_DISK_ACCESS=y`, `CONFIG_DISK_DRIVER_SDMMC=y`, FAT FS; power it with `clip_sd_power_up/down()` (NPM1300 LDO2); example: `samples/sd_card_storage` |
| Wi-Fi (nRF7002, QSPI) | `nrf700x` | driver built by default (`WIFI_NRF70` board default); add `CONFIG_WIFI=y`; examples: `samples/wifi_sta_scanner`, `samples/wifi_http_files` |
| PMIC (NPM1300, I2C1 @ 0x6b) | regulators, battery, GPIOs | `CONFIG_REGULATOR=y`, `CONFIG_MFD_NPM13XX=y` |
| User button (GPIO1.15) | `usr_btn` (`gpio-button` compatible) | raw GPIO, or the driver below |

### Opt-in libraries and drivers (this module)

| Feature | Kconfig | Where |
|---------|---------|-------|
| GPIO button input driver (multi-press / long-press) | `CONFIG_GPIO_BUTTON=y` (+ `CONFIG_INPUT_GPIO_BUTTON_OWN_THREAD=y`, `..._THREAD_STACK_SIZE`, `..._THREAD_PRIORITY`) | `drivers/input/`; example: `samples/oled_button_haptic` |
| 1200-baud USB CDC → mcuboot DFU trigger | `CONFIG_CLIP_USB_DFU=y` (+ `CONFIG_CLIP_USB_DFU_DEFAULT_CDC=y` for a zero-code CDC) | `lib/clip_usb_dfu/`; details in [usb_dfu.md](../guide/firmware-update.md#1200-baud-auto-trigger-app-update) |
| Opus codec | `CONFIG_OPUS_CODEC=y` | `lib/opus/`; example: `samples/voice_recorder` (to SD) or `samples/opus_stream` (to USB) |
| SpeexDSP preprocessing (NS/AGC/dereverb) | `CONFIG_SPEEXDSP=y` | `lib/speexdsp/` |
| Lua 5.5.0 scripting | `CONFIG_LUA=y` | `lib/lua/`; example: `samples/lua_repl` (REPL over USB CDC with `clip.*` hardware bindings) |

### OLED and USB mass storage

The CH1115 driver is enabled by `CONFIG_DISPLAY=y` from the board device tree;
the module's `<clip_oled.h>` draws into a RAM buffer and pushes it with one
`display_write()`. The full app's richer UI (icons, animations) lives in
`applications/clip/src/display.c`. To expose the card as a USB drive, copy
`samples/usb_mass_storage` (new USB stack, `USBD_DEFINE_MSC_LUN`, CDC console
beside it) — and remember the rule the clip app follows: while the host owns
the card, the firmware must not touch the FAT volume.

## 8. Troubleshooting


### "Signature verification failed" on boot

The signing key in your build doesn't match the key in MCUboot on the device.
This should not happen with the board default key. If you overrode the key,
revert to `boards/seeed/clip/sysbuild/root-rsa-2048.pem` and reflash.

### Boot loop (MCUboot keeps restarting)

The app image is too large for the slot. Reduce features or enable size
optimizations:

```
CONFIG_SIZE_OPTIMIZATIONS_AGGRESSIVE=y
CONFIG_LTO=y
```

### "Network core access port is protected" / "debug port unavailable"

The core is asleep or locked. Recover:

```bash
west flash --build-dir build-myapp --recover && nrfutil device reset
```

### "unknown SB_CONFIG_*" variable

The Zephyr environment isn't sourced:

```bash
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)
```

### Can't enter recovery mode

- **Hold the button BEFORE plugging USB** — not after
- USB must be plugged in (VBUS gating — battery-only won't enter DFU)
- If the device is in deep sleep, unplug USB first, then hold button + replug
