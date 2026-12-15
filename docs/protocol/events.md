---
description: "How the reSpeaker Clip reports itself: the device and connection state machines, the unsolicited event notifications, and what the button does in each state."
---

# States, Events and the Button


How the device reports what it is doing: the device and connection state
machines, the unsolicited event notifications on the Response Send
characteristic, and the button gestures that trigger them. For command
responses see the [AT Command Reference](at-commands.md).

<figure>
  <img src="../assets/diagrams/state-machine.svg" alt="State machine: UNINITIALIZED boots to IDLE; START to RECORDING; STOP back; PAUSE and RESUME with PAUSED; WIFI_ON and WIFI_OFF between IDLE and WIFI_SYNC only; TRANSMITTING, ERROR and OTA are dashed">
  <figcaption>The states of the device and the events that move between them.</figcaption>
</figure>


## 5. State Machines

### 5.1 Device State Machine

The device is in exactly one state. Every event is checked against a table;
an event the current state does not allow is refused and the state stays.

| State ↓ / Event → | START | STOP | PAUSE | RESUME | MARK | WIFI_ON | WIFI_OFF |
|-------------------|-------|------|-------|--------|------|---------|----------|
| `IDLE` | `RECORDING` | – | – | – | – | `WIFI_SYNC` | – |
| `RECORDING` | – | `IDLE` | `PAUSED` | – | same | – | – |
| `PAUSED` | – | `IDLE` | – | `RECORDING` | same | – | – |
| `WIFI_SYNC` | – | – | – | – | – | same | `IDLE` |

