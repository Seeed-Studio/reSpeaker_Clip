# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Commit Rules

- Do not add `Co-Authored-By` lines to commit messages.
- Code must compile with zero warnings. Fix all compiler warnings before committing.

## Project Overview

reSpeaker Clip is a Zephyr RTOS firmware project for the Seeed reSpeaker Clip board, based on the Nordic nRF5340 dual-core MCU. It is a voice recording device with BLE, WiFi (access point and router modes), and USB connectivity, AT command control, and UDP file transfer.

The same repository carries the clients that talk to that AT protocol: the Python SDK (`sdk/`), the older Python library and tools (`applications/clip/tests/`), and the SenseCraft Voice app with the Flutter, Android and iOS SDKs (`mobile/`).

- **RTOS**: Zephyr 4.3 through Nordic nRF Connect SDK (NCS) v3.3.0 — active on `main`. NCS v3.2.1 is no longer supported (`main` requires v3.3.0-only Kconfig).
- **Hardware**: nRF5340 (dual-core: Application core + Network core)
- **Key Features**: PDM microphone array, OLED display (CH1115), SD card, WiFi (nRF7002), external SPI flash, haptic motor, battery monitoring (NPM1300 + nRF Fuel Gauge, custom "240"/HSZ 362123 model), USB CDC serial + USB MSC (SD card mass storage), hardware watchdog

This repo (`module.yml` → `board_root`/`dts_root`) also carries the lineage of the related **reSpeaker Lav** lavalier product (see the `reSpeaker Lav/` tree, the `240` battery, and DTS comments referencing "Lav"). The Clip is the active target.

## Environment Setup

Active development uses **NCS v3.3.0** (`main` is the active branch):
```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)
```

`ZEPHYR_EXTRA_MODULES` must be an environment variable (not CMake), because Kconfig module discovery happens before CMake configuration.

The local NCS tree must carry the five MCUboot patches of `patches/mcuboot/` (see *MCUboot Patch Development*): without them the build still succeeds, with a bootloader that has no OLED UI, no VBUS gate on recovery and no erase commands. `git -C ~/ncs/v3.3.0/bootloader/mcuboot status --short` must show eight lines (six modified, two new); apply them again after a fresh NCS install or a `west update` that moved `bootloader/mcuboot`. The copy-paste loop is in `docs/firmware/build.md` ("The MCUboot patches").

> **v3.2.1 is dropped.** `main` migrated to v3.3.0-only Kconfig (e.g. the WPA3 `..._WPA3_IMPLEMENTATION_NONE` choice, commit `099f62f`) and will no longer build against NCS v3.2.1. The `ncs/v3.3.0` branch is an older, diverged v3.3.0 line (~12 commits behind `main`); the local `master` is only the ancient initial import.

Every app on this board builds as a Zephyr **sysbuild** (MCUboot + app core + network-core radio) **by default, with no per-app sysbuild config**. The board provides it all:

- `boards/seeed/clip/Kconfig.sysbuild` — auto-sourced by sysbuild (Zephyr `hwm_v2.cmake`). Defaults `BOOTLOADER_MCUBOOT`, overwrite-only mode, dual-image OTA, `NETCORE_IPC_RADIO` (note: a `choice` symbol — set via `choice NETCORE`, not `config ... default y`), `SECURE_BOOT_NETCORE`, and the RSA signing key (`$(ZEPHYR_RESPEAKER_CLIP_MODULE_DIR)/boards/seeed/clip/sysbuild/root-rsa-2048.pem`).
- `sysbuild/CMakeLists.txt` (module root, registered via `sysbuild-cmake:` in `zephyr/module.yml`) — points the `mcuboot` and `ipc_radio` images at the board's shared config as a **fallback** (an app overrides by providing its own `<app>/sysbuild/<image>.{conf,overlay}`).
- `boards/seeed/clip/sysbuild/` — the real shared files: `mcuboot.conf`, `mcuboot.overlay`, `ipc_radio/prj.conf`, `root-rsa-2048.pem`.
- `boards/seeed/clip/pm_static_clip_nrf5340_cpuapp.yml` — auto-discovered by the NCS partition manager.

So a sample is just `CMakeLists.txt` + `prj.conf` + `src/` and still boots under the custom signed MCUboot. See `docs/firmware/custom-app.md`. Pattern copied from `xiao_esp32c6`.

## Building & Flashing

```sh
# Build (incremental)
west build --build-dir build-clip --board clip/nrf5340/cpuapp applications/clip

# Build (clean)
west build --build-dir build-clip --pristine --board clip/nrf5340/cpuapp applications/clip

# Flash and reset (required: west flash --reset does NOT work on this board)
west flash --build-dir build-clip && nrfutil device reset

# View serial output
minicom -D /dev/ttyACM0 -b 921600  # Clip UART0 debug console @921600 (board default). When a J-Link probe is also connected, the J-Link takes ttyACM0 and the Clip's UART0 bridge is ttyACM1 — adjust to whichever is the "USB Single Serial" / non-J-Link port.
```

**Board identifier**: `clip/nrf5340/cpuapp` (NOT `respeaker/...`)

### Power Management

`CONFIG_PM_DEVICE_RUNTIME=y` enables automatic peripheral power management (UART/I2C/SPI suspend when idle). The debug UART console leaks ~570µA at idle; the `production` snippet disables it, reaching ~350µA at 3.7V (170µA steady baseline). Full idle power budget, regulator map, and measurement procedure: **docs/firmware/power.md** (that file owns the power figures).

### Build Snippets

Snippets: the app-local `production` snippet is in `applications/clip/snippets/` (each snippet has a conf file, optional overlay, and `snippet.yml`); the board-scoped `usb-console` snippet is in the module root `snippets/` (registered through `zephyr/module.yml`, so `-S usb-console` finds it from any app).

| Snippet | Purpose | Changes |
|---------|---------|---------|
| `production` | Low-power production firmware | Disables UART console + UART log backend (`CONFIG_CONSOLE=n`, `CONFIG_UART_CONSOLE=n`, `CONFIG_LOG_BACKEND_UART=n`); FS log default follows (off). Idle ~350µA at 3.7V vs ~higher for the debug build. |

The default (no-snippet) build is the **debug** image: UART console on, FS log to `/SD:/LOG` at INF level (`CLIP_LOG_FS_DEFAULT_ON` defaults to `LOG_BACKEND_UART`); DBG (`AT+LOG=debug`) is compiled for the `audio` and `wifi` modules only. Use the `production` snippet for battery/production builds where the console leak matters.

**Image size budget (hard):** the factory SN page sits at 0xFE000 inside `mcuboot_primary`, so `zephyr.signed.bin` must be **≤ 950272 B** in every variant (measured on the 1.0.0 tree after `AT+PURGE`, the stack/SD/heap/reentrancy fixes, auto-sync preemption, non-enhanced RTC over Wi-Fi/UDP, the AP/STA OLED icons and the charger-error recovery: debug 928012 B — 21.7 KB of headroom — and production 923708 B; SRAM is the tight one: about 2.3 KB and 2.6 KB free of 440 KB). The link fails with `app image overruns the SN backup page` otherwise (`applications/clip/linker/sn_reserve.ld`). Neither the page nor the partition may move — SN layout and MCUboot are frozen in the field. The room is the supplicant's: its own debug output is compiled out (`CONFIG_WIFI_NM_WPA_SUPPLICANT_NO_DEBUG=y`, 25 KB; the firmware's Wi-Fi diagnostics are its own and stay), and before that the debug image sat 156 B under the limit. When the budget is hit again, cut logging first — the app's logs, not the diagnostics.

