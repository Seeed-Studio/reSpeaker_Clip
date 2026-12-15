---
description: "Rules that cut across the AT command protocol of the reSpeaker Clip: errors, timing, security, recommended command sequences and design notes."
---

# Protocol Notes

Cross-cutting rules of the [AT command protocol](index.md): error handling,
timing and constraints, security, recommended command sequences and the design
notes behind them.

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
| `No active session` | `AT+STOP`/`AT+MARK` with nothing recorded since the boot |
| `Not recording` | `AT+STOP`/`AT+MARK`/`AT+PAUSE` while the last recording is stopped, and `AT+PAUSE` while already paused |
| `Not paused` | `AT+RESUME` while not paused |
| `Transfer already in progress` | `AT+DOWNLOAD` for a different session/transport while one is active — answered immediately; re-issuing the SAME session+transport answers ok and continues |
| `No active transfer` | `AT+CANCEL` with nothing transferring |
| `Mode must be normal or enhanced` | Bad `AT+MODE` value |
| `Brightness must be 0-255` | `AT+BRIGHTNESS` out of range |
| `Log mode must be off, info or debug` | Bad `AT+LOG` value |
| `Debug log not available in this build` | `AT+LOG=debug` on production (DBG not compiled; use `info` or the debug image) |
| `Recording or transfer active, stop first` | `AT+FORMAT` or `AT+FACTORY=confirm` while a recording or a transfer runs |
| `recording active, stop first` / `transfer active, cancel first` | `AT+USB=on` while the device is busy |
| `WiFi active, cannot record` | `AT+START` while Wi-Fi is up |
| `Cannot start WiFi in current state` | `AT+WIFI=on` while recording/transferring |

### 8.3 Recovery

- **Storage errors** (`SD card not mounted`, list/format failures): reseat or
  replace the SD card; the SD stack lazily remounts on next access.
- **State errors** (`Already recording`, `Transfer already in progress`): stop
  the active operation first (`AT+STOP` / `AT+CANCEL`).
- **Persistent/hung state**: `AT+REBOOT`, or hold the button to power off into
  ship mode and repower.

## 9. Timing and Constraints

### 9.1 Timeouts the device defines

| Operation | Timeout |
|-----------|---------|
| Reboot after a command | 500 ms (`AT+REBOOT`, `AT+FACTORY`) |
| Wi-Fi bring-up | up to 40 s; router mode waits 45 s for the association and 25 s for the address |
| RTC start without a download | 5 s — the session is aborted |
| Transfer, idle wait between files | 1–3 s |
| UDP: wait for `FILE_ACK` | 2 s, up to 3 retries of `FILE_END` |
| UDP: connection loss | 30 s without any frame |

These are the limits a client should time around; everything else is bounded
by the link. A recording stop waits up to 5 s for the audio thread to flush.

### 9.2 How Long a Reply Takes

Measured over BLE on one device (2026-12-10); the figures are round trips as
a client sees them, and the order of magnitude is what matters:

| Command | Round trip |
|---------|-----------|
| Query that reads memory only (`AT+GSTAT`, `AT+BATT?`, `AT+TIME?`, `AT+MODE?`) | 0.1–0.2 s |
| A setter (`AT+TIME=`, `AT+NAME=`, `AT+BRIGHTNESS=`, `AT+UDP=…`) | 0.1–0.2 s |
| `AT+LIST` / `AT+LIST?<page>&<per_page>` / `AT+LIST=<id>` | 0.1–1.3 s (the card) |
| `AT+STOP` | up to about 3 s (the audio thread flushes the last buffers) |
| `AT+WIFI=on`, `AT+WSTA=<ssid>,<psk>` | up to 40 s |
| `AT+WSCAN` | 4–8 s (the radio is powered up for it and parked again) |
| Anything sent into a running BLE download | as fast as otherwise (the transfer thread steps aside for the reply) |

A setter answers as soon as the value is in memory. Its write to the settings
file on the external flash follows in the background: about 1 s, and about 5 s
about once in forty saves, while the file is compacted. A reboot, and a
power-off the device performs itself, wait for a write that is still pending;
power removed within that second loses that one value.

A client should therefore wait 10 s or more for a setter and several seconds
for a card command, and must not take a slow answer for a lost one: there is
no request id, so a reply that arrives after its command was abandoned is
taken for the answer to the next command unless the client keeps count.

### 9.3 Command queue

The AT server keeps a queue of **10 commands** (`CONFIG_CLIP_AT_SERVER_QUEUE_SIZE`)
and processes them one at a time. There is no rate limiter and no request id —
which is why a client sends one command at a time.

### 9.4 Buffer Sizes

| Buffer | Size |
|--------|------|
| Command buffer | 256 bytes (`CONFIG_CLIP_AT_MAX_CMD_LEN`) |
| Response buffer | 1024 bytes (`CONFIG_CLIP_AT_MAX_RESPONSE_LEN`) |
| File chunk buffer | 4096 bytes (compile-time via Kconfig) |
| Audio buffer | 32KB |
| SD card buffer | 4KB |

## 10. Security Considerations

### 10.1 Authentication

**Encryption (mandatory)**
- Link-layer encryption, level 2 — the device drops a link that is not encrypted
- Association method is **Just Works** (device has no input/output for
  passkey display or numeric comparison; the device auto-confirms pairing)
- Pairing is LE Secure Connections only — legacy pairing is disabled, so a
  central that does not support Secure Connections cannot pair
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
- A second phone cannot take over a bonded Clip on the production image
  (`CONFIG_BT_KEYS_OVERWRITE_OLDEST=n`); the debug image overwrites the bond
- AT+PAIR=reset clears bond manually (also formats the SD card for privacy, then reboots)

## 11. Command Sequences

### 11.1 Typical Recording Workflow

```
1. Connect: App discovers device, connects, pairs
2. Check status: AT+GSTAT
3. Set mode: AT+MODE=enhanced
4. Start recording: AT+START
5. [Optional] Add bookmarks at the current position: AT+MARK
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
- The SpeexDSP AGC is not used (about 15 ms per frame); the integer AGC of the
  merge path is always on and not configurable
