---
description: "Every module of the reSpeaker Clip firmware: main loop and watchdog, event dispatcher, AT server, transports, audio, storage, transfer, Wi-Fi, USB, configuration, BLE, battery, button, display, haptic."
---

# Modules

Every module of `applications/clip/src`: what it is for, its data
structures and its API. What runs through them is on
[Data Flow and State Machines](data-and-states.md).

## Main Application (main.c)

**Purpose**: Application initialization and event loop.

The main thread runs a blocking event loop using `k_msgq` for events and `k_sem` for wake-up notification. All state transitions and side effects (audio start/stop, haptic, display) are handled in this thread. Wi-Fi on/off is the exception: the blocking bring-up/teardown runs on the dedicated Wi-Fi worker thread — the dispatcher only queues the request (`wifi_request_async`) and commits the state transition immediately, so buttons/UI stay responsive during the multi-second nRF70 bring-up.

**Initialization Order** (`clip_init()`):
1. Config (Zephyr Settings on LittleFS)
2. Battery (PMIC and fuel gauge)
3. Haptic motor
4. Display (CH1115 OLED, boot animation)
5. BLE (`bt_enable` must complete before other threads start)
6. Transport layer, BLE transport, UDP transport
7. Audio subsystem (creates audio thread)
8. Storage (SD card FAT32)
9. USB CDC (serial port and mass storage)
10. Transfer subsystem (creates transfer thread)
11. RTC stream (creates the stream thread)
12. Wi-Fi module (does NOT start AP; only initializes SSID)
13. Wi-Fi UDP server (creates UDP thread)
14. AT command registration + AT server thread
15. Button handler (custom input driver)
16. Event dispatcher

**Main Loop** (`clip_main_loop()`):
```c
while (true) {
    /* 1s tick while recording (the recording-time counter); otherwise a 30 s
     * poll, so that the watchdog feeder sees this loop make progress. */
    k_timeout_t wait = (clip_event_get_state() == CLIP_STATE_RECORDING)
                       ? K_MSEC(1000) : K_SECONDS(WDT_POLL_S);
    atomic_inc(&main_loops);           // The loop's progress, read by the feeder
    clip_event_wait(wait);             // Wait for events (or the timeout)
    clip_event_process();              // Process all pending events
    if (clip_event_get_state() == CLIP_STATE_RECORDING) {
        g_ctx.status.recording_time++;
    }
}
```

**Hardware watchdog** (`clip_watchdog_start()`, `clip_wdt_feed()`): the nRF
WDT (`CONFIG_WATCHDOG`) runs with a 60 s timeout (`CONFIG_CLIP_WDT_TIMEOUT_S`)
and is fed from a 15 s timer, so a device whose interrupts or kernel stop is
reset. The feed stops when the main loop has made no progress for 120 s
(`CONFIG_CLIP_WDT_STALL_S`) — because the loop waits with a timeout instead
of forever, that means it hangs in an event handler. The stall is noted in
a retention register (`GPREGRET[1]`) — one byte the chip keeps across every reset, where a fatal
error leaves its reason code too (`.noinit` RAM does not survive a reset on
this board) — so the next boot answers `AT+WSTA=diag` with
`fault: "wdt: main loop stalled"` and `resetreas: 2`. A halt on a debugger
pauses the WDT; power-off is a PMIC ship mode, which removes the supply.

## Event Dispatcher (clip_event.c)

**Purpose**: Central table-driven state machine. All state transitions and side effects are handled here. Button and AT command modules only post events.

**States:**
```c
enum clip_state {
    CLIP_STATE_UNINITIALIZED = 0,
    CLIP_STATE_IDLE,
    CLIP_STATE_RECORDING,
    CLIP_STATE_TRANSMITTING,
    CLIP_STATE_WIFI_SYNC,
    CLIP_STATE_PAUSED,
    CLIP_STATE_ERROR,
    CLIP_STATE_OTA,
};
```

**Events:**
```c
enum clip_event {
    CLIP_EVENT_START = 0,        // Start recording
    CLIP_EVENT_STOP,             // Stop recording
    CLIP_EVENT_PAUSE,            // Pause recording
    CLIP_EVENT_RESUME,           // Resume recording
    CLIP_EVENT_MARK,             // Add bookmark
    CLIP_EVENT_WIFI_ON,          // Turn on WiFi AP
    CLIP_EVENT_WIFI_OFF,         // Turn off WiFi AP
    CLIP_EVENT_POWER_OFF_SHOW,   // Show power-off screen
    CLIP_EVENT_POWER_OFF_EXEC,   // Execute power-off (ship mode)
    CLIP_EVENT_STATUS_SHOW,      // Show status display
    CLIP_EVENT_USB_CONNECTED,    // USB cable plugged in
    CLIP_EVENT_OTA_START,        // OTA update started
    CLIP_EVENT_OTA_DONE,         // OTA update completed
};
```

**Transition Table** (excerpt):
```
                  START  STOP   PAUSE  RESUME MARK   WIFI_ON WIFI_OFF
UNINITIALIZED       --     --     --     --    --      --       --
IDLE              REC     --     --     --    --    WIFI       --
RECORDING           --   IDLE   PAUSED   --   SAME     --       --
TRANSMITTING        --     --     --     --    --    WIFI       --
WIFI_SYNC           --     --     --     --    --     SAME     IDLE
PAUSED              --   IDLE    --    REC   SAME     --       --
ERROR             IDLE     --     --     --    --    WIFI       --
OTA                 --     --     --     --    --    WIFI       --
```

The power-off events (`POWER_OFF_SHOW`, `POWER_OFF_EXEC`) keep the current state
in every row, and `OTA_DONE` takes OTA back to IDLE. Only IDLE, RECORDING,
PAUSED and WIFI_SYNC are entered today: nothing writes TRANSMITTING, ERROR or
OTA — a download runs while the device state stays where it was.

