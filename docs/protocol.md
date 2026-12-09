# reSpeaker Clip - BLE AT Protocol Specification

> **中文版：** [`protocol.zh-CN.md`](protocol.zh-CN.md) — full Chinese translation,
> kept in sync with this file. On any divergence the English version is
> authoritative; code blocks, field names, and error messages are the
> device's literal bytes and are never translated.

## 1. Protocol Overview

### 1.1 Design Principles

The reSpeaker Clip uses a JSON-based AT command protocol for communication between the mobile application and the device. All commands follow the Hayes AT command standard with a unified JSON response format.

**Key Design Principles:**
- **Human-readable**: JSON format for easy debugging and parsing
- **Extensible**: Easy to add new commands without breaking compatibility
- **Non-blocking**: File transfer allows concurrent command processing
- **Robust**: Comprehensive error handling and recovery
- **Efficient**: Binary data transfer over separate characteristic

### 1.2 Transport Layer (BLE GATT)

> **Transports:** AT commands run over three transports — BLE GATT (this
> section), WiFi UDP (Appendix D), and USB CDC ACM serial. All three feed the
> same AT server; the active transport for responses is auto-selected per
> response with priority **UDP > BLE** (USB CDC behaves identically to BLE for
> AT commands). File transfer uses the BLE File Data characteristic or the UDP
> binary frames.

**Service UUID**: `6E400001-B5A3-F393-E0A9-E50E24DCCA9E`

The protocol uses Bluetooth Low Energy with GATT (Generic Attribute Profile) as the transport layer. Three characteristics are provided:
1. **Command Receive** (Write): App sends AT commands to device
2. **Response Send** (Notify): Device sends JSON responses and progress updates
3. **File Data** (Notify): Device streams binary file data

### 1.3 Command Syntax

Three command types are supported:

| Type | Format | Example | Description |
|------|--------|---------|-------------|
| EXEC | `AT+XX` | `AT+GSTAT` | Execute operation without parameters |
| SET | `AT+XX=<value>` | `AT+MODE=enhanced` | Set parameter value |
| GET | `AT+XX?` | `AT+MODE?` | Query current parameter value |

### 1.4 Response Format

All responses use unified JSON format:

**Generic Response Schema:**
```json
{
  "ok": true,
  "data": { ... }
}
```

> The `"data"` value is inserted raw by the response builder, so its shape is
> command-specific (an object, a string, or omitted). Human-readable messages
> (both informational and errors) always use a `"msg"` key, never `"error"`.

**Success Response:**
```json
{
  "ok": true,
  "data": { ... }
}
```

**Error Response:**
```json
{
  "ok": false,
  "msg": "Error message"
}
```

### 1.5 Error Handling

All errors return JSON with `"ok": false` and a `"msg"` field containing a
descriptive message (e.g. `{"ok":false,"msg":"SD card not mounted"}`). There is
**no numeric error code** — handlers return only the message string. A few
commands also return an informational message on success via `"msg"` (e.g.
`AT+FACTORY`, `AT+NAME` clear).

### 1.6 Reference Implementations

A complete Python SDK and host tools live in `applications/clip/tests/` (see
its `README.md` and `EXAMPLES.md` for usage and installation):
- `applications/clip/tests/tools/ble_terminal.py` — interactive AT terminal over BLE
- `applications/clip/tests/tools/udp_terminal.py` — same over the WiFi UDP transport
- `applications/clip/tests/tools/udp_sync.py` — bulk file sync over WiFi UDP
- `applications/clip/tests/tools/record.py` — remote recording control
- `applications/clip/tests/tools/clip-cli.py` — scripted command-line client

The underlying client library (`client.py`, `commands.py`, `transfer.py`,
`codec.py`, `wifi.py`) is in `applications/clip/tests/clip/` and is the
reference for any new client implementation.

## 2. BLE GATT Service Definition

### 2.1 Service UUID: 6E400001-B5A3-F393-E0A9-E50E24DCCA9E

This custom UUID defines the reSpeaker Clip communication service.

### 2.2 Characteristics

#### 2.2.1 Command Receive (Write)

**UUID**: `6E400002-B5A3-F393-E0A9-E50E24DCCA9E`
**Properties**: Write
**Max Length**: 512 bytes
**Purpose**: Receive AT commands from mobile app

The app writes AT command strings to this characteristic. Each write is processed as a complete command.

#### 2.2.2 Response Send (Notify)

**UUID**: `6E400003-B5A3-F393-E0A9-E50E24DCCA9E`
**Properties**: Notify
**Max Length**: MTU - 3 (typically 244 bytes for MTU 247)
**Purpose**: Send JSON responses and progress notifications

The device sends:
- Command responses (success/error)
- Progress updates during file transfer
- Unsolicited event notifications

#### 2.2.3 File Data (Notify)

**UUID**: `6E400004-B5A3-F393-E0A9-E50E24DCCA9E`
**Properties**: Notify
**Max Length**: MTU - 3 (typically 244 bytes for MTU 247)
**Purpose**: Stream binary frame protocol during file transfer

Binary frames are sent through this characteristic. Each notification contains one frame, identified by the first byte (frame type). See Section 4 for the complete binary frame protocol specification.

Frame types sent on this characteristic:
- `0x01` DATA — file data chunk
- `0x10` FILE_START — begin file transfer
- `0x11` FILE_END — end file (with CRC32)
- `0x12` TRANSFER_DONE — all files complete
- `0x13` STREAM_START — begin RTC live stream
- `0x14` STREAM_DATA — RTC live Opus frame
- `0x15` STREAM_END — end RTC live stream

#### 2.2.4 Audio Visualization (Notify)

**UUID**: `6E400005-B5A3-F393-E0A9-E50E24DCCA9E`
**Properties**: Notify
**Max Length**: MTU - 3 (typically 244 bytes for MTU 247)
**Purpose**: Real-time audio energy visualization data

Sends 7 bytes of packed audio energy levels when recording is active.

**Data Format (7 bytes):**
```
[byte0] [byte1] [byte2] [byte3] [byte4] [byte5] [byte6]
  H L     H L     H L     H L     H L     H L     H _
```

- Each byte contains two 4-bit nibble values (High nibble = even index, Low nibble = odd index)
- 6 bytes × 2 values + 1 byte × 1 value = **13 audio energy values**
- Each value range: 0–10 (energy level per frequency band)
- Update rate: ~100 ms when recording is active
- Idle: no notifications sent

**Decoding example (Python):**
```python
values = []
for i in range(6):
    values.append(data[i] >> 4)       # high nibble
    values.append(data[i] & 0x0F)     # low nibble
values.append(data[6] & 0x0F)         # 13th value (low nibble of last byte)
```

### 2.3 Connection Requirements

**Advertised local name:** `Clip XXXX` — the literal string `Clip` followed by a
space and 4 hex digits of the nRF5340 FICR DEVICEID low 16 bits (e.g.
`Clip A1B2`). The WiFi AP SSID uses the same suffix (`ClipAP_A1B2`).

| Requirement | Specification |
|-------------|---------------|
| Pairing | LE Secure Connections, **Just Works** (unauthenticated) — see below |
| Bonding | Required (stored for auto-reconnect, single bond) |
| Encryption | AES-128 CCM, level 2 (mandatory) |
| MTU | Negotiated up to 517 (default 23) |
| Connection Interval | 15-80 ms (adaptive) |

**Pairing/association model (what a client should expect):**

- The device is the security initiator: immediately after connect, its
  `connected()` callback schedules a security request that calls
  `bt_conn_set_security(conn, BT_SECURITY_L2)` (encryption, unauthenticated).
- The device has no display/keyboard for pairing and registers only an
  auto-confirm `pairing_confirm` callback (no passkey display / numeric
  comparison callbacks), so the association method is **Just Works** over LE
  Secure Connections (when the central supports it). There is no PIN to enter
  and no user confirmation number.
- Pairing is **bondable with a single bond slot** (`CONFIG_BT_BONDABLE=y`,
  `CONFIG_BT_MAX_PAIRED=1`, `CONFIG_BT_KEYS_OVERWRITE_OLDEST=y`); keys persist
  in settings. On reconnect the device re-encrypts with the stored LTK and
  disconnects the link if encryption is not reached (level < 2 or pairing
  error), so a client that deleted its bond will be disconnected and must
  re-pair.

### 2.4 MTU Negotiation

The device should negotiate MTU to optimal size:
- **Default MTU**: 23 bytes (BLE specification)
- **Maximum MTU**: 517 bytes (nRF5340 support)
- **Recommended MTU**: 247 bytes (optimal for throughput)

Larger MTU = fewer notifications = higher throughput.

## 3. Command Protocol

### 3.1 Command Types (EXEC, SET, GET)

#### EXEC Commands (No Parameters)
Format: `AT+XX`

Execute an operation or retrieve status:
- `AT+GSTAT` - Get device status
- `AT+DEVICE` - Get device name
- `AT+VERSION` - Get version info
- `AT+START` - Start recording (uses current mode)
- `AT+STOP` - Stop recording
- `AT+MARK` - Add bookmark
- `AT+PAUSE` - Pause recording
- `AT+RESUME` - Resume recording
- `AT+CANCEL` - Cancel transfer
- `AT+LIST` - List sessions/files
- `AT+MARKS` - Get session bookmarks
- `AT+DOWNLOAD` - Download file
- `AT+DELETE` - Delete session
- `AT+FORMAT` - Format SD card
- `AT+POWEROFF` - Power off device
- `AT+REBOOT` - Reboot device
- `AT+DFU` - Reboot into MCUboot DFU/recovery mode
- `AT+WIFI` - Start WiFi AP (equivalent to `AT+WIFI=on`)
- `AT+USB` - Enable USB CDC+MSC

#### SET Commands (With Parameters)
Format: `AT+XX=<value>`

Set configuration or execute with parameters:
- `AT+MODE=<normal|enhanced>` - Set recording mode (`AT+START=<mode>` additionally accepts the legacy alias `merge`)
- `AT+BRIGHTNESS=<0-255>` - Set OLED brightness
- `AT+TIME=<unix_ts>` - Set system time
- `AT+PAIR=<reset>` - Reset BLE pairing
- `AT+GC` - Clean up empty session leftovers (on demand)
- `AT+SN=<sn>[,<mac>]` - Write product serial number (rewrite needs the MAC)
- `AT+FACTORY=<confirm>` - Factory reset
- `AT+START=<mode>` - Start recording with mode override
- `AT+MARK=<note>` - Add bookmark with note
- `AT+DELETE=<session>` - Delete session
- `AT+LIST=<session>` - List session details
- `AT+MARKS=<session>` - Get session bookmarks
- `AT+DOWNLOAD=<session/file>` - Download file
- `AT+WIFI=<on|off>` - Start/stop WiFi AP
- `AT+WSTA=<ssid>,<psk>` - Join a router (STA mode); `on`/`off`/`scan`/`diag` variants
- `AT+UDP=<ip>,<port>` - Sync server for phone-less LAN sync; `auto,<0|1>` / `off` variants
- `AT+USB=<on|off>` - Enable/disable USB CDC+MSC
- `AT+LOG=<off|info|debug>` - Set SD log backend level

#### GET Commands (Query)
Format: `AT+XX?`

Query current configuration:
- `AT+DEVICE?` - Get device name
- `AT+NAME?` - Get user-defined device name
- `AT+MODE?` - Get current mode
- `AT+BRIGHTNESS?` - Get OLED brightness
- `AT+TIME?` - Get current time
- `AT+PAIR?` - Get pairing status
- `AT+GC` - Same as the SET form (EXEC command)
- `AT+SN?` - Get serial number + device MAC
- `AT+WIFI?` - Get WiFi status (AP or STA, with `mode`, `supp`, `last_error`)
- `AT+WSTA?` - Get WiFi STA status
- `AT+UDP?` - Get the sync server configuration
- `AT+USB?` - Get USB status
- `AT+LOG?` - Get SD log backend status

### 3.2 JSON Message Format

All responses use JSON with consistent structure:

**Success with data:**
```json
{
  "ok": true,
  "data": {
    "key": "value"
  }
}
```

**Success without data:**
```json
{
  "ok": true
}
```

**Error:**
```json
{
  "ok": false,
  "msg": "Error message description"
}
```

**Note:** File transfer progress is communicated via binary frames on the File Data characteristic (see Section 4), not as JSON responses.

### 3.3 Command Reference

#### 3.3.1 Status Commands

##### AT+GSTAT - Get Device Status

Get current device state and information.

**Request:**
```
AT+GSTAT
```

**Response:**
```json
{
  "ok": true,
  "data": {
    "state": "IDLE",
    "recording": false,
    "session": null,
    "duration": 0,
    "battery": 85,
    "charging": true,
    "temp": 26,
    "voltage": 3980,
    "mode": "normal",
    "bitrate": 32000,
    "free_space": 1024,
    "device": "Clip"
  }
}
```

**Fields:**
- `state`: Current device state (IDLE/RECORDING/TRANSMITTING/WIFI_SYNC/PAUSED/ERROR; OTA is defined but never entered during an upload)
- `recording`: Whether actively recording (true/false)
- `session`: Current session ID or null — **reported only while recording**; after stop it is `null` (the last id is kept internally for the stop notification only)
- `duration`: Current recording duration in seconds — only while recording; `0` when stopped
- `battery`: Battery percentage (0-100)
- `charging`: Charging status (true/false). Reads false when the battery is full even with USB attached — VBUS presence gates power-off, not this field
- `temp`: Battery temperature in °C (NTC via NPM1300)
- `voltage`: Battery voltage in mV
- `mode`: Recording preset (normal/enhanced)
- `bitrate`: Reported bitrate for the current preset. Both presets currently report 32000 (the encoder uses `CONFIG_CLIP_ENHANCED_BITRATE`; the normal constant is unused).
- `free_space`: Free space in MB
- `device`: Device name string