Build with snippet: `west build ... -- -DSNIPPET_ROOT=$(pwd)/applications/clip -DSNIPPET=production` (under sysbuild the app dir is not searched for snippets — SNIPPET_ROOT must point at it, absolute path).

### Output Firmware

Two images per release: **debug** (`build-clip`, console + SD log) and **production** (`build-clip-prod`, `-- -DSNIPPET_ROOT=$(pwd)/applications/clip -DSNIPPET=production`, console off); 8 artifacts each (merged/CPUNET hex, ota.zip, signed.bin per variant). Version: `applications/clip/VERSION` → `APP_VERSION_STRING`; release.yml derives the release version from the tag itself. Full artifact table, tag+push procedure, manual export block, and botched-release fix: **docs/firmware/release.md**.

**CI** — every workflow runs on PRs and on pushes to `main` and `release/**` (`docs.yml` deploys on `main` and release tags). `firmware.yml`: the application, debug + production, compile check only (west + Zephyr SDK 0.17.0 + NCS v3.3.0 from the composite action `.github/actions/setup-ncs`, which also applies the MCUboot patches). `firmware-images.yml`: the 11 samples and the 10 test images in 7 shards, only when something they are made of changed (paths filter). `python-tests.yml`: the legacy `pytest -m unit` and the SDK tests on Python 3.10 and 3.12. `mobile-ci.yml` analyzes and unit-tests the `mobile/` SDKs **and the app** (`flutter analyze --no-fatal-infos` — the app carries ~30 lint infos — plus its widget tests); `mobile-verify.yml` (push + manual) builds the SDK example. `release.yml` is **tag-triggered**: builds both variants, exports the 8 artifacts, publishes a GitHub Release whose body is `docs/release_notes/vX.Y.Z.md` (must exist before tagging or the job fails). SDK/requirements-install gotchas: docs/firmware/release.md ("CI internals" appendix). Nothing in CI runs a device suite.

**To publish a release:** add `docs/release_notes/v$VERSION.md` + bump `applications/clip/VERSION`, commit, then `git tag vX.Y.Z && git push origin vX.Y.Z` — CI builds and creates the GitHub Release with all artifacts.

## Testing

### Python Tools

```sh
# Install dependencies
pip install -r applications/clip/tests/requirements.txt

# UDP file sync (WiFi AP mode)
python applications/clip/tests/tools/udp_sync.py --session <session_id>
python applications/clip/tests/tools/udp_sync.py --all-sessions

# Recording tool
python applications/clip/tests/tools/record.py

# UDP terminal
python applications/clip/tests/tools/udp_terminal.py
```

WiFi AP: SSID `ClipAP_XXXX` (last 4 hex of chip ID), Password **per-device, randomly generated at first boot** (read it with `AT+WIFI?`; there is no universal default — the old `12345678` constant is unused), IP `192.168.4.1`, UDP Port `8089`. In STA mode (`AT+WSTA`) the device sits on the router-leased IP instead, same port/protocol

### BLE Testing

```sh
# Interactive BLE AT terminal (auto-discovers the device, or pass an address)
python applications/clip/tests/tools/ble_terminal.py
python applications/clip/tests/tools/ble_terminal.py AA:BB:CC:DD:EE:FF
```

Application-level pytest suite lives in `applications/clip/tests/tests/` (run `pytest` from `applications/clip/tests/`): `pytest -m unit` needs no device; the device tests run against a paired Clip over BLE (`CLIP_DEVICE_ADDRESS`) and record what they need, so nothing depends on what is on the card. `test_at_protocol.py` covers every registered command in every accepted form (its table is read from `src/at_commands.c`), `test_combinations.py` the commands in RECORDING / PAUSED / RTC / a running download / WIFI_SYNC, `test_transfer.py` and `test_storage.py` the file frames and the card (the frames are logged by the `device` fixture in `device.file_frames` and checked against `docs/protocol/ble-file-transfer.md`). Destructive tests (`AT+FORMAT`, `AT+PURGE`, `AT+GC`, `AT+PAIR=reset`, `AT+FACTORY=confirm`) run only with `CLIP_TEST_DESTRUCTIVE=1`. Never send those five in an ad-hoc probe. A whole run is 30–40 min on the bench.

### Hardware Tests (Zephyr sysbuild)

```sh
west build --build-dir build-test --board clip/nrf5340/cpuapp --pristine tests/clip
west flash --build-dir build-test && nrfutil device reset
```

### Factory & RF Test Firmware

