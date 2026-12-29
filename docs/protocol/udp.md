---
description: "The UDP file transfer protocol of the reSpeaker Clip over Wi-Fi: frame types, sequence numbers, CRC32 checks, ACK and NACK, heartbeats, AT responses."
---

# UDP File Transfer Protocol


## Overview

Fire-and-forget UDP file transfer protocol for the CLIP embedded device. Designed for
simplicity and minimal RAM footprint (~600 bytes static state, dominated by the
512-byte selective-repeat NACK bitmap; no frame buffering).

**Strategy**: DATA frames are sent without per-frame acknowledgment. Each DATA frame
includes a per-frame CRC32 for corruption detection. Full-file integrity is verified
at FILE_END via an accumulated CRC32, with a FILE_ACK response from the client.

**Network**: Device acts as Wi-Fi AP (IP: 192.168.4.1), client connects to UDP
port 8089. All communication is bidirectional on a single socket.

In **STA mode** (`AT+WSTA=<ssid>,<psk>`, see [AT Command Reference](at-commands.md)) the device is a
station on the user's router instead: same socket, same port 8089, same frames —
only the device address changes to the one leased by the router (returned in the
`AT+WSTA` response and in `AT+WSTA?`). Tools take it with `--host <ip>` / an
explicit address; `udp_sync.py` discovers sessions the same way.

The BLE counterpart of this protocol — the frame types the two transports
share, the RTC live-stream frames and the on-device file layout — is in
[BLE File Transfer](ble-file-transfer.md); the commands that start a
transfer are in the [AT Command Reference](at-commands.md).

<figure>
  <img src="../assets/diagrams/udp-transfer-sequence.svg" alt="Sequence over UDP: plain-text AT+DOWNLOAD, AT_RESP, per file FILE_START, DATA with per-frame CRC32, FILE_END, FILE_ACK OK or with a bitmap of missing frames, TRANSFER_DONE">
  <figcaption>A download over Wi-Fi, with the repair path for lost frames.</figcaption>
</figure>

## Frame Types

| Type | Value | Direction | Description |
|------|-------|-----------|-------------|
| DATA | 0x01 | S→C | File data with seq + per-frame CRC32 |
| FILE_ACK | 0x03 | C→S | File verification result (OK/NACK) |
| FILE_START | 0x10 | S→C | Begin file transfer |
| FILE_END | 0x11 | S→C | End file transfer (full-file CRC32) |
| TRANSFER_DONE | 0x12 | S→C | All files complete |
| STREAM_START | 0x13 | S→C | Begin RTC live stream (same wire format as BLE) |
| STREAM_DATA | 0x14 | S→C | RTC live Opus packet (same wire format as BLE; no per-frame ACK) |
| STREAM_END | 0x15 | S→C | End RTC live stream (same wire format as BLE) |
| AT_RESP | 0x20 | S→C | AT command response (JSON) |
| HEARTBEAT | 0x30 | C→S | Keepalive (client→device only; the device never sends it) |
| EVENT | 0x40 | S→C | Unsolicited JSON event (sync server only; see below) |

All multi-byte fields are **little-endian**.

---

## Frame Definitions

### DATA (0x01) — Server→Client

Carries a chunk of file data with per-frame CRC32 for corruption detection.

```
Byte:  [0]   [1]  [2]  [3]  [4]  [5] [6] [7] [8]  [9 ... 9+N-1]
Field: type  seq_lo seq_hi len_lo len_hi crc32 (4 bytes)     data (N)
```

| Field | Size | Description |
|-------|------|-------------|
| type | 1 | 0x01 |
| seq | 2 | Per-file sequence number (uint16 LE, starts at 0). **Wraps at 4096** (12-bit effective seq space, `UDP_SEQ_MODULO`), so files larger than ~4 MB (4096 × 1024-byte frames) cannot be selectively repaired and must not exceed the bitmap coverage |
| len | 2 | Data length, max 1024 bytes (uint16 LE) |
| crc32 | 4 | IEEE CRC32 of data field only (uint32 LE) |
| data | N | Raw file data |