Stored SD recording and Wi-Fi exclude each other in both directions: stored
`START` (`normal`/`enhanced`) is refused while a Wi-Fi session is up, and
`WIFI_ON` is refused in RECORDING **and in PAUSED**. A paused recording still
holds the Opus encoder and the preprocessor on the system heap, which the Wi-Fi
bring-up needs; and a Wi-Fi session that started from PAUSED used to end in
IDLE with the pipeline still paused — the button could neither start nor stop a
recording until `AT+STOP`. Live RTC streaming (`AT+START=rtc`) is the one
exception: it is accepted in `WIFI_SYNC` (moving to `RECORDING` with SpeexDSP
bypassed so only the ~15.2 KB normal Opus encoder is allocated), `STOP` returns
to `WIFI_SYNC` while Wi-Fi remains up, and `WIFI_OFF` during a UDP RTC stream
tears the stream down and returns to `IDLE`.

**CPU Boost System:**
```c
// Reference-counted: 128MHz when count > 0, 64MHz when count == 0
void clip_cpu_boost_acquire(void);  // Called on recording start
void clip_cpu_boost_release(void);  // Called on recording stop
```

**Event Submission:**
```c
// Non-blocking (for button presses)
int clip_post_event(enum clip_event event);

// Blocking with result (for AT commands)
int clip_post_event_sync(enum clip_event event, struct clip_event_result_info *info);
```

## AT Server (at_server.c, at_commands.c)

**Purpose**: Parse and dispatch AT commands from BLE and UDP transports.

**Architecture**: The AT server runs on a dedicated thread (priority 7, stack 6144 in prj.conf). Commands arrive via a `k_msgq` queue (up to 10 items). Each queue item carries the raw command bytes, length, and transport type for response routing.

**Command Types:**
```c
#define AT_CMD_TYPE_TEST   0  // AT+CMD=?  - Query
#define AT_CMD_TYPE_SET    1  // AT+CMD=... - Set
#define AT_CMD_TYPE_EXEC   2  // AT+CMD     - Execute
#define AT_CMD_TYPE_READ   3  // AT+CMD?    - Read
```

**Command Registration:**
```c
struct at_command {
    const char *name;           // e.g., "GSTAT"
    uint8_t flags;              // AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC
    at_cmd_handler_t handler;
};
```

**Registered Commands (36):**

| Command | Operations | Description |
|---------|-----------|-------------|
| GSTAT | EXEC | Get device status (state, battery, session, time) |
| BATT | QUERY, EXEC | Get battery status (%, charging, voltage mV, temp C) |
| STORAGE | QUERY, EXEC | SD card storage info (total/free/used MB, used %) |
| DEVICE | QUERY, EXEC | Get device name |
| VERSION | EXEC | Get firmware version |
| TIME | SET, QUERY, EXEC | Set/get time (Unix timestamp or YYYYMMDDHHMMSS) |
| MODE | SET, QUERY, EXEC | Set/get recording preset (normal/enhanced) |
| BRIGHTNESS | SET, QUERY, EXEC | Set/get OLED brightness (0-255) |
| POWEROFF | EXEC | Enter PMIC ship mode |
| FACTORY | SET, EXEC | Factory reset (requires confirmation; formats SD + reboot) |
| PAIR | SET, QUERY | Query pairing status, or `AT+PAIR=reset`: clear the bonds, erase the card, reboot |
| AUTODEL | SET, QUERY, EXEC | Auto-delete policy, kept for the clients that still send it: stored and reported, nothing is deleted |
| SN | SET, QUERY | Product serial number (write-once; rewrite requires the device MAC) |
| REBOOT | EXEC | Reboot device (optionally clear bonds) |
| DFU | EXEC | Reboot into MCUboot recovery mode |
| START | EXEC, SET | Start recording (optional mode parameter) |
| STOP | EXEC | Stop recording |
| PAUSE | EXEC | Pause recording |
| RESUME | EXEC | Resume recording |
| MARK | EXEC | Add bookmark at current position |
| LIST | SET, QUERY, EXEC | List sessions (paginated) / session details / file list |
| MARKS | SET, QUERY, EXEC | Get bookmarks for a session (paginated) |
| DOWNLOAD | SET, EXEC | Start file transfer (session or session:file) |
| CANCEL | EXEC | Cancel file transfer |
| DELETE | SET | Delete a session |
| FORMAT | EXEC | Format SD card |
| WIFI | SET, QUERY, EXEC | Start/stop Wi-Fi AP, query status |
| WIFICFG | SET, QUERY | Set/get Wi-Fi AP channel + regulatory domain at runtime |
| NAME | SET, QUERY | Set/get custom BLE device name |
| USB | SET, QUERY, EXEC | Enable/disable USB CDC+MSC, query status (default: off) |
| LOG | SET, QUERY, EXEC | SD log backend level: off \| info \| debug |
| WSTA | SET, QUERY, EXEC | Router mode: `AT+WSTA=<ssid>,<psk>`, on / off / scan / diag, status |
| WSCAN | SET, QUERY, EXEC | Networks in range, to choose a router from a list: `AT+WSCAN` scans, `AT+WSCAN?<page>` reads a page |
| UDP | SET, QUERY, EXEC | Sync server for phone-less LAN sync: `AT+UDP=<ip>,<port>`, `auto,<0\|1>` |
| GC | EXEC | Remove empty session leftovers on demand |
| PURGE | EXEC | Delete every recording on the card, synced or not |

**Response Format**: JSON over the originating transport.
```json
{"ok":true,"msg":"...","data":{...}}
{"ok":false,"msg":"Error description"}
```

**Factory Reset Flow**: `config_factory_reset()` (reset NVS defaults) -> `storage_format_card()` (FAT32 format) -> delayed `sys_reboot(SYS_REBOOT_COLD)` (sends response first, then reboots via `k_work_delayable`).

## Transport Abstraction Layer (transport.h, transport.c)

**Purpose**: Abstract BLE and UDP transports behind a common interface.