Each is a standalone sysbuild image under `tests/<name>`, built like the hardware test above (`west build --build-dir build-<name> --pristine --board clip/nrf5340/cpuapp tests/<name>`). **All of them except `tests/re` opt out of MCUboot** (factory/cert firmware, flashed directly via J-Link) via a per-test `sysbuild.conf` setting `SB_CONFIG_BOOTLOADER_NONE=y` (+ `SB_CONFIG_SECURE_BOOT_NETCORE=n`, and `SB_CONFIG_NETCORE_NONE=y` for tests that don't need BLE).

| Test | Purpose |
|------|---------|
| `tests/clip` | Multi-image hardware test suite (also hosts the `lfxo`/`hfxo` shell below); per-board unique BLE name + AP SSID `Clip_<6hex>` derived from chip id (FICR), read via the `ident` shell command |
| `tests/dtm` | BLE Direct Test Mode for RF conformance/certification (2-wire UART @19200; cpunet runs DTM, cpuapp bridges IPC→UART) |
| `tests/wifi_radio` | nRF70 WiFi radio test for RF certification (TX/RX, tone, IQ, FICR) |
| `tests/wifi_shell` | Nordic's Wi-Fi shell with zperf on the board: the DUT for the EN 300 328 / EN 301 893 adaptivity measurements (EU regulatory domain by default) |
| `tests/battery_cycle` | Battery cycle-life test image — voltage-hysteresis charge/discharge state machine (3.5V/4.12V), discharging via WiFi TX load, fuel-gauge % + state on OLED, temp-hysteresis charge cutoff |
| `tests/re` | Reference-board bring-up: a peripheral soak test with pass/fail totals (builds with MCUboot, the board defaults) |

### Crystal Capacitance Tuning (tests/clip)

The board has no external load capacitors for LFXO/HFXO. Internal capacitors must be enabled via registers. Use the test firmware shell commands to tune:

```
lfxo get                — Read 32.768kHz crystal capacitance
lfxo set <0-3>          — Set (0=external, 1=6pF, 2=7pF, 3=9pF)
hfxo get                — Read 32MHz crystal capacitance
hfxo set <pF>           — Set in pF (7.0-20.0, step 0.5, 0=external)
```

After finding optimal values, configure in device tree:
```dts
&lfxo {
    load-capacitors = "internal";
    load-capacitance-picofarad = <7>;
};
&hfxo {
    load-capacitors = "internal";
    load-capacitance-picofarad = <9>;
};
```

## Documentation

Published as a website — <https://seeed-studio.github.io/reSpeaker_Clip/> — built from `docs/` with VitePress (`docs/.vitepress/config.mts`: nav, sidebar, GitHub-compatible heading anchors) by `.github/workflows/docs.yml` on every push to `main`. The pages are product-level, not firmware-only: sections `product/`, `app/` (the SenseCraft Voice app), `guide/`, `developers/`, `protocol/`, `firmware/`, `release_notes/`. `docs/README.md` is the GitHub-facing map, the writing rules and the "single source of truth" table (which page owns which fact).

- `docs/product/` - overview, hardware (owns the product specifications), quick-start
- `docs/app/` - the phone app: connect, recordings and sync, AI providers, device management, FAQ
- `docs/guide/` - buttons-and-display (owns the gestures), recording, wifi (owns the Wi-Fi modes and network names), usb, firmware-update (owns the update paths), faq
- `docs/developers/` - index, python-sdk, python-lib, mobile-sdk, rtc-streaming, tutorials
- `docs/protocol/index.md` - AT command protocol: overview, GATT service, command grammar
- `docs/protocol/at-commands.md` - every AT command (Appendix A owns the command list)
- `docs/protocol/ble-file-transfer.md`, `udp.md` - the binary frame formats
- `docs/protocol/events.md`, `ble-ota.md`, `notes.md` - states/events/button, mcumgr over BLE, design notes
- `docs/firmware/build.md` - Build and flash: toolchain, build, flash, console, image size budget
- `docs/firmware/architecture/` - System architecture design: `index.md` (overview and
  page map), `modules.md`, `data-and-states.md`, `threads-and-memory.md`,
  `hardware-and-config.md`
- `docs/firmware/extend-at.md`, `custom-app.md` - Add a custom AT command; custom apps (OTA, USB serial DFU recovery, signing)
- `docs/firmware/power.md` - Idle power budget and regulator map (owns the power figures)
- `docs/firmware/testing.md` - Host suites, hardware test images, samples
- `docs/firmware/troubleshooting.md` - Symptom→cause→fix table (build, console, runtime, storage, recovery)
- `docs/firmware/release.md` - Release versions, artifacts, tag+CI procedure, the documentation site
- `docs/firmware/requirements.md`, `audio-quality-standard.md`, `development-log.md` - requirements, audio quality standard (ASR target), development log (a record for the maintainers: `srcExclude` keeps it out of the published site)

Rules that keep a page working on GitHub and on the site: the build fails on a dead link or on a bare `<placeholder>` outside code (escape it or put it in backticks); links inside `docs/` are relative; framework diagrams are generated by `docs/scripts/gen_diagrams.py` into `docs/assets/diagrams/` (edit the generator, not the SVG); pictures are in `docs/assets/`, fetched and compressed by `docs/scripts/fetch_assets.py`. Every page opens with a one-line frontmatter `description` (the meta description and the Open Graph/Twitter tags; the preview picture is generated by `docs/scripts/gen_og_image.py`). Prose spells `Wi-Fi`; identifiers keep `WiFi` (`AT+WIFI`, JSON keys, Kconfig symbols, file names, the OLED prompt texts). A release note stays short — the features and fixes a user notices, a line or two each. Check without a build: `python3 docs/scripts/check_doc_links.py` (links, anchors, placeholders, stale `docs/<page>.md` references across the repository). Local preview: `cd docs && npm ci && npm run dev`.

**Versioned documentation:** every release from 1.0.0 on gets a frozen copy of `docs/` under `/v<version>/` of the site. `docs/scripts/build-snapshots.sh` extracts each release tag and builds it with `DOCS_SNAPSHOT` set (the config then shows a banner and drops the edit link); `docs/scripts/build.sh` (`npm run build:all`) builds the whole site and is what the workflow deploys — on push to `main` and on a pushed release tag. Archiving needs no step at release time. An archived copy is never edited: fix on `main`, or move the tag.

## Application Architecture

The application (`applications/clip/`) uses an event-driven architecture with triple transport support (BLE + WiFi UDP + USB CDC). All three are AT-command channels; the active one is auto-selected per response.

### Event System

Central event dispatcher (`clip_event.c`) with async (non-blocking, from button ISRs) and sync (blocking, from AT commands) posting. Events: START, STOP, PAUSE, RESUME, MARK, WIFI_ON, WIFI_OFF, etc.

### States

IDLE ⇄ RECORDING ⇄ PAUSED, and IDLE ⇄ WIFI_SYNC (`transition_table` in `clip_event.c`). A download runs beside that and does not change the state; TRANSMITTING, ERROR and OTA are in the table but never entered. Stored SD recording and Wi-Fi exclude each other in both directions — Wi-Fi is refused while a recording runs **or is paused**, and stored `START` is refused in `WIFI_SYNC`. Live RTC streaming (`AT+START=rtc`) is accepted in `WIFI_SYNC` (non-enhanced Opus only, ~15.2 KB heap), returns to `WIFI_SYNC` on `STOP`, and tears down to `IDLE` if `WIFI_OFF` arrives during a UDP RTC stream. Holding the physical button during an unattended `AT+UDP=auto,1` sync window preempts the window (cancels transfer, closes Wi-Fi via non-blocking `preempt_work`, then posts `START`).

### Transport Abstraction

`transport.c` provides a unified interface over BLE (`transport_ble.c`), UDP (`transport_udp.c`), and USB CDC (`usb_cdc.c`). Auto-selects active transport (UDP priority over BLE). Max 512 bytes per packet. Separate send vs send_file_data (BLE uses FILE_DATA characteristic). `TRANSPORT_TYPE_USB` carries AT commands over the USB CDC ACM serial port.

### RTC Live Streaming (`rtc_stream.c`)

**AT-only feature** (`AT+START=RTC`): the button's hold-release always starts the SD recording pipeline — a gesture that silently skips the SD card would be too easy to trigger accidentally.

`AT+START=RTC` runs the mic pipeline without touching the SD card; encoded
Opus frames go to a bounded drop-oldest queue (`CONFIG_CLIP_RTC_QUEUE_FRAMES`
× `CONFIG_CLIP_RTC_FRAME_MAX_BYTES`). `AT+DOWNLOAD=<session>` on the active
RTC session **discards** whatever was queued before it (RTC delivers "now" —
pre-DOWNLOAD audio is never sent) and streams `STREAM_START/DATA/END` frames
(0x13/0x14/0x15) over either the **BLE** FILE_DATA characteristic or **Wi-Fi
UDP** (port 8089; `AT+DOWNLOAD` must match the transport that sent `AT+START=RTC`).
When Wi-Fi is up (AP or STA), `audio.c` sets `no_dsp = true` (bypassing SpeexDSP
without altering `AT+MODE?`) so the ~15.2 KB normal Opus encoder fits beside
Wi-Fi (~32.7 KB heap free beside STA, ~18.1 KB beside AP).
Backpressure drops frames (never blocks/retries); since `seq` advances only
after a successful send, device-side drops don't create seq jumps (over BLE,
gaps flag protocol drift; over UDP, gaps indicate lost datagrams).
Session auto-aborts 5 s after START without DOWNLOAD, on BLE disconnect (BLE RTC),
or on Wi-Fi stop/disconnect (UDP RTC).
AT+PAUSE/RESUME pause/resume the stream (pause discards queued data);
AT+MARK is rejected. The audio `data_callback` hook (audio.c) feeds the
queue from the audio thread — callbacks there must stay O(1).

The stream and file transfers share the file-data path and are
**mutually exclusive** (CLIP-015-002): `AT+START=RTC` / RTC `AT+DOWNLOAD` are
refused ("Transfer active, stop it first") during a transfer; a file
`AT+DOWNLOAD` is refused ("RTC stream active, stop it first") while an RTC
session is active.

### USB Interface (`usb_cdc.c`)

