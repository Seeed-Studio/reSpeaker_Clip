# reSpeaker Clip - Development Log

## Current State (2026-12-13, firmware 1.0.0)

> This page is a record for the maintainers and is not published. The pages
> below own the facts; this section only says where the firmware stands.

### Implemented Features

| Feature | Notes |
|---------|-------|
| PDM Microphone Capture | 16 kHz, 2-channel PDM input; recorded as mono (L+R merged) |
| Opus Encoding | 32 kbps mono, both modes |
| SpeexDSP Processing | Noise suppression and dereverberation in `enhanced`; `normal` bypasses it (the integer AGC and the high-pass run in both) |
| Audio Modes | `normal` and `enhanced`, both mono; chosen with `AT+MODE` |
| SD Card Storage | FAT32 on the card inside the housing, timestamp buckets under `/SD:/REC/`; a session is `session.json`, numbered Opus files and `marks.bin` |
| SD Card Idle Power-Gating | 45 s without an access: unmount, disk release, LDO2 off; the next access mounts it again (firmware/architecture/modules.md) |
| SD Card Log Persistence | `LOG_BACKEND_FS`, `/SD:/LOG/`, 128 KB files × 20; `AT+LOG=off\|info\|debug` |
| Bookmark System | `marks.bin` per session; a click while recording sets one |
| RTC Live Streaming | `AT+START=rtc`: Opus frames over BLE File Data or Wi-Fi UDP (port 8089, non-enhanced beside Wi-Fi), nothing stored; AT-only |
| BLE GATT Service | Command, Response, File Data (files and the live stream); Battery, Device Information and SMP upload beside it |
| BLE Event Notifications | State, bookmark, battery, storage, Wi-Fi, USB and power events — to the BLE client only |
| AT Command Protocol | 36 commands (protocol/at-commands.md owns the list) |
| File Transfer (BLE) | Cancel and file-level resume; there is no paused transfer |
| File Transfer (UDP) | Per-file CRC32, file-level retransmit |
| Transport Abstraction | BLE + UDP + USB CDC channels; the active one is chosen per reply (UDP before BLE) |
| Wi-Fi Access Point | `ClipAP_XXXX`, a password generated per device at first boot, 192.168.4.1:8089 |
| Wi-Fi Router Mode | `AT+WSTA`: join with credentials, on/off, `AT+WSCAN` to list the networks in range |
| Wi-Fi Power Rule | On battery the Wi-Fi closes 5 minutes after the last command or transfer, access point and router alike; on the charger it stays |
| Sync Server | `AT+UDP`: the device announces itself when the Wi-Fi comes up and the server (`clip.sync-server`) pulls; `auto,1` joins the router by itself after a recording stops, and holding the button preempts the window to record |
| USB | CDC ACM serial (a third AT channel) and the card as a mass-storage drive; off by default, `AT+USB` |
| Settings | Zephyr settings on LittleFS; a setter answers before its write, which follows in about a second |
| Battery Monitoring | NPM1300 + nRF Fuel Gauge; the displayed percentage is smoothed; automatic power-off at 3.1 V for 2 minutes |
| Button Handler | Hold and release to start, hold to stop, click for a bookmark or the status, double-click to pause and resume, hold 3 s for the power-off screen |
| OLED Display | CH1115 (88×48, I2C): boot animation, status bar (distinct AP hotspot vs STA Wi-Fi fan icons), ten seconds of bars then one dot while recording, the paused screen, two-line prompts, the pairing guide, update progress |
| Haptic Motor | Short, double, long and alert patterns; a failure that follows a press of the button buzzes |
| Event System | Table-driven state machine on the main thread; Wi-Fi bring-up on a worker thread |
| Hardware Watchdog | Reset 60 s after a hang; the fault record names the cause after the reboot |
| Data Resets | `AT+PAIR=reset` (bonds, settings, card) and `AT+FACTORY=confirm` |
| Power Off | `AT+POWEROFF`, the button, or the battery |
| Firmware Update | mcumgr over BLE or USB serial recovery, signed, overwrite-only |
| Serial Number | Three copies with arbitration (internal page, file, setting); the image is bounded below the page |

### Threads and memory

The threads with their stacks and measured high-water marks are in
firmware/architecture/threads-and-memory.md; what the static memory is spent on is on the same page.
Flash: the debug image is 928012 B and the production image 923708 B, against
the bound of 950272 B (the SN page). RAM: about 2.3 KB free of 440 KB in the
debug image (2.6 KB production); the system heap is 70912 B.

### Recording Presets

| Preset | Audio | Bitrate | DSP | Segment Duration |
|--------|-------|---------|-----|-----------------|
| Normal | Mono (L+R merged) | 32 kbps | SpeexDSP off; merge + high-pass + integer AGC | 60 s (while a transfer reads) / 300 s |
| Enhanced | Mono (L+R merged) | 32 kbps | SpeexDSP noise suppression + dereverberation; merge + high-pass + integer AGC | 60 s / 300 s |

