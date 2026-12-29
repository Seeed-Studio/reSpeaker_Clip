---
description: "The binary frames of a BLE file transfer from the reSpeaker Clip: FILE_START, DATA, FILE_END, TRANSFER_DONE, resume, and the on-device file formats."
---

# BLE File Transfer


Recordings are downloaded as **binary frames** on the File Data characteristic
(`0x6E400004`), not as JSON. This page defines the frame types, the transfer
flow with resume, the live-streaming (RTC) frames, and the on-device file
formats the frames carry. For the Wi-Fi path see [UDP File Transfer](udp.md).

<figure>
  <img src="../assets/diagrams/ble-transfer-sequence.svg" alt="Sequence: AT+DOWNLOAD, then per file FILE_START, DATA frames, FILE_END with CRC32, finally TRANSFER_DONE">
  <figcaption>A download, file by file.</figcaption>
</figure>


## 4. File Transfer Protocol (BLE Binary Frame)

### 4.1 Overview

File transfer uses a binary frame protocol over the File Data characteristic (`0x6E400004`). Each BLE notification carries one binary frame, identified by the first byte (frame type). This protocol is shared with the Wi-Fi UDP transport (see [UDP File Transfer](udp.md)), with minor differences.

### 4.2 Frame Types

| Type | Hex | Direction | Description |
|------|-----|-----------|-------------|
| DATA | `0x01` | Device→App | File data chunk |
| FILE_START | `0x10` | Device→App | Begin file transfer |
| FILE_END | `0x11` | Device→App | End file (with full-file CRC32) |
| TRANSFER_DONE | `0x12` | Device→App | All files complete |
| STREAM_START | `0x13` | Device→App | Begin RTC live stream (BLE or UDP) |
| STREAM_DATA | `0x14` | Device→App | RTC live Opus frame (BLE or UDP) |
| STREAM_END | `0x15` | Device→App | End RTC live stream (BLE or UDP) |

**BLE-specific behavior:**
- No per-frame CRC (BLE link layer guarantees reliable delivery)
- No FILE_ACK (no retransmission needed)
- No HEARTBEAT (BLE connection management handles keepalive)
- `STREAM_*` frames use the same wire format on BLE and Wi-Fi UDP (`AT+START=rtc` over UDP requires Wi-Fi to be up and runs without SpeexDSP)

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

Ends the transfer. After a complete download it follows the last file's
`FILE_END` and every file of the session has been acknowledged.

