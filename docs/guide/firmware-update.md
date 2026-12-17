---
description: "Update the reSpeaker Clip firmware: over Bluetooth from the app, over USB from the charging base, or with a programmer. Which file to use for each."
---

# Firmware Update

The reSpeaker Clip ships in a closed housing, so a firmware update never needs
a probe or an opened case: the image goes in over **Bluetooth**, or over
**USB** through the charging base. Both paths speak MCUboot's mcumgr Simple
Management Protocol (SMP) — over the SMP service of the running app, or over
the bootloader's USB CDC-ACM serial port.

> The bootloader's USB serial recovery and the application's UART console are
> independent. **Production builds (console off) still support USB serial DFU.**

## Which way should I update?

| Your situation | Way | You need |
|----------------|-----|----------|
| Everyday, with the phone app | [From the phone app](#from-the-phone-app) | SenseCraft Voice and a Bluetooth connection |
| No app, or the app's update is not an option | [BLE OTA](#ble-ota) with the `-ota.zip`, for example from nRF Connect | A phone with nRF Connect |
| The app no longer starts, or Bluetooth is unavailable | [USB serial recovery](#usb-serial-recovery) | A computer, a data cable and the charging base, and `clip.dfu` (or nrfutil) |
| A developer with a debug probe | [Programmer](#programmer-when-a-probe-is-available) | J-Link and the SWD pads |

Native USB-DFU (`dfu-util`) is **not** used — see
[Why not dfu-util / native USB-DFU?](#why-not-dfu-util--native-usb-dfu).

## What happens during an update

<figure>
  <img src="../assets/diagrams/update-paths.svg" alt="Four ways in: phone app, nRF Connect, USB serial recovery, programmer; the first three upload into the secondary slot, then MCUboot copies the image over the primary slot">
  <figcaption>The everyday paths upload into the secondary slot; a programmer writes the full image.</figcaption>
</figure>


The new image is uploaded into the device's **secondary slot** while the
current firmware keeps running. Nothing active is touched until the whole
image has arrived and its signature has been verified. On the next reboot
MCUboot copies it over the primary slot and starts it; the OLED shows the
upload and the copy as a progress bar.

This board's MCUboot runs in **overwrite-only** mode: there is no
test-and-confirm step and no automatic revert. A good image simply boots; a
bad one has to be replaced by entering recovery again.

An update started from the phone app also **erases the device's settings**:
the Clip comes back with its defaults and has to be paired again.

## Getting the firmware

Official binaries are published on **GitHub Releases** — one release per version
tag, each containing the 8 artifacts listed below:
<https://github.com/Seeed-Studio/reSpeaker_Clip/releases>

- **Field users** normally want the **production** build: upload
  `clip-<version>-production-signed.bin` (app-only upgrade) or
  `clip-<version>-production-ota.zip` (app + network core) — this is the
  low-power image with the serial console disabled.
- **Debug** builds (console on, higher idle current) are for development and
  post-mortem log inspection.
- Developers can also **build locally** — see
  [Build and Flash](../firmware/build.md) and the
  [Custom App Guide](../firmware/custom-app.md). A local build produces
  the same files in the build directory (`zephyr.signed.bin`,
  `dfu_application.zip`, `merged.hex`, ...); Releases just package them with
  version-tagged names.

Staying on an older firmware for a while? Each release keeps its own copy of
this documentation: pick the version in the **Version** menu at the top of the
site. The version a device runs is shown in the app's device page, or answers
to `AT+VERSION`.

## Artifacts (the 8 files per release)

Every GitHub Release (and every local build) produces these — on Releases they
are named `clip-<version>-{debug,production}-*`:

| File | What it is | Use with |
|------|-----------|----------|
| `clip-<version>-*-merged_CPUNET.hex` | Network core: its bootloader and the radio image | Programmer — first |
| `clip-<version>-*-merged.hex` | Application core: MCUboot + app | Programmer — second |
| `clip-<version>-*-signed.bin` | Signed **app** image | USB serial DFU, BLE (mcumgr) |
| `clip-<version>-*-ota.zip` | Multi-image package (app + net core) | USB serial DFU, BLE (mcumgr/nRF Connect) |

(`debug` and `production` variants of each = the 8 files; a local build's
`output/<version>/` export is the same set.)

For an app-only field upgrade, upload the `-signed.bin`. For a full app + net-core
upgrade, upload the `-ota.zip`.

## From the phone app

SenseCraft Voice updates the Clip over Bluetooth — see
[Device management](../app/device.md#firmware-update). It can fetch the new
version from the cloud, or take a firmware file (`zip` or `bin`) you choose.

## USB serial recovery

MCUboot (`CONFIG_MCUBOOT_SERIAL=y`, `CONFIG_BOOT_SERIAL_CDC_ACM=y`) exposes an
SMP console over USB. The device is then in *recovery mode*: the OLED shows
**Recovery Mode**, and the computer sees it as the serial device
*reSpeaker Clip DFU*.

### Enter recovery from the charging base

No tools are needed for this step — only the base, a data cable and a computer.

1. Switch the Clip **off** if it is on. Do this off the base: on USB power the
   device ignores the power-off gesture.
2. Connect the charging base to the computer with a USB **data** cable. A
   charge-only cable will not work.
3. Seat the Clip on the base so that the contacts connect firmly — twist it
   gently.
4. Press and hold the **Action Button** while the device starts, and keep
   holding until the OLED shows **Recovery Mode**.
5. The computer enumerates a serial port:

   | System | Port |
   |--------|------|
   | Windows | `COMx` — several may appear for *reSpeaker Clip DFU*; try the one listed as `vcom: 1` first |
   | macOS | `/dev/cu.usbmodem*` |
   | Linux | `/dev/ttyACM0` |

6. Upload the firmware and reset the device. The Python SDK's `clip.dfu`
   does all of it in one command (finds the recovery port by USB ID, uploads,
   resets):

   ```sh
   pip install "respeaker-clip-sdk[dfu]"   # or, from the repository: pip install -e "./sdk[dfu]"
   clip.dfu clip-<version>-production-signed.bin
   ```

   Or with nrfutil:

   ```sh
   nrfutil device list
   nrfutil mcu-manager serial image-upload --firmware clip-<version>-production-signed.bin --serial-port <port>
   nrfutil mcu-manager serial reset --serial-port <port>
   ```

   If the progress reaches 100 % and the tool does not return by itself, run
   the reset command and check the version afterwards (`AT+VERSION`).

If the **Recovery Mode** screen does not appear, the contacts are probably not
connected — the device is on the base but not on USB. Reseat it and try again.

### The three ways in

Serial recovery can be entered in three ways. All of them need USB power:

- **1200 baud** (recommended when the app runs — every app has it, no button): open
  the device's USB CDC-ACM port at **1200 baud**. The app detects the line-coding
  change, writes the boot-mode retention register, and reboots into serial recovery.
  See [1200-baud auto-trigger](#1200-baud-auto-trigger-app-update) below.
- **Button** (the way in when the app does not run): hold the **Action Button**
  (GPIO1.15) while connecting USB, or while the device powers on — the procedure
  above. The device enumerates as a serial port, e.g. `/dev/ttyACM0` (Linux),
  `COMx` (Windows), `/dev/cu.usbmodem*` (macOS).
- **Software** (app-initiated): the app writes the boot-mode retention register
  (`boot_mode0`, the `zephyr,boot-mode` node) and reboots; MCUboot then enters
  serial recovery on the next boot (e.g. the clip app's `AT+DFU` over BLE).

VBUS gating (MCUboot patch `0001-require-vbus-for-gpio-serial-recovery`) requires a
USB connection for the **button** path, so the device is never left listening for DFU
on battery. The 1200-baud and software paths are not VBUS-gated (VBUS is present
anyway — the trigger arrives over USB).

### 1200-baud auto-trigger (app update)

The standard "open the CDC port at 1200 baud → reboot into the bootloader" pattern
(Arduino/Adafruit/UF2 style) is built into the board, so **every clip app gets it
with no code**. When the host sets the CDC-ACM line coding to 1200, the app sets the
mcuboot boot-mode and reboots; MCUboot enters serial recovery on the next boot.
mcuboot itself does not detect 1200 baud — the app-side trigger drives the existing
`bootmode_set` + recovery flow.

**USB IDs** (Seeed VID `0x2886`):

| State | PID | Meaning |
|-------|-----|---------|
| Application running | `0x0069` | The app's CDC-ACM port — trigger 1200 baud on this one. |
| MCUboot serial recovery | `0x8069` | The `0x8000` bit marks bootloader mode — upload to this port. |

**Trigger from the host** — `clip.dfu` does it for you (it opens the app port at
1200 baud, waits for the recovery port, uploads and resets, all in one go):

```sh
clip.dfu clip-<version>-production-signed.bin
```

By hand (pyserial; any tool that sends `SET_LINE_CODING` at 1200 works):

```sh
python3 -c "import serial; s=serial.Serial('/dev/ttyACMx',1200); s.close()"
```

The device reboots; a new CDC-ACM port (PID `0x8069`) appears. Upload the app:

```sh
nrfutil mcu-manager serial image-upload --firmware clip-<v>-signed.bin --serial-port /dev/ttyACMx
nrfutil mcu-manager serial reset     --serial-port /dev/ttyACMx
```

**clip app caveat — USB is BLE-gated.** The clip app does not enable USB by default;
first send `AT+USB=on` over BLE, then the CDC-ACM port (PID `0x0069`) appears and the
1200-baud trigger works. Samples and custom apps that use the default CDC
(`CONFIG_CLIP_USB_DFU_DEFAULT_CDC=y`, the board default) auto-enable USB at boot, so
no BLE step is needed there.

**Trying a sample, then coming back.** Every image under `samples/` boots under
the same MCUboot, so the same cable and the same command move between the
official firmware and any demo without a probe — `clip.dfu <demo>.signed.bin`
to try one, `clip.dfu <official>.signed.bin` to return:

```sh
clip.dfu build/oled_button_haptic/zephyr/zephyr.signed.bin   # try a demo
clip.dfu clip-<version>-production-signed.bin                # back to official
```

Samples auto-enable USB at boot, so from a running sample no button or
`AT+USB=on` is needed for the next flash. The card is left alone by the samples (they write only their own demo
files); the official app's settings and bonds are kept too — only the
explicit `--erase-settings` / `--erase-sd` remove those.

#### How it's wired (board level)

The trigger lives in the `lib/clip_usb_dfu/` module, compiled into every clip app.
Two Kconfig symbols control it (board defaults in
`boards/seeed/clip/Kconfig.defconfig`):

| Kconfig | Default | What it does |
|---------|---------|--------------|
| `CONFIG_CLIP_USB_DFU` | `y` when `BOOTLOADER_MCUBOOT` is set: every app image has it, while the
bootloader and the test images without MCUboot do not | The shared `clip_usb_dfu_check()` hook — on 1200 baud it calls `bootmode_set(BOOT_MODE_TYPE_BOOTLOADER)` and schedules a deferred reboot. Any app's USB message callback can call it. |
| `CONFIG_CLIP_USB_DFU_DEFAULT_CDC` | `y` | A minimal CDC-ACM interface, auto-initialized and enabled via `SYS_INIT` (Arduino-style), so apps without their own USB stack (e.g. samples) get the trigger with zero code. Apps with their own CDC (the clip app) set this to `n` and call `clip_usb_dfu_check()` from their own USB message callback. |

The hook pulls in `REBOOT`, `UART_LINE_CTRL` (required to read the host-requested
baud — without it `uart_line_ctrl_get()` returns `-ENOTSUP` and the trigger silently
no-ops), and the retention chain (`RETAINED_MEM` / `RETENTION` /
`RETENTION_BOOT_MODE`).

> **Stack note.** The board also bumps `CONFIG_UDC_NRF_THREAD_STACK_SIZE` to 1024
> when the default CDC is on. The UDC driver thread handles host enumeration and is
> only 512 bytes by default; apps that combine the default CDC with
> `LOG_MODE_IMMEDIATE` overflow it during enumeration (manifests as a stack-overflow
> fault at boot). 1024 fixes this; the clip app is unaffected (it uses its own CDC +
> deferred LOG and keeps the 512 default).

## USB serial DFU procedures

Pick any one tool — they all speak SMP over the same CDC-ACM port. Adjust the
serial port and firmware path to your system.

### Option A — `clip.dfu` from the Python SDK (recommended)

A pure-Python mcumgr-over-serial client (`pyserial` is its only dependency; no
nrfutil, no Go toolchain). It finds the Clip by USB ID (`2886:0069` running app
/ `2886:8069` bootloader), triggers the 1200-baud reboot itself when the app is
running, uploads a `signed.bin` or an `ota.zip`, and resets:

```sh
pip install -e "./sdk[dfu]"                       # once, from the repository root

clip.dfu --ports                                  # which Clip ports the computer sees
clip.dfu clip-<version>-production-signed.bin    # app image: trigger, upload, reset
clip.dfu clip-<version>-production-ota.zip       # app + net core package
clip.dfu --list                                   # images, slots, versions, hashes
clip.dfu --reset                                  # leave recovery mode

# MCUboot's recovery commands (both need --confirm):
clip.dfu --erase-settings --confirm               # BLE bonds + settings (LittleFS superblock)
clip.dfu --erase-sd --confirm                     # the card's FAT filesystem

# A custom app / a sample instead of the official firmware:
west build --board clip/nrf5340/cpuapp samples/oled_button_haptic
clip.dfu build/oled_button_haptic/zephyr/zephyr.signed.bin
```

It refuses an image larger than the slot's serial-number page allows
(950 272 bytes) before touching the device. On Linux, if the port is not
accessible, add yourself to `dialout` or run with `sudo`.

### Option B — `nrfutil mcu-manager`

nrfutil (Nordic's tool; ≥ 8.x with the `mcu-manager` plugin) speaks mcumgr SMP
over serial or BLE.

```sh
# List serial ports
nrfutil device list

# Upload the app image (single-core field upgrade)
nrfutil mcu-manager serial image-upload \
    --firmware clip-<version>-production-signed.bin \
    --serial-port /dev/ttyACM0

# ...or the full package (app + net core)
nrfutil mcu-manager serial image-upload \
    --firmware clip-<version>-production-ota.zip \
    --serial-port /dev/ttyACM0

# Reset to apply (MCUboot verifies the signature and copies the image on next boot)
nrfutil mcu-manager serial reset --serial-port /dev/ttyACM0
```

`--firmware` accepts BIN, HEX, or ZIP (ZIP = multi-image package).

### Option C — `mcumgr`

The upstream mcumgr CLI (`go install github.com/apache/mynewt-mcumgr/cli/mcumgr@latest`).

```sh
mcumgr --conntype serial --connstring dev=/dev/ttyACM0,mtu=512 \
    image upload clip-<version>-production-signed.bin

# Inspect / confirm / reset
mcumgr --conntype serial --connstring dev=/dev/ttyACM0,mtu=512 image list
mcumgr --conntype serial --connstring dev=/dev/ttyACM0,mtu=512 reset
```

### Option D — nRF Connect

- **Desktop**: Programmer app → select the serial port → add the `-signed.bin` or
  `-ota.zip` → "Update".
- **Mobile**: Device Manager app → connect over BLE → "Add file" → the `-ota.zip` →
  "Update". (This is the BLE path; see below.)

## BLE OTA

Same SMP protocol over Bluetooth LE. Use the `-ota.zip`.

- **nRF Connect mobile** (Device Manager): connect to the device → "Add file" →
  `clip-<v>-*-ota.zip` → "Update".
- **nrfutil**:
  ```sh
  nrfutil mcu-manager ble image-upload \
      --firmware clip-<version>-production-ota.zip \
      --address <DEVICE-BLE-MAC>
  ```
- **mcumgr**:
  ```sh
  mcumgr --conntype ble --connstring peer_name=Clip \
      image upload clip-<version>-production-ota.zip
  ```
  (`peer_name` does a prefix match against the device's BLE advertised name,
  which is `Clip XXXX` — the 4 hex suffix of the FICR device id. Note that
  `ClipAP_XXXX` is the **Wi-Fi AP SSID**, not the BLE name.)

In nRF Connect the two steps look like this — the DFU button on the connected
device, then the mode dialog after the file is picked:

<div class="shot-row">
  <img src="../assets/app/ota-dfu.jpg" alt="nRF Connect: the connected Clip's services, with the DFU button in the toolbar marked">
  <img src="../assets/app/ota-mode.jpg" alt="nRF Connect: the DFU mode dialog that follows the file selection">
</div>

### BLE OTA from a Linux host (BlueZ) — pairing requirements

A Linux box (jump host, CI rig) can drive BLE OTA through BlueZ, but the
device will **drop every connection at service discovery** ("device
disconnected") or answer `PIN or Key Missing` on re-connect unless BOTH of
the following are in place. Verified on the bench, 2026-12-07:

1. **`Privacy = on`** in `/etc/bluetooth/main.conf` (then
   `systemctl restart bluetooth`). With BlueZ privacy off the central uses
   its public address and distributes no IRK; the device accepts the
   pairing but does not keep the key, and the next connection fails
   encryption. With privacy on (central uses an RPA and distributes
   IRK + identity) pairing and re-connection work. Android/iOS/Windows
   centrals have privacy on by default, which is why the phone apps are
   unaffected. The kernel may refuse a runtime `btmgmt privacy on`
   (`0x0b Rejected`) — set it in `main.conf` and restart `bluetoothd`.
2. **A pairing agent must be registered**: `bt-agent -d -c NoInputNoOutput`
   (run as root; the device pairs Just Works). `bluetoothd` dropping its
   registration (it is lost on every `systemctl restart bluetooth`) makes
   `bluetoothctl pair` fail with `AuthenticationFailed` — restart the agent.
   Check with `pgrep -x bt-agent` (not `pgrep -f`, which matches the shell).

Notes for a script (see `smp_ble.py` in the repo history / test tools):

- The SMP header is big-endian: `op(1) flags(1) len(2) group(2) seq(1) cmd(1)`.
- The SMP characteristic is write-without-response + notify; the device
  reassembles up to `buf_size` (2475 B). Wait ≥3 s after connect before the
  first write (encryption + the device's own MTU exchange land late; earlier
  writes are silently dropped).
- Image upload keys: `image`, `data`, `len` (required on the first packet),
  `off`, optional `sha`. There is **no `slot`** key; an unknown key fails
  the CBOR decode with a top-level `rc`.
- State read and state write share command id 0 (read op / write op); id 2
  is ERASE. To apply the upload: `state write {hash, confirm:false}` (marks
  the slot pending) → `os reset`. A plain reset without the pending mark
  leaves the new image untouched.

## Programmer (when a probe is available)

Full image, no signature-slot dance:

```sh
west flash --build-dir build-clip && nrfutil device reset
# or, with the release files — two cores, two files, network core first:
nrfutil device program --firmware clip-<version>-production-merged_CPUNET.hex --core network --serial-number <JLINK-SN>
nrfutil device program --firmware clip-<version>-production-merged.hex --serial-number <JLINK-SN>
nrfutil device reset --serial-number <JLINK-SN>
```

`--core` is the option of nrfutil 7 and later; nrfutil 6 spells it
`--core-name`. `west flash` programs both files in that order by itself.
`merged.hex` holds only the application core; a blank device has no Bluetooth
without `merged_CPUNET.hex`. On a device that already runs this version's
network core, the second `program` line alone is enough.

On a device that has booted before, the three lines still work as they are
(no `recover` first): measured on nrfutil 8.1, about 2 s for the network core
and 7 s for the application core. Programming the application core erases the
whole core, the serial-number page included — the firmware restores that page
from its backups at boot, so the serial number, the settings and the pairing
(external flash) survive.

> `west flash --reset` does **not** work on this board — reset separately with
> `nrfutil device reset`.

## Why not dfu-util / native USB-DFU?

`dfu-util` speaks the standard USB DFU device class (`USB_DFU_CLASS`), which is a
**different transport** from mcumgr-over-CDC-ACM. MCUboot supports it
(`BOOT_USB_DFU_WAIT`/`BOOT_USB_DFU_GPIO` choice), but it is **disabled** here
(`BOOT_USB_DFU_NO`), and intentionally so:

- The bootloader partition is ~99% full (USB CDC-ACM serial recovery + OLED already
  occupy the slot). Enabling the DFU class on top would overflow it; you would have
  to drop the OLED display patch or the CDC-ACM recovery, or grow the mcuboot
  partition (repartitioning the app slots).
- NCS/mcuboot's primary, well-supported upgrade path is mcumgr SMP — over serial
  CDC-ACM **and** BLE — which already covers USB and wireless field upgrades.

So the mcumgr path (above) is the supported route. `dfu-util` would only be worth
revisiting if a host without mcumgr/nrfutil must be supported and the bootloader
partition is enlarged.

## Post-upgrade verification

After the copy and the reboot:

```sh
nrfutil mcu-manager serial image-list --serial-port /dev/ttyACM0   # running image + hash
# or on the device: AT+VERSION  →  confirms the new version string
```

## Troubleshooting

### No `0x8069` recovery port appears

- **Cable**: try another USB cable — charge-only cables have no data lines.
- **VBUS**: the **button** path is VBUS-gated (MCUboot patch `0001`); without a
  real USB connection the device will never enter serial recovery that way.
- **Button timing**: hold the user button **before/while** plugging USB, and keep
  holding until the device enumerates. The OLED shows "Recovery Mode".
- **1200-baud path on the clip app**: USB is BLE-gated — send `AT+USB=on` over
  BLE first so the app's CDC port (PID `0x0069`) appears, then trigger 1200
  baud. If BLE is unavailable, the **button path is the fallback** — it needs no
  BLE, only a USB connection.

### Upload fails / interrupted mid-upload

Serial recovery is idempotent — nothing is written to the active (primary) slot
until the full image has been received into the secondary slot and its
signature verified. Just re-run the upload from scratch; a partial image in the
secondary slot is harmless.

### Device rejects the image (signature verification failed)

The image was signed with a different key than the one baked into the device's
MCUboot. Re-obtain the official artifacts from
[Releases](https://github.com/Seeed-Studio/reSpeaker_Clip/releases). Note that
this repository's default key (`root-rsa-2048.pem`) is MCUboot's
publicly-available **sample** key — fine for development, but any image you
build yourself with it will only run on development devices expecting that key.

### Bad image boots / device misbehaves after upgrade

This board's MCUboot runs in **overwrite-only** mode
(`MCUBOOT_MODE_OVERWRITE_ONLY` in `boards/seeed/clip/Kconfig.sysbuild`) — the
new image is copied over the primary slot with **no automatic revert** and no
`image-confirm`/revert semantics. If the upgraded image is bad, recovery means
re-entering serial recovery (1200 baud, or button + USB) and uploading a known
good image (e.g. the last working version from Releases).

### Boot loop after repeated pair/unpair

A corrupted settings partition (`/lfs/settings/run` on the external flash)
can stall `settings_load` and boot-loop the app. Recover without opening the
device: enter serial recovery (above) and use the MCUboot custom **erase
settings** mcumgr command (group 64 / peruser, command 1 —
`patches/mcuboot/README.md` patch `0004`), which erases the LittleFS
superblock so the filesystem reformats cleanly on next boot (BLE bonds and app
settings are lost). The **erase SD card** command (command 0) is the sibling
factory-reset.

### Still bricked

The last resort is SWD/J-Link reflashing of the full image (`*-merged_CPUNET.hex`, then `*-merged.hex`) —
a **development** operation that needs an opened device and a probe. Enclosed
field devices should go through RMA instead.