**Error Cases:**
- Never fails (always returns current state)

---

##### AT+TIME - System Time

Get or set system time (Unix timestamp).

**Request (Set):**
```
AT+TIME=1706918430
```

**Request (Get):**
```
AT+TIME?
```

**Response (Set):**
```json
{
  "ok": true,
  "data": { "time": 1706918430 }
}
```

**Response (Get):**
```json
{
  "ok": true,
  "data": { "time": "2024-02-03T10:00:30Z", "restored": false, "uptime": 3612 }
}
```

> Set echoes the Unix timestamp back in `data.time` (integer); Get returns an
> ISO-8601 string in `data.time`. If time was never set, Get returns
> `{"ok":false,"msg":"Time not set (use AT+TIME=<timestamp>)"}`.
>
> `"restored":true` means the clock was restored from persisted settings at
> boot and no live sync has arrived since: the board has no RTC, so time
> elapsed while powered off is lost and the reported time is stale by the
> power-off duration. **Hosts should answer `restored:true` by pushing
> `AT+TIME=<ts>`** (once; the flag clears) before trusting session
> timestamps. Time is persisted at recording stop and at power-off, so the
> stale amount starts from the last of those, not from the last sync.
>
> `"uptime"` is seconds since boot — a small value on a device that has
> "been on for days" reveals a silent reboot (crash/brownout), which is how
> a stale clock can appear without anyone powering the device off.

**Error Cases:**
- `{"ok":false,"msg":"Missing timestamp"}` / `"Invalid timestamp"` / `"Invalid time"`

---

##### AT+VERSION - Version Information

Get firmware version.

**Request:**
```
AT+VERSION
```

**Response:**
```json
{
  "ok": true,
  "firmware": "0.0.6"
}
```

**Fields:**
- `firmware`: Firmware version string (the only field returned)

---

##### AT+BATT - Battery Status

Get the current battery status (SoC %, charging state, voltage, temperature).

**Request:**
```
AT+BATT
```

**Response:**
```json
{
  "ok": true,
  "data": {
    "battery": 85,
    "soc_raw": 86,
    "charging": true,
    "voltage": 3980,
    "temp": 26
  }
}
```

**Fields:**
- `battery`: Displayed battery percentage (0-100, directionally smoothed fuel-gauge SoC)
- `soc_raw`: Un-smoothed fuel-gauge SoC (0-100). Can be higher than `battery` while the display is rate-limited/re-anchoring; use this for diagnostics and field reports.
- `charging`: Charging status (true/false)
- `voltage`: Battery voltage in mV
- `temp`: Battery temperature in °C (NTC via NPM1300; useful for verifying the charge cutoff)
- `vbus`: USB power present
- `chg_status`: nPM1300 `BCHGCHARGESTATUS` bit mask (decimal): 1 battery detected (unreliable), 2 complete, 4 trickle, 8 CC, 16 CV
- `chg_error`: nPM1300 `BCHGERRREASON` bit mask (decimal) — latched charger-FSM error: 1 NTC sensor, 2 VBAT sensor, 4 VBAT low, 8 VTRICKLE, 16 measurement timeout, 32 charge timeout (7 h), 64 trickle timeout (10 min). A non-zero value with none of 2/4/8/16 set in `chg_status` means the charger is latched off right now
- `err_boot`: first non-zero `chg_error` seen during this boot (0 = none); not persisted across reboots
- `trickle` / `cc` / `cv` / `complete`: charger phase flags (decoded from `chg_status`)
- `thermal_off`: charger disabled by the firmware's thermal gate (45 °C stop / <40 °C resume, RAM flag)
- `i2c_fail`: PMIC I2C read failures counted since boot

> Values come from the battery module's periodic poll (NPM1300 + nRF Fuel Gauge); `AT+BATT` replays the last snapshot, it does not sample on demand (polls every 60 s, on PMIC events, ~3 s after VBUS appears and on UI events). Useful for field/debug thermal monitoring.

---

##### AT+STORAGE - SD Card Storage Info

Get SD card storage statistics. Use `AT+STORAGE?` (or bare `AT+STORAGE`).

**Request:**
```
AT+STORAGE?
```

**Response:**
```json
{
  "ok": true,
  "data": {
    "mounted": true,
    "total_mb": 15193,
    "free_mb": 14000,
    "used_mb": 1193,
    "used_pct": 7,
    "recorded_mb": 980
  }
}
```

**Fields:**
- `mounted`: Whether the SD card is currently mounted (see note)
- `total_mb`: Card capacity in MB
- `free_mb`: Free space in MB
- `used_mb`: Used space in MB (`total - free`)
- `used_pct`: Used percentage (0-100)
- `recorded_mb`: Total recorded audio in MB (all sessions)

> When the SD card is idle power-gated (unmounted), the last-known
> `total_mb`/`free_mb` values are reported with `"mounted": false`.
> `total_mb`/`free_mb` of 0 means the card was never seen at boot.

**Error Cases:**
- `{"ok":false,"msg":"Use AT+STORAGE?"}` (any SET argument)
- `{"ok":false,"msg":"Storage unavailable"}`

---

#### 3.3.2 Recording Control

##### AT+START - Start Recording

Start a new recording session.

**Request:**
```
AT+START=normal
```

**Parameters:**
- `mode`: "normal", "enhanced", or "rtc" (legacy alias: "merge" = enhanced; case-insensitive). Omitted → current mode.
  `rtc` starts a live stream instead of an SD recording — BLE only, with the
  File Data characteristic subscribed (Section 4.8). The button cannot start
  RTC; a button hold-release always starts the SD pipeline.

**Response:**
```json
{
  "ok": true,
  "data": {
    "session": "20240203100000"
  }
}
```

RTC sessions additionally report the mode:

```json
{
  "ok": true,
  "data": {
    "session": "20240203100000",
    "mode": "rtc"
  }
}
```