**Transport Types:**
```c
#define TRANSPORT_TYPE_BLE  0
#define TRANSPORT_TYPE_UDP  1
#define TRANSPORT_TYPE_USB  2   // USB CDC ACM — third AT-command channel
```

**Transport Operations:**
```c
struct transport_ops {
    int (*send)(const uint8_t *data, uint16_t len);
    int (*send_file_data)(const uint8_t *data, uint16_t len);
    int (*send_file_start)(const char *session_id, const char *filename, uint32_t size);
    int (*send_file_end)(const char *filename);
    int (*send_transfer_done)(const char *session_id, uint32_t file_count);
    bool (*is_connected)(void);
    void *(*get_conn)(void);
    int (*repair_missing)(struct fs_file_t *file, uint32_t file_size, uint32_t pace_us);
};
```

**Priority**: `transport_get_active()` checks transports in explicit priority order **UDP > BLE** (UDP preferred for large transfers); the USB CDC channel receives responses directly for commands submitted over USB.

**Registration**: Transports register at init time:
```c
transport_register(transport_ble_get());
transport_register(transport_udp_get());
```

## Audio Pipeline (audio.c)

**Purpose**: PDM microphone capture, DSP processing, Opus encoding, and storage writing.

**Audio Thread** (priority 0, stack 32768): The audio thread waits on the `audio_start_q` message queue when idle. When recording, it reads DMIC blocks, processes PCM, encodes Opus, writes to storage, and manages segment files.

**Starting a recording**

When the dispatcher accepts a recording request, the audio thread starts
the microphone and encoder while the dispatcher mounts the card. Once the
microphone is ready, the dispatcher creates the session and first file.
The audio thread stores the earliest Opus packets in order and drains them
into the normal write buffer before START succeeds. The session ID reflects
when the device resolves the on-card path. A slow card can delay the reply.

After codec setup the temporary buffer tries 32, 16, 8 and 4 KiB in order.
At 8 KiB or more the encoder reserves room for 350 packets (seven seconds)
during startup. It can use spare bytes for initial VBR bursts, then limits
each packet to the remaining budget. At 16 KiB this can reduce the payload
to 40 bytes per frame (16 kbit/s), at 8 KiB to 20 bytes (8 kbit/s).
The limit ends when the file is ready. With 4 KiB only 186 packets have
reserved space. When the buffer fills or allocation fails, capture relies on the finite DMIC
queue. Long stalls can still cause gaps. Haptic settling and the four initial
20 ms frames discarded for microphone startup remain outside the recording.
RTC streaming uses its own queue and skips this preparation.

**Pipeline:**
```
PDM DMIC (16kHz, 2ch, 20ms frames)
    |
    v
process_pcm_frame():
    both presets: delay-aligned L+R merge -> high-pass -> integer AGC
    normal:   SpeexDSP bypassed
    enhanced: SpeexDSP noise suppression + dereverb
              (only when config/noise_suppress > 0; the SpeexDSP AGC
               is skipped: about 15 ms per frame)
    |
    v
Opus Encoder (mono, 20ms frames, 320 samples, 32kbps)
    |
    v
Storage write (2-byte length header + Opus packet)
```

**Recording Presets:**

| Preset | Audio Mode | Channels | Bitrate | Complexity | DSP |
|--------|-----------|----------|---------|------------|-----|
| Normal | MERGE | 1 (mono Opus) | 32kbps | 1 | Merge + HPF + integer AGC; **SpeexDSP off** |
| Enhanced | MERGE | 1 (mono Opus) | 32kbps | 1 | Merge + HPF + integer AGC + **SpeexDSP NS/DR** |

Both presets are **mono**. The only audio-path difference is SpeexDSP:
Enhanced runs noise suppression + dereverb when `config/noise_suppress > 0`
(default 12 dB); Normal bypasses it. Both use
`CONFIG_CLIP_ENHANCED_BITRATE`/`CONFIG_CLIP_ENHANCED_COMPLEXITY` because
`current_mode` is always `AUDIO_MODE_MERGE`; `CONFIG_CLIP_NORMAL_BITRATE` and
`CONFIG_CLIP_NORMAL_COMPLEXITY` are currently **unused** (reserved for a future
non-merged path). `AT+MODE` selects the preset; `speex_enabled` is latched at
the next recording start (`audio_start_recording_internal` reads
`config.mode`), so a mode change does not affect an in-progress recording.

**Audio Constants:**
```c
#define AUDIO_SAMPLE_RATE     16000
#define AUDIO_SAMPLE_BITS      16
#define AUDIO_CHANNELS         2  // PDM input channels; Opus output is mono
#define AUDIO_FRAME_MS         20
#define AUDIO_OPUS_FRAME_SIZE  320  // 16000 * 0.020
#define AUDIO_BLOCK_SIZE       1280 // ((16/8) * (16000 * 20/1000)) * 2
#define AUDIO_MAX_PACKET_SIZE  4000
```

**Segment File Management**: Recording is split into segment files. Segment duration adapts to transfer state:
- During sync: `CLIP_AUDIO_SEGMENT_DURATION_SYNC` (60s)
- Not syncing: `CLIP_AUDIO_SEGMENT_DURATION_NO_SYNC` (300s)
- When transfer starts mid-file: immediate slice if file exceeds sync duration

**Pause/Resume**: Pause stops DMIC, powers off microphone, closes current file. Resume creates a new segment file with incremented index, powers on microphone, restarts DMIC.

**Audio Visualization**: Energy level (0-10) calculated from RMS of each frame, sent as BLE notifications every ~200ms. 13-sample history packed into 7 bytes (4 bits per sample).

**DMIC Recovery**: After 2 consecutive timeouts, the DMIC is retriggered automatically.

**Memory**: Audio buffers allocated from `K_MEM_SLAB_DEFINE_STATIC(audio_mem_slab, AUDIO_BLOCK_SIZE, 32, 4)` (32 blocks of 1280 bytes = 40 KB).

