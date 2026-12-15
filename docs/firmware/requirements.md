---
description: "The product requirements of the reSpeaker Clip as implemented in firmware 1.0.0: user stories, functional and non-functional requirements, the state machine, storage, the interface."
---

# reSpeaker Clip - Product Requirements Document

> **This document follows the firmware as it is in 1.0.0.** It began as the
> requirements the project was built against; wherever the implementation
> moved, the text below describes what the device does, and a requirement
> that was not implemented is marked as such. The behaviour itself is
> specified in the
> [AT Command Reference](../protocol/at-commands.md),
> [BLE File Transfer](../protocol/ble-file-transfer.md),
> [UDP File Transfer](../protocol/udp.md),
> [States, Events and the Button](../protocol/events.md),
> [Architecture](architecture/index.md) and
> [Power Management](power.md) — those pages win if they and this one
> ever disagree.

## 1. Product Overview

### 1.1 Product Vision

reSpeaker Clip is a portable Bluetooth recording device that provides high-quality audio capture with seamless mobile app integration. The device enables users to record lectures, meetings, and personal notes with intelligent audio processing, convenient bookmarking, and wireless synchronization via BLE or Wi-Fi UDP.

### 1.2 Target Users

- **Students**: Record lectures and study sessions with bookmarking for key topics
- **Professionals**: Capture meeting minutes and important discussions
- **Journalists**: Record interviews with marked highlights
- **Personal Users**: Voice memos, ideas, and daily notes

### 1.3 Use Case Scenarios

1. **Lecture Recording**: Student records a 2-hour lecture, adds bookmarks for important topics, syncs to phone for transcription
2. **Meeting Capture**: Professional records a team meeting, marks key decisions, transfers via Wi-Fi UDP for faster download
3. **Interview**: Journalist records an interview, bookmarks significant quotes, transfers for editing
4. **Voice Memo**: Quick capture of personal ideas with a single button press
5. **Wi-Fi Bulk Sync**: User connects to device Wi-Fi AP, downloads all recordings at high speed via UDP

### 1.4 Product Positioning

- Portable, clip-on form factor
- High-quality audio processing (SpeexDSP + Opus encoding)
- Dual transport: BLE for mobile app, Wi-Fi UDP for high-speed local sync
- Simple single-button operation with OLED display feedback
- Long battery life (14–18 hours of continuous recording per charge is the product specification figure — 14 h in enhanced mode, 18 h in normal mode, with the 240 mAh cell; production idle ~350µA at 3.7V, 170µA steady baseline)

## 2. User Stories

### 2.1 Core Recording Features

- **US-001**: As a user, I want to start recording with a long button press so I can quickly capture audio
- **US-002**: As a user, I want to stop recording with a long button press so I can end the session
- **US-003**: As a user, I want to add bookmarks during recording with a short button press so I can mark important moments
- **US-004**: As a user, I want to see the current recording state on the OLED display so I know if I'm recording
- **US-005**: As a user, I want to see recording time elapsed on the display so I can track session duration *(not implemented: the recording screen shows no elapsed time; the duration is reported when the recording stops and by `AT+GSTAT`)*
- **US-006**: As a user, I want to pause and resume recording so I can skip interruptions

### 2.2 Mobile App Integration (BLE)

- **US-010**: As a user, I want to connect my phone via Bluetooth so I can transfer recordings
- **US-011**: As a user, I want to see all recording sessions in the app so I can browse them
- **US-012**: As a user, I want to download specific recordings so I can access them on my phone
- **US-013**: As a user, I want to see bookmarks in the app so I can jump to important moments
- **US-014**: As a user, I want to cancel file transfers and resume an interrupted one so I can manage bandwidth *(there is no pause: a download is cancelled with `AT+CANCEL` and restarted from the file it stopped at)*

### 2.3 Device Management

- **US-020**: As a user, I want to see battery level on the OLED display so I know when to charge
- **US-021**: As a user, I want to see charging status on the display so I know it's charging
- **US-022**: As a user, I want to configure recording mode (Normal/Enhanced) so I can balance quality and storage
- **US-023**: As a user, I want to delete old recordings from the app so I can free up space
- **US-024**: As a user, I want to reset the device to factory settings so I can clear all data

### 2.4 Data Synchronization

- **US-030**: As a user, I want recordings to automatically organize into sessions so I can find them easily
- **US-031**: As a user, I want the app to show which files have been transferred so I don't download twice
- **US-032**: As a user, I want to resume file transfers so I can manage bandwidth *(resume starts again from the file that was not completed; a transfer cannot be paused)*
- **US-033**: As a user, I want to see available storage so I know how much recording time remains

### 2.5 Wi-Fi UDP Transfer

- **US-040**: As a user, I want to connect to the device's Wi-Fi AP so I can transfer recordings at high speed
- **US-041**: As a user, I want to download sessions via UDP so I can sync faster than BLE
- **US-042**: As a user, I want to start/stop Wi-Fi from the BLE app or AT commands so I can control when Wi-Fi is active
- **US-043**: As a user, I want to use an interactive UDP terminal for debugging so I can troubleshoot issues

## 3. Functional Requirements

### 3.1 Audio Recording

#### 3.1.1 PDM Microphone Capture

**FR-1.1.1**: The system shall capture audio from PDM microphones at 16 kHz sample rate, 16-bit depth

**FR-1.1.2**: The system shall capture 2-channel PDM audio and record it as mono (delay-aligned L+R merge) for both presets

**FR-1.1.3**: The system shall downmix the 2-channel PDM capture to a single mono Opus stream; there is no stereo recording path in the current firmware

**FR-1.1.4**: The PDM driver shall use double buffering (memory slab) to prevent audio overflow

**FR-1.1.5**: The system shall set the PDM output gain to `0x48` on both channels with `nrf_pdm_gain_set()`. The gain is a digital volume control behind the decimation filter, in 0.5 dB steps around its reset value `0x28`, so `0x48` is +16 dB