> `data` contains only the `session` id (an empty object if the id isn't ready yet).

**Error Cases:**
- `{"ok":false,"msg":"invalid mode (normal/enhanced/merge/rtc)"}` (bad mode argument)
- `{"ok":false,"msg":"Battery too low, charge first"}` (critical-battery lockout; recording also refuses over the button — buzz + "Battery Low" screen). A recording already running stops gracefully when the raw SoC crosses 3% (or 3.45V); the lockout clears on charging/VBUS or recovery to >=8%
- `{"ok":false,"msg":"Already recording or invalid state"}` / `"Audio module busy"` / `"Failed to start recording"`
- `"WiFi active, cannot record"` / `"USB MSC active, disable USB first"` (recording blocked while WiFi/USB active)
- `"RTC requires BLE connected and file data notify enabled"` (RTC preconditions not met)
- `"Transfer active, stop it first"` (RTC mode only: a file transfer is running.
  The stream and file transfer share the BLE File Data characteristic)

**State Change:** IDLE → RECORDING (state broadcast: `"RECORDING"`, or
`"STREAMING"` for RTC sessions)

**Side Effects:**
- Creates new session directory
- Initializes session.json
- Starts audio capture
- Enables button bookmarking

---

##### AT+STOP - Stop Recording

Stop current recording session.

**Request:**
```
AT+STOP
```

**Response:**
```json
{
  "ok": true,
  "data": {
    "session": "20240203100000",
    "duration": 600,
    "frames": 1440000,
    "file_count": 1,
    "total_size": 3600000
  }
}
```

**Fields:**
- `session`: Session ID
- `duration`: Recording duration in seconds
- `frames`: Total audio frames captured
- `file_count`: Number of files in the session (1 for a fresh stop)
- `total_size`: Total bytes of all files

**Error Cases:**
- `{"ok":false,"msg":"No active session"}` / `"Not recording"`

**State Change:** RECORDING → IDLE

**Side Effects:**
- Finalizes session.json
- Closes all files
- Stops audio capture
- Disables button bookmarking

---

##### AT+MARK - Add Bookmark

Add a bookmark at the current recording position.

**Request:**
```
AT+MARK
```

**Response:**
```json
{
  "ok": true,
  "data": {
    "offset": 123
  }
}
```

**Fields:**
- `offset`: Seconds from session start

> A note argument (`AT+MARK=<text>`) is accepted by the parser but is **not
> stored** — the bookmark records only the offset. Bookmarks are stored
> per-session in `marks.bin`.

**Error Cases:**
- `{"ok":false,"msg":"No active session"}` / `"Not recording"` (can only bookmark while
  recording; `"Still starting, retry"` in the first moments after `AT+START`, while the
  audio thread is still initialising)
- `{"ok":false,"msg":"MARK not supported in RTC mode"}` (RTC sessions store nothing
  on-card; checked first, so this is also the answer right after `AT+START=RTC`)

**Side Effects:**
- Writes bookmark to marks.bin
- Sends unsolicited bookmark notification
- Triggers haptic feedback

---

#### 3.3.3 Session Management

##### AT+LIST - List Sessions/Files

List all sessions with pagination, get session details, or list files with pagination.

**Request (All Sessions - First Page):**
```
AT+LIST
```

**Note:** Sessions are sorted newest-first (descending by session ID, which is a timestamp). Sessions are enumerated per request (no persistent cache).

**Request (Paginated Sessions):**
```
AT+LIST?2&10
```

**Request (Session Details):**
```
AT+LIST=20240203100000
```

**Request (Paginated File List):**
```
AT+LIST=20240203100000?1&20
```

**Response (All Sessions - Paginated):**
```json
{
  "ok": true,
  "data": {
    "total": 50,
    "page": 1,
    "per_page": 10,
    "sessions": [
      {"id": "20240203120000", "files": 15, "size": 2621440, "bookmarks": 0},
      {"id": "20240203100000", "files": 30, "size": 5242880, "bookmarks": 5}
    ]
  }
}
```

**Response (Session Details):**
```json
{
  "ok": true,
  "data": {
    "files": 30,
    "size": 5242880,
    "synced": 15,
    "bookmarks": 5,
    "channels": 1,
    "sample_rate": 16000,
    "mode": "mono"
  }
}
```

**Response (Paginated File List):**
```json
{
  "ok": true,
  "data": {
    "total": 200,
    "page": 1,
    "per_page": 10,
    "files": [
      "0001.opus",
      "0002.opus",
      "0003.opus"
    ]
  }
}
```

**Fields:**
- `total`: Total number of items (sessions or files)
- `page`: Current page number (default 1)
- `per_page`: Items per page (default 10; session list caps at 50, file list caps at 20).
  The session list additionally clamps `per_page` to what fits in one response
  (about 12 entries) and reports the value it used — keep paging with the
  returned `per_page` until `page * per_page >= total`
- `sessions`: Array of session objects (session list pagination)
  - `id`: Session ID
  - `files`: Total number of audio files in session
  - `size`: Total bytes of all files
  - `bookmarks`: Number of bookmarks in session
- `files`: Array of file names (file list pagination)
- `id`: Session ID (non-paginated response, deprecated)
- `synced`: Number of files successfully transferred (only in session details)
- `channels`: Audio channels — currently 1 (mono) for both presets; 2 is reserved (only in session details)
- `sample_rate`: Sample rate in Hz, e.g., 16000 (only in session details)
- `mode`: Audio-layout string written by the recorder — currently `"mono"` (`"stereo"` reserved). It does **not** identify the AT+MODE preset; the firmware currently stores the audio mode, not the normal/enhanced preset. (only in session details)

**Usage Examples:**
```
# List sessions (default: first page, 10 items per page)
AT+LIST
# → Returns {"total":50,"page":1,"per_page":10,"sessions":[...]}

# Get second page of sessions
AT+LIST?2&10
# → Returns sessions 11-20

# Get session details (including synced count and audio format)
AT+LIST=20240203100000
# → Returns files, size, synced, bookmarks, channels, sample_rate for specific session

# List files with pagination (page 1, 10 items per page)
AT+LIST=20240203100000?1&10
# → Returns first 10 files

# Resume transfer from next file after synced count
# If synced=15, resume from file 0016.opus
AT+DOWNLOAD=20240203100000:0016.opus
```

**Error Cases:**
- `{"ok":false,"msg":"Session not found"}` (when listing files) / `"Invalid session ID"` / `"SD card not mounted"` / `"Failed to list sessions"`

---

##### AT+DELETE - Delete Session

Delete a recording session and all its files.

**Request:**
```
AT+DELETE=20240203100000
```

**Response:**
```json
{
  "ok": true,
  "data": { "deleted": true }
}
```

**Fields:**
- `deleted`: `true` once the session directory has been removed

**Error Cases:**
- `{"ok":false,"msg":"Session not found"}` / `"Invalid session ID"` / `"cannot delete active session"` / `"Missing session_id"` / `"SD card not mounted"`
- `"Transfer active"` — the session is currently being downloaded; cancel the
  transfer first (`AT+CANCEL`). Deleting it would free the clusters under the
  transfer thread's open file.

**Side Effects:**
- Deletes the session directory and all its files
- Updates session count in GSTAT

---

##### AT+MARKS - Get Session Bookmarks

Retrieve bookmarks for a session. Supports summary and paginated formats.

**Request (Summary):**
```
AT+MARKS=20240203100000
```

**Response (Summary):**
```json
{
  "ok": true,
  "data": {
    "session": "20240203100000",
    "total": 50
  }
}
```

**Request (Paginated, page 1):**
```
AT+MARKS=20240203100000?1&10
```

**Response (Paginated):**
```json
{
  "ok": true,
  "data": {
    "total": 50,
    "page": 1,
    "per_page": 10,
    "bookmarks": [
      {"offset": 30},
      {"offset": 60}
    ]
  }
}
```

**Request (Page 2):**
```
AT+MARKS=20240203100000?2&10
```

**Fields:**
- `session`: Session ID (summary response)
- `total`: Total number of bookmarks
- `page`: Current page number (1-based)
- `per_page`: Items per page (default 20, max 100)
- `bookmarks`: Array of bookmark entries; each entry has only `offset` (seconds from session start). Notes are not stored.

**Pagination Logic:**
- Without `?`: Returns summary with total count
- With `?page&per_page`: Returns specific page
  - Default: page=1, per_page=20
  - Maximum per_page: 100
- Client increments `page` to get next page

**Error Cases:**
- `{"ok":false,"msg":"Missing session_id"}` / `"Invalid session ID"` / `"Failed to get bookmark count"` / `"Failed to get bookmarks"` / `"SD card not mounted"`

---

#### 3.3.4 File Transfer

##### AT+DOWNLOAD - Download File

Start file transfer from device to app. Two modes (the parser only splits on `:`):

**Request (Entire Session):**
```
AT+DOWNLOAD=<session_id>
```

**Request (Single File / Resume):**
```
AT+DOWNLOAD=<session_id>:<filename>
```

**Examples:**
```
# Download all files from session
AT+DOWNLOAD=20250225143000

# Download / resume from a specific file (skips files before it)
AT+DOWNLOAD=20250225143000:0016.opus
```

> Only the `:` separator is parsed. A `/` separator (`session/file`) is **not**
> supported — use `:` for single-file / resume mode.

**RTC Session Case:**

If the requested session is the active RTC session (`AT+START=RTC`), the
command starts the live stream instead of a file transfer (see Section 4.8):

```json
{
  "ok": true,
  "data": { "state": "streaming", "session": "20250225143000" }
}
```

followed by `STREAM_START` / `STREAM_DATA` frames on the File Data
characteristic. The `session:filename` form is rejected for RTC sessions
(`"RTC session has no files"`), and RTC streaming is only available when the
command arrives over BLE (`"RTC streaming requires BLE"` otherwise).

**Resume Logic:**
1. Client queries session details: `AT+LIST=<session_id>`
2. Response includes `synced` count (e.g., 15 files already transferred)
3. Client calculates next file: `synced + 1` → file 0016.opus
4. Client sends: `AT+DOWNLOAD=<session_id>:0016.opus`
5. Device transfers from 0016.opus onwards

**Response (Start, whole session):**
```json
{
  "ok": true,
  "data": { "state": "transmitting", "session": "20250225143000" }
}
```

**Response (Start, single file / resume):**
```json
{
  "ok": true,
  "data": { "state": "transmitting", "session": "20250225143000", "file": "0016.opus", "total": 30, "bytes": 0 }
}
```

**Binary Frames During Transfer:**

After the start response, the device sends binary frames on the File Data characteristic (`0x6E400004`). See Section 4 for the complete frame protocol specification.

**Data Flow:**
1. Device sends JSON start response on Response characteristic
2. For each file:
   - Device sends `FILE_START` frame (filename + size)
   - Device sends `DATA` frames (file data chunks)
   - Device sends `FILE_END` frame (full-file CRC32)
3. Device sends `TRANSFER_DONE` frame (session_id + file_count)
4. Client can resume by sending `AT+DOWNLOAD=session:next_file`

**Disconnect/Resume Flow:**
1. During transfer, BLE disconnects
2. Device automatically cancels transfer
3. Device continues recording (if in RECORDING state)
4. Client reconnects
5. Client sends `AT+DOWNLOAD=session:last_received_file`
6. Transfer resumes from next file

**Re-issue While a Transfer Runs (idempotent):**

`AT+DOWNLOAD` for the session **already streaming over the same transport**
answers `{"ok":true}` with the current progress and changes nothing — hosts
legitimately re-send after a response timeout or UI retry, and interrupting a
running transfer for an identical request would be wrong. A re-issue for a
**different session or different transport** (e.g. the stale-BLE-leg race
during a WiFi handoff) is rejected **immediately** with
`"Transfer already in progress"`; so is a re-issue while the transfer is
paused (use `AT+RESUME`). No busy path waits silently.

**Error Cases:**
- `{"ok":false,"msg":"Transfer already in progress"}` (immediate — see above) / `"Session or file not found"`
- `"Missing session_id"`, `"Invalid session ID"`, or `"DOWNLOAD argument too long"`
- `"Invalid download filename"` unless the resume file is exactly
  `NNNN.opus`, from `0001.opus` through the configured maximum chunk index
- `"RTC stream active, stop it first"` — an RTC session is active; stop the
  stream before downloading a file
- `"Transfer active, stop it first"` — RTC download attempted while a file
  transfer runs

**State Change:** IDLE → TRANSMITTING

---

---

#### 3.3.5 Recording Control

##### AT+PAUSE - Pause Recording

Pause ongoing recording. This pauses **recording only** — it is not a transfer
control (transfers are controlled with `AT+CANCEL`; see Section 4.5).

**Request:**
```
AT+PAUSE
```

**Response:**
```json
{
  "ok": true,
  "data": { "paused": true }
}
```

**State Change:** RECORDING → PAUSED

**Side Effects:**
- Stops DMIC capture
- Closes current file
- Keeps session open
- Recording can be resumed with `AT+RESUME`

> **RTC sessions:** pause stops the BLE stream and discards all buffered
> frames, but the microphone pipeline keeps running. Response carries
> `{"paused":true,"stream":true}` and the device state stays RECORDING.

**Error Cases:**
- `{"ok":false,"msg":"Not recording"}` / `"Failed to pause recording"`

---

##### AT+RESUME - Resume Recording

Resume paused **recording** (has no effect on file transfers).

**Request:**
```
AT+RESUME
```

**Response:**
```json
{
  "ok": true,
  "data": { "resumed": true }
}
```

**State Change:** PAUSED → RECORDING

**Side Effects:**
- Creates new file with incremented index
- Resumes DMIC capture
- Continues in same session

> **RTC sessions:** resume restarts the BLE stream from the current frame.
> Response carries `{"resumed":true,"stream":true}`.

**Error Cases:**
- `{"ok":false,"msg":"Not paused"}` / `"Failed to resume recording"`

---

##### AT+CANCEL - Cancel Transfer

Cancel an ongoing file transfer.

**Request:**
```
AT+CANCEL
```

**Response:**
```json
{
  "ok": true,
  "data": { "canceled": true }
}
```

**State Change:** TRANSMITTING → IDLE

**Side Effects:**
- Closes file
- Discards progress
- Does NOT create .transferred marker

**Error Cases:**
- `{"ok":false,"msg":"No active transfer"}` / `"Failed to cancel transfer"`

---

#### 3.3.6 Storage Management

> Removed: `AT+AUTODEL` never had a device-side implementation (the
> policy was stored, never enforced) and has been deleted entirely.

---

#### 3.3.7 Configuration

##### AT+MODE - Recording Mode

Set recording mode preset.

**Request (Set):**
```
AT+MODE=enhanced
```

**Request (Get):**
```
AT+MODE?
```

**Response (Set/Get):**
```json
{
  "ok": true,
  "data": { "mode": "enhanced" }
}
```

**Valid Values:** "normal", "enhanced"

**Mode Presets:**
- **Normal**: Mono (L+R merged); **SpeexDSP bypassed** (no noise suppression/dereverb); merge + high-pass + integer AGC; 32kbps, complexity 1; segments 60s (syncing) / 300s (idle)
- **Enhanced**: Mono (L+R merged); **SpeexDSP noise suppression + dereverb enabled** (when `noise_suppress > 0`); merge + high-pass + integer AGC; 32kbps, complexity 1; segments 60s (syncing) / 300s (idle)

Both presets are mono and currently use `CONFIG_CLIP_ENHANCED_BITRATE`/`COMPLEXITY`; `CONFIG_CLIP_NORMAL_BITRATE`/`COMPLEXITY` are unused. A mode change takes effect at the next recording start (the Speex enable is latched in `audio_start_recording_internal`), not mid-recording. Bitrate/complexity cannot be changed at runtime.

---

##### AT+BRIGHTNESS - OLED Brightness

Get or set the OLED display brightness (contrast). The value is saved to NVS and applied automatically on every boot.

**Request (Set):**
```
AT+BRIGHTNESS=<value>
```

**Request (Query):**
```
AT+BRIGHTNESS?
```

**Response (Set):**
```json
{
  "ok": true,
  "data": { "brightness": 200 }
}
```

**Response (Query):**
```json
{
  "ok": true,
  "data": { "brightness": 128 }
}
```

**Parameters:**
- `brightness`: Integer 0–255 (0 = dimmest, 255 = maximum brightness, default = 128)

**Error Cases:**
- `{"ok":false,"msg":"Brightness must be 0-255"}` / `"Invalid brightness"` / `"Missing brightness value"`

---

##### AT+DEVICE - Device Name

Get the device name and identifiers.

**Request:**
```
AT+DEVICE
```

**Request (Query):**
```
AT+DEVICE?
```

**Response:**
```json
{
  "ok": true,
  "device": "Clip A1B2",
  "dev": "0a1b2c3d4e5f6071",
  "sn": "SC24A03100012"
}
```

**Fields:**
- `device`: BLE device name (`Clip XXXX`, suffix = last 4 hex of the chip id)
- `dev`: the chip's 64-bit FICR device id as 16 lowercase hex chars — unique per
  chip, stable across firmware updates and re-flashing; the id a sync server
  sees in announcements (`AT+UDP`). Empty/`"unknown"` is never expected.
- `sn`: factory serial number (`AT+SN`), empty if never written

---

##### AT+NAME - User-Defined Device Name

Set or query a user-defined device name. This is stored persistently and survives reboots. It does not affect BLE or WiFi naming.

**Request (Set):**
```
AT+NAME=My Clip
```

**Request (Clear):**
```
AT+NAME=CLEAR
```

**Request (Query):**
```
AT+NAME?
```

**Response (Set):**
```json
{
  "ok": true,
  "data": {"name": "My Clip"}
}
```

**Response (Query):**
```json
{
  "ok": true,
  "data": {"name": "My Clip"}
}
```

**Response (Empty):**
```json
{
  "ok": true,
  "data": {"name": ""}
}
```

**Validation Rules:**
- Length: 1–256 bytes
- Allowed: printable UTF-8 characters (letters, digits, CJK, spaces, `-`, `_`, etc.)
- Not allowed: control characters (0x00–0x1F), empty string
- Surrounding quotes (`"..."`) are stripped from the argument, so `AT+NAME="My Clip"` is equivalent to `AT+NAME=My Clip`
- `AT+NAME=CLEAR` removes the name (sets to empty)

**Error Cases:**
- `{"ok":false,"msg":"Missing name"}` / `"Name too long (max 256 bytes)"` / `"Invalid characters"` / `"Name cannot be empty"` / `"Save failed"`

---

##### AT+WIFI - WiFi AP Control

Control the WiFi Access Point for local file transfer.

**Request (Start):**
```
AT+WIFI=on
```

**Request (Stop):**
```
AT+WIFI=off
```

**Request (Query):**
```
AT+WIFI?
```

**Response (Start):**
```json
{
  "ok": true,
  "data": {
    "ssid": "ClipAP_A1B2",
    "password": "aB3xK9mQ",
    "ip": "192.168.4.1",
    "port": 8089
  }
}
```

**Response (Stop):**
```json
{
  "ok": true,
  "data": { "wifi": "off" }
}
```

**Response (Query):**
```json
{
  "ok": true,
  "data": {
    "running": true,
    "ssid": "ClipAP_A1B2",
    "password": "aB3xK9mQ",
    "ip": "192.168.4.1",
    "port": 8089,
    "connected": true
  }
}
```

**Fields:**
- `ssid`: WiFi SSID (ClipAP_XXXX, last 4 hex of chip ID)
- `password`: WPA2 password — **per-device, randomly generated at first boot**
  (8 printable characters, persisted in settings; read via `AT+WIFI?` over BLE).
  There is no universal default; a device that lost its settings generates a new one
- `ip`: AP IP address (192.168.4.1)
- `port`: UDP transfer port (8089)
- `running`: Whether AP is active
- `connected`: Whether a client is connected
- `mode`: `"ap"` (this command) or `"sta"` (see [AT+WSTA](#atwsta---wifi-sta-join-a-router))
- `supp`: wpa_supplicant state of the interface (`SCANNING`, `COMPLETED`, `none` = interface down)
- `last_error`: outcome of the most recent WiFi bring-up, empty after a success
  (e.g. `ok ap@4458ms`, `ap:no_result@1`, `ready_to`, `cold_retry -116`) — the field
  has no console, so failures name their stage here

All fields are additive: a host written for the pre-STA firmware can ignore
`mode`, `supp` and `last_error`.

**State Change:** IDLE → WIFI_SYNC (on), WIFI_SYNC → IDLE (off)

**Constraints:**
- Cannot start WiFi while recording
- Cannot start recording while WiFi is active
- `AT+WIFI=on` always means **AP mode**: a running STA session is torn down first

**Auto-off:** WiFi AP automatically stops after 3 minutes
(`CONFIG_CLIP_WIFI_TIMEOUT_MS`; 0 disables) — the timer runs from AP start or
the last client disconnect; **an associated client keeps the AP up**, even when idle.
STA sessions ([AT+WSTA](#atwsta---wifi-sta-join-a-router)) are not auto-off.

**Bring-up robustness:** every WiFi start power-cycles the nRF7002. The first
power-on after a long idle can miss the bus driver's fixed handshake windows;
the firmware then retries once with a full RPU cold boot (~3 s more) instead
of failing.

**Error Cases:**
- `{"ok":false,"msg":"Missing argument (on/off)"}` / `"Invalid argument (use on/off)"`
- `"Cannot start WiFi in current state"` / `"Failed to start WiFi AP"` / `"Failed to stop WiFi AP"`
- `{"ok":false,"msg":"Battery too low, charge first"}` — `AT+WIFI=on` is
  refused while discharging below `CONFIG_CLIP_WIFI_MIN_BATTERY_PERCENT`
  (default 15%) or `CONFIG_CLIP_WIFI_MIN_BATTERY_MV` (default 3500 mV).
  Charging / USB VBUS bypasses both floors; an AP that is already running is
  reported with its credentials (no teardown).
- `"WiFi busy"` — an `AT+WIFI=off` arrived while a bring-up was still queued
  or in flight. The OFF was dropped (a newer ON supersedes it), not failed;
  wait for the AP to come up, then turn it off.
- `"WiFi start timed out"` — bring-up did not finish within 40 s (radio in a
  bad state); the AP is not up. Failure/success is judged from the AP's
  actual state at response time, so `ok:true` always means the SSID is
  connectable.

---

##### AT+WSTA - WiFi STA (join a router)

`AT+WIFI` makes the Clip an Access Point that the phone joins. `AT+WSTA` is the
alternative: **the Clip joins the user's router** as a station, phone and Clip
share the LAN, and the phone keeps its internet connection (phones drop an AP
that has no internet). The UDP protocol is unchanged — same port (8089), same
frames — only the device address differs (leased by the router).

**Request (connect with credentials):**
```
AT+WSTA=<ssid>,<psk>
```

**Request (reconnect with the saved credentials):**
```
AT+WSTA=on
```

**Request (leave the router — `AT+WIFI` is AP mode again):**
```
AT+WSTA=off
```

**Request (diagnostics):**
```
AT+WSTA=scan
AT+WSTA=diag
```

**Request (Query):**
```
AT+WSTA?
```

**Response (connected):**
```json
{
  "ok": true,
  "data": {
    "mode": "sta",
    "ssid": "ASUS",
    "ip": "192.168.199.196",
    "port": 8089
  }
}
```

**Fields:**
- `ssid`: the router SSID that was configured
- `ip`: address leased by the router's DHCP — use this as the UDP target
- `port`: UDP transfer port (8089)

**Semantics:**
- Arguments are split on the **first** comma: an SSID must not contain a
  comma, a PSK may. SSID 1–32 chars, PSK 8–64 chars (empty = open network).
  Both are stored in settings and survive a reboot.
- A connect typically takes ~10 s (dual-band scan + association + DHCP); the
  command blocks until it succeeds or definitively fails (budget ~40 s).
- **No auto-off**: a STA session stays up until `AT+WSTA=off`, until an
  `AT+WIFI=on|off` switches back to AP mode, or until the router drops the
  device (the device then sends `{"event":"wifi","status":"off"}` and returns
  to IDLE).
- Compatibility: `AT+WIFI` keeps its pre-STA meaning (AP). While a STA
  session is up, `AT+WIFI=on` tears it down and brings up the AP.
- Same battery floor as `AT+WIFI=on` (15 % / 3500 mV unless charging).
- **Recording is refused while a STA session is up**, exactly like the AP:
  `AT+START` answers `{"ok":false,"msg":"WiFi active, cannot record"}` (and
  the button shows the WiFi-blocked screen). Send `AT+WSTA=off` first; the
  saved credentials reconnect with `AT+WSTA=on` afterwards.

**Error Cases:**
- `"Usage: AT+WSTA=<ssid>,<psk> | on | off"`, `"No credentials, use AT+WSTA=<ssid>,<psk>"`,
  `"Invalid SSID (1-32 chars)"`, `"Invalid PSK (8-64 chars, or empty for open)"`
- `"Battery too low, charge first"`, `"Cannot start WiFi in current state"`
- `"Failed to start STA (<last_error>)"` — the request was refused
- `"Failed to connect (<last_error> rc=<n> c=<on>/<off>/<connect>)"` /
  `"STA start timed out (...)"` — association or DHCP failed. `<last_error>`
  names the stage: `sta:req=<n>` (request rejected), `sta:no_result@<try>,<ms>`
  (no association result), `sta:assoc=<status>@<try>,<ms>` (association failed),
  `sta:dhcp_to@<try>` (no lease), `ready_to` / `rpu_boot=<n>` (radio did not come up).

**Diagnostics (no console in the field):**
- `AT+WSTA=scan` — active scan of both bands while WiFi is off (~4–20 s, powers
  the radio up and down again):
  `{"ok":true,"data":{"scan":"done n=57 best=-25 st=0 | ASUS rssi=-61 band=0 ch=4 sec=1 mfp=0 | 4096ms"}}`
  — `n` BSSes found, strongest RSSI seen, scan status; then the configured
  SSID's strongest BSS (`band` 0 = 2.4 GHz / 1 = 5 GHz, `ch`, `sec` 1 = WPA2-PSK,
  `mfp` 0/1/2) or `-` when the SSID is not visible.
- `AT+WSTA=diag` — supplicant state, event counters (`ev` = association results /
  disconnect results / DHCP leases seen since boot), `conn_ms` (request →
  association result), `calls` (`wifi_on`/`wifi_off`/connect), system-heap
  free bytes and high-water mark, audio thread stack head-room, plus reset
  forensics: `resetreas` (nRF `RESETREAS` of the current boot, decimal — why
  the previous run ended: 1 pin reset, 2 watchdog, 4 software request,
  8 lock-up, 0x10000 brown-out) and `fault` (the fatal error that rebooted
  the previous run, e.g. `fault 3 thr wifi_worker pc 000c1234`; empty if none).
  Both are cleared by a power cycle. Treat `fault` as the verdict:
  `resetreas` is only a hint - the bench unit also reads 8 after an
  ordinary `AT+REBOOT`.

**Crash behaviour:** a CPU fault or stack overflow reboots the device (it does
not halt until power-cycled); the fault is recorded as above. If the device
simply restarts with `fault` empty, the reset was external — check
`resetreas` (brown-out, pin reset, lock-up).

---

##### AT+UDP - Sync Server (phone-less LAN sync)

Tells the device where a "sync server" lives so recordings can be pulled
without a phone. The device never uploads by itself: **whenever WiFi comes
up** (STA or AP) it sends one announcement to the server — the same event the
phone gets over BLE, plus its id — and the server then pulls with the regular
UDP protocol and the Python SDK (`tests/tools/udp_sync_server.py`). CRC32,
ACK and retransmission are exactly those of the phone flow.

**Request (set the server):**
```
AT+UDP=192.168.199.10,8089
```

**Request (unattended sync on/off):**
```
AT+UDP=auto,1
AT+UDP=auto,0
```

**Request (clear the server):**
```
AT+UDP=off
```

**Request (Query):**
```
AT+UDP?
```

**Response:**
```json
{"ok":true,"data":{"host":"192.168.199.10","port":8089,"auto":true,"window_s":90}}
```

**Fields:**
- `host`: server IPv4 (dotted quad). Empty = no server; nothing is announced.
- `port`: server UDP port (1–65535, default 8089 — the device's own port).
- `auto`: unattended sync. When set, the device joins the saved router by
  itself (`AT+WSTA` credentials) **after a recording stops**, **at boot** and
  **after the router dropped it** — but only while the card holds recordings.
  Recording and WiFi are mutually exclusive, so such a session is a short
  window: it closes `window_s` seconds after the last transfer (a transfer in
  progress keeps it open) and the device sends the `off` event before leaving.
- `window_s`: `CONFIG_CLIP_STA_WINDOW_S` (default 90).

Both settings persist in settings (cleared by `AT+FACTORY`, like the other
`config/` keys).

**Announcement (device → server, UDP frame type `0x40`):**
```json
{"event":"wifi","status":"on","dev":"0a1b2c3d4e5f6071","sn":"...",
 "fw":"1.0.0","mode":"sta","ip":"192.168.199.204","port":8089,
 "sessions":3,"bat":96}
```
`dev` is the chip's 64-bit FICR device id (16 hex chars, stable across
firmware updates; also in `AT+DEVICE?`). `sessions` is the number of
recordings on the card (`-1` if the card is not mounted). Three copies go out
0/300/600 ms apart; `status:"off"` is sent once before the link goes down.
The server learns the device's address from the datagram's source and the
`ip`/`port` fields, then pulls (see `docs/udp_protocol.md`).

**Security:** once a server is configured the device accepts UDP commands
from that host only (the AT port has no authentication; STA mode is reachable
from the whole LAN). Without a server the port stays open to whoever knows
the AP password — as before.

**Error Cases:**
- `"Usage: AT+UDP=<ip>,<port> | auto,<0|1> | off"`, `"Usage: AT+UDP=<ip>,<port> (IPv4 dotted quad)"`, `"Invalid port (1-65535)"`
- `"No server, use AT+UDP=<ip>,<port> first"` — `auto,1` needs a target

---

##### AT+USB - USB CDC+MSC Control

Enable or disable USB CDC (serial console) and MSC (mass storage / SD card access).

**Request (Enable):**
```
AT+USB=on
```

**Request (Disable):**
```
AT+USB=off
```

**Request (Query):**
```
AT+USB?
```

**Response (Enable/Disable):**
```json
{
  "ok": true,
  "data": {"status": "on"}
}
```

**Response (Query):**
```json
{
  "ok": true,
  "data": {"status": "on"}
}
```

or

```json
{
  "ok": true,
  "data": {"status": "off"}
}
```

**Auto-disable behavior:**
- USB automatically disables on cable unplug
- USB automatically disables after 10 minutes without a USB cable connected

**SD-card exclusivity:** while USB MSC is enabled the card is handed to the
host and unmounted from the application. AT commands that need the card
(`LIST`, `DOWNLOAD`, `DELETE`, `MARKS`, `FORMAT`, `FACTORY`, `PAIR=reset`,
`LOG=info|debug`) are refused with
`{"ok":false,"msg":"USB MSC active, disable USB first"}`. `AT+USB=off`
remounts the card for the firmware.

---

##### AT+LOG - SD Log Backend Control

Control the SD card log backend (`/SD:/LOG`, rotating files). Useful for post-mortem
debugging on a device without the UART console (e.g. the production image).

**Request (Set):**
```
AT+LOG=off
AT+LOG=info
AT+LOG=debug
```

**Request (Query):**
```
AT+LOG?
```

**Response (Set):**
```json
{
  "ok": true,
  "data": {"log": "info"}
}
```

**Response (Query):**
```json
{
  "ok": true,
  "data": {"log": "off"}
}
```

**Modes:**
| Mode | Behavior |
|------|----------|
| `off` | Deactivates the FS log backend; the SD card is then free to idle power-gate (lowest idle current) |
| `info` | Ensures the SD is mounted, then logs at INF level and above to `/SD:/LOG` |
| `debug` | Same as `info` but at DBG level. **Debug image only**; production rejects it because DBG records are not compiled (`CONFIG_LOG_MAX_LEVEL=3`) |

**Notes:**
- Boot default follows the build: the **debug** image enables `info` at boot; the
  **production** image defaults to `off`. `AT+LOG` overrides this at runtime.
- The production image has UART disabled; use `AT+LOG=info` when you want logs
  written to `/SD:/LOG` (128KB × 20, circular overwrite).
- Enabling the backend (`info`) keeps the SD mounted, which raises idle
  current — use for diagnostics, then set `off` to restore low-power idle.
- The query reports the backend's active level: `off`, `info`, or `debug`
  (`debug` can only be active on a debug image).

**Error Cases:**
- Missing or invalid mode (must be `off`, `info`, or `debug`)
- `{"ok":false,"msg":"Debug log not available in this build"}` when
  `AT+LOG=debug` is used on a production image (DBG compiled out)
- SD card not available when enabling (`info`/`debug`)

---

##### AT+FORMAT - Format SD Card

Format the SD card using FATFS. Deletes all recordings.

**Request:**
```
AT+FORMAT
```

**Response:**
```json
{
  "ok": true
}
```

**Error Cases:**
- `{"ok":false,"msg":"SD card not mounted"}`
- `{"ok":false,"msg":"Recording or transfer active, stop first"}` — formatting
  unmounts the card and runs `f_mkfs`; it is refused while a recording or a
  file transfer still owns it. The FS log backend is stopped automatically
  before the format.

---

##### AT+POWEROFF - Power Off

Shut down the device (enters ship mode for ultra-low power).

**Request:**
```
AT+POWEROFF
```

**Response:**
```json
{
  "ok": true,
  "data": {"poweroff": "shutting down"}
}
```

**Error Cases:**
- `{"ok":false,"msg":"USB power present — unplug USB first"}` — the PMIC refuses ship mode whenever VBUS is present, even with a full battery (the gate is VBUS, not the `charging` flag)

**Side Effects:**
- Displays power off animation
- Stops any active recording (files flush first) and cancels transfers
- Enters PMIC ship mode (requires physical button press to wake)
- All unsaved data is preserved
- If ship mode is rejected, the device recovers — status screen restored,
  buttons re-enabled, `{"event":"poweroff","status":"failed"}` pushed; an
  8-second failsafe reboot guards the whole sequence

---

##### AT+PAIR - Bluetooth Pairing

Manage BLE pairing.

**Request (Query):**
```
AT+PAIR?
```

**Request (Reset):**
```
AT+PAIR=reset
```

**Error Case (guard):** `{"ok":false,"msg":"Recording or transfer active, stop first"}`

**Response (Query, paired):**
```json
{
  "ok": true,
  "msg": "\"paired\",\"addr\":\"AA:BB:CC:DD:EE:FF\""
}
```

**Response (Query, unpaired):**
```json
{
  "ok": true,
  "msg": "\"unpaired\""
}
```

> Note: unlike other query commands, `AT+PAIR?` returns its payload via the
> `"msg"` field (the status word and, when bonded, the peer address are embedded
> as a JSON-like string fragment inside `msg`), not under `"data"`.

**Response (Reset):**
```json
{
  "ok": true,
  "data": { "rebooting": true, "sd_erase": "pending" }
}
```

**Values:**
- "paired": Bonded to device
- "unpaired": Not bonded

**Side Effects of Reset:**
- Clears BLE bond information (`ble_clear_bonds`) and saves settings
  **synchronously** so the deletion survives the reboot
- Replies **immediately** after the bond clear + settings save; the SD card
  erase is deliberately deferred to background work (~500 ms delay) so the
  client does not time out on cards containing many recordings
- **Formats the SD card** in the background — destroys all recordings (privacy
  wipe on unpair)
- Reboots the device after the SD erasure completes
- Requires re-pairing

> The reply (`"sd_erase":"pending"`) is sent before the erase; the reboot
> happens only after the background erase finishes, so the device is
> guaranteed to come back unbonded with a clean SD card.


---

##### AT+GC - Cleanup Empty Sessions (on demand)

Reclaims two classes of sessions and prunes empty REC/date/hour/minute
directories:

- **empty leftovers**: no audio bytes on disk (power-cut starts, husks with
  a 0-byte chunk, stale-json phantoms — the on-disk walk is the authority).
  Bookmarks never block reclamation: a mark is a position inside audio, and
  without the audio it points at nothing
- **fully synced sessions**: every file already transferred to a host
  (`synced >= files` in session.json); the app deletes on merge, leftovers
  are reclaimed here

Never deletes a session with unsynced audio bytes, the current session, or
a session being created. Refused while recording, transferring, USB MSC is
enabled, or an OTA is in progress.

**Request:**
```
AT+GC
```

**Response:**
```json
{ "ok": true, "data": { "removed": 5, "empty": 2, "synced": 3 } }
```

**Error Cases:**
- `{"ok":false,"msg":"Recording active, stop first"}` / `"Transfer active, wait for it to finish"` / `"USB MSC active, eject first"` / `"OTA in progress"`
- `"SD not mounted"` / `"Audio file open, retry in a moment"` / `"Cleanup failed"`

---

##### AT+SN - Product Serial Number

Factory-written device serial number. Stored in the `sn` subtree of the
LittleFS settings file — survives `AT+FACTORY` (which only resets config
keys) and app reflash; **lost** if the settings file itself is wiped (MCUboot
erase-settings, or the corrupt-settings watchdog wipe) — re-write it after
such a recovery.

The query also returns the device's BLE MAC (`bt_id_get` identity address) so
a factory station can read the MAC, look up the SN bound to it in its own
system, and write it back — one query drives the whole station flow.

**Write (first time, SN empty):**
```
AT+SN=SC24A03100012
```

**Rewrite (SN already set):** append the device's own MAC as proof —
ordinary users cannot produce it (phones do not show BLE MACs), while the
station already holds it from its `AT+SN?` query. Colon separators optional,
case-insensitive:
```
AT+SN=SC24A03100042,aabbccddeeff
```

**Query:**
```
AT+SN?
```

**Response (Set):**
```json
{ "ok": true, "data": { "sn": "SC24A03100012" } }
```

**Response (Get):**
```json
{ "ok": true, "data": { "mac": "AA:BB:CC:DD:EE:FF", "sn": "SC24A03100012" } }
```
`"sn":null` when not yet written; `mac` is empty before the BLE stack
provides an identity.

**Format:** SN is 1-32 chars, `[A-Za-z0-9._-]` only. A MAC supplied on a
first write is verified too (catches a station addressing the wrong device).

**Error Cases:**
- `{"ok":false,"msg":"Missing argument (SN)"}` / `"Invalid SN"` / `"SN write failed"`
- `"SN locked (rewrite needs ,<mac>)"` / `"MAC mismatch"` / `"MAC unavailable"`

> The MAC proof guards against accidental overwrites, not adversaries —
> anyone able to run `AT+SN?` can read the MAC. USB note: the USB
> serial-number string descriptor is hwinfo chip-id derived (unique per
> device) and is **not** the product SN.

---

##### AT+FACTORY - Factory Reset

Restore all settings to factory defaults.

**Request:**
```
AT+FACTORY=confirm
```

**Error Cases (guards):**
- `{"ok":false,"msg":"Recording or transfer active, stop first"}` — refused while the card is held
- `{"ok":false,"msg":"Factory reset failed (SD format) — recordings NOT erased"}` — settings were reset but the SD format failed; bonds are NOT cleared and the device does NOT reboot (previously this replied ok:true and continued)

**Response:**
```json
{
  "ok": true,
  "msg": "Factory reset complete, rebooting..."
}
```

**Side Effects:**
- Clears all NVS configuration
- Clears BLE pairing
- Deletes ALL recordings from SD card
- Reboots device

**Error Cases:**
- `{"ok":false,"msg":"Add 'confirm' or 'yes' to proceed"}` / `"Factory reset failed"`

**Warning:** Requires "confirm" parameter to prevent accidental execution.

---

##### AT+REBOOT - Reboot Device

Restart the device.

**Request:**
```
AT+REBOOT
```

**Response:**
```json
{
  "ok": true,
  "data": { "reboot": "restarting" }
}
```

**Side Effects:**
- Terminates current recording (if any)
- Stops file transfer (if any)
- Reboots device

---

##### AT+DFU - Enter DFU/Recovery Mode

Set the boot-mode retention register and reboot into MCUboot serial recovery
(for USB/BLE firmware upgrade).

**Request:**
```
AT+DFU
```

**Response:**
```json
{
  "ok": true,
  "data": { "dfu": "rebooting" }
}
```

**Error Cases:**
- `{"ok":false,"msg":"Failed to set boot mode"}`

**Side Effects:**
- Writes `BOOT_MODE_TYPE_BOOTLOADER` to the retention register
- Reboots into MCUboot serial recovery (~500 ms after the response)

---

##### AT+WIFICFG - WiFi Channel / Regulatory Domain

Configure the WiFi AP channel and 2-letter regulatory domain (applied on the
next WiFi start). Valid channels: **1–13 (2.4 GHz) or 36–165 (5 GHz)**.

**Request (Set):**
```
AT+WIFICFG=36:US
```

**Request (Get):**
```
AT+WIFICFG?
```

**Response (Set):**
```json
{
  "ok": true,
  "msg": "Saved (apply on next WiFi start)",
  "data": { "channel": 36, "reg_domain": "US" }
}
```

> Set is the only command that returns both a `"msg"` (informational) and a
> `"data"` echo.

**Response (Get):**
```json
{
  "ok": true,
  "data": { "channel": 36, "reg_domain": "US" }
}
```

**Error Cases:**
- `{"ok":false,"msg":"Missing argument (format: channel:CC)"}` / `"usage: channel:CC e.g. 36:US"` (no colon / domain not 2 letters)
- `"channel: 1-13 (2.4G) or 36-165 (5G)"` (invalid channel)
- `"reg domain: 2-letter country"` (non-letters)

> A lowercase reg domain is accepted and auto-uppercased (`36:us` → `US`).

---

## 4. File Transfer Protocol (BLE Binary Frame)

### 4.1 Overview

File transfer uses a binary frame protocol over the File Data characteristic (`0x6E400004`). Each BLE notification carries one binary frame, identified by the first byte (frame type). This protocol is shared with the WiFi UDP transport (see Appendix D), with minor differences.

### 4.2 Frame Types

| Type | Hex | Direction | Description |
|------|-----|-----------|-------------|
| DATA | `0x01` | Device→App | File data chunk |
| FILE_START | `0x10` | Device→App | Begin file transfer |
| FILE_END | `0x11` | Device→App | End file (with full-file CRC32) |
| TRANSFER_DONE | `0x12` | Device→App | All files complete |
| STREAM_START | `0x13` | Device→App | Begin RTC live stream (BLE only) |
| STREAM_DATA | `0x14` | Device→App | RTC live Opus frame (BLE only) |
| STREAM_END | `0x15` | Device→App | End RTC live stream (BLE only) |

**BLE-specific behavior:**
- No per-frame CRC (BLE link layer guarantees reliable delivery)
- No FILE_ACK (no retransmission needed)
- No HEARTBEAT (BLE connection management handles keepalive)
- `STREAM_*` frames exist on BLE only (RTC over WiFi/UDP is not supported)

### 4.3 Frame Formats

#### DATA Frame

File data chunk with sequence number.

```
[type:1][seq_lo:1][seq_hi:1][len_lo:1][len_hi:1][payload:N]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x01` |
| 1 | 2 | seq | Sequence number (uint16 LE) |
| 3 | 2 | len | Payload length (uint16 LE) |
| 5 | N | payload | Raw Opus data |

**Header size:** 5 bytes
**Max payload:** MTU - 3 - 5 (e.g., 239 bytes for MTU 247)

#### FILE_START Frame

Signals the beginning of a new file transfer.

```
[type:1][fn_len:1][filename:fn_len][file_size:4]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x10` |
| 1 | 1 | fn_len | Filename length |
| 2 | N | filename | UTF-8 filename (e.g., `"0015.opus"`) |
| 2+N | 4 | file_size | Total file size in bytes (uint32 LE) |

#### FILE_END Frame

Signals the end of the current file with a full-file CRC32 for integrity verification.

```
[type:1][crc32:4]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x11` |
| 1 | 4 | crc32 | IEEE CRC32 of entire file data (uint32 LE) |

CRC32 is computed over all DATA frame payloads concatenated (i.e., the complete file data). Uses polynomial 0xEDB88320 (same as zlib.crc32 with initial value 0xFFFFFFFF).

#### TRANSFER_DONE Frame

Signals that all files in the session have been transferred.

```
[type:1][sid_len:1][session_id:sid_len][file_count:4]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x12` |
| 1 | 1 | sid_len | Session ID length |
| 2 | N | session_id | Session ID string (e.g., `"20260326120000"`) |
| 2+N | 4 | file_count | Total files transferred (uint32 LE) |

#### STREAM_START Frame

Signals the beginning of an RTC live stream (sent once after `AT+DOWNLOAD`
on an RTC session).

```
[type:1][sid_len:1][session_id:sid_len]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x13` |
| 1 | 1 | sid_len | Session ID length |
| 2 | N | session_id | Session ID string (e.g., `"20260326120000"`) |

#### STREAM_DATA Frame

One live Opus frame (20 ms of audio). Same layout as the DATA frame but on
an independent sequence space. Frames are emitted in capture order; when the
device is under BLE backpressure it **drops frames instead of blocking**.
Note that `seq` advances only after a frame is successfully handed to the
BLE link, so dropped frames do **not** consume sequence numbers: loss shows
up as missing frames, not as `seq` jumps. Receivers should still treat a
`seq` discontinuity as a protocol-drift indicator (defensive), not as a
device-side loss count.

```
[type:1][seq_lo:1][seq_hi:1][len_lo:1][len_hi:1][payload:N]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x14` |
| 1 | 2 | seq | Stream sequence number (uint16 LE, starts at 0) |
| 3 | 2 | len | Payload length (uint16 LE) |
| 5 | N | payload | One Opus packet |

#### STREAM_END Frame

Signals the end of the RTC stream.

```
[type:1][reason:1]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x15` |
| 1 | 1 | reason | `0`=stopped by AT+STOP, `1`=start timeout, `2`=BLE disconnect |

### 4.4 Transfer Flow

```
App                              Device
 │                                  │
 │─ AT+DOWNLOAD=20260326120000 ───>│
 │<─ {"ok":true} ──────────────────│
 │                                  │
 │  For each file in session:
 │                                  │
 │<─ FILE_START("0001.opus", 2400)─│
 │<─ DATA(seq=0, len=239, ...) ────│
 │<─ DATA(seq=1, len=239, ...) ────│
 │<─ DATA(seq=2, len=239, ...) ────│
 │<─ ...                          │
 │<─ DATA(seq=9, len=183, ...) ────│  Last chunk (<239)
 │<─ FILE_END(crc32=0xA1B2C3D4) ──│
 │                                  │
 │<─ FILE_START("0002.opus", 2400)─│
 │<─ DATA(seq=0, ...) ─────────────│
 │<─ ...                          │
 │<─ FILE_END(crc32=...) ──────────│
 │                                  │
 │<─ TRANSFER_DONE("20260326120000", 30)│
 │                                  │
```

**Key points:**
- All frames for a session are sent on the same File Data characteristic
- AT command responses continue to arrive on the Response characteristic during transfer
- The device can process AT commands (e.g., `AT+GSTAT`) concurrently with file transfer

### 4.5 Flow Control

File transfer runs in the background. AT commands can be sent during transfer:

**Supported during transfer:**
- `AT+GSTAT` — Query status (returns "TRANSMITTING" state with `state`, `session`, `total`, `bytes` fields)
- `AT+CANCEL` — Cancel transfer (thread-safe: handled in transfer thread)

> `AT+PAUSE`/`AT+RESUME` apply to **recording only**, not to transfers — there
> is no paused transfer state. The only transfer controls are `AT+CANCEL` and
> resume-via-`AT+DOWNLOAD=session:file` (Section 4.6).

**Example:**
```
App: AT+DOWNLOAD=20260326120000
Device: {"ok":true}
Device: <FILE_START frame>
Device: <DATA frames...>
App: AT+GSTAT  (Non-blocking!)
Device: {"ok":true, "data":{"state":"TRANSMITTING",...}}
Device: <DATA frames continue...>
Device: <FILE_END frame>
Device: <TRANSFER_DONE frame>
```

### 4.6 Resume from File

To resume a partially transferred session, use the colon syntax:

```
AT+DOWNLOAD=<session_id>:<start_file>
```

**Resume logic:**
1. Client queries session details: `AT+LIST=<session_id>`
2. Response includes `synced` count (e.g., 15 files already transferred)
3. Client calculates next file: `synced + 1` → file `0016.opus`
4. Client sends: `AT+DOWNLOAD=<session_id>:0016.opus`
5. Device transfers from `0016.opus` onwards

**Example:**
```
# Query synced count
AT+LIST=20260326120000
→ {"ok":true,"data":{"synced":15,"files":30,...}}

# Resume from file 0016.opus
AT+DOWNLOAD=20260326120000:0016.opus
→ {"ok":true}
```

### 4.7 Continuous Sync (Real-time)

When the device is actively recording, the client can start a transfer that continues until recording stops. This enables real-time file download during recording.

**Flow:**
1. Start recording: `AT+START=enhanced`
2. Immediately start download: `AT+DOWNLOAD=<session_id>`
3. Device streams files as they are written to SD card
4. When recording stops (`AT+STOP`), device sends `TRANSFER_DONE`
5. Client knows all files have been received

**Usage in tools:**
- `record.py` — real-time sync during recording
- `clip-web.py` — background sync task when recording starts
- Both use `SessionSync(continuous=True)`

### 4.8 RTC Live Streaming

RTC mode streams microphone audio live over BLE without writing anything to
the SD card. It favors low latency over completeness: the device keeps only a
small bounded queue of encoded frames and drops the oldest ones when the
consumer is absent or too slow.

**Preconditions:** BLE connected **and** the File Data characteristic CCCD
subscribed (notify enabled) before `AT+START=RTC`.

**Flow:**
1. Client connects and subscribes to File Data notifications
2. `AT+START=RTC` → response carries the session id, mic pipeline starts
   (device state broadcast: `"STREAMING"`). Frames are encoded immediately
   but only buffered (bounded, drop-oldest).
3. `AT+DOWNLOAD=<session_id>` → device **discards** whatever was queued
   before this point (RTC delivers "now" — pre-DOWNLOAD audio is never
   sent), sends `STREAM_START`, then `STREAM_DATA` frames in real time
4. `AT+STOP` → `STREAM_END` (reason 0), session torn down

**Pause/resume:** `AT+PAUSE` discards all buffered data and stops emission
(the mic pipeline keeps running); `AT+RESUME` continues from the current
frame. `AT+MARK` is rejected in RTC mode.

**Automatic teardown:** the session aborts itself (event `rtc`/`timeout`) if
`AT+DOWNLOAD` does not arrive within 5 s of `AT+START=RTC`, or immediately on
BLE disconnect.

**Notes:**
- RTC sessions never appear in `AT+LIST` (nothing is stored)
- Re-sending `AT+DOWNLOAD=<rtc_session>` while the stream runs is idempotent
  (answered ok, stream continues) — same rule as file transfer
- The stream shares the File Data characteristic with file transfer; the two
  are mutually exclusive in both directions (CLIP-015-002): `AT+START=RTC`
  and the RTC `AT+DOWNLOAD` answer `"Transfer active, stop it first"` while a
  file transfer runs, and a file `AT+DOWNLOAD` answers
  `"RTC stream active, stop it first"` while an RTC session is active
- Backpressure policy: dropped frames are counted, never retried. Because
  `seq` only advances on successful send, frame loss appears as missing
  frames (sequence discontinuities should not occur under current firmware
  and the reliable BLE link; treat any as protocol drift)

## 5. State Machines

### 5.1 Device State Machine

```
┌─────────────────────────────────────────────────────────────┐
│                      Global Device State                     │
├─────────────────────────────────────────────────────────────┤
│                                                             │
│  ┌──────────────┐                                          │
│  │ UNINITIALIZED│                                          │
│  └───────┬──────┘                                          │
│          │ boot complete                                    │
│          ▼                                                  │
│  ┌──────────────┐  AT+START/button RTC   ┌──────────┐       │
│  │     IDLE     │<────────────────────────│RECORDING │       │
│  └──┬───┬──────┘                        └─────┬────┘       │
│     │   │                                      │            │
│     │   │ AT+WIFI=on                             │ AT+STOP/   │
│     │   ▼                                      │ Long press │
│     │ ┌──────────────┐                          │            │
│     │ │  WIFI_SYNC  │                          │            │
│     │ └──────┬───────┘                          ▼            │
│     │        │                                      │            │
│     │        │ AT+WIFI=off                          │            │
│     │        ▼                                      │            │
│     │     IDLE                                    ┌─────┴────┐       │
│     │                                            │   IDLE   │       │
│     │ AT+DOWNLOAD                                  └──────────┘       │
│     │                                            │                    │
│     ▼                                            ▼                    │
│  ┌──────────────┐                                       │
│  │ TRANSMITTING │  (AT+CANCEL / completion / disconnect  │
│  └──────┬───────┘   → IDLE; no PAUSED transfer state)    │
│          │                                                │
│          │ AT+CANCEL / Error                              │
│          ▼                                                │
│  ┌──────────────┐                                       │
│  │    ERROR     │──────────────────────────────────────┘
│  └──────────────┘         Recovery / AT+REBOOT          │
│                                                             │
└─────────────────────────────────────────────────────────────┘
```

**States:**
- **UNINITIALIZED**: Booting, hardware initialization
- **IDLE**: Ready to record, transfer, or start WiFi
- **RECORDING**: Actively recording audio
- **TRANSMITTING**: Actively transferring file
- **WIFI_SYNC**: WiFi AP active, file transfer available
- **PAUSED**: Recording paused
- **ERROR**: Error state, requires intervention
- **OTA**: Defined for firmware-upload flows but never entered during an upload
  (DFU activity is tracked by a separate flag); button input is ignored while
  an upload runs

**Constraints:**
- Cannot start WiFi while recording (RECORDING → WIFI_SYNC is invalid)
- Cannot start recording while WiFi is active (WIFI_SYNC → RECORDING is invalid)
- Only IDLE state can transition to RECORDING or WIFI_SYNC

### 5.2 Recording State Machine

```
┌─────────────────────────────────────────────────────────┐
│                    Recording State                       │
├─────────────────────────────────────────────────────────┤
│                                                         │
│   ┌──────────┐   Button hold-release / AT+START        ┌────────┐│
│   │   IDLE   │ ─────────────────────────────> │RECORDING│
│   └──────────┘                                  └────┬───┘
│        ▲                                             │   │
│        │                Long press (1s) / AT+STOP    │   │
│        │ <───────────────────────────────────────────┘   │
│        │                                                     │
│   Short press (add bookmark - only during recording)        │
│                                                         │
└─────────────────────────────────────────────────────────┘
```

**Transitions:**
- IDLE → RECORDING: `AT+START` (SD or RTC) or a button hold-release (SD only — RTC is AT-only)
- RECORDING → IDLE: Long button press OR `AT+STOP`

**Recording-Specific Actions:**
- Short press during RECORDING: Add bookmark

### 5.3 Transfer State Machine

```
┌─────────────────────────────────────────────────────────┐
│                    Transfer State                        │
├─────────────────────────────────────────────────────────┤
│                                                         │
│   ┌──────────┐      AT+DOWNLOAD       ┌──────────────┐ │
│   │   IDLE   │ ──────────────────────>│ TRANSMITTING │ │
│   └──────────┘                        └──────┬───────┘ │
│         │                                │        │
│         │   AT+CANCEL / completion /     │        │
│         │   disconnect (auto-cancel) /   │        │
│         └──────── timeout ───────────────┘        │
│                                                         │
└─────────────────────────────────────────────────────────┘
```

**Transitions:**
- IDLE → TRANSMITTING: `AT+DOWNLOAD`
- TRANSMITTING → IDLE: `AT+CANCEL` OR completion OR timeout OR transport disconnect (auto-cancel)

> There is **no PAUSED transfer state**. `AT+PAUSE`/`AT+RESUME` act on
> recording only (Section 3.3.5). If the transport drops mid-transfer, the
> device cancels the transfer and returns to IDLE; the client resumes with
> `AT+DOWNLOAD=<session_id>:<next_file>` (Section 4.6).

### 5.4 Connection State Machine

```
┌─────────────────────────────────────────────────────────┐
│                   BLE Connection State                  │
├─────────────────────────────────────────────────────────┤
│                                                         │
│   ┌─────────────┐                                      │
│   │ DISCONNECTED│<─────────────────────────┐           │
│   └──────┬──────┘                          │           │
│          │                                 │           │
│          │ Connect / Auto-advertise        │           │
│          ▼                                 │           │
│   ┌─────────────┐                          │           │
│   │  CONNECTING │                          │           │
│   └──────┬──────┘                          │           │
│          │                                 │           │
│          │ Connected                       │           │
│          ▼                                 │           │
│   ┌─────────────┐   Pairing required? ┌───┴──────┐    │
│   │  CONNECTED  │ ──────────────────>│  PAIRING  │    │
│   └──────┬──────┘                    └─────┬─────┘    │
│          │                                 │          │
│          │ Paired                          │          │
│          ▼                                 │          │
│   ┌─────────────┐                          │          │
│   │   BONDED    │<─────────────────────────┘          │
│   └──────┬──────┘                                     │
│          │                                             │
│          │ Disconnect / AT+PAIR=reset                  │
│          └─────────────────────────────────────────────┘
│                                                         │
└─────────────────────────────────────────────────────────┘
```

**States:**
- **DISCONNECTED**: Not connected, advertising
- **CONNECTING**: Connection in progress
- **CONNECTED**: Connected but not paired
- **PAIRING**: Pairing process active
- **BONDED**: Connected and bonded (secure)

## 6. Data Formats

### 6.1 On-Card Recording Layout

Recordings use one fixed FAT32 layout:

```
/SD:/REC/YYYYMMDD/HH/MM/SS/
  session.json
  marks.bin
  0/0001.opus
```

`YYYYMMDDHHMMSS` remains the session ID exposed by `AT+LIST`, `AT+DOWNLOAD`,
and `AT+DELETE`; `SS` is its final two digits. Segment files are placed in
numbered group directories, with at most `CONFIG_CLIP_STORAGE_FILES_PER_GROUP`
files in each group. The former `/SD:/REC/<session_id>/` layout is unsupported.

### 6.2 Session Metadata (session.json)

Stored in each session directory, contains session information, sync progress, and audio format.

**Created**: When recording starts (session is created)
**Updated**: When recording stops (duration, files updated) and when transfer ends (synced count)

```json
{
  "id": "20240203100000",
  "duration": 600,
  "files": 30,
  "synced": 15,
  "channels": 1,
  "sample_rate": 16000,
  "mode": "mono"
}
```

**Fields:**
- `id`: Session ID (timestamp format: YYYYMMDDHHMMSS, 14 digits)
- `duration`: Recording length in seconds (0 while recording)
- `files`: Total number of audio files in session (0 while recording)
- `synced`: Number of files that have been successfully transferred
- `channels`: Audio channels (currently 1 for both presets; 2 is reserved)
- `sample_rate`: Sample rate in Hz (e.g., 16000)
- `mode`: Audio-layout string written by the recorder (`"mono"` currently;
  `"stereo"` reserved). It does **not** identify the AT+MODE preset — use
  `channels` for decoder setup. (Historical docs said "normal"/"enhanced"; the
  current firmware writes the audio mode string instead.)

**Purpose:**
- Track transfer progress for resume functionality
- Store audio format for proper decoding/playback
- Enable cleanup of already-transferred files
- Support disconnect/reconnect scenarios

**Example Usage:**
```
# Session has 30 files, 15 have been transferred
# Audio is mono (1 channel) at 16kHz for both presets; the mode field is "mono"
# Next transfer should start from file 0016.opus
AT+DOWNLOAD=20240203100000:0016.opus
```

### 6.3 Bookmark Data (marks.bin)

Binary format for efficient bookmark storage.

**Header (6 bytes):**
```
[4 bytes magic: "BMRK"]
[2 bytes count: uint16_t]
```

**Entry (4 bytes each, `count` entries):**
```
[4 bytes offset: uint32 - seconds from session start]
```

Only the offset is stored — there is no timestamp, file index, or note field.

**Usage:**
- Stored on device: `/SD:/REC/YYYYMMDD/HH/MM/SS/marks.bin` (bucketed layout, Section 6.1)
- Created when session starts
- Updated when bookmarks are added (in-memory, flushed on save)

### 6.4 Bookmarks JSON (bookmarks.json)

JSON format exported after sync for frontend visualization.

**File location:** `recordings/{session_id}/bookmarks.json`

**Format:**
```json
[
  {"offset": 30},
  {"offset": 60},
  {"offset": 90}
]
```

**Fields per bookmark:**
- `offset`: Seconds from session start (for positioning in merged audio)

> Bookmarks store only the offset — there is no note text.

**Usage:**
- Generated by sync tools (sync.py, record.py)
- Used by frontend to display markers on audio timeline
- Position calculation: `byte_offset = offset * sample_rate * channels * bytes_per_sample`

### 6.5 Opus Frame Format

Each Opus file is a sequence of frames:

```
[2 bytes length][Opus frame data][2 bytes length][Opus frame data]...
```

- **Length**: uint16, little-endian
- **Frame data**: Raw Opus encoded bytes
- **Frame size**: Typically 20ms @ 16kHz = 320 samples

> **Playback note:** the recorded `NNNN.opus` files are this raw
> length-prefixed Opus container — **not** Ogg Opus or WebM. Standard players
> will not play them as-is. Use the reference tooling to convert:
> `applications/clip/tests/clip/codec.py` (`convert_to_ogg_opus()`, wraps the
> raw frames into a valid Ogg Opus file) or
> `applications/clip/tests/tools/decode_opus.py` (decodes directly to WAV).
> Decoder parameters (sample rate, channel count) come from the session's
> `session.json` (`sample_rate`, `channels` fields, Section 6.2).

### 6.6 Transfer Marker

There is **no** `.transferred` marker file. Transfer progress is persisted as
the `synced` file count inside the session's `session.json` (Section 6.2,
updated after each successful transfer, stored at
`/SD:/REC/YYYYMMDD/HH/MM/SS/session.json`).

**Purpose:**
- Marks how many files were successfully transferred (resume point)
- Used by auto-delete policy and the untransferred-session indicator

## 7. Notifications and Events

### 7.1 Unsolicited Notifications

The device sends unsolicited notifications via the Response characteristic for important events.

#### 7.1.1 Recording State Change

Sent when recording state changes (start, stop, pause, resume). Uses `"event":"state"` to distinguish from AT command responses.

```json
{"event":"state","state":"RECORDING","session":"20240203100000"}
```

**Trigger:** Persistent recording starts with `AT+START` or a button
hold-release; RTC streaming starts with `AT+START=rtc` (AT only).

```json
{"event":"state","state":"IDLE","session":"20240203100000","duration":600}
```

**Trigger:** Recording stops (AT+STOP or button long press). `duration` is in seconds.

```json
{"event":"state","state":"PAUSED","session":"20240203100000"}
```

**Trigger:** Recording paused (AT+PAUSE)

```json
{"event":"state","state":"RECORDING","session":"20240203100000"}
```

**Trigger:** Recording resumed (AT+RESUME)

**Fields:**
- `event`: Always `"state"` for state change events
- `state`: New state — `"RECORDING"`, `"IDLE"`, or `"PAUSED"`
- `session`: Session ID
- `duration`: Recording duration in seconds (only present on stop/IDLE)

**Notes:**
- Sent on the Response Send characteristic (same as AT responses)
- Distinguish from AT responses by checking for the `"event"` field
- Not sent if BLE is not connected or notifications are not enabled
- Triggered by both AT commands and button events

#### 7.1.2 Bookmark Mark Event

Sent when a bookmark is added during recording.

```json
{"event":"mark","session":"20240203100000","mark_count":3}
```

**Trigger:** Bookmark added (AT+MARK or button short press)

**Fields:**
- `event`: Always `"mark"` for bookmark events
- `session`: Session ID
- `mark_count`: Total number of bookmarks in the session after this mark

#### 7.1.3 Connection / WiFi / USB / Storage Events

Other state-change events use the generic two-field form
`{"event":"<name>","status":"<status>"}` (built by `ble_notify_event`):

| `event` | `status` | Trigger |
|---------|----------|---------|
| `ble` | `connected` / `disconnected` | A central connects / disconnects |
| `wifi` | `on` / `off` | WiFi AP started / stopped (manual or auto-off) |
| `usb` | `on` / `off` | USB CDC enabled / disabled (cable, 10-min auto-off, or `AT+USB`) |
| `storage` | `full` | SD card crosses the storage-full threshold; recording is refused |
| `rtc` | `timeout` | RTC session aborted — no `AT+DOWNLOAD` within the start timeout (Section 4.8) |
| `battery` | `low` | Raw SoC crossed 3% (or 3.45V): active recording stopped gracefully, new recordings refused until charge/recovery |
| `poweroff` | `failed` | Power-off rejected (ship mode refused); device recovered |

This is the complete list of `ble_notify_event` sources.

Example:
```json
{"event":"usb","status":"on"}
```

> Distinguish notifications from AT responses by the presence of the `"event"`
> field. There is no generic `battery_low` / `storage_low` / `error` push
> notification; low battery is shown on the OLED only.

### 7.2 Audio Visualization Data

Real-time audio energy data is sent via the Audio Visualization characteristic (`0x6E400005`), not as a JSON event. See Section 2.2.4 for the data format.

### 7.3 BLE Event Notifications

Connection, WiFi, USB, and storage events are documented in Section 7.1.3 —
they all use the generic `{"event":"<name>","status":"<value>"}` form (e.g.
`{"event":"ble","status":"connected"}`) on the Response Send characteristic.
There is no separate `{"ok":true,"event":"connected"}` message format.

**Client handling:** When receiving a JSON message on the Response Send characteristic, check for the `"event"` key. If present, the message is an event notification rather than a command response.

## 8. Error Handling

### 8.1 Error Response Format

Every error is a JSON object with `"ok": false` and a human-readable `"msg"`
string. **There are no numeric error codes** — handlers return only the message.

```json
{
  "ok": false,
  "msg": "Human-readable error message"
}
```

### 8.2 Common Error Messages

These message strings appear across commands (exact text from the handlers):

| Message | Typical cause |
|---------|---------------|
| `SD card not mounted` | SD not present / not mounted when a storage command runs |
| `Failed to list sessions` | SD I/O error enumerating sessions |
| `Session not found` | Unknown session id |
| `cannot delete active session` | `AT+DELETE` on the active session |
| `Invalid session ID` | Malformed id |
| `Already recording or invalid state` | `AT+START` while recording |
| `No active session` / `Not recording` | `AT+STOP`/`AT+MARK`/`AT+PAUSE` with nothing running |
| `Not paused` | `AT+RESUME` while not paused |
| `Transfer already in progress` | `AT+DOWNLOAD` for a different session/transport while one is active — answered immediately; re-issuing the SAME session+transport answers ok and continues |
| `No active transfer` | `AT+CANCEL` with nothing transferring |
| `Mode must be normal or enhanced` | Bad `AT+MODE` value |
| `Brightness must be 0-255` | `AT+BRIGHTNESS` out of range |
| `Log mode must be off, info or debug` | Bad `AT+LOG` value |
| `Debug log not available in this build` | `AT+LOG=debug` on production (DBG not compiled; use `info` or the debug image) |
| `Cannot format while recording` | `AT+FORMAT` while recording |
| `Recording in progress, stop first` | `AT+USB`/`AT+WIFI` blocked by active recording |
| `Cannot start WiFi in current state` | `AT+WIFI=on` while recording/transferring |

### 8.3 Recovery

- **Storage errors** (`SD card not mounted`, list/format failures): reseat or
  replace the SD card; the SD stack lazily remounts on next access.
- **State errors** (`Already recording`, `Transfer already in progress`): stop
  the active operation first (`AT+STOP` / `AT+CANCEL`).
- **Persistent/hung state**: `AT+REBOOT`, or hold the button to power off into
  ship mode and repower.

## 9. Timing and Constraints

### 9.1 Command Timeouts

| Operation | Timeout |
|-----------|---------|
| Command processing | 5 seconds |
| File open | 2 seconds |
| Recording start | 3 seconds |
| Factory reset | 10 seconds |
| Reboot | 5 seconds |

### 9.2 Transfer Timeouts

| Operation | Timeout |
|-----------|---------|
| Transfer start | 10 seconds |
| Between chunks | 30 seconds |
| Total transfer | 1 hour |

### 9.3 Rate Limiting

To prevent BLE congestion:
- **Max commands per second**: 10
- **Min interval between notifications**: 20ms

### 9.4 Buffer Sizes

| Buffer | Size |
|--------|------|
| Command buffer | 512 bytes |
| Response buffer | 512 bytes |
| File chunk buffer | 4096 bytes (compile-time via Kconfig) |
| Audio buffer | 32KB |
| SD card buffer | 4KB |

## 10. Security Considerations

### 10.1 Authentication

**LE Secure Connections (mandatory)**
- Uses Elliptic Curve Diffie-Hellman (ECDH)
- Association method is **Just Works** (device has no input/output for
  passkey display or numeric comparison; the device auto-confirms pairing)
- Consequently pairing is unauthenticated — MITM protection is *not* provided
  by the pairing process itself; physical proximity at pairing time is assumed

### 10.2 Encryption

**AES-128 CCM (mandatory)**
- All BLE traffic encrypted
- Keys derived from pairing process
- Bonded devices store keys for reconnection

### 10.3 Authorization

**Single Bond Policy**
- Device stores bond for one central device
- New pairing clears previous bond
- AT+PAIR=reset clears bond manually (also formats the SD card for privacy, then reboots)

## 11. Command Sequences

### 11.1 Typical Recording Workflow

```
1. Connect: App discovers device, connects, pairs
2. Check status: AT+GSTAT
3. Set mode: AT+MODE=enhanced
4. Start recording: AT+START
5. [Optional] Add bookmarks: AT+MARK=Important point
6. Stop recording: AT+STOP
7. [Later] Sync session (see 11.2)
```

### 11.2 Complete Sync Workflow

```
1. List sessions: AT+LIST
2. For each session:
   a. Get session info: AT+LIST=<session>  (includes synced count, audio format)
   b. Get bookmarks: AT+MARKS=<session>
   c. Download: AT+DOWNLOAD=<session>
   d. Receive binary frames (FILE_START → DATA → FILE_END per file)
   e. Receive TRANSFER_DONE frame
   f. Verify file CRC32 from FILE_END frames
3. Optionally delete session: AT+DELETE=<session>
```

### 11.3 Error Recovery Sequences

**Transfer Failure Recovery:**
```
1. Detect error (disconnect or timeout)
2. Device automatically cancels transfer on disconnect
3. Wait for reconnection (auto-reconnect)
4. Query session: AT+LIST=<session_id> (get synced count)
5. Resume from next file: AT+DOWNLOAD=<session_id>:<next_file>
```

**SD Card Error Recovery:**
```
1. Detect error: {"ok":false,"msg":"SD card not mounted"}
2. Stop current operation
3. Reinsert SD card
4. Wait for detection
5. Retry operation
```

## 12. Design Notes

**Notes:**
- New commands are additive (old apps ignore unknown events)
- Optional fields can be added to responses
- Bitrate and complexity are mode-specific (configured at build time via Kconfig), not individually configurable at runtime
- Transfer chunk size is compile-time (`CONFIG_CLIP_TRANSFER_CHUNK_SIZE`)
- AGC is not supported (SpeexDSP FIXED_POINT build limitation)

## Appendix A: Complete Command Reference

### Quick Reference Table

| Command | Type | Purpose | Section |
|---------|------|---------|---------|
| AT+GSTAT | EXEC | Get device status | 3.3.1 |
| AT+TIME | GET/SET | System time | 3.3.1 |
| AT+VERSION | EXEC | Version info | 3.3.1 |
| AT+BATT | EXEC | Battery status (%, charging, mV, °C) | 3.3.1 |
| AT+STORAGE | EXEC/GET | SD storage statistics | 3.3.1 |
| AT+DEVICE | EXEC/GET | Device name | 3.3.7 |
| AT+START | EXEC/SET | Start recording | 3.3.2 |
| AT+STOP | EXEC | Stop recording | 3.3.2 |
| AT+MARK | EXEC/SET | Add bookmark | 3.3.2 |
| AT+LIST | GET/SET | List sessions/files | 3.3.3 |
| AT+DELETE | SET | Delete session | 3.3.3 |
| AT+MARKS | GET/SET | Get bookmarks | 3.3.3 |
| AT+DOWNLOAD | SET | Download file | 3.3.4 |
| AT+PAUSE | EXEC | Pause recording | 3.3.5 |
| AT+RESUME | EXEC | Resume recording | 3.3.5 |
| AT+CANCEL | EXEC | Cancel transfer | 3.3.5 |
| AT+FORMAT | EXEC | Format SD card | 3.3.7 |
| AT+POWEROFF | EXEC | Power off device | 3.3.7 |
| AT+WIFI | EXEC/GET/SET | WiFi AP control | 3.3.7 |
| AT+USB | GET/SET | USB CDC+MSC control | 3.3.7 |
| AT+MODE | GET/SET | Recording mode | 3.3.7 |
| AT+BRIGHTNESS | GET/SET | OLED brightness | 3.3.7 |
| AT+PAIR | GET/SET | BLE pairing | 3.3.7 |
| AT+FACTORY | SET | Factory reset | 3.3.7 |
| AT+REBOOT | EXEC | Reboot | 3.3.7 |
| AT+NAME | GET/SET | User device name (≤256 bytes) | 3.3.7 |
| AT+LOG | GET/SET | SD log backend (off/info/debug) | 3.3.7 |
| AT+DFU | EXEC | Reboot into MCUboot DFU/recovery | 3.3.7 |
| AT+WIFICFG | GET/SET | WiFi channel / reg domain | 3.3.7 |

## Appendix B: Example Sessions

### Session 1: First Time Setup

```
App: AT+GSTAT
Device: {"ok":true,"data":{"state":"IDLE","battery":100,"charging":false,...}}

App: AT+TIME=1706918430
Device: {"ok":true}

App: AT+MODE=enhanced
Device: {"ok":true}
```

### Session 2: Recording and Transfer

```
App: AT+START
Device: {"ok":true,"data":{"session":"20240203100000",...}}
Device: {"event":"state","state":"RECORDING","session":"20240203100000"}

[Recording in progress, Audio Vis data streaming on char 0x6E400005...]

App: AT+MARK=Important point
Device: {"ok":true,"data":{"timestamp":1706918430,...}}
Device: {"event":"mark","session":"20240203100000","mark_count":1}

App: AT+STOP
Device: {"ok":true,"data":{"duration":600,...}}
Device: {"event":"state","state":"IDLE","session":"20240203100000","duration":600}

App: AT+LIST
Device: {"ok":true,"data":{"total":1,"sessions":[...]}}

App: AT+DOWNLOAD=20240203100000
Device: {"ok":true}
Device: <FILE_START "0001.opus" size=2400>
Device: <DATA seq=0 len=239 payload=...>
Device: <DATA seq=1 len=239 payload=...>
...
Device: <FILE_END crc32=0xA1B2C3D4>
Device: <FILE_START "0002.opus" size=2400>
Device: <DATA seq=0 ...>
...
Device: <FILE_END crc32=...>
Device: <TRANSFER_DONE "20240203100000" count=30>
```

## Appendix C: Performance Characteristics

### BLE Transfer Rates

| MTU | Throughput | 1MB Time |
|-----|------------|----------|
| 23 | ~8 KB/s | ~2m 5s |
| 247 | ~22 KB/s | ~46s |
| 517 | ~28 KB/s | ~36s |

**Optimal Configuration:** MTU 517

### WiFi UDP Transfer Rates

| Scenario | Throughput | 1MB Time |
|----------|------------|----------|
| Typical WiFi | ~500 KB/s | ~2s |

### Memory Usage

| Component | Usage |
|-----------|-------|
| Audio buffer | 32 KB |
| Opus encoder | 20 KB |
| SpeexDSP | 10 KB |
| Transfer buffer | 4 KB |
| BLE stack | ~50 KB |
| Total fixed | ~116 KB |

**Available heap:** ~32 KB from 192 KB non-secure SRAM

## Appendix D: WiFi UDP Transfer Protocol

The WiFi UDP transport provides high-speed local file transfer when the device is in WiFi AP mode. It uses the same binary frame protocol as BLE (Section 4) with additional frames for reliability and keepalive.

### D.1 WiFi AP Configuration

| Parameter | Value |
|-----------|-------|
| SSID | `ClipAP_XXXX` (last 4 hex digits of chip ID) |
| Password | Per-device random (8 chars, generated at first boot) |
| IP Address | `192.168.4.1` |
| UDP Port | `8089` |
| Protocol | UDP |

### D.2 Frame Types

| Type | Hex | Direction | Description |
|------|-----|-----------|-------------|
| DATA | `0x01` | Device→Client | File data (with per-frame CRC32) |
| FILE_ACK | `0x03` | Client→Device | File verification result |
| FILE_START | `0x10` | Device→Client | Begin file transfer |
| FILE_END | `0x11` | Device→Client | End file (full-file CRC32) |
| TRANSFER_DONE | `0x12` | Device→Client | All files complete |
| AT_RESP | `0x20` | Device→Client | AT command response (JSON) |
| HEARTBEAT | `0x30` | Client→Device | Keepalive (client-originated) |

> RTC live-stream frames (`0x13`–`0x15`, Section 4.3) are BLE-only and are
> not defined for the UDP transport.

### D.3 BLE vs WiFi UDP Comparison

| | BLE | WiFi UDP |
|---|---|---|
| AT command | BLE Write char | UDP plain text `"AT+XXX\n"` |
| AT response | BLE Notify (JSON) | UDP AT_RESP frame (`0x20`) |
| DATA header | 5 bytes | 9 bytes (+4 CRC32) |
| Per-frame CRC | None (link layer) | IEEE CRC32 per frame |
| FILE_ACK | None | Yes (CRC mismatch → retransmit) |
| Heartbeat | None | ~200 ms during transfer, 30s idle timeout |
| Throughput | ~15 KB/s | ~500 KB/s |

### D.4 Frame Formats (UDP-specific differences)

#### DATA Frame (UDP)

```
[type:1][seq_lo:1][seq_hi:1][len_lo:1][len_hi:1][crc32:4][payload:N]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x01` |
| 1 | 2 | seq | Sequence number (uint16 LE, wraps at 4096) |
| 3 | 2 | len | Payload length (uint16 LE) |
| 5 | 4 | crc32 | IEEE CRC32 of payload (uint32 LE) |
| 9 | N | payload | Raw Opus data |

**Header size:** 9 bytes (4 bytes larger than BLE due to per-frame CRC32)
**Max payload:** 1024 bytes

#### FILE_ACK Frame (Client→Device)

**Legacy ACK form (2 bytes):**
```
[type:1][result:1]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x03` |
| 1 | 1 | result | `0x00` = CRC OK, `0x01` = CRC mismatch |

**Selective-NACK form (result = `0x01` with bitmap):**
```
[type:1][result:1][total_seqs:2][missing_bitmap:N]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x03` |
| 1 | 1 | result | `0x01` (CRC mismatch) |
| 2 | 2 | total_seqs | Total DATA sequence numbers in the file (uint16 LE) |
| 4 | N | missing_bitmap | Bitmap of missing sequence numbers: bit `i` set = seq `i` not received (LSB-first, 1 byte per 8 seqs) |

Sent by client after receiving FILE_END. With the bitmap, the device
retransmits only the missing DATA frames (selective repair); without a bitmap
(legacy 2-byte form or empty bitmap), it retransmits the whole file (up to 3
retries).

#### AT_RESP Frame

```
[type:1][len_lo:1][len_hi:1][json_data:N]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x20` |
| 1 | 2 | len | JSON response length (uint16 LE) |
| 3 | N | json_data | JSON response text |

#### HEARTBEAT Frame (Client→Device keepalive)

```
[type:1][timestamp:4]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x30` |
| 1 | 4 | timestamp | Uptime in milliseconds (uint32 LE) |

**Client interval:** ~200 ms during an active transfer (keeps the phone's WiFi
radio out of power-save); sent as a general keepalive when idle (the reference
client uses ~5 s)
**Timeout:** 30 seconds without activity on the UDP socket (any frame counts) —
the device drops the connection (`CONFIG_CLIP_UDP_CONNECTION_TIMEOUT_MS`)
**Note:** the device only receives heartbeats; it does not originate them.

### D.5 AT Command Format (UDP)

AT commands are sent as plain text over UDP (no binary framing):

```
AT+GSTAT\n
AT+LIST\n
AT+DOWNLOAD=20260326120000\n
```

The trailing newline (`\n`) is required.

### D.6 Shared Frame Formats

FILE_START, FILE_END, and TRANSFER_DONE frames use the same format as BLE (see Section 4.3).

### D.7 Transfer Flow (UDP)

```
Client                            Device (192.168.4.1:8089)
 │                                  │
 │─ AT+DOWNLOAD=20260326120000\n ─>│
 │<─ AT_RESP({"ok":true,...}) ─────│
 │                                  │
 │  For each file:
 │<─ FILE_START("0001.opus", 2400)─│
 │<─ DATA(seq=0, len=1024, ...) ───│
 │<─ DATA(seq=1, len=1024, ...) ───│
 │<─ ...                          │
 │<─ FILE_END(crc32=0xA1B2C3D4) ──│
 │─ FILE_ACK(0x00) ──────────────>│  CRC OK
 │                                  │
 │  (If CRC mismatch:)
 │<─ FILE_END(crc32=...) ──────────│  Retransmit
 │─ FILE_ACK(0x01) ──────────────>│  CRC NACK
 │                                  │
 │<─ TRANSFER_DONE("20260326...", 30)│
 │                                  │
```
## Appendix E: Button Events

The device has a single user button (GPIO1.15, active-low) with multi-level press detection.

### E.1 Button Actions

| Action | Trigger | Behavior |
|--------|---------|----------|
| Single Click | Press & release (< 1s) | Context-dependent (see below) |
| Long Press | Hold > 1s | Start/stop recording, confirm with vibration |
| Long Press Level 1/2/3 | Continue holding > 2s/3s/4s | Power off screen (cancel on release) |
| Release | Button released | Execute deferred action or power off |
| Double Click | Two quick presses | Reserved (no action) |

### E.2 Single Click Behavior

| Current State | Action |
|---------------|--------|
| RECORDING | Add bookmark |
| PAUSED | Add bookmark |
| IDLE | Show status bar (timed) |
| WIFI_SYNC | Show status bar (timed) |
| ERROR | Show status bar (timed) |

### E.3 Long Press Behavior

**Recording active:**
1. At 1s hold → Stop recording immediately + vibrate
2. Continue holding → Enter power-off flow

**Idle / Error / WiFi Sync:**
1. At 1s hold → Vibrate to confirm threshold
2. Continue holding → Enter power-off flow
3. On release before power-off levels → Start recording

**Charging:** Power-off is blocked. Long press levels are ignored.

### E.4 Power-Off Flow

1. Long press reaches Level 1 (> 2s hold) → Power-off screen displayed
2. User releases button → Device enters ship mode (ultra-low power)
3. If user releases before Level 1 → Action canceled, no power-off

### E.5 State Change Notifications

Button actions that change state send unsolicited notifications:

| Action | Notification |
|--------|-------------|
| Start recording | `{"event":"state","state":"RECORDING",...}` |
| Stop recording | `{"event":"state","state":"IDLE",...}` |
| Add bookmark | `{"event":"mark","session":"...","mark_count":N}` |


## Appendix F: Extending the Protocol — Adding a New AT Command

This is the copy-paste walkthrough for adding a new command to the firmware.
Example: a hypothetical `AT+PING` that returns `{"ok":true,"data":{"pong":true}}`.

All commands are registered in `applications/clip/src/at_commands.c`, inside
`at_commands_register()`. There is no array — each command is a
`static const struct at_command` registered individually with
`at_server_register_cmd()`.

**Handler signature** (`applications/clip/include/at_server.h`):

```c
typedef int (*at_cmd_handler_t)(struct at_cmd_ctx *ctx, char *response, size_t len);
```

- `ctx->name` / `ctx->type` / `ctx->args` carry the parsed command (args is
  the raw string after `=`, or NULL).
- The handler writes the JSON response (and trailing `\n`) into `response`
  and returns the number of bytes written; return an `AT_ERR_*` code
  (e.g. `AT_ERR_PARAM`, `AT_ERR_NOMEM`) on failure — the server then sends
  the error JSON itself.

**1. Write the handler** (anywhere above `at_commands_register()`):

```c
/* PING - connectivity test */
static int cmd_ping_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    int n = snprintf(response, len, "{\"ok\":true,\"data\":{\"pong\":true}}");
    if (n < 0 || n >= len - 2) {
        return AT_ERR_NOMEM;
    }
    response[n] = '\n';
    return n + 1;
}
```

For responses with a `"msg"` or dynamic `"data"`, prefer the existing helper
`create_json_response(bool success, const char *message, const char *data_json, char *response, size_t len)`
(it builds `{"ok":true|false}` plus optional `,"msg":"..."` and `,"data":<raw json>`
— pass `data_json` as a rendered JSON fragment string).

**2. Register it** in `at_commands_register()`:

```c
    /* PING - connectivity test */
    static const struct at_command ping_cmd = {
        .name = "PING",
        .flags = AT_CMD_EXEC,
        .handler = cmd_ping_handler,
    };
    err = at_server_register_cmd(&ping_cmd);
    if (err) return err;
```

`struct at_command` fields in order: `name`, `flags` (`AT_CMD_SET`,
`AT_CMD_QUERY`, `AT_CMD_EXEC` — see `at_server.h`), `handler`.

**3. Build, flash, test:**

```sh
west build --build-dir build-clip --board clip/nrf5340/cpuapp applications/clip
west flash --build-dir build-clip && nrfutil device reset   # --reset does NOT work on this board
python applications/clip/tests/tools/ble_terminal.py        # then type PING or AT+PING
```

`ble_terminal.py` auto-prepends `AT+` if the input doesn't already start with
`AT+`, so `PING` and `AT+PING` are equivalent. The same command also works
over UDP (`udp_terminal.py`) and USB CDC since all transports feed one AT
server.

**4. Document it** in this file — add the full command section under 3.3.x
and a row in the Appendix A quick reference table, in the same PR.

## Appendix G: BLE OTA for Client Developers

For mobile apps implementing in-app firmware update.

**Transport.** The running application exposes the standard mcumgr SMP
service over BLE (`CONFIG_NCS_SAMPLE_MCUMGR_BT_OTA_DFU=y` in
`applications/clip/prj.conf`, which selects Zephyr's `MCUMGR_TRANSPORT_BT`):

- Service UUID: `8D53DC1D-1DB7-4CD3-868B-8A527460AA84`
- Characteristic (write + notify): `DA2E7828-FBCE-4E01-AE9E-261174997C48`

Speak plain mcumgr/SMP (CBOR-encoded image management group) over that
characteristic — the same protocol `mcumgr` / `newtmgr` clients use.

**No bootloader reboot needed.** Image upload happens into the secondary slot
while the application keeps running. The device is dual-image
(`CONFIG_MCUMGR_GRP_IMG_UPDATABLE_IMAGE_NUMBER=2`): image 0 = application
core, image 1 = network core.

**Swap semantics — important.** This board's MCUboot runs in **overwrite-only
mode** (`MCUBOOT_MODE_OVERWRITE_ONLY` is the board default in
`boards/seeed/clip/Kconfig.sysbuild`). That means:

- There is **no image-test / image-confirm / automatic revert**. The classic
  mcumgr "test then confirm" dance does not apply.
- After upload completes, send the mcumgr reset (OS group) — on reboot
  MCUboot overwrites the primary slot with the new image and boots it
  **immediately and unconditionally**. A bad image cannot roll back.

**Which artifact to upload:**

- `clip-<ver>-ota.zip` (the sysbuild `dfu_application.zip`) — multi-image
  package containing app core **and** network core images. Preferred.
- `clip-<ver>-signed.bin` — application-core image only.

Both are attached to each GitHub Release. Host-tool procedures (mcumgr CLI,
nRF Connect, USB serial DFU fallback) are covered in
[`docs/usb_dfu.md`](usb_dfu.md).
