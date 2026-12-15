# reSpeaker Clip - System Architecture

## 1. Architecture Overview

### 1.1 System Context

The reSpeaker Clip is an embedded audio recording device built on Zephyr RTOS, running on the Nordic nRF5340 dual-core microcontroller. It provides high-quality audio capture with BLE and WiFi synchronization to mobile devices.

**External Actors:**
- **End User**: Interacts via button and CH1115 OLED display
- **Mobile App**: Interacts via BLE GATT or WiFi UDP
- **SD Card**: Stores audio recordings (FAT32)
- **Charging Source**: Powers device via USB-C

**System Boundaries:**
- Hardware: nRF5340, NPM1300 PMIC, PDM microphones, SD card, nRF7002 WiFi
- Firmware: Zephyr RTOS v4.3 (NCS v3.3.0) + custom application
- Protocols: BLE AT command protocol, CLIP UDP transfer protocol

### 1.2 Architectural Drivers

**Primary Drivers:**
1. **Memory Constraints**: 440 KB of SRAM and 936 KB of flash for the application image, both nearly full
2. **Real-Time Audio**: Must process audio with < 20ms per-frame budget
3. **Power Efficiency**: CPU boost system (128MHz recording / 64MHz idle)
4. **Dual Transport**: BLE for always-available control, WiFi UDP for fast file transfer
5. **UI Simplicity**: Single button, 88x48 OLED display, haptic motor

**Quality Attributes:**
- Performance: Event-driven architecture, reference-counted CPU frequency scaling
- Reliability: File-level retransmit with per-file CRC32, DMIC timeout recovery
- Maintainability: Table-driven state machine, transport abstraction layer
- Power Efficiency: WiFi manual start/stop, microphone power gating, PMIC ship mode

### 1.3 Design Principles

1. **Event-Driven Main Loop**: All state transitions and side effects processed in the main thread via `k_msgq` event queue and `k_sem` notification (WiFi on/off side effects are queued to a dedicated worker thread — see §5)
2. **Table-Driven State Machine**: State transitions defined in a static lookup table (`transition_table[][]`) with transition actions in a single `switch` statement
3. **Transport Abstraction**: BLE and UDP backends implement a common `transport_ops` interface
4. **CPU Boost (Reference Counted)**: 128MHz during recording, 64MHz idle; `clip_cpu_boost_acquire()` / `clip_cpu_boost_release()` via `atomic_t` counter
5. **Kconfig Per-Mode Parameters**: Bitrate and complexity are compile-time per-mode constants, not runtime configurable
6. **Graceful Degradation**: Optional subsystems (storage, WiFi, display, button) fail softly; init continues

## 2. High-Level Architecture

<figure>
  <img src="../assets/diagrams/firmware-layers.svg" alt="Five layers: application, service, processing, drivers, Zephyr and NCS, each with its modules">
  <figcaption>The five layers and what lives in each.</figcaption>
</figure>


### 2.1 Layered Architecture

```
+---------------------------------------------------------+
|                   Application Layer                      |
|  +-------------+  +-------------+  +-----------------+  |
|  | Event       |  | AT Server   |  | Button          |  |
|  | Dispatcher  |  | (36 cmds)   |  | Handler         |  |
|  +-------------+  +-------------+  +-----------------+  |
+---------------------------------------------------------+
|                    Service Layer                         |
|  +-------------+  +-------------+  +-----------------+  |
|  | Transport   |  | Transfer    |  | Config          |  |
|  | (BLE/UDP/   |  | Manager     |  | (Settings/NVS)  |  |
|  |  USB)       |  |             |  |                 |  |
|  +-------------+  +-------------+  +-----------------+  |
+---------------------------------------------------------+
|                  Processing Layer                        |
|  +-------------+  +-------------+  +-----------------+  |
|  | Audio       |  | SpeexDSP    |  | Opus            |  |
|  | Capture     |  | (NS + DR)   |  | Encoder         |  |
|  +-------------+  +-------------+  +-----------------+  |
+---------------------------------------------------------+
|             Hardware Abstraction Layer                   |
|  +-------+  +-------+  +-------+  +------+  +--------+ |
|  | PDM   |  | SD    |  | BLE   |  | WiFi |  | PMIC   | |
|  | DMIC  |  | FAT32 |  | Stack |  | nRF  |  | NPM1300| |
|  +-------+  +-------+  +-------+  +------+  +--------+ |
+---------------------------------------------------------+
|                 Zephyr RTOS Kernel                       |
|  k_msgq | k_sem | k_mutex | k_thread | k_mem_slab      |
+---------------------------------------------------------+
```

### 2.2 Component Diagram