## Storage (storage.c)

<figure>
  <img src="../../assets/diagrams/storage-layout.svg" alt="The microSD card with REC and LOG; the SPI flash with the two update slots and LittleFS">
  <figcaption>Where the recordings, the settings and the update images live.</figcaption>
</figure>


**Purpose**: SD card file management with FAT32 filesystem.

**Mount Point**: `/SD:`
**Base Path**: `/SD:/REC/`

**Directory Structure:**
```
/SD:/REC/
+-- 20260328/                # Date
    +-- 12/                  # Hour
        +-- 05/              # Minute
            +-- 30/          # Second; full session ID is 20260328120530
                +-- session.json
                +-- marks.bin
                +-- 0/       # Up to 100 segment files per group
                    +-- 0001.opus
                    +-- 0002.opus
```

The timestamp-bucket layout is the only supported on-card recording format.
`AT+LIST`, `AT+DOWNLOAD`, and `AT+DELETE` continue to use the complete 14-digit
session ID; old `/SD:/REC/<session_id>/` directories are not read.

**Write Buffer**: 4KB buffered writes (`CONFIG_CLIP_STORAGE_CHUNK_SIZE=4096`) for efficient SD card I/O.

**Session Lifecycle**: `storage_create_session()` -> `storage_create_file()` -> `storage_write_frame()` -> `storage_close_file()` -> `storage_close_session()`

**File Coordination**: A `file_closed_sem` signals the transfer thread when a file is closed and ready for transfer, enabling live recording sync.

**Bookmarks**: Binary format (`marks.bin`): 4-byte magic "BMRK", 2-byte count, then N x 4-byte offset entries (uint32 seconds from session start).

A cold wake waits 100 ms for power to settle. A failed attempt releases the
disk and cuts power for 100 ms before trying again with a 250 ms and then a
500 ms settling interval. Boot adds one quick 20 ms attempt first. These
intervals exclude driver timeouts. A mount succeeds after the recording
directory and capacity checks pass. `AT+STORAGE?` keeps the elapsed time,
attempt count and last error from that cycle across warm requests.

A failed unmount leaves card power on. Mounting never formats the card.
Provision blank cards with a supported FAT filesystem before recording.

**SD Card Idle Power-Gating** (low power): when no recording / transfer / AT / USB /
log activity occurs for 45s (`CONFIG_CLIP_SD_IDLE_DELAY_MS`), the SD stack is torn
down to recover idle current — `fs_unmount` → disk release → SPI4 runtime-PM
suspend → CS parked low → LDO2 off. The release is a forced de-init
(`DISK_IOCTL_CTRL_DEINIT` with `force`), not the plain reference-count
decrement: the disk layer counts one reference per real mount, `f_mkfs()` takes
one that nothing balances, and with the count one high the power-off cut the
rail on a card the driver still believed initialised — every later mount failed
until a reboot. The next access mounts the card again through
`storage_ensure_mounted()`: every attempt is a real power cycle, and one that
fails leaves the card off, so the next one is clean too. Safety: the
filesystem is flushed (unmount) before LDO2 is removed, and the power-off is
refused while a file is being written, while the busy callback says so
(recording, transfer, OTA, USB, the SD log), during a delete walk over the
whole card (`AT+GC`, `AT+PURGE`: at about 0.14 s per session it outlasts the
delay on a card of more than about 320 recordings), while an AT command holds
the card (`storage_card_hold()`: every command, for its whole run) and for 3 s
after any mount (the lease — a recording start works on the card before the
machine says RECORDING). The holder and the lease close the race with a mount
that lands on the very tick of the timer: the handler was already waiting for
the lock the resume held, and it cut the rail from under the list or the start
that had just asked for the card. API: `storage_idle_poweroff()` /
`storage_resume()` / `storage_ensure_mounted()` / `storage_is_sd_powered()` /
`storage_card_hold()` / `storage_card_release()` / `storage_set_busy_cb()`.

<figure>
  <img src="../../assets/diagrams/sd-card-lifecycle.svg" alt="The card's cycle: off with LDO2 and the SPI bus asleep; a command mounts it, which powers it and counts one reference; in use, every AT command holds it and a mount counts for three seconds; 45 seconds later it is released for good and the next mount is a clean power cycle">
  <figcaption>The card is powered only while something needs it; every mount is a clean power cycle.</figcaption>
</figure>

Every 500 audio frames (10 seconds), the recorder flushes the buffered
packets and syncs the FAT directory entry. This preserves a complete frame
boundary for recovery after a reset. Data after the last successful sync
may be lost. Card firmware and power loss during writes can affect durability.

**Storage-Full Protection**: usage is tracked via `fs_statvfs`.
`storage_is_full()` returns true when SD usage reaches
`CONFIG_CLIP_STORAGE_FULL_PERCENT` (default 95%). The recorder rechecks this limit every 10 seconds and before opening another segment. On full, recording is refused
and *Cannot Record* / *Storage Full* is shown on the OLED; a write error
while recording stops it with *Rec Stopped* / *Storage Full*. A BLE event is
posted in both cases.

**SD Card Log Persistence**: Logs persist to the SD card for field debugging.
- Enabled by `CONFIG_LOG_BACKEND_FS=y`
- Log directory: `/SD:/LOG/`
- Log files: `log.000001` ... (prefix `log.`, 128KB per file, up to 20 files,
  circular overwrite)