**Header size**: 9 bytes. **Max payload**: 1024 bytes. **Max frame**: 1033 bytes.

### FILE_ACK (0x03) — Client→Server

Sent by client after verifying full-file CRC32 at FILE_END.

```
OK:               [0]   [1]
                  type  result(0x00)

NACK whole-file:  [0]   [1]
                  type  result(0x01)

NACK + bitmap:    [0]   [1]      [2] [3]        [4 ... 4+B-1]
                  type  result   total_seqs(2)  bitmap(B)
                        (0x01)    LE
```

| Field | Size | Description |
|-------|------|-------------|
| type | 1 | 0x03 |
| result | 1 | 0x00 = CRC OK, 0x01 = CRC mismatch |
| total_seqs | 2 | Total DATA frames in the file (only with bitmap). uint16 LE. |
| bitmap | ceil(total_seqs/8) | Bit i set = seq i is MISSING (only with bitmap). |

**Frame size**: 2 bytes for OK / legacy NACK; 4 + ceil(total_seqs/8) bytes for a
selective NACK (bitmap). Distinguished by length.

**Selective repeat (backward compatible)**: On a CRC mismatch, a client that tracks
received seqs sends `result=0x01` + `total_seqs` + a bitmap of the missing frames. The
server re-reads and retransmits only those seqs (at their original seq), then re-sends
FILE_END — converging even when each round loses different frames. A legacy server reads
only `result` (byte 1) and ignores the trailing fields → whole-file retransmit. A legacy
client such as the one in `applications/clip/tests` sends a two-byte NACK.
The Python SDK in `sdk/` requests only missing sequences for 1024-byte
DATA packets in files up to 4 MiB. It accepts a full restart from older
firmware and requests a full retry when the assembled file fails CRC32.
Retransmitted frames
are paced (inter-frame delay halving each repair round, configurable via
`CONFIG_CLIP_UDP_REPAIR_PACE_US`).

### FILE_START (0x10) — Server→Client

```
Byte:  [0]   [1]    [2 ... 2+N-1]  [2+N ... 2+N+3]
Field: type  fn_len  filename       file_size (4)
```

| Field | Size | Description |
|-------|------|-------------|
| type | 1 | 0x10 |
| fn_len | 1 | Filename length (0-63) |
| filename | fn_len | UTF-8 encoded filename |
| file_size | 4 | File size in bytes (uint32 LE) |

### FILE_END (0x11) — Server→Client

```
Byte:  [0]   [1] [2] [3] [4]
Field: type  crc32 (4)
```

| Field | Size | Description |
|-------|------|-------------|
| type | 1 | 0x11 |
| crc32 | 4 | IEEE CRC32 of complete file data (uint32 LE) |

Client independently computes CRC over all received DATA payloads and compares.

### TRANSFER_DONE (0x12) — Server→Client

```
Byte:  [0]   [1]    [2 ... 2+N-1]  [2+N ... 2+N+3]
Field: type  sid_len  session_id   file_count (4)
```

| Field | Size | Description |
|-------|------|-------------|
| type | 1 | 0x12 |
| sid_len | 1 | Session ID length |
| session_id | sid_len | UTF-8 session ID |
| file_count | 4 | Files acknowledged when the transfer ended (uint32 LE) |

Sent **once**, after the last file's `FILE_ACK` (the acknowledged count is
saved as the session's `synced` files before it goes out). Unlike `FILE_END`
it is not repeated, so on a lossy link that one datagram can go missing. A
client that has received and acknowledged every expected file already has the
complete transfer: the Python library in `applications/clip/tests` and the
Python SDK in `sdk/` wait 3 s for `TRANSFER_DONE` and then finish; so do the
Flutter, Android and iOS SDKs. A file the device sends again (the ACK of its
first copy was lost) is acknowledged before the transfer is taken as
complete. Over BLE the frame is the only end: a session that is still being
recorded grows while it is read, so a file count proves nothing there.