```
+----------------------------------------------------------+
|                      Mobile App                          |
+------------------------+---------------------------------+
                         | BLE (GATT) / WiFi (UDP)
+------------------------v---------------------------------+
|               reSpeaker Clip Device                      |
|                                                         |
|  +---------------------------------------------------+ |
|  |               User Interface                      | |
|  |  +----------+  +----------+  +------------------+  | |
|  |  | Button   |  | Display  |  | Haptic Motor     |  | |
|  |  | (input   |  | (CH1115  |  | (PMIC GPIO,      |  | |
|  |  |  driver) |  |  OLED)   |  |  optional)       |  | |
|  |  +----+-----+  +----+-----+  +------------------+  | |
|  +-------|-------------|-------------------------------+ |
|          |             |                                 |
|  +-------v-------------v-------------------------------+ |
|  |              Event Dispatcher                      | |
|  |  Table-driven state machine in main thread         | |
|  |  States: UNINITIALIZED, IDLE, RECORDING,           | |
|  |          TRANSMITTING, WIFI_SYNC, PAUSED, ERROR, OTA | |
|  +-------|-------------------------------------------+ |
|          |                                               |
|  +-------v-------+  +----------------+  +-------------+  |
|  | AT Server     |  | Transport      |  | Transfer    |  |
|  | (dedicated    |  | Abstraction    |  | Manager     |  |
|  |  thread)      |  | Layer          |  | (dedicated  |  |
|  | 36 commands   |  | BLE/UDP/USB    |  |  thread)    |  |
|  +---------------+  +----------------+  +-------------+  |
|                                                         |
|  +---------------------------------------------------+ |
|  |              Audio Pipeline                         | |
|  |  PDM DMIC -> SpeexDSP (merge+NS+DR) -> Opus       | |
|  |  (dedicated thread, 32KB stack)                   | |
|  +---------------------------------------------------+ |
|                                                         |
|  +---------------------------------------------------+ |
|  |  Config (Zephyr Settings on LittleFS)              | |
|  |  Storage (FAT32 on SD card)                        | |
|  |  WiFi AP (nRF7002, 5GHz ch36)                      | |
|  |  UDP Server (port 8089, dedicated thread)          | |
|  +---------------------------------------------------+ |
|                                                         |
|  +---------------------------------------------------+ |
|  |               Hardware HAL                          | |
|  +---------------------------------------------------+ |
+----------------------------------------------------------+
```

### 2.3 Technology Stack

| Layer | Technology | Version |
|-------|-----------|---------|
| RTOS | Zephyr | 4.3 (NCS v3.3.0) |
| MCU | Nordic nRF5340 | Dual-core (App + Net) |
| Audio Codec | Opus | Embedded build |
| Audio DSP | SpeexDSP | Custom (noise suppress + dereverb) |
| WiFi | nRF7002 | AP mode (5GHz) |
| Display | CH1115 | I2C, 88x48 |
| PMIC | NPM1300 | I2C, battery + regulators |
| Build System | CMake / West | LTO + -Oz |
| Language | C | C11 |

## 3. Module Decomposition

### 3.1 Main Application (main.c)

**Purpose**: Application initialization and event loop.

The main thread runs a blocking event loop using `k_msgq` for events and `k_sem` for wake-up notification. All state transitions and side effects (audio start/stop, haptic, display) are handled in this thread. WiFi on/off is the exception: the blocking bring-up/teardown runs on the dedicated WiFi worker thread — the dispatcher only queues the request (`wifi_request_async`) and commits the state transition immediately, so buttons/UI stay responsive during the multi-second nRF70 bring-up.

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
12. WiFi module (does NOT start AP; only initializes SSID)
13. WiFi UDP server (creates UDP thread)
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

### 3.2 Event Dispatcher (clip_event.c)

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

### 3.3 AT Server (at_server.c, at_commands.c)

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
| WIFI | SET, QUERY, EXEC | Start/stop WiFi AP, query status |
| WIFICFG | SET, QUERY | Set/get WiFi AP channel + regulatory domain at runtime |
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

### 3.4 Transport Abstraction Layer (transport.h, transport.c)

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

### 3.5 Audio Pipeline (audio.c)

**Purpose**: PDM microphone capture, DSP processing, Opus encoding, and storage writing.

**Audio Thread** (priority 0, stack 32768): The audio thread waits on the `audio_start_q` message queue when idle. When recording, it reads DMIC blocks, processes PCM, encodes Opus, writes to storage, and manages segment files.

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

### 3.6 Storage (storage.c)

<figure>
  <img src="../assets/diagrams/storage-layout.svg" alt="The microSD card with REC and LOG; the SPI flash with the two update slots and LittleFS">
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

**Storage-Full Protection**: usage is tracked via `fs_statvfs`.
`storage_is_full()` returns true when SD usage reaches
`CONFIG_CLIP_STORAGE_FULL_PERCENT` (default 95%). On full, recording is refused
and *Cannot Record* / *Storage Full* is shown on the OLED; a write error
while recording stops it with *Rec Stopped* / *Storage Full*. A BLE event is
posted in both cases.

**SD Card Log Persistence**: Logs persist to the SD card for field debugging.
- Enabled by `CONFIG_LOG_BACKEND_FS=y`
- Log directory: `/SD:/LOG/`
- Log files: `log.000001` ... (prefix `log.`, 128KB per file, up to 20 files,
  circular overwrite)
- Backend level is runtime-controlled by `AT+LOG=off|info` (see §3.3).
  `AT+LOG=debug` is **debug-image only**: production is compiled with
  `LOG_MAX_LEVEL=INF`, so DBG records do not exist and the command is rejected.
- Boot default follows the build: `CLIP_LOG_FS_DEFAULT_ON` tracks
  `LOG_BACKEND_UART` (debug image → INF on; production image → off). While the
  backend is active the SD stays mounted (higher idle current); `off` lets it
  idle power-gate.

### 3.7 Transfer (transfer.c)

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

### 3.8 WiFi Module (wifi.c)

**Purpose**: WiFi AP mode control for nRF7002.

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

**Manual Start**: WiFi radio is NOT started at boot (`CONFIG_NRF_WIFI_IF_AUTO_START=n`). `wifi_on()` brings up the interface and starts the AP; `wifi_off()` stops AP and powers off radio. Both run on the dedicated WiFi worker thread (queued via `wifi_request_async()` from the event dispatcher; AT+WIFI blocks on `wifi_wait_ops_done()` from the AT thread to keep its "ok:true ⇒ AP is up" response timing). This saves ~30mA when WiFi is not in use.