```
[type:1][sid_len:1][session_id:sid_len][file_count:4]
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 1 | type | `0x12` |
| 1 | 1 | sid_len | Session ID length |
| 2 | N | session_id | Session ID string (e.g., `"20260326120000"`) |
| 2+N | 4 | file_count | Last completed transfer position (uint32 LE), zero if none |

The frame carries **no status**. Cancellation and errors can also produce
`TRANSFER_DONE`. A resume from file 3 can end at position 3 even when the
client never received files 1 and 2. Before deleting a session, check every
expected filename, length and CRC against the files saved locally.

For new transfers, the device advances `synced` only over a contiguous run
starting at file 1 or extending the previously saved prefix. Downloading
only file 3 of a new session leaves `synced` at 0. A replay of file 1
preserves an existing prefix of 2. Recovery of an interrupted recording
resets the prefix because rescanning can change the file set.

When a segment ends inside a length field or payload, the device still
sends the original bytes, including the incomplete tail. It keeps the
saved sync position before that segment so cleanup can preserve the
recording. Keep the original download and use the complete frames for
playback. The framing check cannot detect corruption inside a packet.

BLE tracks successful sends of the file end frame. It cannot confirm that
the client saved the file. Resume from the first missing local file when
local data and device progress disagree.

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
- The device answers AT commands (e.g., `AT+GSTAT`) while the transfer runs: the reply does not wait for the download to end

### 4.5 Flow Control

File transfer runs in the background. AT commands can be sent during transfer:

**Supported during transfer:**
- `AT+GSTAT` — Query status. The device state does not change for a download
  (it stays `IDLE`, or `RECORDING`); the progress is the DATA stream itself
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
Device: {"ok":true, "data":{"state":"IDLE",...}}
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

#### Byte resume

With firmware supporting byte resume, a receiver can reconnect over BLE or
UDP and request the remaining bytes of a closed recording. Keep only a
contiguous prefix. If its length is `n`, compute `zlib.crc32(prefix)` and send
`AT+DOWNLOAD=<session_id>:<start_file>:<n>:<crc32>` with the CRC as eight hex
digits. Check that the response echoes `offset` equal to `n`. If the request
fails, keep the local prefix or explicitly restart the file.

- `FILE_START` still declares the full size. DATA sequence zero starts at
  byte `n`. The prefix may end inside an Opus frame.
- `FILE_END` carries the CRC32 of the entire file including the prefix.
  Verify the complete size and CRC before publishing the result.
- Later files in the same session start at byte zero. No new state file is
  required on the card. A partial download never advances the synced count
  for that file.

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

RTC mode streams microphone audio live over **BLE** or **Wi-Fi UDP** without
writing anything to the SD card. It favors low latency over completeness: the
device keeps only a small bounded queue of encoded frames and drops the oldest
ones when the consumer is absent or too slow.

**Preconditions:**
- **Over BLE:** BLE connected **and** the File Data characteristic CCCD
  subscribed (notify enabled) before `AT+START=RTC`.
- **Over Wi-Fi UDP:** Wi-Fi up (AP or STA) and UDP transport active (a datagram
  received from the client, e.g. `AT+START=RTC` itself). `AT+DOWNLOAD` must
  arrive on the **same transport** that sent `AT+START=RTC`.
- When Wi-Fi is up (even for a BLE RTC stream), the firmware automatically
  bypasses SpeexDSP and runs normal Opus encoding (~15.2 KB heap) so the codec
  fits alongside Wi-Fi without changing the saved `AT+MODE?` setting.

**Flow:**
1. Client connects (and subscribes to File Data notifications on BLE)
2. `AT+START=RTC` → response carries the session id, mic pipeline starts
   (device state broadcast: `"STREAMING"`). Frames are encoded immediately
   but only buffered (bounded, drop-oldest).
3. `AT+DOWNLOAD=<session_id>` → device **discards** whatever was queued
   before this point (RTC delivers "now" — pre-DOWNLOAD audio is never
   sent), sends `STREAM_START`, then `STREAM_DATA` frames in real time
4. `AT+STOP` → `STREAM_END` (reason 0), session torn down (returns to
   `WIFI_SYNC` if Wi-Fi is up, otherwise `IDLE`)

**Pause/resume:** `AT+PAUSE` discards all buffered data and stops emission
(the mic pipeline keeps running); `AT+RESUME` continues from the current
frame. `AT+MARK` is rejected in RTC mode.

**Automatic teardown:** the session aborts itself (BLE event `rtc`/`timeout`
on BLE sessions) if `AT+DOWNLOAD` does not arrive within 5 s of
`AT+START=RTC`, on BLE disconnect (for BLE RTC), or when Wi-Fi disconnects /
turns off (for UDP RTC).

**Notes:**
- RTC sessions never appear in `AT+LIST` (nothing is stored)
- Re-sending `AT+DOWNLOAD=<rtc_session>` while the stream runs is idempotent
  (answered ok, stream continues) — same rule as file transfer
- The stream shares the file-data path with file transfer; the two are mutually
  exclusive in both directions (CLIP-015-002): `AT+START=RTC` and the RTC
  `AT+DOWNLOAD` answer `"Transfer active, stop it first"` while a file transfer
  runs, and a file `AT+DOWNLOAD` answers `"RTC stream active, stop it first"`
  while an RTC session is active
- Backpressure policy: dropped frames are counted, never retried. Because
  `seq` only advances on a successful send, device-side queue drops do not
  create sequence gaps (over BLE, a gap signals protocol drift; over UDP, a
  gap indicates a datagram lost on the wireless link)


---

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
**Updated**: At each segment rollover (file count and size made durable), when
recording stops (duration, `recording` closed) and when a transfer ends (`synced`)

```json
{
  "id": "20240203100000",
  "duration": 600,
  "files": 30,
  "size": 3600000,
  "synced": 15,
  "channels": 1,
  "sample_rate": 16000,
  "mode": "mono",
  "recording": false
}
```

**Fields:**
- `id`: Session ID (timestamp format: YYYYMMDDHHMMSS, 14 digits) — the second the
  recording started. No two recordings share one: a new id is later than the
  previous one of the same boot while the clock stands still, and never one
  that is already on the card
- `duration`: Recording length in seconds (0 until the recording stops)
- `files`: Number of audio files in the session (updated at every segment rollover)
- `size`: Total bytes of audio written so far
- `synced`: Number of files that have been successfully transferred
- `channels`: Audio channels (currently 1 for both presets; 2 is reserved)
- `sample_rate`: Sample rate in Hz (e.g., 16000)
- `mode`: Audio-layout string written by the recorder (`"mono"` currently;
  `"stereo"` reserved). It does **not** identify the AT+MODE preset — use
  `channels` for decoder setup. (Historical docs said "normal"/"enhanced"; the
  current firmware writes the audio mode string instead.)
- `recording`: `true` until the session is closed by a stop, `false` afterwards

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