The frame carries **no status**: the device sends the same one after
`AT+CANCEL` and after a transfer that stopped on an error (a file it could not
read, a send that failed), with the files acknowledged so far as `file_count`.
So the frame alone does not make a download complete — a client compares the
files it verified itself with the count the session lists, and one that
deletes sessions after syncing them (`--delete`) keeps a session whose last
files never arrived.

### AT_RESP (0x20) — Server→Client

```
Byte:  [0]   [1] [2]  [3 ... 3+N-1]
Field: type  len (2)   json_data
```

| Field | Size | Description |
|-------|------|-------------|
| type | 1 | 0x20 |
| len | 2 | Response length (uint16 LE) |
| json_data | len | UTF-8 encoded JSON |

### EVENT (0x40) — Server→Client (sync server)

Sent only when a sync server is configured (`AT+UDP`). Frame:
`[0]=0x40`, `[1..2]=length (uint16 LE)`, `[3..]=UTF-8 JSON`:

```
Byte:  [0]   [1] [2]  [3 ... 3+N-1]
Field: type  len (2)   json
```

```json
{"event":"wifi","status":"on","dev":"0a1b2c3d4e5f6071","sn":"...",
 "fw":"1.0.0","mode":"sta","ip":"192.168.199.204","port":8089,
 "sessions":3,"bat":96}
```

Emitted when Wi-Fi comes up (three copies, about 50/350/650 ms) and once (`status`
`"off"`) before it goes down. Existing clients ignore the type: it is neither
an AT response (0x20) nor file data, so a client with a command in flight is
never confused. The announcement does not change where the device sends its
replies: a command that reaches it between two copies is answered to the
socket that sent it. On receipt the server pulls the device at `ip:port` with
the normal protocol (`clip.sync-server` / `LanSyncServer` in the Python SDK,
or the legacy `tools/udp_sync_server.py`); several devices are told
apart by `dev` and addressed from the datagram's source address (DHCP
addresses and the nRF70 station MAC are not stable identifiers).

### STREAM_START (0x13), STREAM_DATA (0x14), STREAM_END (0x15) — Server→Client