### Build & Flash

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)

west build --build-dir build-clip --board clip/nrf5340/cpuapp applications/clip
west flash --build-dir build-clip && nrfutil device reset     # --reset alone does not work on this board
minicom -D /dev/ttyACM0 -b 921600
```

### Not Implemented

| Feature | Notes |
|---------|-------|
| Stored SD recording while the Wi-Fi is up | Refused in both directions (enhanced mode + Wi-Fi does not fit in the 70 KB heap; see firmware/architecture/threads-and-memory.md). Non-enhanced RTC live streaming (`AT+START=rtc`) does run beside Wi-Fi |
| An RTC live stream started from the button | The stream is AT-only (BLE or Wi-Fi UDP); a button hold always starts a stored SD recording |
| Events to a client on UDP | Only the sync server gets an unsolicited frame (the announcement); state and bookmark events go to the BLE client |
| SD card insertion and removal | The card sits inside the housing; there is no detection |
| A clock that runs while the device is off | No timekeeper: the clock stands still, so a recording made after a night switched off carries an earlier time |
| `TRANSMITTING`, `ERROR`, `OTA` states and a paused transfer | In the table, never entered |
| Setters for noise suppression and dereverberation | Kconfig defaults |
| Deleting by age | `AT+AUTODEL` stores and reports the policy; nothing is deleted automatically |

> Low-power idle is implemented: the `production` snippet (console off)
> reaches about 350 µA; see power.md.

---

## Change History

> Historical entries describe the firmware at the time they were written; the
> sections above are the current behaviour.

### 2026-12-13 - 1.0.0

The first release with its own release notes (release_notes/v1.0.0.md owns
the list); what shaped the firmware, in order:

- The SN page bound in the linker, then the log diet and the supplicant's
  debug output compiled out to pay for the features under it.
- Router mode (`AT+WSTA`, `AT+WSCAN`), the five-minute idle rule for the
  Wi-Fi, the sync server (`AT+UDP`), and the clients for all three.
- `AT+PURGE` back, the phantom-recording and zombie-start fixes, replies
  that no longer wait behind a download, settings saved in the background.
- The hardware watchdog and the fault record; the screens (bars that follow
  the voice, prompts that say why, a double-click for pause and resume).
- The SD card that stayed dead after a format: the disk layer's reference
  count, traced on the bench (troubleshooting.md, Storage).
- Stacks sized from their measured high-water marks (firmware/architecture/threads-and-memory.md).

### 2026-06-16 - v0.0.5 Release

- **Idle power: ~1.5mA → ~170µA (production)** via four changes, each measured on the 3V3 rail:
  - nRF5340 internal regulators switched to DCDC (`vregmain`/`vregradio` = `NRF5X_REG_MODE_DCDC`); ~500–600µA
  - SD card idle power-gating: after 45s of no record/transfer/AT/USB activity, unmount → disk deinit → SPI4 runtime-PM suspend → park CS low → LDO2 off; lazy remount on next access via `storage_ensure_mounted()`
  - SPI bias-pull-up removed from `spi3`/`spi4` (push-pull needs no pull-up) and `bias-pull-down` added to `spi4_sleep`; ~750µA
  - UART console keeps UARTE active at idle (~570µA, baud-independent); the `production` snippet disables console + UART log backend
- **Debug / production firmware split** via the `production` snippet: debug keeps UART console + SD log at INF; production strips both for low power. Both exported to `output/0.0.5/`
- **FS log backend (`/SD:/LOG`) now AT-controlled**: new `AT+LOG=off|info|debug` toggles it at runtime; boot default coupled to `LOG_BACKEND_UART` (debug on / production off) so the app-only Kconfig symbol is never broadcast into the mcuboot sysbuild image. `debug` is debug-image only; production caps `LOG_MAX_LEVEL` at INF and rejects it.
- **Storage-full handling**: percentage-based (`CLIP_STORAGE_FULL_PERCENT`, default 95%) via `fs_statvfs`; recording refused with a "Storage Full" on-screen error and BLE event when SD is full
- **AT+NAME**: capacity 32B → 256B; surrounding quotes stripped from the argument
- **BLE reliability**: fixed slow-advertising interval (was a copy-paste of the fast interval); un-bonded devices also drop to slow advertising; connection params tightened (interval 15–30, supervision timeout 800); CCC handlers use a notify mask (`&`) instead of equality
- **Transfer cancel**: thread-safe, marks the transfer ERROR synchronously so re-download works after a BLE drop
- **Battery**: reserve capacity + early low-battery shutdown; SoC smoothing bypassed below reserve so a true low reading is acted on immediately
- **Python client (`tests/clip`)**: retries AT commands on BLE-notify drops; robust JSON parse around brace-matched notifications
- New storage API: `storage_idle_poweroff()` / `storage_resume()` / `storage_ensure_mounted()` / `storage_is_full()` / `storage_set_busy_cb()`

### 2026-05-18 - v0.0.1 Release

- Version reset to 0.0.1 for initial release
- SD card log persistence: LOG_BACKEND_FS writes WRN+ERR logs to /SD:/LOG/, 64KB files x10 max, circular overwrite
- USB CDC security: disabled by default, controlled via AT+USB command, auto-disables on USB disconnect
- BLE event notifications: state changes (recording/idle/paused), bookmark marks, BLE/Wi-Fi/USB status events sent as JSON via GATT notify
- Wi-Fi auto-off: 3 minute timeout (CONFIG_CLIP_WIFI_TIMEOUT_MS=180000), timer resets on client disconnect
- BLE security: LE Secure Connections pairing, encrypted link required
- Partition resize: mcuboot 96KB -> 84KB, app core slot0 940KB (268KB secure + 192KB non-secure + 256KB OTA slot + 192KB OTA non-secure)
- AT+NAME command: custom BLE device name, stored in NVS
- AT+USB command: enable/disable USB CDC, query status
- Memory: app core ~915KB FLASH, ~445KB RAM

### 2026-04-17 - UI Overhaul and Bug Fixes (v2.0.5)

- UI overhaul: 24x24 icons, 8x16 font, battery fix, charging display
- Low battery (<10%) full-screen display
- Disable idle BT/Wi-Fi icons, add OTA icon, instant transfer display refresh
- Fuel gauge: nRF Fuel Gauge integration, SoC smoothing, charging status
- OTA progress display
- Wi-Fi client connected icon
- Fix FILE_ACK NACK: skip CRC update on UDP send failure
- Fix AT+CANCEL race: cancel handled in transfer thread via volatile flag
- Fix AT+LIST sorting: sessions sorted newest-first with shared cache
- Fix DOWNLOAD response: add bytes field (use %u not %llu)
- Fix Ctrl+C in Python tools: gracefully merge downloaded files on interrupt
- Fix unexpected disconnect: merge files on disconnect/timeout
- Transfer file retry limit increased from 5 to 10

### 2026-03-28 - Documentation and Code Cleanup

- Removed AT+BITRATE, AT+COMPLEXITY, AT+AGC, AT+CHUNKSIZE, AT+PROGRESS commands
- Bitrate and complexity are now mode-specific via Kconfig (not runtime configurable)
- AGC removed entirely (SpeexDSP FIXED_POINT build limitation)
- Transfer chunk size is compile-time only (CONFIG_CLIP_TRANSFER_CHUNK_SIZE)
- Unified all config defaults to Kconfig (removed hardcoded macros from config.h)
- Added DSP timing to encode log (avg/min/max for both Opus and DSP)
- Updated all documentation to match current codebase

### 2026-03-27 - Wi-Fi/BLE Coexistence and Transport Refactoring

- Added Wi-Fi/BLE coexistence configuration (nrf_wifi_coex_config_pta/non_pta)
- Added Wi-Fi/BLE coex hardware reset on Wi-Fi stop
- Fixed compiler warnings: net_if_ipv4_addr_add return type, deprecated net_if_ipv4_set_netmask
- Refactored transport layer: transport.h abstraction with BLE + UDP backends
- Rewrote UDP protocol: fire-and-forget with per-file CRC32 (replaced sliding window)
- Fixed button status bar in WIFI_SYNC state
- Added CPU boost system (128MHz/64MHz reference-counted)
- Event-driven main loop (k_msgq + k_sem)

### 2026-03-23 - Audio Recording Optimization

- On-demand encoder/DSP initialization
- Microphone power control (on/off with stabilization delay)
- Removed VBR settings (21ms → ~12ms encode time)
- Increased audio thread stack to 32KB and priority to 0
- Fixed AT command JSON format and buffer check
- Increased AT server thread stack from 2KB to 4KB (stack overflow fix)
- Set HFCLK divider to 1 for maximum CPU frequency (128MHz)

### 2026-02-26 - Mode Mapping Fix and DSP Restriction

- Fixed mode mapping: Normal=stereo (no DSP), Enhanced=mono (with DSP)
- DSP only enabled in enhanced mode
- Bitrate scaling: mono=1x, stereo=2x

### 2026-02-25 - Simultaneous Recording and BLE Transfer

- Added transfer_resume_from() for file-level resume
- Simultaneous recording and BLE transfer
- Disconnect callback cleanup
- Extended AT+DOWNLOAD with session/start_file syntax
- Python sync tool with auto-detection and resume support

### 2026-02-24 - Session Storage Structure

- Session directories: /SD:/REC/YYYYMMDDHHMMSS/
- session.json, files.lst, marks.bin per session
- AT+TIME command for time synchronization
- Fallback session IDs when time not synced

### 2026-02-20 - Initial Implementation

- BLE GATT service with 3 characteristics
- AT command parser (EXEC/SET/GET)
- State machine (IDLE/RECORDING/TRANSMITTING/PAUSED/ERROR)
- NVS configuration storage
- Opus encoding integration
- SpeexDSP noise suppression and dereverberation
- SD card FAT32 storage
- Audio recording thread
- Custom button input driver