The device enumerates over USB (Seeed VID `0x2886`) with two classes:
- **CDC ACM serial** — a third AT-command channel (`TRANSPORT_TYPE_USB`), wired into `at_server` exactly like BLE/UDP.
- **MSC mass storage** — exposes the SD card as a drive (LUN `"SD"`).

It is **VBUS-aware**: auto-disables USB immediately on VBUS removal, and auto-disables after 10 min if USB is enabled but no cable is present (`USB_NO_VBUS_TIMEOUT_MS`). State changes are pushed to the app via `ble_notify_event("usb", ...)`.

### AT Commands

All commands return JSON responses. Key commands:
- `AT+START` / `AT+STOP` - Recording control
- `AT+LIST` / `AT+LIST?page&per_page` - Session listing (sorted newest-first)
- `AT+DOWNLOAD=<session_id>` - Start file transfer
- `AT+CANCEL` - Cancel transfer (thread-safe via volatile flag)
- `AT+DELETE=<session_id>` - Session management
- `AT+MODE`, `AT+BRIGHTNESS`, `AT+AUTODEL` - Configuration. `AT+AUTODEL` was removed, then restored for the clients that still send it: the policy is stored and reported and nothing is deleted, as it always was. `noise_suppress`/`dereverb_enabled` have no AT setter and keep their Kconfig defaults
- `AT+PURGE` - Deletes every recording on the card, synced or not (the command the app's purge sends; bare `AT+PURGE`, no confirm argument). `AT+GC` is the one that keeps the unsynced ones. Refused by the same guards as `AT+GC` (`reject_if_card_busy`, which also remounts an idle card)
- `AT+PAIR=reset` / `AT+FACTORY=confirm` - Data resets. The reply is sent before anything is cleared (clearing the bonds drops the link the reply travels on — that was "unpair takes forever"); the wipe runs as background work and the device is back ~14 s after the command. Until the reboot `clip_data_reset_pending()` makes `AT+START`, the button and `AT+DOWNLOAD` answer "Data reset in progress, wait for the reboot"
- `AT+WIFI=on|off` - WiFi AP control (start is refused while discharging below `CLIP_WIFI_MIN_BATTERY_PERCENT` (15%) / `_MV` (3500 mV); charging/VBUS bypasses; an already-running AP is not torn down). On battery the Wi-Fi closes itself `CLIP_WIFI_IDLE_TIMEOUT_S` (300 s) after the last UDP command or file frame, or a client joining or leaving — AP and STA alike, with a client associated too; it stays up on the charger, and below the Wi-Fi battery floor it closes when nothing is transferred (`wifi_activity_touch()`, counted as `idle_offs` in `AT+WSTA=diag`). Over UDP, `off` (and `AT+WSTA=off`) answers first and tears the Wi-Fi down 300 ms later (`after_reply` in `struct at_cmd_ctx`): sent after the teardown, the reply travelled over the Wi-Fi it had just turned off and never arrived
- `AT+UDP=<ip>,<port>|auto,<0|1>|off|?` - Sync server for phone-less LAN sync (`udp_push.c`): when WiFi comes up the device announces itself (UDP frame 0x40, same JSON as the BLE `wifi` event + `dev` FICR id); the Python SDK provides `LanSyncServer` / `clip.sync-server` (`sdk/src/clip/sync_server.py`, plus legacy `tests/tools/udp_sync_server.py`). `auto,1`: the device joins the router by itself after a recording stops / at boot / after router loss, for `CLIP_STA_WINDOW_S` (90 s) after the last transfer; holding the button during an unattended window preempts it (cancels transfer, closes Wi-Fi, starts recording). In STA mode with a server configured, UDP commands from other hosts are dropped; on the device's own access point every station is served.
- `AT+WSTA=<ssid>,<psk>|on|off|?` - STA mode (**experimental in the 1.0.0 docs**: `AT+WSTA`, `AT+WSCAN` and `AT+UDP` are marked as not part of the release's acceptance test — keep the markers on `release_notes/v1.0.0.md`, `guide/wifi.md`, `protocol/at-commands.md`, `app/device.md` and the SDK pages in step): the device joins the user's router (phone and device share the LAN); the UDP server then runs on the router-leased IP (port 8089 unchanged). Closes by the same idle rule as the AP; a router disconnect ends the session and powers the RPU down; 802.11 power save is enabled while associated (`CLIP_STA_PS_TIMEOUT_MS`); `AT+WIFI` keeps meaning AP and tears a STA session down first. Diagnostics: `AT+WSTA=scan` (dual-band scan), `AT+WSTA=diag` (supplicant state, event/heap counters); `AT+WIFI?` carries `mode`/`supp`/`last_error`.
- `AT+WSCAN|?<page>` - the networks in range, for choosing a router from a list: both bands, the 14 strongest, one entry per SSID (its strongest BSS: a network on both bands appears once, as the stronger BSS), strongest first, 7 per page; `sec` is `open` / `wpa2` (joinable — a WPA2/WPA3 network included) / `wpa3` (WPA3-only, not joinable: the supplicant is built without SAE — `CONFIG_WIFI_NM_WPA_SUPPLICANT_WPA3_IMPLEMENTATION_NONE`, off since 04-21 for its ~23 KB of flash) / `wpa` / `wep` / `enterprise` / `other`. Refused while recording or paused, below the Wi-Fi battery floor and while the Wi-Fi is up. A scan takes 4–8 s
- `AT+LOG=off|info|debug` - SD log backend (debug default: info; `debug` only on the debug image — production is compiled at INF and rejects it); off lets the SD card idle power-gate
- `AT+TIME=<timestamp>` - Time sync
- `AT+MARKS=<session_id>` - Bookmark management

### Audio Pipeline

`audio.c`: PDM microphone → mono merge (delay-aligned L+R) → high-pass → integer AGC → Opus 32 kbps mono. **Both** presets are mono; `normal` bypasses SpeexDSP, `enhanced` runs SpeexDSP noise suppression + dereverb (when `noise_suppress > 0`). Both currently use the `CLIP_ENHANCED_*` bitrate/complexity constants; `CONFIG_CLIP_NORMAL_BITRATE/COMPLEXITY` are unused. SpeexDSP AGC is NOT available in the FIXED_POINT build.

### Storage & Transfer

- `transfer.c` - File transfer engine: cancel, and resume from a file (`transfer_resume_from`). Runs on dedicated thread. Cancel is thread-safe via volatile flag checked in transfer loop. There is **no paused transfer state**: `TRANSFER_STATE_PAUSED` is never set and `transfer_pause_requested` is only ever cleared.
- **`TRANSFER_DONE` (0x12) carries no status**: the device sends it after `AT+CANCEL` and on every transfer error too, with the acknowledged count. The Python SDK and the legacy library therefore count the files they verified against the session's listed total and never `--delete` a partial pull (SDK `download_session()` raises `TransferError`; legacy `SessionSync.sync()` answers `status: "incomplete"`, `WiFiSync.download_session()` returns `False`). Regression tests: `sdk/tests/test_transfer.py`, `tests/tests/test_transfer.py::TestIncompleteSync`, `tests/tests/test_unit.py::TestWiFiSync`.
- `storage.c` - FAT filesystem on SD card, session management (session.json per session), file numbering (0001.opus, 0002.opus...), binary bookmark storage (marks.bin)

### UDP File Transfer Protocol

Binary frame protocol with per-file CRC32 verification:
- Frame types: DATA (0x01), FILE_ACK (0x03), FILE_START (0x10), FILE_END (0x11), TRANSFER_DONE (0x12), STREAM_START (0x13), STREAM_DATA (0x14), STREAM_END (0x15), AT_RESP (0x20), HEARTBEAT (0x30), EVENT (0x40)
- FILE_DATA: type(1) + seq(2) + length(2) + data(variable)
- FILE_ACK: type(1) + status(1) + received_count(2) + crc32(4)

### Display & UI

- `display.c` - CH1115 OLED (88x48) with custom icon rendering. Status bar queries live Wi-Fi state (`wifi_ap_is_running()` / `wifi_is_sta_mode()`) with top priority over idle BLE/unsynced indicators: STA mode draws the standard 3-arc Wi-Fi fan (`ICON_WIFI_CONNECTED`), AP mode draws concentric hotspot rings (`ICON_WIFI_AP`). Recording screen: 10 s of fourteen rounded bars in fixed positions that stretch and shrink with the log-scaled mic level (`audio_get_energy_fine()`), then one still REC dot for the whole recording (no periodic redraw — power; an elapsed-time display beside it was tried and withdrawn on request) — the same in both modes; paused: the bars with the elapsed time, drawn once. Errors are prompts — the exclamation mark above two lines, `display_post_error(headline, reason)` (plays the alert vibration: a start that failed must be felt) and `display_post_notice()` (no vibration: what the phone asked for, the shutdown): *Cannot Record* / {Battery Low, WiFi Is On, USB Drive On, SD Card Error, Storage Full, Try Again}, *Rec Stopped* / *Storage Full*, *WiFi Error* / …, *Powering Off* / *Battery Empty*. A paired phone/computer connecting or Wi-Fi turning on (`display_notify_wifi`) wakes the screen for 3 s only (`DISPLAY_CONNECT_TIMEOUT_MS`, `g_brief_show`), and a transfer never wakes it (`display_set_transferring` only refreshes a status bar that is already up)
- `icons.c` - XBM-format display icons
- `button.c` - Multi-press, long-press support via custom input driver; double-click pauses a recording and resumes a paused one (the pause buzzes only after the microphones are off)
- `haptic.c` - Vibration motor feedback via PMIC GPIO
- `battery.c` - NPM1300 PMIC battery monitoring + nRF Fuel Gauge (model in `battery_model.inc`). Polls every 60 s. Displayed % is a directionally rate-limited view of the fuel-gauge SoC (`CONFIG_CLIP_BATTERY_DISPLAY_MAX_STEP`, default 3%/poll, 0=raw), persisted across reboot; `AT+BATT` also exposes `soc_raw` (un-smoothed). Idle feed is `CONFIG_CLIP_BATTERY_IDLE_CURRENT_UA=350`µA (measured at 3.7V; the old 400µA over-counted). Charge termination 4.25V. `vbatlow-charge-enable` lets the charger recover a deeply discharged/protected cell. A latched nPM1300 charger error is released by the poll only when it is one of the two safety timers (`BCHGERRREASON` 32/64, no other bit), no charge phase runs and the thermal gate is off — 3 attempts per VBUS session, 30 s apart (`CONFIG_CLIP_CHARGE_ERROR_RECOVERY`, default y; never observed on hardware, a latched error could not be reproduced on the bench). Automatic power-off is voltage-based: ≤`CLIP_BATTERY_SHUTDOWN_MV` (3.1V) for `CLIP_BATTERY_SHUTDOWN_CONFIRM_MS` (2 min), valid readings, no charging/VBUS; graceful stop/save/ship mode. SoC is never the trigger; low battery still shows a UI warning (≤15%).

## Known Pitfalls

Names + one-liners for AI recall; full symptom→cause→fix detail in **docs/firmware/troubleshooting.md**:

- **`%llu` not supported**: minimal printf prints `"lu"` — use `%u` + `(unsigned int)` cast. + details: docs/firmware/troubleshooting.md
- **UDP `sendto()` silent drops**: returns success even when the WiFi TX queue drops packets; CRC only after confirmed send; file-level retry recovers.
- **`except Exception` misses `KeyboardInterrupt`** (BaseException) — use bare `except:`.
- **FAT directory order** is not chronological — sorted cached listing invalidated on mutations.
- **`AT+USB=off` must not pull the card from under MSC**: `usbd_disable()` returns as soon as the configuration is reset; the `usbd_msc` thread (coop prio −1) may still be inside its last `disk_access_read()` on SPI4 when the AT thread (prio 7) runs on. `usb_cdc_disable()` used to call `storage_ensure_mounted()` right away, which does `sd_power_down()` (forced `DEINIT`, SPI4 suspend, LDO2 off) — with the host mid-`Read(10)` that was a precise data bus fault (`AT+WSTA=diag` → `fault: "fatal 25"`, resetreas 8) and the reply to `AT+USB=off` never arrived. It now sleeps 150 ms between `usbd_disable()` and the remount. Regression test: `tests/tests/test_usb_msc.py::TestUsbMassStorage` (opt-in `CLIP_TEST_USB_MSC=1`, the Clip on its base cabled to the host; the sysfs helpers find the disk behind hubs by walking to the nearest `idVendor` ancestor).
- **Releasing the SD card is a reference count**: the disk layer counts one reference per real mount (FatFs calls `disk_initialize` on every mount, and `f_mkfs()` calls it too — nothing balances that one). With the count one high the idle power-off only decremented and cut LDO2 on a card the driver still believed initialised: every later mount failed until a reboot (*SD Error* on each recording start after an `AT+FORMAT`; a boot mount retry leaves the count high too). The power-off now releases the disk for good (`DISK_IOCTL_CTRL_DEINIT` with `force`, `sd_power_down()`), the format balances its own reference, and a mount that fails leaves the card off so the next attempt is a clean power cycle. The idle tick must not pull the card from work that just mounted it: every AT command holds the card (`storage_card_hold()`) and a mount counts as a use for 3 s. Regression tests: `TestDestructive::test_the_card_comes_back_after_a_format_and_an_idle_power_off`, `test_storage.py::TestIdlePowerOff`.
- **Transfer thread safety**: coordinate AT vs transfer thread via volatile flags (`transfer_cancel_requested`).
- **Logs persist to SD** (`/SD:/LOG`, rotating 128KiB) — read post-mortem; `LOG_DEFAULT_LEVEL=0` compiles logs out.
- **Corrupt settings boot loop**: corrupt `/lfs/settings/run` blocks `settings_load` ~40s; watchdog (3s) wipes + reboots; manual recovery via MCUboot erase-settings. Reflashing the app does NOT clear it (external flash).
- **Fatal errors reboot + leave a record**: `applications/clip/src/fault_record.c` owns `k_sys_fatal_error_handler` (write the reason code to `NRF_POWER->GPREGRET[1]` FIRST, then log panic, then `sys_arch_reboot`). NCS's `CONFIG_RESET_ON_FATAL_ERROR` must stay off (duplicate symbol). Read the cause after a spontaneous reboot with `AT+WSTA=diag` → `fault` (`fatal <n>`, Zephyr's reason) + `resetreas`. A reboot with empty `fault` was a requested one (AT+REBOOT, OTA), an external reset (pin/lock-up/power cut) or the watchdog with its feeder dead.
- **`.noinit` RAM does not survive a reset on this board**: a word written into `.noinit` reads `0xffffffff` after `AT+REBOOT` and after a watchdog reset, and it is already gone in the first `PRE_KERNEL_1` hook, so nothing in the app clears it (the chip does not guarantee RAM across a reset; MCUboot, which runs in the same RAM, was not ruled out). The fault record lived there and was therefore always empty after a reboot. What survives every reset is `NRF_POWER->GPREGRET[1]` (one byte, DTS node `gpregret2`; verified on the bench across a software and a watchdog reset). `GPREGRET[0]` (DTS `gpregret1`, `boot_mode0`) is MCUboot's boot mode — the USB DFU trigger writes it. Never put data that must cross a reboot into `.noinit`.
- **A hang is reset by the hardware watchdog** (`CONFIG_WATCHDOG`, `main.c`): the nRF WDT runs with a 60 s timeout (`CONFIG_CLIP_WDT_TIMEOUT_S`) and is fed from a 15 s timer. The feed stops once the main loop has made no progress for 120 s (`CONFIG_CLIP_WDT_STALL_S`) — which is why `clip_main_loop()` waits 30 s instead of forever when idle: never put `K_FOREVER` back there, or an idle device stops feeding. After the reset `AT+WSTA=diag` shows `resetreas` 2 and `fault` `wdt: main loop stalled` (`fault_record_wdt_stall()`, a register write from the timer interrupt); interrupts masked gives `resetreas` 2 with `fault` empty. A handler on the main thread that can legitimately block for minutes needs the stall time raised. A debugger halt pauses the WDT; the Kconfig symbol is `WATCHDOG`, not `WDT`
- **Start/stop protocol is a queue with a generation** (`audio_start_q`, CLIP-015-001): a plain flag + semaphore let a STOP in the start window be erased by the next START, and the leftover token then started a "zombie" recording (IDLE on screen, mic writing). Every START and STOP bumps `start_gen`; the audio thread drops stale requests and initialises from the request's own parameters. Don't reintroduce `stop_requested`-only cancellation.
- **FatFs LFN mode vs heap and reentrancy**: with `CONFIG_FS_FATFS_LFN_MODE_HEAP=y` (`FF_USE_LFN == 3`), `dir_clear()` allocates a whole cluster (16.9 KB on the bench card) from the system heap three times per stored recording start (peaking at 33.4 KB normal / 68.5 KB enhanced). With `CONFIG_FS_FATFS_LFN_MODE_BSS=y` (`FF_USE_LFN == 1`), Zephyr's `Kconfig.fatfs` silently disables `CONFIG_FS_FATFS_REENTRANT` (`depends on !FS_FATFS_LFN_MODE_BSS`), so concurrent audio/bookmark/AT/log threads corrupt `FATFS.win[]` (`-EIO` mid-recording or mid-purge). Use `CONFIG_FS_FATFS_LFN_MODE_STACK=y` + `CONFIG_FS_FATFS_MAX_LFN=64` (130 B on stack, shrinks every `struct fs_dirent` by 191 B, keeps `CONFIG_FS_FATFS_REENTRANT=y` active — guarded by a `BUILD_ASSERT` in `storage.c`); recording start peaks where it stays (16.5 KB / 51.7 KB).
- **Codec state vs WiFi heap**: the Opus encoder + SpeexDSP preprocessor are allocated from the 70 KB system heap at recording start (~50 KB) and MUST be released at recording stop — kept cached they made every `AT+WIFI=on` after a recording fail (heap 19 KB free) and wedged the state machine. Check `AT+WSTA=diag` `heap_free` before/after a recording. It is released when a start fails after creating it too (that path used to keep 15–50 KB until the next stop). Measured 2026-12-13: a recording 15.2 KB (51.7 KB in enhanced mode), the access point 36.2 KB, a router session 21.6 KB — what fits beside what is the table in docs/firmware/architecture/threads-and-memory.md.
- **No Wi-Fi from PAUSED**: `transition_table[PAUSED][WIFI_ON]` is 0 on purpose, same as RECORDING (a paused recording still holds the codec). It used to be `WIFI_SYNC`: once that session ended the device sat in IDLE with the pipeline still paused — button START got `-EBUSY`, STOP is invalid in IDLE — until an `AT+STOP` force-stop. Regression test: `applications/clip/tests/tests/test_recording.py::test_wifi_refused_while_paused` (needs a device).
- **A thread stack is sized from its measured high-water mark**: stacks are pre-filled (`CONFIG_INIT_STACKS`), so `k_thread_stack_space_get()` over the kernel's thread list (`CONFIG_THREAD_MONITOR`, a bench-only image) gives every thread's mark. On 2026-12-11 the Wi-Fi worker thread (wifi.c) had **24 bytes left** of its 4096 once the device had joined a router, and the log thread 392 of Zephyr's 2048 default (it runs the SD card backend's FAT writes). The worker is 6144 now, paid for by the AT server thread (4736 of 8192 in use); the log thread is 3072, paid for by the system work queue (1336 of 4096). The table is in docs/firmware/architecture/threads-and-memory.md (Thread overview). `AT+WSTA=diag` reports the audio thread's mark only.
- **Cross-thread flags must be `volatile`**: with LTO the compiler kept the AT thread's early `false` of `ap_running` in a register across the whole bring-up, so AT+WIFI/AT+WSTA answered "failed" for a session that was up. Any flag written on one thread and read on another is `volatile` (or atomic).
- **The UDP transport has ONE reply address** (`udp_client_addr`, learned from the last datagram received): never re-point it for an unsolicited send. The sync-server announcement used to (`transport_udp_set_peer()`), and the reply to the server's first `AT+LIST` (≈1.2 s per page, read from the card) went to the server's *listen* port — the legacy `list_sessions()` timed out, fell back to the default page of 10, and older sessions were never pulled. Unsolicited frames go through `transport_udp_send_event_to()`.
- **STA on a 2.4 GHz SSID starves BLE** (measured: 5–46 of 30–50 AT commands lost, RTT 0.2–0.5 s; 5 GHz SSID: 0 lost, ~150 ms). The firmware configures the PTA for the STA path and enables 802.11 power save (`CLIP_STA_PS_TIMEOUT_MS`, 600 ms, 0 = off) — it helps, 2.4 GHz is still degraded. Recommend 5 GHz SSIDs.
- **net_mgmt callback masks**: a callback's `event_mask` must cover exactly ONE (layer, layer code) — the dispatcher compares both fields with `==`. Combining WiFi results with `NET_EVENT_IPV4_ADDR_ADD` in one callback means it is never called (that was the STA "association timeout").
- **STA + BLE coexistence**: the PTA must be configured for the STA path too (`wifi_coex_configure`); an associated 2.4 GHz station with default tables starves BLE (AT responses take seconds, then the link dies).
- **A Wi-Fi start can still drop the BLE link**: the link goes silent about 2 s after the nRF7002 is powered and dies a supervision timeout 16 s later, so the reply to `AT+WIFI=on` never arrives although the Wi-Fi comes up. Bench: 4 of 14 starts before, 3 of 48 with the link on `conn_params_wifi_busy` (60–90 / 1600) for the whole Wi-Fi session and `ble_set_wifi_busy(true)` waiting (≤ 7 s) for that timing before the RPU is powered. Not resolved — it is below the application (netcore / RPU). `CONFIG_BT_PERIPHERAL_PREF_TIMEOUT` must stay at 1600: Zephyr's default of 42 made the host itself request a 420 ms supervision timeout. Reconnect and ask `AT+WIFI?`.
- **Advertising is re-checked every 5 s** (`adv_work`, `ADV_ENSURE_PERIOD`): Zephyr's `le_conn_complete_prio()` clears the host's `BT_ADV_ENABLED` on every peripheral Connection Complete, a failed one included (HCI 0x3e), and nothing there restarts legacy advertising — the device stayed invisible after a failed connection attempt until its button was pressed. On `-EALREADY` the handler must return at once: rescheduling the fast→slow timer there kept an unbonded device on the fast interval for good.
- **RPU power-down pins**: after `net_if_down()` the nRF70 bus driver leaves BUCKEN/IOVDD disconnected (high-Z); `wifi_rpu_park_pins()` drives them low again.
- **Answer first, then drop the link**: `bt_unpair()` (and anything that disconnects) must never run before the reply is sent, or no client sees it. `AT+PAIR=reset` replies, then does the work in `pair_reset_work`.
- **A finished recording is not a live one**: `audio_get_session_id()` keeps the id of the last recording after its stop. Anything that means "being recorded right now" must also test `audio_is_recording() || audio_start_pending()` (`session_is_being_recorded()` in transfer.c) — the id alone made every "stop, then download" a live sync: `total: 0` and a 2 s wait for a next file.
- **The transfer thread must step aside for a reply**: the file stream (`bt_gatt_notify`, `K_FOREVER` for an ATT buffer) and the transfer thread (prio 5) take every buffer before the AT server thread (prio 7) gets one, so a command sent during a download was answered when the download ended. `ble_send()` counts the replies waiting (`g_replies_waiting`, atomic: several threads send) and `ble_send_file_data()` sleeps up to 1 s while the count is non-zero. Regression test: `test_combinations.py::TestWhileTransferring::test_a_command_is_answered_while_the_download_runs`.
- **Session ids must be unique**: the id is the start second. `generate_session_id()` (audio.c) makes every id later than the previous one of the same boot (unless the clock was set to another time) and skips ids already on the card — minted from the clock alone, two starts in one second (a stop in the start window, then a start) wrote the second recording into the first one's session.
- **Settings file line limit**: `CONFIG_SETTINGS_FILE_MAX_LINES` must stay well above the number of distinct keys (~24: `config/*`, `time`, `sn`, the fuel-gauge state, the unsynced flag, `bt/*`). The file backend rewrites the whole file once it holds one line less than the limit, and the rewrite leaves one line per key — at 16 the limit was never undercut again, so **every save of a changed value rewrote the whole file**: 3.5–4.8 s per setter (`AT+TIME=`, `AT+NAME=`, `AT+BRIGHTNESS=`) against 0.45 s for a value that was already stored, on the system workqueue for the saves the device makes itself (the unsynced flag, the fuel-gauge state every ten minutes). It is 64 now: a save is an append of 1.0 s and the rewrite (5 s) comes once in about 40 saves; at 32 it still came once in 8.
- **A setter's reply does not mean the value is on the flash**: `config_set*()` puts the value in RAM, marks the key in `config_dirty` and answers (0.1–0.2 s); the write runs on the system workqueue 100 ms later (`config_save_later()`, about 1 s, 5 s on a compaction). Anything that reboots or powers the device off must call `config_flush()` first — `reboot_work_handler()` and the ship-mode chain do. A power cut within that second loses the value; a failed write is logged, not answered.
- **A command of 0 or ≥ 256 bytes gets no reply**: `at_server_submit_cmd` drops it before the parser sees it (`CONFIG_CLIP_AT_MAX_CMD_LEN`). Both Python clients refuse such a command locally (`encode_command`), and a test that sends one would poison the link for the rest of the suite.
- **SN page vs image size**: the SN backup page (0xFE000) must stay above the signed image (≤ 950272 B). An image that overruns it gets its MCUboot TLV erased by the boot-time SN heal → empty mcumgr image list, brick on the next reboot. Bound: `linker/sn_reserve.ld` (data LMA end + TLV); runtime guard in `sn_write_both()`. + details: docs/firmware/troubleshooting.md
- **SPI NOR `size` is in bits**: the `jedec,jesd216` binding defines `size` as the capacity in bits and `spi_nor.c` divides it by 8. The Clip's `size = <DT_SIZE_M(64)>` is 64 Mbit = 8 MiB — correct, matches the partitions. `DT_SIZE_M(8)` would describe a 1 MiB device and put the LittleFS partition (0x130000) beyond its end.
- **A board `Kconfig.sysbuild` default must carry its own condition**: `SECURE_BOOT_NETCORE default y` is harmless for a cpuapp main board, but with cpunet as the main board (`tests/dtm`) the nRF symbol has no prompt, the image's `SB_CONFIG_SECURE_BOOT_NETCORE=n` could not apply, the default won and NCS's sysbuild crashed in `set_config_bool` with no netcore image name. It is `default y if SUPPORT_NETCORE` now. Anything defaulted in `boards/seeed/clip/Kconfig.sysbuild` gets the same treatment.
- **The nRF70 operating mode is chosen at the sysbuild level**: the board enables `SB_CONFIG_WIFI_NRF70` for every image, and NCS's `WIFI_NRF70_OPER_MODES` choice defaults to system mode — it puts `CONFIG_NRF70_SYSTEM_MODE=y` into the image's `.config.sysbuild`, which brings the WPA supplicant and networking in, and an image's own `CONFIG_NRF70_RADIO_TEST=y` cannot settle that choice (Kconfig aborts on the conflicting selection). `tests/wifi_radio` sets `SB_CONFIG_WIFI_NRF70_RADIO_TEST=y`, like Nordic's `wifi/radio_test` sample. And an overlay that disables `i2c1` must also switch the nPM1300 MFD/GPIO drivers off (`CONFIG_MFD_NPM13XX=n`, `CONFIG_GPIO_NPM13XX=n`): the PMIC node stays enabled and `mfd_npm13xx.c` references the bus device.
- **`BT_UUID_128_ENCODE`'s last argument must be a 64-bit literal** (`ULL`): a hex value small enough for an `int` is one, and the macro shifts it by 32 (`-Wshift-count-overflow`, ten warnings in `samples/ble_peripheral`).
- Build/console pitfalls (ZEPHYR_EXTRA_MODULES must be env var; v3.2.1 unsupported; ttyACM0/ACM1 with J-Link attached, Clip port = USB PID `2886:0069`): docs/firmware/troubleshooting.md.