- Backend level is runtime-controlled by `AT+LOG=off|info` ([AT Server](#at-server-at_serverc-at_commandsc)).
  `AT+LOG=debug` is **debug-image only**: production is compiled with
  `LOG_MAX_LEVEL=INF`, so DBG records do not exist and the command is rejected.
- Boot default follows the build: `CLIP_LOG_FS_DEFAULT_ON` tracks
  `LOG_BACKEND_UART` (debug image → INF on; production image → off). While the
  backend is active the SD stays mounted (higher idle current); `off` lets it
  idle power-gate.

## Transfer (transfer.c)

**Purpose**: File-level transfer over BLE or UDP with retransmit support.

**Transfer Thread** (priority 5, stack 4096 in prj.conf): Triggered by `transfer_start()` via semaphore. Reads files from SD card in chunks (`CONFIG_CLIP_TRANSFER_CHUNK_SIZE=4096`) and sends via the active transport.

**Features:**
- File-level retransmit (up to `TRANSFER_MAX_FILE_RETRIES=10` retries)
- Per-file CRC32 verification
- Pause/resume/cancel — cancel is thread-safe via a volatile flag and marks the
  transfer `TRANSFER_STATE_ERROR` synchronously, so a fresh download works
  correctly after a BLE drop (the transfer is fully inactive before the next start)
- Continuous mode (transfer while recording)
- Progress tracking (bytes, files, percent)
- Resume from specific file (reconnect scenario)

**Transfer States:**
```c
enum transfer_state {
    TRANSFER_STATE_IDLE = 0,
    TRANSFER_STATE_TRANSMITTING,
    TRANSFER_STATE_PAUSED,
    TRANSFER_STATE_COMPLETED,
    TRANSFER_STATE_ERROR
};
```

**Chunk Buffer**: Static 4KB buffer avoids stack allocation.

## Wi-Fi Module (wifi.c)

**Purpose**: Wi-Fi AP mode control for nRF7002.

**Configuration** (defaults; channel/reg-domain are runtime settings persisted in settings key `config/wifi_channel` / the reg-domain value, settable at any time via `AT+WIFICFG=<channel>:<CC>` — channels 1-13 (2.4GHz) or 36-165 (5GHz)):
```c
#define WIFI_AP_SSID_PREFIX "ClipAP_"     // + 4 hex digits of chip ID
                                        // no fixed password: a per-device random
                                        // 8-char key is generated at first boot
                                        // (config/wifi_password, shown by AT+WIFI?)
#define WIFI_AP_CHANNEL 36               // 5GHz default (CONFIG_CLIP_WIFI_AP_CHANNEL)
#define WIFI_AP_MAX_CLIENTS 1
#define WIFI_AP_REG_DOMAIN "US"          // CONFIG_CLIP_WIFI_AP_REG_DOMAIN
#define WIFI_AP_UDP_PORT 8089
```

**Static IP**: `192.168.4.1/24`

**Manual Start**: Wi-Fi radio is NOT started at boot (`CONFIG_NRF_WIFI_IF_AUTO_START=n`). `wifi_on()` brings up the interface and starts the AP; `wifi_off()` stops AP and powers off radio. Both run on the dedicated Wi-Fi worker thread (queued via `wifi_request_async()` from the event dispatcher; AT+WIFI blocks on `wifi_wait_ops_done()` from the AT thread to keep its "ok:true ⇒ AP is up" response timing). This saves ~30mA when Wi-Fi is not in use.

**Low-battery start guard**: starting the AP is refused while discharging below `CONFIG_CLIP_WIFI_MIN_BATTERY_PERCENT` (default 15%) or `CONFIG_CLIP_WIFI_MIN_BATTERY_MV` (default 3500 mV); charging or VBUS bypasses both (external power feeds the system). `AT+WIFI=on` returns `{"ok":false,"msg":"Battery too low, charge first"}`; the `CLIP_EVENT_WIFI_ON` transition enforces the same guard for non-AT callers. An AP that is already running is left alone.

**Wi-Fi Auto-Off**: one idle rule for both modes (`wifi_activity_touch()`, `wifi_idle_work`): on battery the Wi-Fi switches itself off `CONFIG_CLIP_WIFI_IDLE_TIMEOUT_S` (300 s) after the last thing that used it — every datagram received over UDP, every data frame sent in a transfer, a client joining or leaving the access point. It no longer matters whether a station is associated. While VBUS is present it stays up; below the Wi-Fi battery floor an open session closes after 30 s without a transfer (`wifi_battery_changed()`, called from the battery poll, looks again at once). It replaced an AP-only 3-minute timer that a connected client cancelled for good.

**BLE/Wi-Fi Coexistence**: `CONFIG_NRF70_SR_COEX=y` with PTA configuration for 5GHz band.

## USB CDC Security (usb_cdc.c)

**Purpose**: USB CDC serial interface with security controls for production use.

**Default State**: USB CDC is **disabled** at boot. This prevents unauthorized serial console access in the field.

**Control**: The `AT+USB` command enables/disables USB CDC:
- `AT+USB=on`: Enable USB CDC, serial console becomes available
- `AT+USB=off`: Disable USB CDC
- `AT+USB?`: Query current USB CDC status (returns `{"status":"on"}` or `{"status":"off"}`)

**Auto-Off**: USB CDC automatically disables when the USB cable is physically disconnected. This prevents the interface from remaining enabled after debugging sessions.

**Security Rationale**: In production, the USB CDC console exposes AT commands and log output. By defaulting to disabled and requiring explicit BLE-enabled activation, the attack surface is reduced for end-user deployments.

## Wi-Fi UDP Server (wifi_udp.c)

**Purpose**: Receive AT commands and ACK frames from Wi-Fi clients.

**UDP Thread** (priority 5, stack 2048 in prj.conf): Listens on port 8089, dispatches incoming packets.

**Protocol** (CLIP UDP Transfer Protocol, see [UDP File Transfer](../../protocol/udp.md)):
- Device sends: DATA, FILE_START, FILE_END, TRANSFER_DONE, AT_RESP
- Device receives: FILE_ACK, HEARTBEAT, AT commands (plain text)

**Heartbeat**: The **client** sends HEARTBEAT (about every 200 ms during a
transfer). The device only uses it to refresh activity / the 30 s connection
timeout; the device never sends a heartbeat itself.

## Configuration (config.c)

**Purpose**: Persistent configuration via Zephyr Settings subsystem on LittleFS.

**Storage Backend**: LittleFS mounted at `/lfs`, settings stored at `/lfs/settings/run`.

**Settings Keys (13 config keys + time + SN):**

| Key | Settings Path | Type | Default | Description |
|-----|--------------|------|---------|-------------|
| CONFIG_KEY_MODE (0x03) | config/mode | uint8_t | 0 (normal) | Recording preset |
| CONFIG_KEY_NOISE (0x04) | config/noise_suppress | uint8_t | 12 | Noise suppression (dB) |
| CONFIG_KEY_DEREVERB (0x09) | config/dereverb_enabled | bool | true | Dereverberation |
| CONFIG_KEY_BRIGHTNESS (0x0A) | config/oled_brightness | uint8_t | 32 | OLED brightness |
| CONFIG_KEY_WIFI_PASSWORD | config/wifi_password | char[9] | generated | Wi-Fi AP password |
| CONFIG_KEY_DEVICE_NAME | config/device_name | char[257] | "" | User-defined name |
| CONFIG_KEY_WIFI_CHANNEL | config/wifi_channel | uint8_t | 36 | Wi-Fi AP channel |
| CONFIG_KEY_WIFI_REG_DOMAIN | config/wifi_reg_domain | char[3] | "US" | Wi-Fi regulatory domain |
| — | config/wifi_sta_ssid | char[33] | "" | Router network (`AT+WSTA`) |
| — | config/wifi_sta_psk | char[65] | "" | Router passphrase |
| — | config/udp_host | char[16] | "" | Sync server address (`AT+UDP`) |
| — | config/udp_port | uint16_t | 8089 | Sync server port |
| — | config/wifi_auto | uint8_t | 0 | Unattended sync window (`AT+UDP=auto`) |
| — | time/unix_timestamp | int64_t | — | Last synced time |
| — | sn/value | string | "" | Factory serial number |

`noise_suppress` and `dereverb_enabled` have **no AT setter** in the current
firmware; they keep their Kconfig defaults (enhanced mode uses them when
initialising SpeexDSP). `AT+MODE` only changes `config/mode`.

**Time Persistence**: Unix timestamp saved to `time/unix_timestamp`. On boot, time is restored from storage and advanced by elapsed uptime. This allows session IDs to remain meaningful across reboots.

**Writes**: a setter puts the value in memory and answers; the write to `/lfs/settings/run` follows 100 ms later (`CONFIG_SAVE_DELAY`) on the system workqueue, one dirty bit per key in `config_dirty` and one for the clock — so the reply never waits for the external flash (about 1 s per append, about 5 s when the file is compacted). `config_flush()` writes what is still pending and runs before a reboot and before ship mode; `config_save()` writes every key and drops what is pending.

<figure>
  <img src="../../assets/diagrams/settings-persistence.svg" alt="A setter stores the value in memory and the reply goes out at once; 100 ms later the system work queue writes the last value of each changed key, one line appended to the settings file on the external flash; about once in forty saves the whole file is rewritten">
  <figcaption>The reply does not wait for the flash: the value is kept in memory and written in the background.</figcaption>
</figure>

**Factory Reset**: Resets the 8 `config/*` keys to Kconfig defaults. `time/unix_timestamp` and `sn/value` are **not** touched.

## BLE Module (ble.c, transport_ble.c)

**Purpose**: BLE GATT service with AT command protocol.

**Service UUID**: Nordic UART Service (NUS) compatible.

**Characteristics:**
- Command Receive: Write (AT commands from client)
- Response Send: Notify (JSON responses)
- File Data: Notify (binary file transfer data)
- Audio Visualization: Notify (packed energy level data)

**Pairing**: BLE SMP with bonding, 1 max paired device, encrypted connection.

**Advertising & Connection Parameters**: Fast advertising for a short window after
boot/connect-drop, then drops to **slow advertising** — the code uses
`BT_GAP_ADV_FAST_INT_MIN_2`/`MAX_2` (100–150 ms), including for un-bonded
devices, to minimise idle current. (A 1–2 s interval was tried and rejected
because phones connected unreliably; the older "~1 s" note was stale.) While no
peer is connected advertising is re-checked every 5 s (`adv_work`,
`ADV_ENSURE_PERIOD`): Zephyr stops legacy advertising on a connection attempt
that was never established and does not restart it. Once
connected, the link requests a tight interval (15–30, i.e. 18.75–37.5 ms) with a
supervision timeout of 1600 units (16 s); parameter-update requests from the central
are accepted (clamped) rather than
rejected, so iOS/Android centrals settle quickly and the link stays stable.
For as long as a Wi-Fi session is up the link runs on a relaxed timing instead
(60–90 units, 16 s; `ble_set_wifi_busy()`), and a Wi-Fi start waits up to 7 s for
that timing to be in effect before the nRF7002 is powered; `wifi_off()` restores
the default. The parameters the device reports at connect time
(`CONFIG_BT_PERIPHERAL_PREF_*`) are 15–30 units with a 16 s timeout — with
Zephyr's default timeout of 42 the host itself asked for 420 ms.

## BLE Event Notifications

**Purpose**: Push real-time state and status events to the connected BLE client via the Response characteristic (notify).

Event notifications are JSON objects sent over the BLE GATT Response characteristic whenever the device state changes or a significant event occurs. The mobile app can subscribe to these notifications to update its UI without polling.

**Event Types:**

| Event | Format | Trigger |
|-------|--------|---------|
| State change | `{"event":"state","state":"RECORDING","session":"..."}` | Recording start/stop/pause/resume |
| State change (with duration) | `{"event":"state","state":"IDLE","session":"...","duration":120}` | Recording stop (includes duration in seconds) |
| Bookmark added | `{"event":"mark","session":"...","mark_count":3}` | Bookmark added during recording |
| BLE status | `{"event":"ble","status":"connected"}` / `"disconnected"` | BLE connection change |
| Wi-Fi status | `{"event":"wifi","status":"on"}` / `"off"` | Wi-Fi AP enabled/disabled |
| USB status | `{"event":"usb","status":"on"}` / `"off"` | USB CDC enabled/disabled |

**Implementation**: Events are dispatched immediately from the event processing context (not deferred). `ble_notify_state_change()` handles state transitions, `ble_notify_event()` handles status events (BLE/Wi-Fi/USB). Both use the same GATT notify mechanism on the Response characteristic.

## Battery Monitor (battery.c)

**Purpose**: Battery monitoring via NPM1300 PMIC with nRF Fuel Gauge.

**Fuel Gauge**: Uses `CONFIG_NRF_FUEL_GAUGE=y` with `CONFIG_NRF_FUEL_GAUGE_VARIANT_SECONDARY_CELL=y` and the profiled `clip_25C` 240 mAh cell model for State of Charge (SoC) estimation. The current profile is a **single-temperature 25°C** model (`temps={25}`); temperature interpolation outside 25°C is not represented, so wide-temperature accuracy would require re-profiling at 5/25/45°C. The opaque gauge state is saved in LittleFS and explicitly loaded at boot, so SoC remains continuous across restart rather than being re-estimated from the recovered cell voltage. The saved state is tagged with a CRC of the battery model; it is discarded automatically after a model or state-format update.

**Displayed %**: a *directionally rate-limited* view of the fuel gauge's integer
SoC — the displayed value moves at most `CONFIG_CLIP_BATTERY_DISPLAY_MAX_STEP`
(default 3 percentage points) per 60 s, so a normal charge/discharge tracks
with zero lag while a spurious jump is clamped. The limit is per time, not per
call: the extra polls that a UI refresh or a USB event triggers do not step
the display faster. Right after USB power appears the display holds for a
moment instead of following the charging-voltage jump, and when the charger
reports complete it goes to 100 % at once. The displayed value is persisted
across reboot (seeded on boot), and setting the Kconfig step to 0 restores
the raw gauge value.

**Low-SoC recovery / raw reporting**: `AT+BATT` returns `battery` (displayed,
smoothed) and `soc_raw` (un-smoothed gauge). While discharging, the display
normally only re-anchors upward when the gauge is ≥20 points higher; below 20%
that rule would latch a 0% display while the gauge still reads 1–19%, so the
low-display path now tracks upward at the normal 3%/poll step. The boot-time
stale-state heal uses a 5-point voltage gap for persisted seeds ≤5% (instead of
20), so an OTA/reboot cannot resume a phantom-drained 0%. The idle current fed
to the gauge defaults to **350µA** (`CONFIG_CLIP_BATTERY_IDLE_CURRENT_UA`,
measured at 3.7V); the previous 400µA over-counted by 50µA and drained
the gauge to 0% while the cell still held charge.

**Reporting**: Battery level (0-100%), charging status reported via AT+GSTAT and displayed on OLED status bar. A low-battery warning (15% or below, discharging) shows a UI event. Automatic power-off is **voltage-based**: at/below `CONFIG_CLIP_BATTERY_SHUTDOWN_MV` (default 3.1V) continuously for `CONFIG_CLIP_BATTERY_SHUTDOWN_CONFIRM_MS` (default 2 minutes), with valid sensor readings and no charging/VBUS; any reading above the floor resets the confirmation. It calls the normal graceful shutdown chain (stop recording, close files, cancel transfer, save fuel-gauge/time, ship mode). The displayed/raw SoC is never used to trigger shutdown; manual `AT+POWEROFF` / button still works.

**Charge Termination**: 4.25V (raised from 4.20V) so the fuel gauge reaches ~100% instead of settling at ~99%. The cell (240/HSZ 362123) is 4.20V-rated; 4.25V is a mild overcharge (reduced cycle life, accepted for accurate 100%).

**Deep-Discharge Recovery**: `vbatlow-charge-enable` in the DTS allows the charger to activate even when the cell is below the VBATLOW threshold (~2.4V), e.g. after the protection IC trips. The NPM1300 then trickle-charges (10% ICHG) until the cell recovers. No software watchdog is needed — the PMIC handles it in hardware.

**Charger error latch** (`CONFIG_CLIP_CHARGE_ERROR_RECOVERY`, default y): a latched `BCHGERRREASON` stops the charger until VBUS is cycled or the error-clear task is written — the driver's init only sets the charger enable, so the latch survives an MCU reboot. Of the error bits only the two safety timers are documented triggers (PS 6.2.7): a cell that did not cross the trickle threshold in 10 min, a charge that did not terminate in 7 h. The poll releases exactly those, and only when no other bit is set, no charge phase is running (stale bits), the battery is not full and the thermal gate has not switched the charger off: it writes the charging current, which the driver maps to `TASKCLEARCHGERR` + `BCHGENSET`. Bounded to 3 attempts per VBUS session, 30 s apart, so a cell that trips the timer again and again is not restarted forever; the attempt count resets when VBUS goes away (a replug also clears the latch in hardware). Sensor error bits (NTC, VBAT) have no documented trigger and are left latched for `AT+BATT` (`chg_error`, `err_boot`) to show. No bench reproduction of a latched timer error exists — the path is compiled in, not observed on hardware.


## Button Handler (button.c)

**Purpose**: Translate button hardware events into device events.

**Driver**: Custom GPIO input driver (`CONFIG_GPIO_BUTTON`) with own thread (stack 512, priority 5).

**Button Events and Actions:**

| Event | State | Action |
|-------|-------|--------|
| Single click | RECORDING / PAUSED | `CLIP_EVENT_MARK` (bookmark) |
| Single click | IDLE / ERROR / WIFI_SYNC | `CLIP_EVENT_STATUS_SHOW` |
| Double-click | RECORDING / PAUSED | `CLIP_EVENT_PAUSE` / `CLIP_EVENT_RESUME` |
| Long press | RECORDING | `CLIP_EVENT_STOP` |
| Long press + release | IDLE | `CLIP_EVENT_START` — an SD recording; the button never starts an RTC stream |
| Long press level 1 (about 3 s), not on USB power | Any | `CLIP_EVENT_POWER_OFF_SHOW` |
| Release (after power-off show) | Any | `clip_request_shutdown()` — a dedicated shutdown thread that bypasses the event queue |

**Power-Off Sequence**: Two-step shutdown. Hold button shows power-off confirmation screen. Release triggers PMIC ship mode via `regulator_parent_ship_mode()`.

## Display Controller (display.c)

**Purpose**: Event-driven CH1115 OLED display with UI state machine.

**Specifications:**
- Controller: CH1115
- Resolution: 88x48 pixels
- Interface: I2C
- Address: 0x3c
- Icons: 24x24 pixel XBM format
- Font: 8x16 pixel

**UI States:**
```c
enum ui_state {
    UI_STATE_OFF,              // Display off
    UI_STATE_PAIRING_GUIDE,    // BLE not bonded
    UI_STATE_STATUS_BAR,       // Battery, connection, mode
    UI_STATE_REC_WAVE,         // Recording: bars following the voice (first 10 s)
    UI_STATE_REC_DOT,          // Recording: one still dot
    UI_STATE_MARKING,          // Bookmark flash
    UI_STATE_PAUSED,           // Paused recording
    UI_STATE_POWER_OFF,        // Power-off confirmation
    UI_STATE_USB_CONNECTED,    // USB plugged in
    UI_STATE_OTA,              // OTA in progress
    UI_STATE_OTA_PROGRESS,     // OTA with progress bar
    UI_STATE_ERROR,            // Prompt: what happened, and why
    UI_STATE_LOW_BATTERY,      // Low battery (<=15%, discharging) fullscreen
    UI_STATE_WIFI_BLOCKED,     // WiFi active, cannot record
    UI_STATE_USB_BLOCKED,      // USB MSC active, cannot record
};
```

**Animations:**
- Recording: for the first 10 seconds a row of fourteen rounded bars in fixed
  positions that stretch and shrink with the log-scaled microphone level
  (`audio_get_energy_fine()`), each at its own phase — 2 px dashes in
  silence, up to 45 px tall at the loudest; then one still dot for the rest
  of the recording — the display thread sleeps and nothing is redrawn (an
  elapsed time beside the dot, updated every second, was tried and withdrawn
  for power). Paused: the pause bars beside the elapsed time in 8x16 digits,
  read from the encoded frames (`audio_recording_elapsed_sec()`) and drawn
  once. The same screens in `normal` and `enhanced` (the modes differ in the
  audio pipeline, not on the display)
- Prompts: the exclamation mark above two lines, the outcome and the
  reason —
  `display_post_error(headline, reason)` plays the alert vibration as well,
  so a recording that did not start is felt; `display_post_notice()` is the
  same screen without it (what the phone asked for, and the shutdown, which
  buzzes on its own). Five seconds, three over a running recording. The
  texts: *Cannot Record* / *Battery Low*, *WiFi Is On*, *USB Drive On*,
  *SD Card Error*, *Storage Full*, *Try Again*; *Rec Stopped* / *Storage
  Full*; *WiFi Error* / *Battery Low* or *Try Again*; *Powering Off* /
  *Battery Empty*. The power-off screen is the power symbol and *Power Off*
- Bookmark: flash animation
- Status: auto-timeout after 10 seconds (`CONFIG_CLIP_DISPLAY_STATUS_TIMEOUT_MS`, default 10000);
  3 seconds when a paired phone/computer connects or Wi-Fi comes up while the
  screen is off (`g_brief_show`). A transfer never wakes the screen — only a
  status bar that is already up picks up its icon
- Low battery: fullscreen warning when battery falls to 15% or below (one-shot until recharged)

**Status Bar Icons** (24x24 XBM, priority order on the right):
1. Wi-Fi active (live `wifi_ap_is_running()` / `wifi_is_sta_mode()`): **STA** uses the standard 3-arc Wi-Fi fan (`ICON_WIFI_CONNECTED`); **AP** uses the concentric hotspot rings (`ICON_WIFI_AP`)
2. Active BLE file transfer (`ICON_ARROW`)
3. Unsynced recordings on SD (`ICON_DISCONNECT_NOT_TRANSFORM`)
4. BLE connected (`ICON_ARROW`)
5. Charging (`ICON_WIRED_TRANSFER`)

Left side: battery level icon (0–100% fill + charging bolt) and 8x16 percentage.

**Brightness**: Configurable via `CONFIG_KEY_BRIGHTNESS` (0-255).

## Haptic Motor (haptic.c)

**Purpose**: Haptic feedback via PMIC GPIO.

**Hardware**: nRF5340 P1.06 -> NPM1300 GPIO1 -> BUCK1 (MOTOR_3V3) enable.

**Kconfig**: `CONFIG_CLIP_HAPTIC_MOTOR_ENABLED=n` (disabled by default).

**Patterns:**

| Pattern | Description | Duration |
|---------|-------------|----------|
| HAPTIC_SHORT | Single tap | 100ms |
| HAPTIC_DOUBLE | Double tap | 100ms on, 100ms off, 100ms on |
| HAPTIC_LONG | Long pulse | 500ms |
| HAPTIC_ALERT | Alert sequence | 150ms x2 + 400ms |

**Usage**: a stop HAPTIC_DOUBLE; a pause, a resume and a bookmark HAPTIC_SHORT (a pause only after the microphones are off, so the motor is not recorded); the one-second mark while the button is held for a start HAPTIC_SHORT (button.c). Every error prompt (`display_post_error()`) plays HAPTIC_ALERT — a start refused by the battery, the card or a full storage, and a recording stopped by a write error. The power-off confirmation buzz plays on the haptic thread while the device shuts down.
