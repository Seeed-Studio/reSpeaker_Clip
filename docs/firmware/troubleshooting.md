# Firmware Troubleshooting

Symptoms → cause → fix, grouped by area. Each entry is deliberately short.

## Build

| Symptom | Cause | Fix |
|---------|-------|-----|
| App/module Kconfig not found, board files missing | `ZEPHYR_EXTRA_MODULES` not set, or set as a CMake variable | `export ZEPHYR_EXTRA_MODULES=$(pwd)` — must be an **environment variable**; Kconfig module discovery happens before CMake configuration |
| Mysterious Kconfig errors (e.g. WPA3 `..._WPA3_IMPLEMENTATION_NONE` missing) | Building against NCS v3.2.1 | `main` requires **NCS v3.3.0** (`source ~/ncs/v3.3.0/zephyr/zephyr-env.sh`); v3.2.1 is unsupported |
| `snippet not found` / snippet ignored | Under sysbuild the app dir is not on the snippet search path (or `SNIPPET_ROOT` was passed relative) | Use `-- -DSNIPPET_ROOT=$(pwd)/applications/clip -DSNIPPET=production` — `SNIPPET_ROOT` must be an absolute path |
| MCUboot changes don't appear in the image | Incremental build | MCUboot changes require a **pristine** build (`--pristine`) |
| Compiler warnings block commit | Repo rule | Fix all warnings before committing; zero-warning policy |
| Link fails: `app image overruns the SN backup page at 0xFE000` | The signed app image must end below the factory SN page: `zephyr.signed.bin` ≤ **950272 B** (0xE8000). The bound is checked against the end of the `.data` load images plus the MCUboot TLV (`linker/sn_reserve.ld`) | Shrink the image — logging is the usual lever (each DBG call site ≈ 100–150 B). Never move the page or resize `mcuboot_primary`: the SN layout **and** MCUboot are frozen in the field |

## Console / serial

| Symptom | Cause | Fix |
|---------|-------|-----|
| Can't find the device console; `/dev/ttyACM0` shows J-Link traces | J-Link probe takes `ttyACM0` when attached | Clip's UART0 bridge moves to `/dev/ttyACM1` — use whichever port is the "USB Single Serial" / non-J-Link one. Identify the Clip port by USB PID `2886:0x0069` (`lsusb`) |
| `west flash --reset` doesn't reset the board | Board quirk | Run `nrfutil device reset` after `west flash` |
| No output at all | Wrong baud or console compiled out | Debug builds: 921600 baud. Production snippet builds have **no console** by design |

## Runtime