`same` keeps the state. One pair of commands is accepted in `WIFI_SYNC`
without touching the table: `AT+START=rtc` starts the live stream and
`AT+STOP` ends it, both leaving the state `WIFI_SYNC` — a stored recording
(`AT+START` without `rtc`) and `AT+MARK` are refused there like the table
says. The status-display, USB and power-off events keep it
in every row. `UNINITIALIZED`, `TRANSMITTING`, `ERROR` and `OTA` are in the
firmware's table but never entered, so they are left out here; the complete
table is in the
[Product Requirements](../firmware/requirements.md#42-state-transition-table).

**States a client sees** — the `state` field of `AT+GSTAT` and of the
`state_change` event: `IDLE`, `RECORDING`, `PAUSED`, `WIFI_SYNC`
(`UNINITIALIZED` only while booting).

- **IDLE**: Ready to record, download, or start Wi-Fi
- **RECORDING**: Actively recording audio
- **PAUSED**: Recording paused — still a recording
- **WIFI_SYNC**: Wi-Fi session active (access point or router mode), downloads available

**Constraints:**
- Wi-Fi cannot be started while a recording runs **or is paused**: `AT+WIFI=on`
  and `AT+WSTA` answer `Cannot start WiFi in current state`. Stop the
  recording first.
- A stored SD recording cannot be started while Wi-Fi is up, in either mode:
  `AT+START` (normal/enhanced) is refused. `AT+START=rtc` (non-enhanced live
  stream) **is** allowed from `WIFI_SYNC` (moves to `RECORDING`, and `STOP`
  returns to `WIFI_SYNC` while Wi-Fi remains up; `WIFI_OFF` during a UDP RTC
  stream stops the stream and returns to `IDLE`).
- `PAUSE` only from `RECORDING`; `RESUME` only from `PAUSED`.

> A download does not change the state: there is no `TRANSMITTING` state in
> practice and no paused transfer. An `OTA` upload reports its progress
> without changing the state; button input is ignored while an upload runs.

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
│   Double-click (pause / resume)                             │
│                                                         │
└─────────────────────────────────────────────────────────┘
```

**Transitions:**
- IDLE → RECORDING: `AT+START` (SD or RTC) or a button hold-release (SD only — RTC is AT-only)
- RECORDING → IDLE: Long button press OR `AT+STOP`

**Recording-Specific Actions:**
- Short press during RECORDING: Add bookmark
- Double-click during RECORDING: pause; during PAUSED: resume (`AT+PAUSE` / `AT+RESUME` do the same)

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
> recording only ([recording control](at-commands.md#recording-control)). If the transport drops mid-transfer, the
> device cancels the transfer and returns to IDLE; the client resumes with
> `AT+DOWNLOAD=<session_id>:<next_file>` ([Section 4.6](ble-file-transfer.md#46-resume-from-file)).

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


---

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
- `state`: New state — `"RECORDING"`, `"IDLE"`, `"PAUSED"`, or `"STREAMING"` for an RTC session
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

#### 7.1.3 Connection / Wi-Fi / USB / Storage Events

Other state-change events use the generic two-field form
`{"event":"<name>","status":"<status>"}` (built by `ble_notify_event`):

| `event` | `status` | Trigger |
|---------|----------|---------|
| `ble` | `connected` / `disconnected` | A central connects / disconnects |
| `wifi` | `on` / `off` | Wi-Fi AP started / stopped (manual or auto-off) |
| `usb` | `on` / `off` | USB CDC enabled / disabled (cable, 10-min auto-off, or `AT+USB`) |
| `storage` | `full` | SD card crosses the storage-full threshold; recording is refused |
| `rtc` | `timeout` | RTC session aborted — no `AT+DOWNLOAD` within the start timeout ([Section 4.8](ble-file-transfer.md#48-rtc-live-streaming)) |
| `battery` | `low` | Raw SoC crossed 3% (or 3.45V): active recording stopped gracefully, new recordings refused until charge/recovery |
| `battery` | `critical` | Sent right before the automatic power-off at the critical voltage |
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

Real-time audio energy data is sent via the Audio Visualization characteristic (`0x6E400005`), not as a JSON event. See [Section 2.2.4](index.md#224-audio-visualization-notify) for the data format.

### 7.3 BLE Event Notifications

Connection, Wi-Fi, USB, and storage events are documented in Section 7.1.3 —
they all use the generic `{"event":"<name>","status":"<value>"}` form (e.g.
`{"event":"ble","status":"connected"}`) on the Response Send characteristic.
There is no separate `{"ok":true,"event":"connected"}` message format.

**Client handling:** When receiving a JSON message on the Response Send characteristic, check for the `"event"` key. If present, the message is an event notification rather than a command response.


---

## Appendix E: Button Events

The device has a single user button (GPIO1.15, active-low) with multi-level press detection.

### E.1 Button Actions

| Action | Trigger | Behavior |
|--------|---------|----------|
| Single Click | Press & release (< 1s) | Context-dependent (see below) |
| Long Press | Hold ≥ 1s | While recording or paused: stop at once. While idle: one short vibration; the start waits for the release |
| Long Press, next level | Still holding at about 3s | The power-off screen; ignored on USB power |
| Release | Button released | While idle after the 1 s mark: start. On the power-off screen: switch off |
| Double Click | Two quick presses (< 200 ms apart) | Pauses a recording; resumes a paused one |

### E.2 Single Click Behavior

| Current State | Action |
|---------------|--------|
| RECORDING | Add bookmark |
| PAUSED | Add bookmark |
| IDLE | Show status bar (timed) |
| WIFI_SYNC | Show status bar (timed) |
| ERROR | Show status bar (timed) |

### E.3 Long Press Behavior

**Recording active or paused:**
1. At 1s hold → Stop recording immediately + vibrate
2. Continue holding → Enter power-off flow

**Idle / Error / Wi-Fi Sync:**
1. At 1s hold → Vibrate to confirm threshold (in `WIFI_SYNC`, only when an unattended `AT+UDP=auto,1` sync window is active; manual Wi-Fi refuses recording)
2. Continue holding to about 3s → Enter power-off flow
3. On release before that → Start recording (in an unattended `AT+UDP=auto,1` window, cancels any pull, closes Wi-Fi and starts recording automatically; in manual `WIFI_SYNC`, shows *Cannot Record* / *WiFi Is On*)

**Charging:** Power-off is blocked on USB power (VBUS), whatever the battery says.

### E.4 Power-Off Flow

1. The hold reaches about 3s → Power-off screen displayed
2. User releases button → Device enters ship mode (ultra-low power)
3. If user releases before Level 1 → Action canceled, no power-off

### E.5 State Change Notifications

Button actions that change state send unsolicited notifications:

| Action | Notification |
|--------|-------------|
| Start recording | `{"event":"state","state":"RECORDING",...}` |
| Stop recording | `{"event":"state","state":"IDLE",...}` |
| Add bookmark | `{"event":"mark","session":"...","mark_count":N}` |
| Double-click (pause) | `{"event":"state","state":"PAUSED",...}` |
| Double-click (resume) | `{"event":"state","state":"RECORDING",...}` |