**Low-battery start guard**: starting the AP is refused while discharging below `CONFIG_CLIP_WIFI_MIN_BATTERY_PERCENT` (default 15%) or `CONFIG_CLIP_WIFI_MIN_BATTERY_MV` (default 3500 mV); charging or VBUS bypasses both (external power feeds the system). `AT+WIFI=on` returns `{"ok":false,"msg":"Battery too low, charge first"}`; the `CLIP_EVENT_WIFI_ON` transition enforces the same guard for non-AT callers. An AP that is already running is left alone.

**Wi-Fi Auto-Off**: one idle rule for both modes (`wifi_activity_touch()`, `wifi_idle_work`): on battery the Wi-Fi switches itself off `CONFIG_CLIP_WIFI_IDLE_TIMEOUT_S` (300 s) after the last thing that used it — every datagram received over UDP, every data frame sent in a transfer, a client joining or leaving the access point. It no longer matters whether a station is associated. While VBUS is present it stays up; below the Wi-Fi battery floor an open session closes after 30 s without a transfer (`wifi_battery_changed()`, called from the battery poll, looks again at once). It replaced an AP-only 3-minute timer that a connected client cancelled for good.

**BLE/WiFi Coexistence**: `CONFIG_NRF70_SR_COEX=y` with PTA configuration for 5GHz band.

### 3.8a USB CDC Security (usb_cdc.c)

**Purpose**: USB CDC serial interface with security controls for production use.

**Default State**: USB CDC is **disabled** at boot. This prevents unauthorized serial console access in the field.

**Control**: The `AT+USB` command enables/disables USB CDC:
- `AT+USB=on`: Enable USB CDC, serial console becomes available
- `AT+USB=off`: Disable USB CDC
- `AT+USB?`: Query current USB CDC status (returns `{"status":"on"}` or `{"status":"off"}`)

**Auto-Off**: USB CDC automatically disables when the USB cable is physically disconnected. This prevents the interface from remaining enabled after debugging sessions.

**Security Rationale**: In production, the USB CDC console exposes AT commands and log output. By defaulting to disabled and requiring explicit BLE-enabled activation, the attack surface is reduced for end-user deployments.

### 3.9 WiFi UDP Server (wifi_udp.c)

**Purpose**: Receive AT commands and ACK frames from WiFi clients.

**UDP Thread** (priority 5, stack 2048 in prj.conf): Listens on port 8089, dispatches incoming packets.

**Protocol** (CLIP UDP Transfer Protocol, see [UDP File Transfer](../protocol/udp.md)):
- Device sends: DATA, FILE_START, FILE_END, TRANSFER_DONE, AT_RESP
- Device receives: FILE_ACK, HEARTBEAT, AT commands (plain text)

**Heartbeat**: The **client** sends HEARTBEAT (about every 200 ms during a
transfer). The device only uses it to refresh activity / the 30 s connection
timeout; the device never sends a heartbeat itself.

### 3.10 Configuration (config.c)

**Purpose**: Persistent configuration via Zephyr Settings subsystem on LittleFS.

**Storage Backend**: LittleFS mounted at `/lfs`, settings stored at `/lfs/settings/run`.

**Settings Keys (13 config keys + time + SN):**

| Key | Settings Path | Type | Default | Description |
|-----|--------------|------|---------|-------------|
| CONFIG_KEY_MODE (0x03) | config/mode | uint8_t | 0 (normal) | Recording preset |
| CONFIG_KEY_NOISE (0x04) | config/noise_suppress | uint8_t | 12 | Noise suppression (dB) |
| CONFIG_KEY_DEREVERB (0x09) | config/dereverb_enabled | bool | true | Dereverberation |
| CONFIG_KEY_BRIGHTNESS (0x0A) | config/oled_brightness | uint8_t | 32 | OLED brightness |
| CONFIG_KEY_WIFI_PASSWORD | config/wifi_password | char[9] | generated | WiFi AP password |
| CONFIG_KEY_DEVICE_NAME | config/device_name | char[257] | "" | User-defined name |
| CONFIG_KEY_WIFI_CHANNEL | config/wifi_channel | uint8_t | 36 | WiFi AP channel |
| CONFIG_KEY_WIFI_REG_DOMAIN | config/wifi_reg_domain | char[3] | "US" | WiFi regulatory domain |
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

**Factory Reset**: Resets the 8 `config/*` keys to Kconfig defaults. `time/unix_timestamp` and `sn/value` are **not** touched.

### 3.11 BLE Module (ble.c, transport_ble.c)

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
For as long as a WiFi session is up the link runs on a relaxed timing instead
(60–90 units, 16 s; `ble_set_wifi_busy()`), and a WiFi start waits up to 7 s for
that timing to be in effect before the nRF7002 is powered; `wifi_off()` restores
the default. The parameters the device reports at connect time
(`CONFIG_BT_PERIPHERAL_PREF_*`) are 15–30 units with a 16 s timeout — with
Zephyr's default timeout of 42 the host itself asked for 420 ms.

### 3.11a BLE Event Notifications

**Purpose**: Push real-time state and status events to the connected BLE client via the Response characteristic (notify).

Event notifications are JSON objects sent over the BLE GATT Response characteristic whenever the device state changes or a significant event occurs. The mobile app can subscribe to these notifications to update its UI without polling.

**Event Types:**

| Event | Format | Trigger |
|-------|--------|---------|
| State change | `{"event":"state","state":"RECORDING","session":"..."}` | Recording start/stop/pause/resume |
| State change (with duration) | `{"event":"state","state":"IDLE","session":"...","duration":120}` | Recording stop (includes duration in seconds) |
| Bookmark added | `{"event":"mark","session":"...","mark_count":3}` | Bookmark added during recording |
| BLE status | `{"event":"ble","status":"connected"}` / `"disconnected"` | BLE connection change |
| WiFi status | `{"event":"wifi","status":"on"}` / `"off"` | WiFi AP enabled/disabled |
| USB status | `{"event":"usb","status":"on"}` / `"off"` | USB CDC enabled/disabled |