## MCUboot Patch Development

MCUboot source is in the NCS tree (`~/ncs/v3.3.0/bootloader/mcuboot`). Patches are stored in `patches/mcuboot/` and the bootloader image is configured by the board sysbuild files in `boards/seeed/clip/sysbuild/` (`mcuboot.conf`, `mcuboot.overlay`, `ipc_radio/prj.conf`, signing key `root-rsa-2048.pem` — a copy of the mcuboot default key; generate your own for production). See `docs/firmware/custom-app.md` for the full custom app / OTA / recovery guide.

The full development workflow (modify NCS-tree source → pristine build → verify on hardware → export patch via `git diff` + the sed trick for new files → verify clean apply on a fresh tree → update the README) lives in **patches/mcuboot/README.md** ("Patch development workflow"). CI (`.github/actions/setup-ncs`) applies these patches idempotently (`git apply --check` loop) before building, and fails when one is not in the tree afterwards.

### Current patches (`patches/mcuboot/`)

| Patch | Purpose |
|-------|---------|
| `0001-require-vbus-for-gpio-serial-recovery.patch` | Only allow GPIO/serial recovery when VBUS is present |
| `0002-add-oled-display-support.patch` | OLED status UI in the bootloader (new `io_display.c`) |
| `0003-add-serial-upload-progress-hook.patch` | Serial upload progress hook |
| `0004-add-custom-mcumgr-commands.patch` | Custom mcumgr commands (erase SD on-demand LDO2, erase settings 128KB) |
| `0005-add-swap-copy-progress-hook.patch` | Swap/copy progress hook |