Live RTC streaming (`AT+START=rtc` + `AT+DOWNLOAD=<session>`) over UDP reuses
the exact wire format defined in [BLE File Transfer §4.8](ble-file-transfer.md#48-rtc-live-streaming):

- `STREAM_START (0x13)`: `[0x13][id_len:1][session_id:id_len]`
- `STREAM_DATA (0x14)`: `[0x14][seq_lo:1][seq_hi:1][len_lo:1][len_hi:1][opus_payload:len]`
- `STREAM_END (0x15)`: `[0x15][reason:1]` (`0` = stopped, `1` = timeout, `2` = disconnect)

Frames are fire-and-forget (no `FILE_ACK`, no retransmit), sent to the UDP peer
that issued `AT+START=rtc` / `AT+DOWNLOAD`. While Wi-Fi is up, the firmware
automatically runs RTC without SpeexDSP enhancement so the encoder and Wi-Fi
stack fit in the system heap together.

### HEARTBEAT (0x30) — Client→Server

The device **never sends** HEARTBEAT frames — it only receives them (to reset the
connection-inactivity timer). Sending them is a client-side choice: the Python
library in `applications/clip/tests` sends one every 5 seconds, the Python SDK
sends one when it connects so that answers are routable.

```
Byte:  [0]   [1] [2] [3] [4]
Field: type  timestamp (4)
```

| Field | Size | Description |
|-------|------|-------------|
| type | 1 | 0x30 |
| timestamp | 4 | Opaque sender timestamp (reference client: Unix epoch milliseconds, uint32 LE). The device does not interpret it. |

---

## Protocol Flow

```
Client                              Server
  |                                   |
  |--- "AT+DOWNLOAD=session\n" -------|  (plain text)
  |                                   |
  |<-- AT_RESP (JSON) ----------------|
  |                                   |
  |<-- FILE_START (fn, size) ---------|
  |                                   |
  |<-- DATA(seq=0, crc, payload) -----|
  |<-- DATA(seq=1, crc, payload) -----|   fire-and-forget (no per-frame ACK)
  |<-- DATA(seq=2, crc, payload) -----|
  |                                   |
  |  ... (until file done) ...       |
  |                                   |
  |<-- FILE_END(crc32) ---------------|
  |--- FILE_ACK(OK/NACK) ------------|
  |                                   |  (on NACK: selective repair or
  |                                   |   whole-file retransmit, then FILE_END)
  |  ... (next file, if any) ...     |
  |                                   |
  |<-- TRANSFER_DONE(sid, count) -----|
  |                                   |
```

---

## Transfer Strategy

### Server Side

- **Fire-and-forget**: DATA frames are sent without waiting for per-frame ACK
- **Per-frame CRC32**: Each DATA frame includes CRC of its payload for corruption detection
- **Full-file CRC32**: Server accumulates CRC32 across all DATA frames for a file
- **CRC over the full file**: The file CRC covers every frame regardless of `sendto()` success, so FILE_END's CRC matches the complete file the client reassembles. A frame whose send fails is repaired by selective repeat.
- **FILE_END + wait**: After sending all DATA, server sends FILE_END with accumulated CRC32 and waits for FILE_ACK
- **Selective repeat**: On a NACK carrying a bitmap, server retransmits only the missing seqs (at their original seq), then re-sends FILE_END. Falls back to whole-file retransmit when no bitmap is present (legacy client). Up to 10 retries per file.
- **Thread-safe cancel**: AT+CANCEL sets a volatile flag checked by the transfer thread; cancel handling (close file, send TRANSFER_DONE, cleanup) runs entirely in the transfer thread to avoid races with the AT command thread

### Client Side

- **Discard corrupted frames**: Frames with per-frame CRC mismatch are silently dropped
- **Packet order** — The Python SDK writes validated packets at their sequence
  offsets in a temporary file and ignores duplicates. The legacy Python
  client appends in arrival order.
- **File verification** — Before acknowledging success, the SDK checks the
  complete file length and CRC32 and saves the file.
- **Lost acknowledgements** — If the same FILE_END arrives again before
  another FILE_START, the SDK repeats its response without creating a second copy.

### Retransmission

- Server retries FILE_END up to 3 times, only on FILE_ACK **timeout** (2-second timeout each); a NACK does not consume a FILE_END retry
- On NACK, the server immediately escalates to repair: selective retransmit of the bitmap's missing seqs (if a bitmap was sent), falling back to whole-file retransmit from FILE_START — then re-sends FILE_END
- Max 10 repair rounds per file before abort (`TRANSFER_MAX_FILE_RETRIES`, a compile-time constant in `transfer.h` — not a Kconfig)
- No per-frame ACK; per-frame repair happens only via the selective-repeat path after a FILE_END NACK (whole-file when the client sends a legacy NACK)

### Transfer Modes / Flow Control

- **Cancel mid-transfer**: `AT+CANCEL` sets a volatile flag checked by the transfer
  thread; the transfer aborts after the current file and the cleanup (close file,
  send TRANSFER_DONE, state reset) runs in the transfer thread.
- **Pause/resume**: `AT+PAUSE` / `AT+RESUME` control **recording only** — they do not
  pause or resume an in-flight transfer. There is no transfer-level pause.
- **No stored recording beside Wi-Fi**: `AT+WIFI=on` and `AT+WSTA` are refused
  while a recording runs or is paused, and `AT+START` is refused while the Wi-Fi
  is up, so a UDP download never runs beside a recording. What does run beside
  Wi-Fi is the live stream (`AT+START=rtc`, non-enhanced mode,
  [Section 4.8](ble-file-transfer.md#48-rtc-live-streaming)). Recording while a
  download runs is a Bluetooth combination
  (`applications/clip/tests/tools/record.py`).

---

## CRC32

### Algorithm

IEEE Ethernet CRC32 (polynomial 0xEDB88320, reflected).

### Usage

1. **Per-frame CRC**: Each DATA frame includes CRC of its payload. Client verifies
   immediately and discards corrupted frames.
2. **Full-file CRC**: FILE_END includes CRC of complete file data. Client
   independently computes and compares for end-to-end verification.

### Important

Both server (Zephyr) and client (Python) must use the **same algorithm**:
- Server: `crc32_ieee_update(0, data, len)` — Zephyr handles `~crc` internally
- Client: `binascii.crc32(data)` — standard Python CRC32
- For accumulation across chunks, both support passing the running CRC:
  - Server: `crc = crc32_ieee_update(crc, chunk, chunk_len)` (starting from 0)
  - Client: `crc = binascii.crc32(chunk, crc)` (starting from 0)

---

## Compared with BLE

| | BLE | Wi-Fi UDP |
|---|---|---|
| AT command | Written to the Command Receive characteristic | Plain text `AT+XXX\n` |
| AT response | Notification on Response Send | `AT_RESP` frame (`0x20`) |
| DATA header | 5 bytes (type, seq, len) | 9 bytes (+ per-frame CRC32) |
| Per-frame CRC | None — the link layer guarantees delivery | IEEE CRC32 on every DATA frame |
| Repair | Resume from a file (`AT+DOWNLOAD=<session>:<file>`) | `FILE_ACK` with a missing-sequence bitmap |
| Keepalive | None | Client HEARTBEAT (`0x30`), 30 s inactivity timeout |
| Throughput | ~8–28 KB/s (MTU 23–517) | ~500 KB/s |
| Port / address | GATT service `6E400001-…` | UDP `8089`, device at `192.168.4.1` (AP) or the router-leased IP (STA) |

---

## Timing Parameters

| Parameter | Default | Description |
|-----------|---------|-------------|
| Heartbeat interval | client-side (5 s in the Python library) | Keepalive frequency — the client's choice; the device never sends heartbeats. (`CONFIG_CLIP_UDP_HEARTBEAT_INTERVAL_MS` exists in Kconfig but is unused by the firmware.) |
| Connection timeout | 30000 ms | No activity = disconnected (`CONFIG_CLIP_UDP_CONNECTION_TIMEOUT_MS`) |
| FILE_ACK timeout | 2000 ms | Max wait for FILE_ACK after FILE_END |
| FILE_END retries | 3 | Max FILE_END retransmissions before abort |

---

## Error Handling

| Scenario | Detection | Recovery |
|----------|-----------|----------|
| Corrupted DATA frame | Per-frame CRC mismatch | Client discards frame (no ACK needed) |
| Lost DATA frame | Full-file CRC mismatch at FILE_END | Client sends NACK, server retransmits entire file |
| Lost FILE_END | Client timeout waiting for FILE_END | Server retries FILE_END |
| Lost FILE_ACK | Server timeout waiting for FILE_ACK | Server retries FILE_END |
| Connection lost | Heartbeat timeout (30s) | Server resets transport state |


### Resuming inside a file

Use the [byte resume command](ble-file-transfer.md#byte-resume) with a
contiguous local prefix. Selective repair uses sequence numbers relative to
the suffix. Sequence `s` starts at `offset + s * 1024` and the bitmap covers
`ceil((file_size - offset) / 1024)` packets. A full retry of that suffix
starts at the same offset. The final CRC covers the whole file.