**Implementation**: Events are dispatched immediately from the event processing context (not deferred). `ble_notify_state_change()` handles state transitions, `ble_notify_event()` handles status events (BLE/WiFi/USB). Both use the same GATT notify mechanism on the Response characteristic.

### 3.12 Battery Monitor (battery.c)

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


### 3.13 Button Handler (button.c)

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

### 3.14 Display Controller (display.c)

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

### 3.15 Haptic Motor (haptic.c)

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

## 4. Data Flow Architecture

<figure>
  <img src="../assets/diagrams/audio-pipeline.svg" alt="Audio pipeline: PDM microphones, merge, high-pass, AGC, limiter, optional noise suppression and dereverberation, Opus, then SD card or live stream">
  <figcaption>The audio path, one 20 ms frame at a time.</figcaption>
</figure>


### 4.1 Audio Recording Flow

```
PDM DMIC (16kHz, 2ch PDM input; recorded as mono)
    |
    v  (DMA, memory slab buffers)
Audio Thread: dmic_read() -> buffer (1280 bytes)
    |
    v
process_pcm_frame():
    both presets: delay-aligned L+R merge -> high-pass -> integer AGC
    normal:   SpeexDSP bypassed
    enhanced: + SpeexDSP noise suppression + dereverb
    |
    v
Opus Encoder (20ms frame, 320 samples)
    |
    v
storage_write_frame():
    [2-byte length][Opus packet] -> write buffer -> SD card
    |
    v
Segment file check:
    If frames_in_file >= segment_duration -> close file, open new segment
```

### 4.2 Command Processing Flow

```
Mobile App
    |
    +--[BLE]--> ble_write_cb() --> at_server_submit_cmd(data, len, TRANSPORT_TYPE_BLE)
    |                                       |
    |                                       v  (k_msgq_put)
    |                              AT Server Thread
    |                              parse_command() -> lookup handler -> execute
    |                                       |
    |                                       v
    |                              Response via transport_send_to()
    |
    +--[UDP]--> wifi_udp handle_packet() --> at_server_submit_cmd(data, len, TRANSPORT_TYPE_UDP)
                                            |
                                            v  (k_msgq_put)
                                           AT Server Thread
                                           parse_command() -> lookup handler -> execute
                                            |
                                            v
                                           transport_udp_send_response()
```

### 4.3 File Transfer Flow (UDP)

```
AT+DOWNLOAD=session_id
    |
    v
transfer_start() --> transfer thread triggered (semaphore)
    |
    v
For each file in session:
    send_file_start() --> [FILE_START frame]
    For each 4KB chunk:
        send_file_data() --> [DATA frames with seq numbers]
        Wait for ACK
        If NACK: retransmit file (up to 10 retries)
    send_file_end() --> [FILE_END frame]
    |
    v
send_transfer_done() --> [TRANSFER_DONE frame]
```

### 4.4 Button Event Flow

```
GPIO interrupt (P1.15, active-low)
    |
    v
Input driver (own thread, priority 5)
    |
    v
button_event_callback():
    Map action to clip_event
    clip_post_event() --> k_msgq_put + k_sem_give
    |
    v
Main thread: clip_event_process()
    Lookup transition_table[current_state][event]
    execute_transition():
        audio_start/stop_recording()
        haptic_play_pattern()
        display_post_event()
```

## 5. Thread Architecture

<figure>
  <img src="../assets/diagrams/threads.svg" alt="Thread map around the main event loop: button driver and AT server post events; audio, transfer, UDP, RTC stream, Wi-Fi worker, display and shutdown threads with their priorities">
  <figcaption>The threads and what they exchange.</figcaption>
</figure>


### 5.1 Thread Overview

*Effective values — `applications/clip/prj.conf` overrides several Kconfig defaults (noted below).*

| Thread | Priority | Stack Size | High-water mark | Purpose |
|--------|----------|------------|-----------------|---------|
| Main (event loop) | 0 | 6144 (CONFIG_MAIN_STACK_SIZE) | 3200 | Event processing, state transitions |
| WiFi worker | 5 | 6144 (wifi.c `K_THREAD_DEFINE`) | 4072 | Blocking AP bring-up/teardown and router join (queued from dispatcher) |
| Audio recording | 0 | 32768 (CONFIG_CLIP_AUDIO_STACK_SIZE) | 26432 | DMIC read, DSP, Opus encode, storage write |
| AT Server | 7 | 6144 (CONFIG_CLIP_AT_SERVER_STACK_SIZE, prj.conf; Kconfig default 4096) | 4736 | AT command parsing and dispatch |
| Transfer | 5 | 4096 (CONFIG_CLIP_TRANSFER_STACK_SIZE, prj.conf; Kconfig default 16384) | 2944 | File transfer (read + send chunks) |
| UDP Server | 5 | 2048 (CONFIG_CLIP_UDP_THREAD_STACK_SIZE, prj.conf; Kconfig default 4096) | 416 | WiFi UDP packet handling |
| Input driver | 5 | 512 (CONFIG_INPUT_GPIO_BUTTON_THREAD_STACK_SIZE) | 144 | Button debounce and event detection |
| Display UI | 6 | 2048 (`K_THREAD_DEFINE` in display.c) | 488 | Status bar and animations |
| RTC stream | 4 | 2048 (CONFIG_CLIP_RTC_STACK_SIZE) | — | Live Opus frames to BLE |
| Shutdown | 1 | 4096 (static, clip_event.c) | — | Power-off sequence outside the event queue |
| Shutdown failsafe | 1 | 2048 (static, clip_event.c) | 104 | Cuts power if the shutdown hangs |
| Haptic | 4 | 1024 (haptic.c, only with the motor enabled) | 152 | Vibration patterns |
| Logging | K_LOWEST_APPLICATION_THREAD_PRIO | 3072 (CONFIG_LOG_PROCESS_THREAD_STACK_SIZE, prj.conf; Zephyr default 2048) | 1656 | Formats the records and runs the backends, the SD card's FAT writes included |
| System work queue | -1 | 3072 (CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE, prj.conf; Zephyr default 4096) | 1336 | Settings saves, the fuel-gauge state, the SD idle power-off |
| BLE stack | - | 4096 (CONFIG_BT_RX_STACK_SIZE) | 1568 | Zephyr BLE internal |
| WPA supplicant / hostapd | - | 10240 (CONFIG_WIFI_NM_WPA_SUPPLICANT_THREAD_STACK_SIZE) | 6888 | WiFi auth |
| Network management | - | 4600 | 3448 | Zephyr net_mgmt events |