#### 3.1.2 Audio Processing Pipeline

**FR-1.2.1**: The system shall apply noise suppression using SpeexDSP. The level is set at build time (`CONFIG_CLIP_DEFAULT_NOISE`, default 12 dB); there is no AT command for it

**FR-1.2.2**: The system shall apply dereverberation using SpeexDSP (enabled or disabled at build time with `CONFIG_CLIP_DEFAULT_DEREVERB`, default on; fixed level=40, decay=30; no AT command)

**FR-1.2.3**: Automatic Gain Control: the SpeexDSP AGC is not available (the library is built with FIXED_POINT, which does not support AGC). A custom lightweight integer AGC + high-pass filter runs in **both** presets; the SpeexDSP preprocessor itself only runs in Enhanced mode.

**FR-1.2.4**: The system shall provide two recording presets:
- **Normal**: Mono (L+R merged), SpeexDSP bypassed, merge + HPF + integer AGC, 32 kbps
- **Enhanced**: Mono (L+R merged), SpeexDSP noise suppression + dereverb + integer AGC + HPF, 32 kbps

**FR-1.2.5**: SpeexDSP noise suppression/dereverberation shall apply only in Enhanced mode. Normal still uses the merged mono path plus HPF and the custom integer AGC; only the SpeexDSP stage is bypassed.

**FR-1.2.6**: The system shall process audio in real-time with < 50ms latency

#### 3.1.3 Opus Encoding

**FR-1.3.1**: The system shall encode audio using the Opus codec

**FR-1.3.2**: Bitrate is set at compile time via Kconfig (not user-configurable at runtime). Both presets are mono and currently use `CONFIG_CLIP_ENHANCED_BITRATE=32000`; `CONFIG_CLIP_NORMAL_BITRATE` is unused.

**FR-1.3.3**: Encoding complexity is set at compile time via Kconfig (not user-configurable at runtime). Both presets currently use `CONFIG_CLIP_ENHANCED_COMPLEXITY=1`; `CONFIG_CLIP_NORMAL_COMPLEXITY` is unused.

**FR-1.3.4**: The encoder shall use VBR enabled, unconstrained quality, voice-optimized signal, 16-bit LSB depth, DTX/FEC/packet loss compensation disabled

**FR-1.3.5**: The system shall write Opus frames with 2-byte little-endian length prefix to storage files

**FR-1.3.6**: The system shall split recordings into time-based segments with dynamic duration:
- During active transfer (sync): CONFIG_CLIP_AUDIO_SEGMENT_DURATION_SYNC seconds (default: 60s)
- When not transferring: CONFIG_CLIP_AUDIO_SEGMENT_DURATION_NO_SYNC seconds (default: 300s)

**FR-1.3.7**: When transitioning from non-transferring to transferring, the system shall immediately slice the current file if it exceeds the sync segment duration

#### 3.1.4 Recording Modes

**FR-1.4.1**: Normal preset: mono (merged L+R), no SpeexDSP (noise suppression/dereverb off), merge + HPF + integer AGC, 32 kbps

**FR-1.4.2**: Enhanced preset: mono (merged L+R), SpeexDSP noise suppression + dereverb + custom integer AGC + HPF, 32 kbps

**FR-1.4.3**: Recording mode shall be stored in NVS and configurable via AT+MODE command

### 3.2 Storage Management

#### 3.2.1 SD Card File System

**FR-2.1.1**: The system shall use FAT32 file system on SD card via SDHC-SPI

**FR-2.1.2**: The system shall store recordings in `/SD:/REC/` directory

**FR-2.1.3**: The system shall detect SD card insertion/removal. **Not implemented**: the card sits inside the housing and has no detect switch. The firmware mounts it on first use and reports mount and I/O errors instead

**FR-2.1.4**: The system shall report SD card errors to user via AT command responses

**FR-2.1.5**: The system shall handle SD card write errors gracefully (close file, continue recording without storage)

**FR-2.1.6**: The system shall persist logs to the SD card for field debugging (`CONFIG_LOG_BACKEND_FS=y`, stored in `/SD:/LOG/`, rotating 128 KiB files x20 max, circular overwrite; default INF level in the debug build, runtime-switchable via `AT+LOG=off|info|debug`)

#### 3.2.2 Session Organization

**FR-2.2.1**: The system shall store a `YYYYMMDDHHMMSS` session in the fixed
timestamp bucket `/SD:/REC/YYYYMMDD/HH/MM/SS/`. The complete 14-digit session ID
remains the external identifier used by AT commands. Two recordings never share
an ID: a new one is later than the previous ID of the same boot while the clock
stands still (two starts in one second — a stop in the start window, then a
start — used to write the second over the first; a clock set to another time is
followed again) and is never an ID that is already on the card (the clock
restarts at its last saved second after a power cycle).

**FR-2.2.2**: The system shall create `session.json` with the session metadata (`id`, `duration` in seconds, `files`, `size` in bytes, `synced`, `channels`, `sample_rate`, `mode`, `recording` — see §7.3). `mode` is the channel layout of the file (`"mono"`), not the recording preset

**FR-2.2.3**: Audio files shall be stored in numbered group directories below
the session directory and named `{NNNN}.opus` (e.g., `0/0001.opus`,
`0/0002.opus`). Each group contains at most
`CONFIG_CLIP_STORAGE_FILES_PER_GROUP` files.

**FR-2.2.4**: The system shall create `marks.bin` for bookmark data (magic "BMRK", 2-byte count, N * 4-byte offsets)

**FR-2.2.5**: Session metadata shall include: `id`, `duration`, `files`, `size`, `synced`, `channels`, `sample_rate`, `mode`, `recording`

#### 3.2.3 Bookmark System

**FR-2.3.1**: The system shall add bookmarks on short button press during recording

**FR-2.3.2**: Bookmarks store offset in seconds from session start (4-byte uint32)