See `patches/mcuboot/README.md` for per-patch details.

## Board & Hardware

### Device Tree (`boards/seeed/clip/clip_nrf5340_cpuapp.dts`)

- **PDM0**: Microphone array (alias: `dmic0`)
- **I2C1**: NPM1300 PMIC at 0x6b (5 GPIOs, battery, regulators)
- **I2C2**: CH1115 OLED at 0x3c (88x48, reset: gpio1.9)
- **SPI3**: External SPI flash PY25Q64H (CS: gpio0.20, 8MB), powered by `flash_vdd` (gpio0.27)
- **SPI4**: SD card via SDHC-SPI (CS: gpio0.9)
- **QSPI**: nRF7002 WiFi module
- **USBD**: CDC ACM serial (3rd AT channel) + MSC (SD card mass storage)
- **nrf_radio_coex**: WiFi/BLE PTA coexistence (req/status0/grant/swctrl1 on P0.28/25/31/30)
- **GPIO1.15**: User button (pull-up, active-low)

The DTS is split across includes: `clip-pinctrl.dtsi`, `clip-cpuapp_partitioning.dtsi`, `clip-shared_sram.dtsi`, `nrf70_common.dtsi`, plus `clip_nrf5340_cpunet.dts` (network core) and `_ns.dts` (non-secure/TrustZone). `boot_mode0` (retention register in `gpregret1`, `zephyr,boot-mode`) gates MCUboot serial-recovery entry. Battery profile is the "240" cell (HSZ 362123, 240 mAh).