The **high-water marks** are what each thread ever used of its stack, in
bytes, measured on the bench (2026-12-11): stacks are pre-filled
(`CONFIG_INIT_STACKS=y`) and read with `k_thread_stack_space_get()` over the
kernel's thread list, on a bench-only image, in these states — idle, a
recording in both modes, a download over BLE, the access point, a router
join, a download over UDP, and a purge of 47 recordings. A dash means the
thread did not run there. `AT+WSTA=diag` reports the audio thread's mark
only (`audio_stack_free`). Before a stack is shrunk, measure the thread in
the state that loads it: the Wi-Fi worker sat on 24 bytes with its old
4096, and the log thread on 392 with the default.

**Priority Rationale:**
- **Audio (0)**: the only hard deadline in the system — one Opus frame every 20 ms
- **Main (0)**: the dispatcher shares the top priority with audio; it only runs transitions
- **Transfer (5)** / **UDP (5)** / **Input (5)** / **Wi-Fi worker (5)**: I/O work
- **AT Server (7)**: the lowest application priority (a lower number is higher in Zephyr), so a slow command never delays audio
- **Shutdown (1)**: above everything but audio and main, so a power-off cannot be starved

### 5.2 Inter-Thread Communication

**Message Queues (k_msgq):**
- `clip_ev_msgq`: Device events (button -> main thread), 8 items
- `at_ctx.msgq`: AT commands (BLE/UDP -> AT server thread), 10 items

**Semaphores (k_sem):**
- `event_notify_sem`: Main loop wake-up (1 slot, binary)
- `audio_start_q`: start/stop requests to the audio thread, four slots, each stamped with a generation counter so a stale request cannot start a "zombie" recording
- `stop_done_sem`: Audio thread stop-completion signal
- `transfer_trigger_sem`: Transfer thread start signal
- `file_closed_sem`: Storage -> transfer coordination

**Mutexes (k_mutex):**
- `audio_state_mutex`: Protects recording_active, is_paused, session_id
- `audio_energy_mutex`: Protects energy level and history

**Atomic Variables (atomic_t):**
- `g_state`: Device state (lock-free read via `atomic_get`)
- `g_boost_refcnt`: CPU boost reference count

**Work Queues (k_work):**
- `reboot_work`: Delayed reboot (allows AT response to be sent first)

## 6. State Machine Design

<figure>
  <img src="../assets/diagrams/state-machine.svg" alt="State machine: UNINITIALIZED boots to IDLE; START to RECORDING; STOP back; PAUSE and RESUME with PAUSED; WIFI_ON and WIFI_OFF between IDLE and WIFI_SYNC only; TRANSMITTING, ERROR and OTA are dashed">
  <figcaption>States and transitions; dashed boxes are in the table but not entered today.</figcaption>
</figure>


### 6.1 Device State Machine