**FR-2.3.3**: Bookmarks are stored in binary format (`marks.bin`): magic "BMRK" + count + offset array

**FR-2.3.4**: The system shall support AT+MARK command to add bookmark during recording

**FR-2.3.5**: The system shall support AT+MARKS command with pagination to retrieve bookmarks

#### 3.2.4 Auto-Purge Policies

**FR-2.4.1**: Auto-delete is **not implemented**. `AT+AUTODEL` is accepted again for backward compatibility with the clients that send it, and as it always was the policy is only stored and reported — nothing is deleted automatically. Sessions are deleted explicitly with `AT+DELETE=<session_id>` after a verified sync, or reclaimed by `AT+GC`.

**FR-2.4.2**: The system shall identify fully synced sessions (synced_files == file_count) for cleanup

**FR-2.4.3**: The system shall provide `AT+DELETE=<session_id>` command to delete a specific session

**FR-2.4.4**: The system shall provide `AT+PURGE` to delete every session on the card, synced or not (the app's purge flow). It shall be refused while a recording runs, is paused or is starting, a transfer is active, USB mass storage is enabled, an OTA is in progress or a data reset is pending

### 3.3 Transport Layer

#### 3.3.1 Transport Abstraction

**FR-3.1.1**: The system shall implement a transport abstraction layer supporting BLE, UDP, and USB CDC transports

**FR-3.1.2**: Transport priority: UDP > BLE for active transport selection (UDP preferred for large transfers); USB CDC is a third AT-command channel with responses routed directly back over USB

**FR-3.1.3**: The transport layer shall support send, send_file_data, send_file_start, send_file_end, send_transfer_done, is_connected operations

#### 3.3.2 BLE Communication

**FR-3.2.1**: The system shall implement BLE GATT service with UUID `6E400001-B5A3-F393-E0A9-E50E24DCCA9E`

**FR-3.2.2**: The system shall provide Command Receive characteristic (Write): `6E400002-B5A3-F393-E0A9-E50E24DCCA9E`

**FR-3.2.3**: The system shall provide Response Send characteristic (Notify): `6E400003-B5A3-F393-E0A9-E50E24DCCA9E`

**FR-3.2.4**: The system shall provide File Data characteristic (Notify): `6E400004-B5A3-F393-E0A9-E50E24DCCA9E`

**FR-3.2.5**: The system shall require LE Secure Connections pairing. Legacy pairing is disabled (`CONFIG_BT_SMP_SC_PAIR_ONLY`), so a central without Secure Connections support cannot pair. The association method is Just Works: the device has no input or output, so the link is encrypted but not authenticated against a man-in-the-middle

**FR-3.2.6**: The system shall require encrypted connection

**FR-3.2.7**: The system shall support audio visualization data via BLE (7-byte packed energy level history, sent every ~200ms)

**FR-3.2.8**: The system shall send BLE event notifications for real-time state monitoring. Events shall include: state changes (IDLE/RECORDING/PAUSED with session ID and duration), bookmark additions (session ID, mark count), and status events (BLE connected/disconnected, Wi-Fi on/off, USB on/off). Events are JSON objects sent via GATT notify on the Response characteristic.

**FR-3.2.9**: BLE event notifications shall be dispatched immediately when events occur (not deferred), enabling the mobile app to update its UI without polling.

#### 3.3.3 Wi-Fi UDP Communication

**FR-3.3.1**: The system shall support Wi-Fi AP mode via nRF7002 (SSID: `ClipAP_XXXX`; the password is a random 8-character string generated per device at first boot — since 1.0.0 there is no universal default, read it with `AT+WIFI?`). Channel and regulatory domain are runtime settings (`AT+WIFICFG=channel:CC`)

**FR-3.3.2**: Wi-Fi AP shall use static IP `192.168.4.1` with DHCP server

**FR-3.3.3**: UDP file transfer server shall listen on port 8089

**FR-3.3.4**: UDP protocol shall use binary frame format with sequence numbers and CRC32 verification. The client sends HEARTBEAT (0x30) frames during a transfer; the device sends none (see §7.6)

**FR-3.3.5**: Frame types: DATA (0x01), FILE_ACK (0x03), FILE_START (0x10), FILE_END (0x11), TRANSFER_DONE (0x12), AT_RESP (0x20), HEARTBEAT (0x30)

**FR-3.3.6**: Wi-Fi shall be started manually (not auto-start) to save power when not in use

**FR-3.3.6a**: On battery the Wi-Fi shall switch itself off after a configurable idle time (`CONFIG_CLIP_WIFI_IDLE_TIMEOUT_S`, 300 s), in AP and in STA mode alike, with or without a client: the count restarts at every command or file frame over UDP and when a client joins or leaves. While VBUS is present it stays up. Below the Wi-Fi battery floor an open session closes after 30 s without a transfer; a transfer in progress finishes first. Set to 0 to disable

**FR-3.3.6b**: Wi-Fi start shall be refused while discharging below `CONFIG_CLIP_WIFI_MIN_BATTERY_PERCENT` (default 15%) or `CONFIG_CLIP_WIFI_MIN_BATTERY_MV` (default 3500 mV); charging or VBUS bypasses both. `AT+WIFI=on` returns `Battery too low, charge first`.

**FR-3.3.7**: Wi-Fi driver shall use Wi-Fi/BLE coexistence (MPSL_CX + NRF70_SR_COEX)

**FR-3.3.8**: The device shall list the networks in range for choosing a router (`AT+WSCAN`): both bands, the strongest first, one entry per SSID, in pages, with name, band, channel, signal and security of the network's strongest BSS (a network on both bands is one entry, as the stronger BSS). `open` and `wpa2` are joinable with `AT+WSTA`, WPA3-only and enterprise networks are marked as such. The scan is refused while a recording runs or is paused, below the Wi-Fi battery floor and while the Wi-Fi is up

#### 3.3.4 AT Command Protocol

**FR-3.4.1**: The system shall support EXEC commands: `AT+XX`

**FR-3.4.2**: The system shall support SET commands: `AT+XX=<value>`

**FR-3.4.3**: The system shall support GET commands: `AT+XX?`

**FR-3.4.4**: The system shall use JSON format for all responses

**FR-3.4.5**: The system shall return success response: `{"ok": true, "data": {...}}`

**FR-3.4.6**: The system shall return error response: `{"ok": false, "msg": "message"}` — the key is `msg`, never `error`. Some successful commands carry an informational `msg` as well

**FR-3.4.7**: AT commands shall be accepted from BLE, UDP, and USB CDC transports

#### 3.3.5 AT Command Set

The device has 36 commands in 1.0.0, each specified in the
[AT Command Reference](../protocol/at-commands.md):

| Area | Commands |
|------|----------|
| Status | `AT+GSTAT`, `AT+BATT`, `AT+STORAGE`, `AT+DEVICE`, `AT+VERSION`, `AT+TIME`, `AT+SN` |
| Recording | `AT+START`, `AT+STOP`, `AT+PAUSE`, `AT+RESUME`, `AT+MARK`, `AT+LIST`, `AT+MARKS`, `AT+GC`, `AT+PURGE` |
| Recordings and transfer | `AT+DOWNLOAD`, `AT+CANCEL`, `AT+DELETE`, `AT+FORMAT` |
| Connectivity | `AT+WIFI`, `AT+WSTA`, `AT+WSCAN`, `AT+WIFICFG`, `AT+UDP`, `AT+USB`, `AT+NAME` |
| Configuration | `AT+MODE`, `AT+BRIGHTNESS`, `AT+LOG`, `AT+AUTODEL` |
| Maintenance | `AT+DFU`, `AT+POWEROFF`, `AT+FACTORY`, `AT+PAIR`, `AT+REBOOT` |

#### 3.3.6 File Transfer Protocol

**FR-3.6.1**: The system shall support streaming file transfer via BLE notify or UDP

**FR-3.6.2**: Transfer chunk size is a compile-time constant: CONFIG_CLIP_TRANSFER_CHUNK_SIZE=4096 bytes

**FR-3.6.3**: The system shall support transfer cancel via AT+CANCEL. An interrupted or cancelled download is resumed by starting it again: the files already transferred (`synced` in `session.json`) are skipped. There is no paused transfer state

**FR-3.6.4**: The system shall allow non-blocking commands during transfer. A reply is not delayed by a running download: the transfer thread yields its ATT buffers to a waiting reply (measured: 0.3 s one second into a BLE download)

**FR-3.6.5**: The system shall update synced_files count in session.json on successful file transfer

**FR-3.6.6**: The system shall support continuous transfer mode: when recording while transferring, newly completed files are automatically queued

**FR-3.6.7**: The transfer subsystem shall coordinate with storage to wait for files to finish writing before transfer

#### 3.3.7 Connection Management

**FR-3.7.1**: The system shall auto-advertise when not connected. Advertising is re-checked every 5 s while no peer is connected, so it also comes back after a connection attempt that was never established — an event on which Zephyr stops legacy advertising without restarting it

**FR-3.7.2**: The system shall support bonding/pairing with mobile app (max 1 bonded device)

**FR-3.7.3**: The system shall store bond information in NVS

**FR-3.7.4**: The system shall allow AT+PAIR=reset to clear pairing. It is a full reset of the device's data: the bonds are cleared, then the settings storage is rebuilt and the SD card formatted before the device reboots

**FR-3.7.5**: The system shall reconnect automatically to bonded device

### 3.4 User Interface

#### 3.4.1 Button Input

**FR-4.1.1**: The system shall detect long press (> 1 second) on user button (GPIO1.15)

**FR-4.1.2**: The system shall detect short press on user button

**FR-4.1.3**: Long press shall toggle recording state:
- IDLE -> RECORDING (start new session)
- RECORDING -> IDLE (stop recording)

**FR-4.1.4**: Short press during recording shall add bookmark. A double click (two presses < 200 ms apart) shall pause a recording and resume a paused one; it had no action before

**FR-4.1.5**: Button input shall work even when BLE is connected

**FR-4.1.6**: The system shall use a custom GPIO button driver (CONFIG_GPIO_BUTTON) with dedicated thread

#### 3.4.2 OLED Display

**FR-4.2.1**: The system shall drive a CH1115 OLED display (88x48 pixels, I2C interface)

**FR-4.2.2**: Display shall use an event-driven UI state machine with dedicated UI thread

**FR-4.2.3**: UI states: OFF, PAIRING_GUIDE, STATUS_BAR, REC_WAVE, REC_DOT, MARKING, PAUSED, POWER_OFF, USB_CONNECTED, OTA, LOW_BATTERY (one-shot fullscreen warning until recharged)

**FR-4.2.4**: Display shall show recording state with wave/dot animation during recording

**FR-4.2.5**: Display shall show recording time during recording. **Not implemented**: the recording screen shows the wave/dot animation only. The elapsed time is reported when the recording stops (`AT+STOP`, the `state_change` event) and by `AT+GSTAT`

**FR-4.2.6**: Display shall show battery level and charging indicator

**FR-4.2.7**: Display shall show pairing guide when not bonded

**FR-4.2.8**: Display shall show status bar with battery, connection, and mode info

**FR-4.2.9**: Display shall show bookmark animation on AT+MARK

**FR-4.2.10**: Display brightness shall be configurable via AT+BRIGHTNESS (0-255, stored in NVS)

**FR-4.2.11**: Display shall show a fullscreen low-battery warning when the displayed battery level falls to 15% or below while discharging (one-shot until recharged). Automatic power-off is voltage-based (≤3.1V for 2 minutes, no charging/VBUS) and independent of the displayed percentage.

**FR-4.2.12**: Display shall update every 50ms for animation (DISPLAY_ANIMATION_PERIOD)

#### 3.4.3 Haptic Feedback

**FR-4.3.1**: The system shall provide haptic feedback on recording start (HAPTIC_SHORT: 100ms)

**FR-4.3.2**: The system shall provide haptic feedback on recording stop (HAPTIC_DOUBLE: 100ms on, 100ms off, 100ms on)

**FR-4.3.3**: The system shall provide haptic feedback on bookmark addition (HAPTIC_SHORT, from the button or `AT+MARK`)

**FR-4.3.3a**: A pause shall buzz short (HAPTIC_SHORT), and only after the microphones are off, from the button's double-click or `AT+PAUSE`: the motor must not be the last thing recorded

**FR-4.3.4**: The system shall provide haptic feedback on power off (HAPTIC_DOUBLE: 100-100-100ms)

**FR-4.3.5**: Haptic motor control is via PMIC GPIO1 -> BUCK1 (MOTOR_3V3), enabled by CONFIG_CLIP_HAPTIC_MOTOR_ENABLED (off by default in Kconfig, on in this application)

### 3.5 Power Management

#### 3.5.1 Battery Monitoring

**FR-5.1.1**: The system shall monitor battery via NPM1300 PMIC with nRF Fuel Gauge for accurate State of Charge estimation

**FR-5.1.2**: The system shall report a directionally rate-limited view of the nRF Fuel Gauge SoC: the displayed % moves at most `CONFIG_CLIP_BATTERY_DISPLAY_MAX_STEP` (default 3 points) per 60s poll, is persisted across reboot, and setting the step to 0 restores the raw gauge value

**FR-5.1.3**: The system shall report battery level in AT+GSTAT response

**FR-5.1.4**: The system shall display battery level on OLED

**FR-5.1.5**: The system shall automatically power off at/below `CONFIG_CLIP_BATTERY_SHUTDOWN_MV` (default 3.1V) continuously for `CONFIG_CLIP_BATTERY_SHUTDOWN_CONFIRM_MS` (default 2 minutes), using valid sensor readings and only while not charging/VBUS. Any reading above the floor resets the confirmation. The shutdown uses the graceful chain (stop recording, close files, cancel transfer, save fuel-gauge/time, ship mode) and never uses the displayed/raw SoC as the trigger.

#### 3.5.2 Charging Status

**FR-5.2.1**: The system shall detect charging state via NPM1300 PMIC

**FR-5.2.2**: The system shall report charging status in AT+GSTAT response

**FR-5.2.3**: The system shall display charging indicator on OLED

**FR-5.2.4**: When VBUS is present, no charge phase is running, the battery is not full, the thermal gate has not switched the charger off, and the latched nPM1300 charger error (`BCHGERRREASON`) is one of the two documented safety timers (trickle timeout, charge timeout) with no other bit set, the system shall release the charger by writing the charging current (`CONFIG_CLIP_CHARGE_ERROR_RECOVERY`, default y) — at most 3 attempts per VBUS session, 30 s apart. Sensor error bits are never released automatically

#### 3.5.3 CPU Frequency Scaling

**FR-5.3.1**: The system shall boost CPU to 128MHz during recording (nrfx_clock_divider_set HFCLK_DIV_1)

**FR-5.3.2**: The system shall drop CPU to 64MHz when idle (nrfx_clock_divider_set HFCLK_DIV_2)

**FR-5.3.3**: CPU boost shall be reference-counted to support concurrent audio and transfer operations

#### 3.5.4 PMIC Control

**FR-5.4.1**: The system shall control microphone power through the nPM1300 LDO1 rail (1.8 V): on while recording, off otherwise

**FR-5.4.2**: OLED power (`oled_reg`, gpio1.8) is switched on at boot and stays on; no code turns it off

**FR-5.4.3**: The Wi-Fi RF switch rail (`rfsw_reg`, gpio0.29) is declared always-on; no code switches it

**FR-5.4.4**: The system shall communicate with NPM1300 PMIC via I2C (address 0x6b)

**FR-5.4.5**: The system shall support ship mode power-off via regulator_parent_ship_mode()

### 3.6 Configuration & Settings

**FR-7.1**: The system shall store configuration in Zephyr settings subsystem (backed by LittleFS on external flash)

**FR-7.2**: The system shall provide AT commands for the configuration options that have a runtime setter (recording preset, brightness, device name, Wi-Fi channel and regulatory domain, sync server, log level). Noise suppression and dereverberation are build-time only

**FR-7.3**: The system shall support factory reset via AT+FACTORY=confirm (clears config, formats SD card, clears BLE bonds, reboots; the serial number is preserved)

**FR-7.4**: Configuration shall persist across reboots. A setter answers as soon as the value is in memory (0.1–0.2 s); its write to the external flash follows in the background, and a reboot or a power-off the device performs itself waits for a write that is still pending

**FR-7.5**: The system shall store Unix timestamp in settings for time persistence across reboots

### 3.7 Mobile App Requirements

**FR-6.1**: The mobile app shall discover and connect to device via BLE

**FR-6.2**: The mobile app shall send AT commands to control device

**FR-6.3**: The mobile app shall receive and parse JSON responses

**FR-6.4**: The mobile app shall stream file data from device (BLE or UDP)

**FR-6.5**: The mobile app shall display recording sessions with pagination

**FR-6.6**: The mobile app shall display session bookmarks with pagination

**FR-6.7**: The mobile app shall start/stop Wi-Fi AP for high-speed transfer

## 4. State Machine

### 4.1 Device States

| State | Description |
|-------|-------------|
| UNINITIALIZED | Boot, not yet ready |
| IDLE | Ready, not recording, no Wi-Fi session |
| RECORDING | Active audio recording |
| TRANSMITTING | In the transition table, never entered: a download runs while the device state stays where it was |
| WIFI_SYNC | Wi-Fi session active (access point or router mode), UDP transfer available |
| PAUSED | Recording paused — still a recording: the codec state stays allocated |
| ERROR | In the transition table, never entered |
| OTA | In the transition table, never entered: an upload reports its progress without changing the state |

Only `IDLE`, `RECORDING`, `PAUSED` and `WIFI_SYNC` are entered in 1.0.0. The
authoritative description of each event is in
[States, Events and the Button](../protocol/events.md).

### 4.2 State Transition Table

Same table as `transition_table` in `clip_event.c` (`same` = the state does not change, `–` = the event is refused):

```
                  START    STOP     PAUSE    RESUME   MARK     WIFI_ON  WIFI_OFF  POFF_S  POFF_E  STATUS  USB     OTA_S   OTA_D
UNINITIALIZED       –        –        –        –        –        –        –      same    same      –       –       –       –
IDLE             RECORDING   –        –        –        –     WIFI_SYNC    –      same    same    same    same    same    same
RECORDING           –      IDLE    PAUSED      –      same      –        –      same    same      –      same    same    same
TRANSMITTING        –        –        –        –        –    WIFI_SYNC     –      same    same      –      same    same    same
WIFI_SYNC           –        –        –        –        –      same      IDLE    same    same    same    same    same    same
PAUSED              –      IDLE      –     RECORDING  same      –        –      same    same      –      same    same    same
ERROR           IDLE        –        –        –        –    WIFI_SYNC     –      same    same    same    same    same    same
OTA                 –        –        –        –        –    WIFI_SYNC     –      same    same    same      –     same     IDLE
```

Two exceptions exist only in the experimental `CONFIG_CLIP_STA_RECORDING` build (off by default): a device joined to a router may then start a recording, and keeps recording when the link goes down.

### 4.3 State Constraints

**SC-1**: No Wi-Fi during a recording: `WIFI_ON` is refused in RECORDING and in PAUSED (a paused recording still holds the codec state on the heap); Wi-Fi can only be started from IDLE

**SC-2**: No stored recording during Wi-Fi: stored `START` (`normal`/`enhanced`) is refused while a Wi-Fi session is up; non-enhanced `AT+START=rtc` is allowed beside Wi-Fi (returning to `WIFI_SYNC` on `STOP`), and holding the button during an unattended `AT+UDP=auto,1` window preempts the window to start recording

**SC-3**: Pause/resume only during recording

**SC-4**: Transfer can occur independently of recording; it does not change the device state

## 5. Non-Functional Requirements

### 5.1 Performance Requirements

**NFR-1.1**: Audio latency from microphone to encoded data shall be < 50ms

**NFR-1.2**: File transfer speed over BLE shall be > 20 KB/s

**NFR-1.3**: File transfer speed over Wi-Fi UDP shall be significantly faster than BLE

**NFR-1.4**: Battery life for continuous recording: 14 hours in enhanced mode and 18 hours in normal mode per charge — the product specification figures, with the 240 mAh cell. No bench measurement of a full discharge is recorded in this repository (the earlier ">8 hours" figure was derived from a wrong 500 mAh assumption); production idle is ~350µA at 3.7V / 170µA steady baseline

**NFR-1.5**: Button response time shall be < 100ms

**NFR-1.6**: Display update time shall be < 50ms (50ms animation period)

**NFR-1.7**: AT command response time shall be < 200ms (excluding file transfer)

### 5.2 Reliability Requirements

**NFR-2.1**: The system shall handle SD card removal without data corruption

**NFR-2.2**: The system shall handle BLE disconnect during transfer without data loss (transfer can resume)

**NFR-2.3**: The system shall recover from audio buffer overflow (DMIC timeout recovery with retrigger)

**NFR-2.4**: The system shall maintain data integrity on unexpected power loss

**NFR-2.5**: The system shall handle concurrent button and BLE/UDP commands

**NFR-2.6**: The device shall reset itself when it hangs. The nRF hardware watchdog (`CONFIG_WATCHDOG`) is fed every 15 s with a 60 s timeout, so a device whose interrupts or kernel stop is reset; the feed stops when the main loop has made no progress for 120 s (`CONFIG_CLIP_WDT_STALL_S`), so an event handler that never returns is reset too. The next boot reports it: `resetreas` 2 and `fault` `wdt: main loop stalled`

### 5.3 Security Requirements

**NFR-3.1**: BLE connection shall require LE Secure Connections pairing, Just Works association (see FR-3.2.5)

**NFR-3.2**: All BLE communication shall be encrypted

**NFR-3.3**: The system shall support only one bonded device at a time (CONFIG_BT_MAX_PAIRED=1)

**NFR-3.4**: The system shall allow unpairing via AT+PAIR=reset

**NFR-3.5**: Factory reset shall clear all sensitive data (config, SD card, BLE bonds)

**NFR-3.6**: USB CDC serial interface shall be disabled by default. It shall only be enabled via the `AT+USB=on` command over BLE, and shall automatically disable when the USB cable is physically disconnected. This prevents unauthorized serial console access in production devices.

### 5.4 Compatibility Requirements

**NFR-4.1**: The system shall be compatible with BLE 5.0+ central devices

**NFR-4.2**: The system shall support iOS BLE Central API

**NFR-4.3**: The system shall support Android BLE GATT API

**NFR-4.4**: The system shall support SDHC cards

**NFR-4.5**: Wi-Fi AP default: 5GHz channel 36, US regulatory domain (runtime-configurable via AT+WIFICFG, channels 1-13 or 36-165)

### 5.5 Maintainability Requirements

**NFR-5.1**: The system shall support firmware updates via BLE (MCUmgr SMP OTA DFU, dual-image)

**NFR-5.2**: The system shall log errors for debugging (configurable log level via Kconfig)

**NFR-5.2a**: The system shall persist logs to the SD card (`/SD:/LOG/`) for field debugging. Logs are stored in rotating files (128 KiB each, max 20 files) with circular overwrite; the debug build defaults to INF level and the level is runtime-controlled by `AT+LOG=off|info|debug`. This enables post-mortem analysis of issues that occur in the field without requiring a live serial connection.

**NFR-5.3**: The system shall provide version information via AT+VERSION

**NFR-5.4**: The system shall provide diagnostic information via AT+GSTAT

## 6. Hardware Requirements & Constraints

### 6.1 nRF5340 Specifications

**HC-1.1**: Application Core: ARM Cortex-M33 @ 128MHz (boost) / 64MHz (idle)

**HC-1.2**: Network Core: ARM Cortex-M33 @ 64MHz

**HC-1.3**: Total SRAM: 512KB (split between cores); the application image is linked into 440 KB of it

**HC-1.4**: Total Flash: 1MB (split between cores)

### 6.2 Memory Constraints

**HC-2.1**: Internal flash (1 MB): 88 KB MCUboot bootloader + 936 KB application (single primary slot, overwrite-only — no A/B swap)

**HC-2.2**: Network-core image runs from RAM (`ram_flash`), not internal flash

**HC-2.2a**: External SPI flash OTA staging: 960 KB app-core secondary slot + 256 KB network-core secondary slot (MCUboot overwrite-only); remainder ~6.8 MB LittleFS

**HC-2.3**: External SPI Flash: 8MB total (PY25Q64H), ~6.8MB LittleFS for settings

**HC-2.4**: Heap: 70 912 bytes (CONFIG_HEAP_MEM_POOL_SIZE=70912) — shared by the Opus encoder, the SpeexDSP preprocessor and the Wi-Fi bring-up, which is why recording and Wi-Fi exclude each other

### 6.3 Power Constraints

**HC-3.1**: Battery: 4.20V-rated 240 mAh LiPo ("240" / HSZ 362123 cell)

**HC-3.2**: PMIC: NPM1300 with multiple regulators

**HC-3.3**: Charging: USB-C

**HC-3.4**: Power consumption targets:
- Recording: < 80mA
- Idle: < 10mA
- Transfer: < 40mA
- Sleep: < 1mA

**HC-3.5**: Wi-Fi shall switch itself off after 5 minutes without a command or a transfer on battery (`CONFIG_CLIP_WIFI_IDLE_TIMEOUT_S=300`) to maintain idle power targets when it is left on but unused (about 60 mA while the access point is up)

### 6.4 Peripheral Utilization

**HC-4.1**: PDM0: Microphone array interface (alias: dmic0)

**HC-4.2**: SPI4: SD card via SDHC-SPI (CS: gpio0.9)

**HC-4.3**: BLE via nRF5340 radio

**HC-4.4**: QSPI: nRF7002 Wi-Fi module

**HC-4.5**: GPIO1.15: User button (with custom input driver)

**HC-4.6**: I2C1: NPM1300 PMIC (address 0x6b) -- power, battery, 5 GPIOs

**HC-4.7**: I2C2: CH1115 OLED display (address 0x3c, 88x48, reset: gpio1.9)

**HC-4.8**: SPI3: External SPI flash PY25Q64H (CS: gpio0.20, 8MB)

## 7. Data Requirements

### 7.1 Audio Data Format

**DR-1.1**: Audio codec: Opus, stored as raw packets with a two-byte length prefix (DR-1.4) — no Ogg container on the device

**DR-1.2**: Sample rate: 16 kHz

**DR-1.3**: Bit depth: 16-bit

**DR-1.4**: Frame format: [2-byte little-endian length][Opus frame data]

**DR-1.5**: Frame size: 20ms (320 samples @ 16kHz)

**DR-1.6**: Max packet size: 4000 bytes

### 7.2 File Naming Convention

**DR-2.1**: Session directory: the fixed timestamp bucket `/SD:/REC/YYYYMMDD/HH/MM/SS/`; the 14-digit `YYYYMMDDHHMMSS` session ID (e.g., `20260328100500`) is what the AT commands use

**DR-2.2**: Audio files: `{NNNN}.opus` (e.g., `0001.opus`, `0002.opus`)

**DR-2.3**: Session metadata: `session.json`

**DR-2.4**: Bookmark data: `marks.bin`

### 7.3 Session Metadata (session.json)

Written when the recording starts and rewritten when it stops and after each transfer:

```json
{
  "id": "20260328100500",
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

`duration` is in seconds, `size` in bytes, `synced` the number of files transferred so far, and `recording` is `true` until the session is closed.

### 7.4 Bookmark Format (marks.bin)

Binary format (little-endian):
```
[Header: 4 bytes magic "BMRK"]
[Count: 2 bytes uint16]
[Entry 1: 4 bytes uint32 - offset in seconds from session start]
[Entry 2: 4 bytes uint32]
...
```

### 7.5 Configuration Storage (Settings/NVS)

**DR-5.1**: All configuration stored in Zephyr settings subsystem (backed by LittleFS on external SPI flash)

**DR-5.2**: Settings file path: `/lfs/settings/run`

**DR-5.3**: Settings keys — 13 under `config/`, plus `time/unix_timestamp` and `sn/value`:

| Settings Path | Default | Description |
|--------------|---------|-------------|
| config/mode | normal | Recording preset |
| config/noise_suppress | 12 | Noise suppression level (dB) — build-time, no AT command |
| config/dereverb_enabled | true | Dereverberation enabled — build-time, no AT command |
| config/oled_brightness | 32 | OLED brightness (0-255) |
| config/device_name | empty | Custom BLE device name (empty: `Clip XXXX`) |
| config/wifi_password | generated per device | Access-point password, created at first boot |
| config/wifi_channel | 36 | Access-point channel |
| config/wifi_reg_domain | US | Regulatory domain |
| config/wifi_sta_ssid | empty | Router to join in router mode (`AT+WSTA`) |
| config/wifi_sta_psk | empty | Its passphrase |
| config/udp_host | empty | Sync server (`AT+UDP`) |
| config/udp_port | 8089 | Sync server port |
| config/wifi_auto | 0 | Unattended sync (`AT+UDP=auto,1`) |

`AT+FACTORY` resets the `config/` keys only; the serial number (`sn/value`) and the time are kept.

**DR-5.4**: Time persistence: `time/unix_timestamp` (int64, saved/restored on boot)

### 7.6 UDP Protocol

**DR-6.1**: Binary frame protocol with sequence numbers and CRC32 verification

**DR-6.2**: Frame types: DATA (0x01), FILE_ACK (0x03), FILE_START (0x10), FILE_END (0x11), TRANSFER_DONE (0x12), AT_RESP (0x20), HEARTBEAT (0x30)

**DR-6.3**: Max UDP data per frame: 1024 bytes (`UDP_MAX_DATA_PER_FRAME`), behind a 9-byte header (type, sequence, length, CRC32)

**DR-6.4**: The device sends no heartbeat. The client sends HEARTBEAT (0x30) frames while a transfer runs; `CONFIG_CLIP_UDP_HEARTBEAT_INTERVAL_MS` is defined but not used

**DR-6.5**: Connection timeout: 30000ms (CONFIG_CLIP_UDP_CONNECTION_TIMEOUT_MS)

## 8. Storage Capacity Planning

### 8.1 Bitrate and Storage

| Preset | Channels | Bitrate (total) | Storage per Hour | Notes |
|------|----------|-----------------|-------------------|-------|
| Normal | Mono | 32 kbps | ~14.4 MB/hour | SpeexDSP bypassed; merge + HPF + integer AGC |
| Enhanced | Mono | 32 kbps | ~14.4 MB/hour | SpeexDSP noise suppress + dereverb + integer AGC |

The capacity examples below are computed against the current mono 32 kbps Opus rate (both presets, ~14.4 MB/hour).

### 8.2 Capacity Examples

| SD Card Size | Recording Hours (approx) |
|-------------|------------------------|
| 1 GB | ~69 hours |
| 4 GB | ~278 hours |
| 8 GB | ~556 hours |
| 32 GB | ~2222 hours |

These are codec-rate figures for bare cards. The storage and recording
time published for the product are in [Product: Hardware](../product/hardware.md).

## 9. User Interface Requirements

### 9.1 Button Interaction Design

**UI-1.1**: Long press (> 1s): Toggle SD recording state (IDLE <-> RECORDING)

**UI-1.2**: Short press (< 1s): Add bookmark (during recording)

**UI-1.2a**: Double click (< 200 ms between the presses): pause a recording, resume a paused one

**UI-1.3**: Button debounce: handled by custom GPIO input driver

**UI-1.4**: Haptic feedback on press confirmation (when haptic motor enabled)

### 9.2 OLED Screen Layout (88x48 pixels)

**UI-3.1**: Pairing guide screen: shown when BLE not bonded

**UI-3.2**: Recording screen: the bars follow the real-time audio energy for the first 10 s, then one still dot for the rest of the recording (nothing is redrawn: power). Not the elapsed time — tried and withdrawn on request (2026-12-13)

**UI-3.3**: Paused screen: the pause bars beside the elapsed time, drawn once

**UI-3.4**: Status bar: battery level (24x24 icons with 0–100% fill + charging) and right-hand state icon — Wi-Fi takes top priority with distinct icons for router STA (standard 3-arc Wi-Fi fan) vs access-point AP (concentric hotspot rings), followed by active BLE transfer, unsynced recordings, BLE connected, and charging. Shown for 3 s when a paired phone/computer connects or Wi-Fi comes up while the screen is off (it was the full 10 s); a transfer does not wake the screen

**UI-3.5**: Power-off confirmation screen: the power symbol and *Power Off* (releasing switches off)

**UI-3.6**: USB connected screen: the cable icon for 3 s when VBUS arrives (it was the status bar's 10 s), then the status bar with the charging symbol

**UI-3.7**: OTA update progress screen

**UI-3.8**: Low battery fullscreen warning (<=15%, discharging; one-shot until recharged)

### 9.3 Audio Visualization

**UI-4.1**: Recording display follows the real-time microphone level (a log-scaled 0–100 value from the audio thread; the 0–10 energy of the audio-vis characteristic is the BLE feed and is unchanged)

**UI-4.2**: Energy history (13 samples) is packed into 7 bytes and sent via BLE every ~200ms

**UI-4.3**: Display animation is a row of fourteen rounded bars that stretch and shrink with the microphone level for the first 10 seconds of a recording (2 px dashes in silence, up to 45 px at the loudest), then one still record dot — the same in both modes (1.0.0 replaced the mode-specific fast bars / slow dot, which did not follow the voice)

## 10. Glossary

| Term | Definition |
|------|------------|
| BLE | Bluetooth Low Energy |
| GATT | Generic Attribute Profile (BLE protocol) |
| PDM | Pulse Density Modulation (microphone interface) |
| Opus | Open-source audio codec |
| SpeexDSP | Audio processing library (noise suppression, dereverb) |
| NVS | Non-Volatile Storage (Zephyr settings/KV store) |
| PMIC | Power Management IC (NPM1300) |
| AT Command | Hayes-style command protocol |
| Session | A complete recording event with metadata |
| Bookmark | User-marked timestamp within a recording |
| Chunk | Segment file (time-based split of a recording) |
| Transport | Abstraction layer for BLE, UDP, and USB CDC communication |
| UDP | User Datagram Protocol (Wi-Fi file transfer) |

## 11. References

- Zephyr RTOS Documentation: https://docs.zephyrproject.org/
- nRF5340 Product Specification: https://infocenter.nordicsemi.com/
- Opus Codec RFC: https://datatracker.ietf.org/doc/html/rfc6716
- BLE GATT Specification: https://www.bluetooth.com/specifications/gatt/
- NPM1300 PMIC Datasheet: Nordic Semiconductor
- CH1115 OLED Datasheet: Wuxi Cloud