### Power Management

`CONFIG_PM_DEVICE_RUNTIME=y` (UART/I2C/SPI suspend when idle, resume on access). Debug UART console leaks ~570µA at idle (baud-independent); the `production` snippet disables it → ~350µA at 3.7V. Full idle-power budget (DCDC ~500–600µA saving, SD idle power-gating after 45s, NRF70 QSPI low power, BLE advertising adder), regulator map, and how to measure: **docs/firmware/power.md**.

### PMIC & Regulators

PMIC (I2C1 @ 0x6b): BUCK1 (motor), BUCK2 (main 3.3V), LDO1 (mic 1.8V), LDO2 (SD 3.3V); GPIO-controlled mic_vdd (gpio1.14), oled_vdd (gpio1.8), rfsw_vdd (gpio0.29), flash_vdd (gpio0.27). Details: docs/firmware/power.md.

### External Flash Partitions

8MB SPI flash: OTA slot 0 (960KB), OTA slot 1 (256KB), LittleFS (~6.8MB).

## Custom Drivers & Libraries

### Drivers (`drivers/`)

- **Input** (`input/`): GPIO button driver with multi-level long press and double-click. Enable: `CONFIG_GPIO_BUTTON=y` (+ `CONFIG_INPUT_GPIO_BUTTON_OWN_THREAD=y`, stack/priority via `CONFIG_INPUT_GPIO_BUTTON_THREAD_*`)

