# States, Events and the Button


How the device reports what it is doing: the device and connection state
machines, the unsolicited event notifications on the Response Send
characteristic, and the button gestures that trigger them. For command
responses see the [AT Command Reference](at-commands.md).

<figure>
  <img src="../assets/diagrams/state-machine.svg" alt="State machine: UNINITIALIZED boots to IDLE; START to RECORDING; STOP back; PAUSE and RESUME with PAUSED; WIFI_ON and WIFI_OFF with WIFI_SYNC; TRANSMITTING, ERROR and OTA are dashed">
  <figcaption>The states of the device and the events that move between them.</figcaption>
</figure>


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
- **OTA**: Firmware update in progress

> Only `IDLE`, `RECORDING`, `PAUSED` and `WIFI_SYNC` are entered by the 1.0.0
> application. `TRANSMITTING` and `ERROR` are in the transition table but have
> no writer: a download runs while the device state stays where it was, and
> `OTA` reports its progress without changing the state.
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
> recording only ([Section 3.3.5](at-commands.md#335-recording-control)). If the transport drops mid-transfer, the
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

#### 7.1.3 Connection / WiFi / USB / Storage Events

Other state-change events use the generic two-field form
`{"event":"<name>","status":"<status>"}` (built by `ble_notify_event`):

| `event` | `status` | Trigger |
|---------|----------|---------|
| `ble` | `connected` / `disconnected` | A central connects / disconnects |
| `wifi` | `on` / `off` | WiFi AP started / stopped (manual or auto-off) |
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

Connection, WiFi, USB, and storage events are documented in Section 7.1.3 —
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
