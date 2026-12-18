---
description: "The AT command protocol of the reSpeaker Clip: the BLE GATT service, the command grammar, the JSON replies, and the three transports."
---

# AT Command Protocol


The reSpeaker Clip is controlled with a JSON **AT-command protocol**. The same
commands travel over three transports — **BLE** (the everyday link for phones
and desktops), **Wi-Fi UDP** (fast file transfer, in AP or router mode) and the
**USB CDC serial port** — and every answer is JSON: `{"ok":true,"data":{...}}`
or `{"ok":false,"msg":"..."}`.

The specification is organised as follows:

| Page | Contents |
|------|----------|
| [AT Command Reference](at-commands.md) | Every command (`AT+GSTAT`, `AT+START`, `AT+LIST`, `AT+WSTA`, ...) with examples, plus the quick-reference table and example sessions |
| [BLE File Transfer](ble-file-transfer.md) | Binary frames on the File Data characteristic (file download, resume, RTC live streaming) and the on-device data formats |
| [States, Events and the Button](events.md) | Device and connection state machines, event notifications, button gestures |
| [UDP File Transfer](udp.md) | The Wi-Fi frame protocol with per-frame CRC32 and repair |
| [BLE OTA for Client Developers](ble-ota.md) | mcumgr/SMP image upload over BLE |
| [Protocol Notes](notes.md) | Error handling, timing, security, command sequences, design notes |

This page is the overview: design principles, the BLE GATT service and the
transport rules that all of the above share.

<figure>
  <img src="../assets/diagrams/transports.svg" alt="Three clients over BLE GATT, Wi-Fi UDP and USB CDC feed one AT server, whose handlers post to the event system; answers return on the same transport">
  <figcaption>One command set, three transports, one AT server.</figcaption>
</figure>


---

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
> section), Wi-Fi UDP ([UDP page](udp.md)), and USB CDC ACM serial. All three feed the
> same AT server, and every answer goes back on the transport the command
> arrived on. File transfer uses the BLE File Data characteristic or the UDP
> binary frames; a transfer needs a *connected* transport, picked in the order
> **UDP > BLE**.

**Service UUID**: `6E400001-B5A3-F393-E0A9-E50E24DCCA9E`

The protocol uses Bluetooth Low Energy with GATT (Generic Attribute Profile) as the transport layer. Three characteristics are provided:
1. **Command Receive** (Write): App sends AT commands to device
2. **Response Send** (Notify): Device sends JSON responses and progress updates
3. **File Data** (Notify): Device streams binary file data

<figure>
  <img src="../assets/diagrams/at-command-sequence.svg" alt="Sequence between the client, the transport, the AT thread and the device: the command is queued for the AT thread, parsed, the handler runs while the card is held, the JSON reply goes back on the transport that asked; afterwards events such as the button, a state change, the battery or USB arrive unsolicited">
  <figcaption>The path of one command, from the client to the reply — and the events that arrive afterwards.</figcaption>
</figure>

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
- `applications/clip/tests/tools/udp_terminal.py` — same over the Wi-Fi UDP transport
- `applications/clip/tests/tools/udp_sync.py` — bulk file sync over Wi-Fi UDP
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
**Properties**: Write Without Response — a Write *Request* is not supported
**Permissions**: encrypted link (`WRITE_ENCRYPT`)
**Max Length**: 255 bytes — longer writes are dropped (`CONFIG_CLIP_AT_MAX_CMD_LEN` is 256), and nothing answers them or an empty write: keep every command between 1 and 255 bytes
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

Binary frames are sent through this characteristic. Each notification contains one frame, identified by the first byte (frame type). See [Section 4](ble-file-transfer.md) for the complete binary frame protocol specification.

Frame types sent on this characteristic:
- `0x01` DATA — file data chunk
- `0x10` FILE_START — begin file transfer
- `0x11` FILE_END — end file (with CRC32)
- `0x12` TRANSFER_DONE — the transfer has ended (every file acknowledged, or a cancel or failure — the frame carries no status)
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
  L H     L H     L H     L H     L H     L H     L _
```

- Each byte contains two 4-bit values; the **low nibble is the even index, the
  high nibble the odd one** (the firmware packs `value[2i] | value[2i+1] << 4`)
- 6 bytes × 2 values + 1 byte × 1 value = **13 audio energy values**, the
  microphone level over time, oldest first
- Each value range: 0–10
- Update rate: every 200 ms when recording is active
- Idle: no notifications sent

**Decoding example (Python):**
```python
values = []
for i in range(6):
    values.append(data[i] & 0x0F)     # low nibble: even index
    values.append(data[i] >> 4)       # high nibble: odd index
values.append(data[6] & 0x0F)         # 13th value (low nibble of last byte)
```

### 2.3 Connection Requirements

**Advertised local name:** `Clip XXXX` — the literal string `Clip` followed by a
space and 4 hex digits of the nRF5340 FICR DEVICEID low 16 bits (e.g.
`Clip A1B2`). The Wi-Fi AP SSID uses the same suffix (`ClipAP_A1B2`): Zephyr's
`hwinfo_get_device_id()` returns the two DEVICEID words big-endian, DEVICEID[1]
first, so the last four bytes are DEVICEID[0].

| Requirement | Specification |
|-------------|---------------|
| Pairing | LE Secure Connections only (legacy pairing disabled), **Just Works** (unauthenticated); encryption mandatory — see below |
| Bonding | Required (stored for auto-reconnect, single bond) |
| Encryption | AES-128 CCM, level 2 (mandatory) |
| MTU | Negotiated up to 517 (default 23) |
| Connection Interval | 18.75–37.5 ms by default (7.5–15 ms while an RTC stream runs, 75–112.5 ms when idle); requests from the central are clamped, not rejected |

**Pairing/association model (what a client should expect):**

- The device is the security initiator: immediately after connect, its
  `connected()` callback schedules a security request that calls
  `bt_conn_set_security(conn, BT_SECURITY_L2)` (encryption, unauthenticated).
- The device has no display/keyboard for pairing and registers only an
  auto-confirm `pairing_confirm` callback (no passkey display / numeric
  comparison callbacks), so the association method is **Just Works** over LE
  Secure Connections. Legacy pairing is disabled
  (`CONFIG_BT_SMP_SC_PAIR_ONLY`), so a central that does not support Secure
  Connections cannot pair. There is no PIN to enter and no user confirmation
  number.
- Pairing is **bondable with a single bond slot** (`CONFIG_BT_BONDABLE=y`,
  `CONFIG_BT_MAX_PAIRED=1`); keys persist in settings. The debug image also
  sets `CONFIG_BT_KEYS_OVERWRITE_OLDEST=y`, so a new pairing replaces the
  stored bond; the production image leaves it off — a second phone cannot take
  a paired device over until it is unpaired (`AT+PAIR=reset`). On reconnect the device re-encrypts with the stored LTK and
  disconnects the link if encryption is not reached (level < 2 or pairing
  error), so a client that deleted its bond will be disconnected and must
  re-pair.

### 2.4 MTU Negotiation

The device should negotiate MTU to optimal size:
- **Default MTU**: 23 bytes (BLE specification)
- **Maximum MTU**: 517 bytes (nRF5340 support)
- **Recommended MTU**: 247 bytes (optimal for throughput)

Larger MTU = fewer notifications = higher throughput.