### Libraries (`lib/`)

- **Opus** (`opus/`): Audio compression. Enable: `CONFIG_OPUS_CODEC=y`
- **SpeexDSP** (`speexdsp/`): Audio preprocessing. Enable: `CONFIG_SPEEXDSP=y`
- **Lua 5.5.0** (`lua/`): Scripting with REPL. Enable: `CONFIG_LUA=y`
- **USB DFU trigger** (`clip_usb_dfu/`): Board-level 1200-baud USB CDC reboot-into-MCUboot-recovery trigger. Enable: `CONFIG_CLIP_USB_DFU=y` (plus `CONFIG_CLIP_USB_DFU_DEFAULT_CDC=y` for a minimal auto-enabled CDC ACM)

## Project Structure

- `boards/seeed/clip/` - Board Support Package (device trees, Kconfig, CMake)
- `applications/clip/` - Main application
  - `src/` - main.c, at_commands.c, at_server.c, audio.c, battery.c (+ generated `battery_model.inc`), ble.c, button.c, clip_event.c, config.c, display.c, fault_record.c, haptic.c, icons.c, libc_shims.c, rtc_stream.c, storage.c, transfer.c, udp_push.c, transport.c, transport_ble.c, transport_udp.c, usb_cdc.c, wifi.c, wifi_udp.c
  - `include/` - Headers for each module
  - `sysbuild/` - MCUboot + network-core radio sysbuild config
  - `snippets/production/` - The low-power production snippet
  - `linker/` - `sn_reserve.ld`: bounds the image below the SN page at 0xFE000
  - `tests/clip/` - Python library (wifi.py, codec.py, transfer.py, etc.)
  - `tests/tools/` - Tools: ble_terminal.py, clip-cli.py, clip-web.py, decode_opus.py, record.py, serial_terminal.py, sync.py, test_cancel_handoff.py, udp_sync.py, udp_terminal.py, udp_sync_server.py (LAN sync server)
  - `tests/tests/` - Application pytest suite: test_at_protocol (every command, table read from the firmware), test_combinations (state x command), test_basic, test_config, test_recording, test_storage, test_transfer, test_reply_pairing, test_udp (the UDP transport, opt-in `CLIP_TEST_UDP=1`) + test_unit (no device); `at_reply.py` holds the shared reply/frame checks. `test_edge_cases.py` exists only as a local, git-ignored file
  - `prj.conf` - Kconfig
- `samples/` - Eleven user-facing demos, every one with a USB CDC console (`boards/clip_nrf5340_cpuapp.overlay`), the 1200-baud DFU trigger and a uniform README; index in `samples/README.md`: hello_world, oled_button_haptic, sd_card_storage, mic_vu_meter, opus_stream, voice_recorder, ble_peripheral, wifi_sta_scanner, wifi_http_files, lua_repl (Lua 5.5 REPL with `clip.*` hardware bindings), usb_mass_storage. Shared header-only helpers live in `include/clip_oled.h` (88x48 OLED framebuffer + 5x7 font) and `include/clip_board.h` (haptic, mic LDO1, SD LDO2 power-gating, USB console helpers, chip id). The bench harnesses (wifi_ap_iperf, wifi_sta_iperf, wifi_ble_coex, suspend_to_ram) are under `tests/`.
- `drivers/` - Custom device drivers (input)
- `lib/` - Libraries (opus, speexdsp, lua, clip_usb_dfu)
- `sdk/` - The Python SDK (`respeaker-clip-sdk`, package `clip`): typed async client over BLE or Wi-Fi and the `clip.*` command-line tools; independent of `applications/clip/tests`
- `mobile/` - The SenseCraft Voice app (`app/`) and the Flutter, Android and iOS SDKs (`sdk/`); own `CONTRIBUTING.md`
- `skills/` - Instructions for AI coding agents: `clip-dev` (firmware), `clip-sdk` (Python SDK)
- `patches/mcuboot/` - The MCUboot patches applied to the NCS tree (see "MCUboot Patch Development")
- `tests/` - Firmware test/bench tools (all but `re` opt out of MCUboot — direct J-Link flash): `clip` (HW suite), `battery_cycle` (battery cycle-life), `dtm` (BLE DTM RF cert), `wifi_radio` (nRF70 WiFi RF cert), `wifi_shell` (Wi-Fi shell + zperf, the adaptivity DUT), `re` (reference bring-up)
- `docs/` - The documentation site: sections `product/ app/ guide/ developers/ protocol/ firmware/`, release notes (`release_notes/`), scripts (`docs/scripts/`)