| Symptom | Cause | Fix |
|---------|-------|-----|
| Log prints `"lu"` literally for 64-bit values | Zephyr minimal printf has no `%llu` | Use `%u` with `(unsigned int)` cast for 64-bit values |
| Python tool won't exit on Ctrl+C | `except Exception` doesn't catch `KeyboardInterrupt` (it's a `BaseException`) | Use bare `except:` or handle `KeyboardInterrupt` explicitly |
| UDP transfer shows CRC/data mismatches, lost chunks | `sendto()` returns success even when the WiFi TX queue silently drops packets | Don't trust single-send success; CRC is only updated after confirmed send, file-level retry recovers losses |
| Transfer can't be cancelled or races with AT commands | AT commands and transfer run on different threads | Coordinate via `volatile` flags (e.g. `transfer_cancel_requested`) checked in the transfer loop |
| AT+WIFI/AT+WSTA answers "failed" although WiFi is up | A cross-thread state flag read as a plain `bool`: with LTO the compiler kept the AT thread's earlier "false" in a register across the whole bring-up (single-threaded model) | Such flags in `wifi.c` are `volatile` (`ap_running`, `wifi_mode`, `wifi_ready`, ...). Any new flag written on one thread and read on another must be `volatile` (or atomic) — and the AT verdict trusts the completed operation, not one instant of the flag |
| Device shows IDLE but `AT+GSTAT` says `recording:true` and a session keeps growing ("zombie recording") | A STOP in the recording-start window did not cancel the queued start; a following START erased the stop flag and the leftover token started a recording nobody asked for (CLIP-015-001) | Fixed: start requests carry a generation (`audio_start_q`), every STOP bumps it and the audio thread drops stale requests. Older firmware: one more `AT+STOP` force-stops it |
| Mixed file and stream frames on the BLE File Data characteristic, or RTC "streaming" with no audio | RTC stream and file transfer were not mutually exclusive (CLIP-015-002) | Fixed: `AT+START=RTC` / RTC `AT+DOWNLOAD` are refused during a transfer; a file `AT+DOWNLOAD` is refused while an RTC session is active |
| `AT+LIST?1&50` returns ~15 entries; page 2 is empty although `total` is larger (older sessions never sync) | The response buffer (1024 B) held only ~15 entries, but the page arithmetic used the requested per_page (50), so page 2 started at offset 50 | Fixed: the device clamps per_page to what fits and reports it. Clients just increment `page` |
| The sync server logs "10 session(s) on the card" although the card holds more, and older recordings are never pulled | The reply to the server's first `AT+LIST` was sent to the server's listen port: the device's own announcement (copies at 0/300/600 ms) re-pointed the UDP reply address while that list was being read from the card (~1 s per page). The server's request timed out and it fell back to the plain `LIST`, i.e. the default page | Fixed: the announcement is sent without touching the reply address (`transport_udp_send_event_to()`). The bundled server asks for a page twice; its warning "paginated listing failed" means the fallback was taken |
| Over BLE, the Python library's `list_all_sessions()` returns only the first 60 sessions; the oldest are never synced | It asked for 15 entries per page, the device serves 12 (clamped to one response) and reports that — but the loop's stop check `(page - 1) * per_page >= total` used the 15 and ended the listing at page 5 | Fixed in the library: the check uses the `per_page` the device reports. The `sdk/` client and the Flutter SDK page until the list is complete |
| A UDP download ends with "Timeout (N frames, 60s)" although every file arrived | The final `TRANSFER_DONE` is a single, unrepeated datagram. When it is lost the client waited for the whole stall timeout and reported a failure for a complete download (the device had already marked the session synced) | The bundled library finishes once every expected file passed its CRC (3 s grace for `TRANSFER_DONE`). The `sdk/` client still ends a transfer on `TRANSFER_DONE` or its own timeout |
| The device restarted by itself (BLE dropped, `AT+TIME?` uptime went backwards) | CPU fault / stack overflow (now reboots instead of halting), or an external reset | `AT+WSTA=diag`: `fault` names the fault and thread of the previous run; if it is empty the reset was external. `resetreas` (nRF RESETREAS: 8 lock-up, 0x10000 brown-out, 1 pin) is only a hint - the bench unit also reads 8 after an ordinary `AT+REBOOT`. The console shows the full fault before the reboot |
| `AT+WIFI=on` fails right after a recording (`last_error` `ap:req=-22` / `ap:no_result`), and a recording started afterwards cannot be stopped ("Already recording" / "Not recording" until reboot) | The Opus encoder + SpeexDSP preprocessor live in the 70 KB system heap and used to stay cached after a recording: ~50 KB remained allocated, so WiFi could not get its ~20 KB (`AT+WSTA=diag` → `heap_free` 19 KB instead of 69 KB); a recording start that then failed left the dispatcher in RECORDING with nothing recording | Fixed: the codec state is released at recording stop (`audio_stop_recording_internal`), a failed start posts STOP, and STOP with nothing recording commits IDLE. Check `heap_free` before and after a recording — it must return to the boot value |
| `AT+START` accepted but `AT+STOP` answers "Not recording" and `AT+START` "Already recording or invalid state" | Audio thread failed to start (alloc/SD) while the dispatcher had already committed RECORDING | The audio thread now posts STOP on a failed start and the dispatcher resyncs to IDLE; older firmware needs a reboot |
| STA (AT+WSTA) "association timeout" every attempt; DHCP lease never seen | One net_mgmt callback covered WiFi results AND `NET_EVENT_IPV4_ADDR_ADD` — the dispatcher delivers an event only to a callback whose mask has exactly the event's layer and layer code, so the combined mask matched neither | One callback per (layer, layer code): `WIFI_STA_MGMT_EVENTS` and `WIFI_STA_IPV4_EVENTS` are registered separately |
| BLE is unusable (commands lost, RTT seconds, link drops) while the device is associated to a 2.4 GHz router in STA mode | 2.4 GHz WiFi/BLE coexistence: the station has to receive every beacon and broadcast frame; with a shared antenna BLE loses most connection events. Not a host-load problem: the same session on a 5 GHz SSID leaves BLE at its normal ~150 ms RTT with zero loss | Use a 5 GHz SSID for STA mode (dual-band routers with one SSID pick 5 GHz via network selection). The firmware configures the PTA for the STA path and enables 802.11 power save (`CONFIG_CLIP_STA_PS_TIMEOUT_MS`), which helps but does not clear the 2.4 GHz case. AP mode is unaffected (it only transmits beacons) |
| `AT+WSTA=off` over UDP gets no response | The command tears WiFi down before the AT response can be sent | Expected: send it over BLE, or treat the missing reply as success (`AT+WSTA?` afterwards) |
| nRF7002 does not come up on the first WiFi start after a long idle ("ready_to" / "if_up") | A cold RPU can miss the bus driver's fixed handshake windows (one RDSR2 read, a 10 ms RDSR1 poll) | The firmware retries once with a full RPU cold boot; `AT+WIFI?` → `last_error` shows `cold_retry <rc>` when that happened |

## Storage

| Symptom | Cause | Fix |
|---------|-------|-----|
| Session list in wrong order after new recordings | FAT directory order is not chronological | Listing uses a cached sorted buffer invalidated on mutations — ensure every mutation invalidates it |
| Need post-mortem logs after a crash/field issue | Logs persist to SD (`CONFIG_LOG_BACKEND_FS=y`, rotating 128KiB files) | Read `/SD:/LOG/` off the card. On release hardware use `AT+LOG=info`; production is compiled at INF, so `AT+LOG=debug` is rejected. Use the debug image for DBG (compiled for the `audio` and `wifi` modules only — flash budget) |
| `AT+LOG=debug` returns `Debug log not available in this build` | Production caps `CONFIG_LOG_MAX_LEVEL` at INF; no DBG strings exist | Expected. Use `AT+LOG=info` on production, or flash the debug image when DBG is needed |
| Battery shows 0% but device still runs for days | Low-SoC display re-anchor held small upward corrections; idle-current feed was 400µA vs measured ~350µA at 3.7V, so the gauge drained early | Fixed: idle feed 350µA, low-SoC display re-anchor, fg-state format v4 reset; `AT+BATT` now reports `soc_raw`. If `soc_raw` is still ~0 at >3.5V, re-calibrate the cell model/idle current |
| Device powers off by itself around 3.1V | Expected voltage-based auto power-off (3.1V for 2 min, no USB/charging) | Charge before use; this is not a fault. `AT+POWEROFF` is still manual, and plugging USB before the 2-min window cancels it |
| SD card dead after 45s idle | Not a fault — idle power-gating (unmount → LDO2 off) | Any access lazily remounts via `storage_ensure_mounted()` |

## Recovery / boot

| Symptom | Cause | Fix |
|---------|-------|-----|
| Boot hangs ~40s, loops (often after repeated BLE pair/unpair) | Corrupt `/lfs/settings/run` blocks `settings_load` | Normally auto-recovered by the watchdog on the system workqueue (wipes the file + reboots if load exceeds `CLIP_SETTINGS_LOAD_TIMEOUT_MS`=3s). Manual recovery: MCUboot custom mcumgr "erase settings" command (erase LFS 128KB). Reflashing the app does **not** clear it — settings live in external flash |
| App-only update via raw J-Link of `zephyr.signed.hex` to slot 0 doesn't boot | Image must be installed through MCUboot | Use USB serial DFU or BLE OTA (see `docs/usb_dfu.md`) |
| mcumgr `image list` returns `{"images":[]}`; the next reboot ends in the bootloader error screen | An image that overran the SN page (0xFE000) got its MCUboot TLV erased by the boot-time SN heal, so slot 0 has no TLV and fails validation (`BOOT_VALIDATE_SLOT0`) on the next boot | While the app still runs: upload an image ≤ 950272 B, mark it pending, reset. Already stuck: button + USB serial recovery (`docs/usb_dfu.md`). Builds can no longer produce this (link fails), and `sn_write_both()` refuses to erase a page the running image reaches into |