The transitions the application performs, in plain text (the full table,
including the rows it never enters, is in §5 and in the
[Product Requirements](requirements.md#42-state-transition-table)):

```
  UNINITIALIZED --boot--> IDLE

  IDLE --START--> RECORDING --STOP--> IDLE
  RECORDING --PAUSE--> PAUSED --RESUME--> RECORDING
  PAUSED --STOP--> IDLE

  IDLE --WIFI_ON--> WIFI_SYNC --WIFI_OFF--> IDLE
  WIFI_SYNC --START(rtc)--> RECORDING --STOP--> WIFI_SYNC
  RECORDING(udp-rtc) --WIFI_OFF--> IDLE

  (MARK, STATUS_SHOW, USB and the power-off screen events keep the state)
```

**Valid Transitions:**

| From | To | Trigger | Side Effects |
|------|-----|---------|-------------|
| IDLE | RECORDING | START | audio_start, display rec |
| RECORDING | IDLE / WIFI_SYNC | STOP | audio_stop, haptic (two buzzes), display status (returns to WIFI_SYNC if Wi-Fi is still up) |
| RECORDING | PAUSED | PAUSE | audio_pause, haptic, display pause |
| PAUSED | RECORDING | RESUME | audio_resume, haptic, display rec |
| PAUSED | IDLE / WIFI_SYNC | STOP | audio_stop, haptic (two buzzes), display status |
| IDLE | WIFI_SYNC | WIFI_ON | wifi_request_async(on) — worker runs wifi_on() |
| WIFI_SYNC | RECORDING | START (RTC only) | audio_start_rtc (no_dsp), rtc_stream_session_begin, display rec |
| WIFI_SYNC | IDLE | WIFI_OFF | wifi_request_async(off) / pure state commit (see wifi.c) |
| RECORDING (UDP RTC) | IDLE | WIFI_OFF | rtc_stream_stop + audio_stop + wifi_request_async(off) |
| Any | (same) | MARK | audio_add_bookmark, haptic, display mark |
| Any | (same) | STATUS_SHOW | display status |
| Any | (same) | POWER_OFF_SHOW | display power-off screen |
| Any | (same) | power-off release | `clip_request_shutdown()`: stop recording, cancel a transfer, save the gauge state, PMIC ship mode |

**Refused** (`CLIP_EVENT_INVALID`, the state does not change): `WIFI_ON` in
RECORDING or PAUSED; stored `START` (`normal`/`enhanced`) in WIFI_SYNC; `PAUSE`
outside RECORDING; `RESUME` outside PAUSED. During an unattended `AT+UDP=auto,1`
window, holding the physical button preempts the window (cancels any pull,
closes Wi-Fi and then posts `START` once `IDLE`).

### 6.2 Transfer State Machine

Managed independently by the transfer subsystem. Does not affect device state directly.

```
  +--------+  transfer_start()  +---------------+
  |  IDLE  |------------------->| TRANSMITTING  |
  +---+----+                    +---+-----+-----+
      ^                             |       |
      |                             |       | cancel
      |        transfer_cancel()    |       |
      +-----------------------------+       |
      |                                     |
      |        completion                   v
      +------------------------------+  ERROR  |
                                     +--------+
```

## 7. Error Handling Strategy

### 7.1 Error Categories

| Category | Example | Severity | Recovery |
|----------|---------|----------|----------|
| DMIC Timeout | 2 consecutive timeouts | Low | Auto-retrigger DMIC |
| DMIC Read Error | I2S error | Medium | Stop recording |
| Opus Encode Error | opus_encode() < 0 | High | Drop frame, continue |
| SD Card Write Error | fs_write() failure | High | Close file, continue without storage |
| SD Card Init Error | Mount failure | Low | Continue without storage |
| BLE Disconnect | Connection lost | Medium | Transfer pause (BLE) |
| WiFi Init Error | AP start failure | Low | Continue without WiFi |
| Invalid State Transition | Event not allowed | Low | Log warning, return CLIP_EVENT_INVALID |

### 7.2 Graceful Degradation

**Init failures**: Most subsystems (storage, WiFi, display, button, transfer) log a warning and continue if initialization fails. BLE, the transport layer, the BLE transport, audio, AT command registration, the AT server and the event dispatcher abort the boot when they fail.

**Recording with issues**: DMIC timeouts trigger auto-recovery. SD write errors close the current file but recording continues. Opus encode errors drop individual frames.

**Transfer with issues**: File-level retransmit up to 10 retries. Transfer aborts after exhausting retries for a single file.

## 8. Configuration Reference

### 8.1 Build-Time Configuration (Kconfig)

| Option | Default | Description |
|--------|---------|-------------|
| CLIP_NORMAL_BITRATE | 32000 | **Reserved — currently unused** (the encoder always runs MERGE and uses ENHANCED_*) |
| CLIP_NORMAL_COMPLEXITY | 1 | **Reserved — currently unused** (same reason) |
| CLIP_ENHANCED_BITRATE | 32000 | Enhanced preset Opus bitrate (bps); also used by Normal |
| CLIP_ENHANCED_COMPLEXITY | 1 | Enhanced preset Opus complexity (0-10); also used by Normal |
| CLIP_DEFAULT_NOISE | 12 | Default noise suppression (dB) |
| CLIP_DEFAULT_DEREVERB | y | Default dereverberation enabled |
| CLIP_DEFAULT_BRIGHTNESS | 32 | Default OLED brightness (0-255) |
| CLIP_BATTERY_IDLE_CURRENT_UA | 350 | Idle current fed to the fuel gauge, measured at 3.7V (µA) |
| CLIP_BATTERY_DISPLAY_MAX_STEP | 3 | Max displayed SoC change per 60s poll (%) |
| CLIP_BATTERY_SHUTDOWN_ENABLE | y | Voltage-based critical auto power-off |
| CLIP_BATTERY_SHUTDOWN_MV | 3100 | Auto power-off voltage floor (mV) |
| CLIP_BATTERY_SHUTDOWN_CONFIRM_MS | 120000 | Continuous low-voltage time before shutdown (ms) |
| CLIP_STORAGE_FULL_PERCENT | 95 | SD usage % at which recording is refused |
| CLIP_LOG_FS_DEFAULT_ON | y (if LOG_BACKEND_UART) | FS log backend on at boot (debug y / production n) |
| CLIP_HAPTIC_MOTOR_ENABLED | n | Enable haptic motor |
| CLIP_AT_SERVER_QUEUE_SIZE | 10 | AT command queue depth |
| CLIP_AT_SERVER_STACK_SIZE | 4096 | AT server thread stack (bytes) |
| CLIP_AT_SERVER_PRIORITY | 7 | AT server thread priority |
| CLIP_AT_MAX_CMD_LEN | 256 | Maximum AT command length |
| CLIP_AT_MAX_RESPONSE_LEN | 1024 | Maximum AT response length |
| CLIP_AUDIO_STACK_SIZE | 32768 | Audio thread stack (bytes) |
| CLIP_AUDIO_THREAD_PRIORITY | 0 | Audio thread priority |
| CLIP_AUDIO_SEGMENT_DURATION_SYNC | 60 | Segment duration during transfer (seconds) |
| CLIP_AUDIO_SEGMENT_DURATION_NO_SYNC | 300 | Segment duration without transfer (seconds) |
| CLIP_TRANSFER_STACK_SIZE | 16384 | Transfer thread stack (bytes) |
| CLIP_TRANSFER_THREAD_PRIORITY | 5 | Transfer thread priority |
| CLIP_TRANSFER_CHUNK_SIZE | 4096 | Transfer chunk size (bytes) |
| CLIP_UDP_THREAD_STACK_SIZE | 4096 | UDP server thread stack (bytes) |
| CLIP_UDP_THREAD_PRIORITY | 5 | UDP server thread priority |
| CLIP_UDP_RECV_BUF_SIZE | 2048 | UDP receive buffer size |
| CLIP_UDP_MAX_DATA_SIZE | 1024 | UDP maximum data per packet |
| CLIP_UDP_HEARTBEAT_INTERVAL_MS | 5000 | Declared but unused: heartbeats are sent by the client |
| CLIP_UDP_CONNECTION_TIMEOUT_MS | 30000 | UDP connection timeout |
| CLIP_STORAGE_CHUNK_SIZE | 4096 | Storage write buffer size |
| CLIP_WIFI_IDLE_TIMEOUT_S | 300 | Wi-Fi auto-off: idle seconds before the Wi-Fi is switched off (both modes, on battery), 0 to disable |
| CLIP_WIFI_MIN_BATTERY_PERCENT | 15 | Minimum displayed SoC (%) to start WiFi; 0 disables |
| CLIP_WIFI_MIN_BATTERY_MV | 3500 | Minimum battery voltage (mV) to start WiFi; 0 disables |

> `applications/clip/prj.conf` overrides several defaults: AT server stack
> 6144 (not 4096), transfer stack 4096 (not 16384), UDP thread stack 2048
> (not 4096), log thread stack 3072 (not 2048), system work queue 3072 (not
> 4096), haptic motor enabled (Kconfig default `n`). Those effective values
> are the ones in §5.1.

### 8.2 Runtime Configuration (Zephyr Settings on LittleFS)

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| config/mode | uint8_t | 0 | Recording preset (0=normal, 1=enhanced) |
| config/noise_suppress | uint8_t | 12 | Noise suppression level (dB) |
| config/dereverb_enabled | bool | true | Dereverberation enabled |
| config/oled_brightness | uint8_t | 32 | OLED brightness (0-255) |
| config/wifi_password | char[9] | generated | WiFi AP password |
| config/device_name | char[257] | "" | User-defined device name |
| config/wifi_channel | uint8_t | 36 | WiFi AP channel |
| config/wifi_reg_domain | char[3] | "US" | WiFi regulatory domain |
| time/unix_timestamp | int64_t | - | Synced time (for session IDs) |
| sn/value | string | "" | Factory serial number (survives AT+FACTORY) |

## 9. Memory Architecture

<figure>
  <img src="../assets/diagrams/flash-partitions.svg" alt="Internal flash: MCUboot 88 KB and the 936 KB primary slot ending with the serial-number page; external flash: 960 KB and 256 KB update slots and LittleFS; network core: MCUboot, two images, settings">
  <figcaption>Where the bootloader, the application, the update slots and the settings live.</figcaption>
</figure>


### 9.1 Key Memory Consumers

The largest residents, from the map file of the debug image:

| Consumer | Size | Where it comes from |
|-----------|------|-----------|
| System heap | 70 912 B | `CONFIG_HEAP_MEM_POOL_SIZE` in prj.conf: the codec state, and what the Wi-Fi bring-up takes |
| Audio memory slab | 32 × 1280 B = 40 960 B | `K_MEM_SLAB_DEFINE_STATIC` (audio.c): the microphone frames |
| nRF70 driver data heap | 40 000 B | `CONFIG_NRF_WIFI_DATA_HEAP_SIZE` |
| Audio thread stack | 32 768 B | `CONFIG_CLIP_AUDIO_STACK_SIZE` |
| nRF70 driver control heap | 20 000 B | `CONFIG_NRF_WIFI_CTRL_HEAP_SIZE` |
| Network TX buffer pool | 16 384 B | `CONFIG_NET_PKT_BUF_TX_DATA_POOL_SIZE` |
| RTC stream queue | 32 × 384 B = 12 288 B | `CONFIG_CLIP_RTC_QUEUE_FRAMES` × `CONFIG_CLIP_RTC_FRAME_MAX_BYTES` |
| AT server context | 11.8 KB | the reply buffer and the command queue (at_server.c) |
| Thread stacks | about 110 KB in all | §5.1 |
| Transfer chunk buffer, FATFS write buffer and window | 4096 B each | static |

**The system heap by state** (bench, 2026-12-13; `AT+WSTA=diag` →
`heap_free`, 70 912 B in total):

| State | Used |
|-------|------|
| Idle | about 1.3 KB |
| Recording, normal mode | 15.2 KB — the Opus encoder |
| Recording, enhanced mode | 51.7 KB — the Opus encoder and the SpeexDSP preprocessor |
| Access point on | 36.2 KB |
| Joined to a router | 21.6 KB |
| A download, over BLE or over UDP | nothing (its buffers are static) |

A recording takes its heap when it starts (the encoder, then in enhanced
mode the preprocessor) and holds it until it stops. A recording that is
stored on the card used to take one cluster more for a moment — 16.9 KB on
the bench card — because FatFs clears every new directory through a
temporary heap buffer whenever its long-name working buffer is on the heap
(`FF_USE_LFN == 3`). That buffer lives on the stack now (`CONFIG_FS_FATFS_LFN_MODE_STACK`
with `CONFIG_FS_FATFS_MAX_LFN=64`, 130 B per call — keeping `CONFIG_FS_FATFS_REENTRANT`
enabled, which Zephyr's Kconfig forbids under the static BSS mode), a new
directory is written sector by sector instead, and the
start peaks where it stays: 16.5 KB in normal mode, where it used to reach
33.4 KB, and 51.7 KB in enhanced, where it used to reach 68.5 KB with 2.4 KB
left. An RTC start creates no directory and never had that peak.

That is the budget behind "recording and Wi-Fi exclude each other". Measured
on the bench with the block lifted and the Wi-Fi up first:

| Beside | Stored, normal mode | RTC stream, normal mode | Enhanced mode |
|--------|---------------------|-------------------------|---------------|
| A router session | 36.8 KB used, about 33 KB free | the same | 73.3 KB: does not fit |
| The access point | 51.4 KB used, about 18 KB free | the same | 87.9 KB: the start runs out of memory and the device restarts |

In normal mode a recording fits beside either Wi-Fi mode. Live RTC streaming
(`AT+START=rtc`) takes advantage of that directly: when Wi-Fi is up, the
firmware forces `no_dsp` (bypassing SpeexDSP without altering `AT+MODE?`),
leaving ~32.7 KB heap free beside STA and ~18.1 KB beside AP. Stored SD
recordings stay blocked while Wi-Fi is up (unless experimental
`CONFIG_CLIP_STA_RECORDING` is enabled, off by default).

Measured at link time on the 1.0.0 tree: the RAM region is 440 KB, of which
the image uses 448 160 bytes in the debug build and 447 912 bytes in the
production build — about 2.4 KB and 2.6 KB free. The application is built for
the secure domain (`clip/nrf5340/cpuapp`), so the 192 KB non-secure SRAM
split of the nRF5340 is not in play.

### 9.2 Flash Storage

MCUboot runs in **overwrite-only** mode (no A/B swap, no rollback — the incoming
image is copied over the primary slot directly). The network-core image runs from
RAM (`ram_flash`), not internal flash. Layout (see
`boards/seeed/clip/pm_static_clip_nrf5340_cpuapp.yml`):

**Internal flash (1 MB):**

| Partition | Address | Size | Purpose |
|-----------|---------|------|---------|
| MCUboot | 0x000000 | 88 KB | Bootloader (RSA-signed, OLED + USB serial recovery) |
| Application (primary, slot0) | 0x016000 | 936 KB | App-core firmware — single slot, overwrite-only |

**External SPI flash (PY25Q64H, 8 MB / 64 Mbit):**

| Partition | Address | Size | Purpose |
|-----------|---------|------|---------|
| App OTA (mcuboot_secondary) | 0x000000 | 960 KB | App-core OTA staging |
| Netcore OTA (mcuboot_secondary_1) | 0x0f0000 | 256 KB | Network-core OTA staging |
| LittleFS (lfs_storage) | 0x130000 | ~6.8 MB | Settings, BLE bonds, fuel-gauge state |

## 10. Hardware Interfaces

<figure>
  <img src="../assets/diagrams/hardware-blocks.svg" alt="Block diagram: nRF5340 application and network cores, nRF7002 Wi-Fi on QSPI, PDM microphones, OLED, microSD, SPI flash, USB, and the nPM1300 power manager with battery and vibration motor">
  <figcaption>The board at a glance; the tables below list every bus and pin.</figcaption>
</figure>


### 10.1 Key GPIO Pins

| Pin | Function | Direction |
|-----|----------|-----------|
| GPIO1.15 | User button | Input, pull-up, active-low |
| GPIO1.14 | PDM level-shifter enable (PDM_EN) | Output |
| GPIO1.8 | OLED display power enable | Output |
| GPIO1.9 | OLED display reset | Output |
| GPIO0.29 | WiFi RF switch power | Output |
| GPIO1.6 | Haptic motor (PMIC GPIO1) | Output |

### 10.2 I2C Devices

| Bus | Address | Device |
|-----|---------|--------|
| I2C1 | 0x6b | NPM1300 PMIC (battery, regulators, 5 GPIOs) |
| I2C2 | 0x3c | CH1115 OLED display (88x48) |

### 10.3 SPI Devices

| Bus | Device | Chip Select |
|-----|--------|------------|
| SPI3 | PY25Q64H external flash (8MB) | GPIO0.20 |
| SPI4 | SD card (SDHC-SPI) | GPIO0.9 |

### 10.4 PMIC Regulators (NPM1300)

| Regulator | Output | Purpose | Control |
|-----------|--------|---------|---------|
| BUCK1 | MOTOR_3V3 | Vibration motor power | PMIC GPIO1 |
| BUCK2 | VDD_3V3 | Main system power | Always-on |
| LDO1 | VDDMIC_1V8 | Microphone power | Runtime-gated (on while recording) |
| LDO2 | VDD_SD | SD card power | Runtime-gated (idle power-off) |

GPIO-controlled power rails: `oled_vdd` (GPIO1.8), `rfsw_vdd` (GPIO0.29),
`flash_vdd` (GPIO0.27). The microphones are powered by the PMIC's LDO1; GPIO1.14
only enables their level shifter.

### 10.5 Power Management

The nRF5340 main and radio regulators are configured for **DCDC** mode
(`vregmain`/`vregradio`), which saves ~500–600µA over LDO. Combined with SD card
idle power-gating (LDO2 + SPI4 off after 45s inactivity, §3.6), removal of the SPI
`bias-pull-up`, and the production snippet disabling the UART console (which
otherwise leaks ~570µA), the production image reaches **~350µA** at 3.7 V while
BLE-connectable — 170µA of it is the steady baseline, the rest BLE and display
wake-ups. The debug image idles higher because the console stays on.
`CONFIG_PM_DEVICE_RUNTIME=y` lets UART/I²C/SPI suspend between accesses.
`CONFIG_NRF70_QSPI_LOW_POWER` is deliberately `n`: the low-power mode raced the
per-transaction re-initialisation of the bus.
