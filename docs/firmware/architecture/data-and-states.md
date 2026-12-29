---
description: "What moves through the reSpeaker Clip firmware — audio, commands, files, button events — its device and transfer state machines, and the error handling strategy."
---

# Data Flow and State Machines

What moves through the modules — audio, commands, files, button
events — the two state machines that decide what is allowed when,
and how errors are handled.

## Data Flow Architecture

<figure>
  <img src="../../assets/diagrams/audio-pipeline.svg" alt="Audio pipeline: PDM microphones, merge, high-pass, AGC, limiter, optional noise suppression and dereverberation, Opus, then SD card or live stream">
  <figcaption>The audio path, one 20 ms frame at a time.</figcaption>
</figure>


### Audio Recording Flow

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

### Command Processing Flow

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

### File Transfer Flow (UDP)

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

### Button Event Flow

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

## State Machine Design

<figure>
  <img src="../../assets/diagrams/state-machine.svg" alt="State machine: UNINITIALIZED boots to IDLE; START to RECORDING; STOP back; PAUSE and RESUME with PAUSED; WIFI_ON and WIFI_OFF between IDLE and WIFI_SYNC only; TRANSMITTING, ERROR and OTA are dashed">
  <figcaption>States and transitions; dashed boxes are in the table but not entered today.</figcaption>
</figure>


### Device State Machine

The transitions the application performs, in plain text (the full table,
including the rows it never enters, is in the
[Product Requirements](../requirements.md#42-state-transition-table)):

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

### Transfer State Machine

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

## Error Handling Strategy

### Error Categories

| Category | Example | Severity | Recovery |
|----------|---------|----------|----------|
| DMIC Timeout | 2 consecutive timeouts | Low | Auto-retrigger DMIC |
| DMIC Read Error | I2S error | Medium | Stop recording |
| Opus Encode Error | opus_encode() < 0 | High | Drop frame, continue |
| SD Card Write Error | fs_write() failure | High | Stop recording and report the storage error |
| SD Card Init Error | Mount failure | High | Reject SD recording after retries, keep RTC available |
| BLE Disconnect | Connection lost | Medium | Transfer pause (BLE) |
| Wi-Fi Init Error | AP start failure | Low | Continue without Wi-Fi |
| Invalid State Transition | Event not allowed | Low | Log warning, return CLIP_EVENT_INVALID |

### Graceful Degradation

**Init failures**: Most subsystems (storage, Wi-Fi, display, button, transfer) log a warning and continue if initialization fails. BLE, the transport layer, the BLE transport, audio, AT command registration, the AT server and the event dispatcher abort the boot when they fail.

**Recording with issues**: DMIC timeouts trigger auto-recovery. SD write errors stop recording and notify the user. Opus encode errors drop individual frames.

**Transfer with issues**: File-level retransmit up to 10 retries. Transfer aborts after exhausting retries for a single file.
