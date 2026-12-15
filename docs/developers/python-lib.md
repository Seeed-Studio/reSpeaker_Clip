---
description: "The first Python library and tools for the reSpeaker Clip: ClipDevice, ClipCommands, SessionSync and WiFiSync, the clip-cli and the web tool."
---

# Python Library and Tools

`applications/clip/tests/` holds the first Python library for the Clip —
`ClipDevice`, `ClipCommands`, `SessionSync`, `WiFiSync` — together with a set
of command-line tools and the host test suite. It still works and is where
most of the ready-made tools live. For new code prefer the
[Python SDK](python-sdk.md) in `sdk/`, which is typed, serialises commands and
streams downloads; the two do not share code.

## Install

```sh
cd applications/clip/tests
pip install -r requirements.txt
```

Python 3.10 or newer, a Bluetooth adapter with BLE, and a Wi-Fi adapter for the
Wi-Fi tools. Set `CLIP_DEVICE_ADDRESS=AA:BB:CC:DD:EE:FF` to skip discovery.

## Concepts

| Class | Transport | Role |
|-------|-----------|------|
| `ClipDevice` | Bluetooth LE | Connects, pairs, sends AT commands, receives notifications |
| `ClipCommands` | — | High-level wrappers around the AT commands, built on a `ClipDevice` |
| `SessionSync`, `FileTransfer` | Bluetooth LE | Downloads a session, with resume |
| `WiFiDevice` | Wi-Fi UDP | Same `send_command()` interface as `ClipDevice`, over UDP |
| `WiFiSync` | Wi-Fi UDP | Blocking download of whole sessions |
| `codec` | — | Raw Opus frames to Ogg Opus, or to WAV through an Opus decoder |

A recording is a **session**; its ID is 14 digits such as `20261209093152`.
The device stores the audio as raw, length-prefixed Opus frames — not an Ogg
container — so a `.opus` file from the device must be converted before a
player or a transcription service can read it.

## Quick start

```python
import asyncio
from pathlib import Path
from clip import ClipDevice, ClipCommands, SessionSync

async def main():
    async with ClipDevice() as device:               # finds "Clip XXXX"
        cmds = ClipCommands(device)
        state = await cmds.get_state()
        print(state.state, state.battery)            # e.g. IDLE 96

        session_id = await cmds.start_recording("normal")
        await asyncio.sleep(10)
        await cmds.stop_recording()

        sync = SessionSync(device)
        result = await sync.sync(session_id, Path("recordings"))
        print(result["file_count"], "files")

asyncio.run(main())
```

Over Wi-Fi — join the Clip's network first; the password comes from `AT+WIFI?`
over Bluetooth:

```python
from pathlib import Path
from clip.wifi import WiFiSync

sync = WiFiSync("192.168.4.1", 8089)      # blocking, no asyncio needed
sync.connect()
for s in sync.list_sessions():
    print(s["id"])
sync.download_session(session_id, Path("recordings"), convert_ogg=True)
sync.disconnect()
```

## Command-line tools

All tools live in `applications/clip/tests/tools/`.

| Tool | What it does |
|------|--------------|
| `clip-cli.py` | The unified CLI: status, version, list, record, sync, delete, config, bookmark, terminal — over BLE (default) or `--transport wifi` |
| `ble_terminal.py` | Interactive AT terminal over Bluetooth; finds the device by itself |
| `udp_terminal.py` | Interactive AT terminal over Wi-Fi |
| `serial_terminal.py` | Interactive AT terminal over the USB serial port |
| `sync.py` | Downloads sessions over Bluetooth |
| `udp_sync.py` | Downloads sessions over Wi-Fi, CRC32-verified |
| `udp_sync_server.py` | A sync server: listens for the device's announcements and pulls its recordings — see [Wi-Fi](../guide/wifi.md) |
| `record.py` | Records and syncs at the same time; `SPACE` and `M` add bookmarks |
| `decode_opus.py` | Converts a downloaded `.opus` file to WAV |
| `clip-web.py` | A browser panel with status, recording control, session list, sync progress and configuration |
| `erase_settings.py` | Erases the settings partition through the bootloader's recovery mode |

A session with the CLI looks like this:

```sh
python tools/clip-cli.py status
python tools/clip-cli.py record --duration 5
python tools/clip-cli.py list
python tools/clip-cli.py sync --session <session_id>
```

![clip-cli status output: state, battery, mode, bitrate, session, duration](../assets/dev/cli-status.png)

![clip-cli list output: four sessions with file counts and sizes](../assets/dev/cli-list.png)

Wi-Fi from the CLI — switch the access point on from an interactive terminal
first (`python tools/ble_terminal.py`, then `AT+WIFI=on`; its reply carries the
network name, the address and the port), join that network on the computer,
then talk to the device over UDP:

```sh
python tools/clip-cli.py --transport wifi status
python tools/clip-cli.py --transport wifi sync --all-sessions
```

The browser panel (`clip-web.py`, served on port 5000) offers the same
actions with a live audio-visualisation and sync progress; it has a small REST
API and a WebSocket for scripts.

## API reference

### `ClipDevice`

| Signature | Returns | Notes |
|-----------|---------|-------|
| `ClipDevice(address=None, name_filter="Clip", debug=False)` | `ClipDevice` | Discovers devices when `address` is `None` |
| `await connect(timeout=10.0, sync_time=True, lazy_device_name=False)` | `None` | Three attempts; `sync_time` sets the device clock |
| `await disconnect()` | `None` | Stops the notifications |
| `await send_command(command, timeout=10.0)` | `dict` | An AT command and its JSON answer. The device answers each command exactly once, in order; a reply that is late is never given to the next command |
| `is_connected`, `device_name` | property | |
| `set_audio_vis_callback(fn)` | — | Live audio-energy notifications while recording |
| `get_transfer_progress()` | `dict` | Bytes and files of a running download |
| `await cancel()` | — | Cancels a transfer |

### `ClipCommands`

| Area | Methods |
|------|---------|
| Information | `get_version()`, `get_state()`, `get_time()`, `set_time(ts)`, `get_pairing_status()`, `get_battery_status()`, `get_storage_info()`, `reboot()` |
| Recording | `start_recording(mode="normal")`, `stop_recording()`, `pause_recording()`, `resume_recording()`, `add_bookmark()`, `get_bookmarks(session_id)`, `get_bookmarks_count(session_id)`, `ensure_idle()` |
| Sessions | `list_sessions(page=1, per_page=10)`, `list_all_sessions(per_page=15)`, `get_session_info(id)`, `list_session_files(id)`, `delete_session(id)`, `format_sd_card()` |
| Configuration | `get_mode()`, `set_mode(mode)`, `get_brightness()`, `set_brightness(value)`, `get_device_name()`, `set_device_name(name)`, `get_user_name()`, `get_config_dict()`, `set_config_dict(config, ignore_errors=True)` |
| Wi-Fi and USB | `wifi_on()`, `wifi_off()`, `get_wifi_status()`, `get_wifi_config()`, `set_wifi_config(channel, reg_domain)`, `usb_on()`, `usb_off()`, `get_usb_status()` |
| Maintenance | `power_off()`, `enter_dfu()`, `factory_reset()`, `pair_reset()`, `get_log_level()`, `set_log_level(mode)`, `cancel_transfer()` |
| Helpers | `wait_for_state(target, timeout=10.0)`, `wait_for_recording_to_start(5.0)`, `wait_for_recording_to_stop(5.0)` |

Of the device settings, only the mode, the brightness, the name and the Wi-Fi
configuration can be changed at runtime. Bitrate, codec complexity and noise
suppression are build-time settings and have no command.

### `SessionSync`

| Signature | Returns | Notes |
|-----------|---------|-------|
| `SessionSync(device, commands=None)` | `SessionSync` | Extends `FileTransfer` |
| `await sync(session_id, output_dir, delete_after=False, continuous=False, force=False, progress_callback=None, session_info=None, start_file=None)` | `dict` — `file_count`, `total_size`, `files`, `merged_file` | Resume is detected automatically; `force=True` starts over |
| `await sync_all(output_dir, delete_after=False, progress_callback=None)` | list | Every session |
| `await cancel()` | `None` | Thread-safe |

### `WiFiDevice` and `WiFiSync`

| Signature | Returns | Notes |
|-----------|---------|-------|
| `WiFiDevice(host="192.168.4.1", port=8089, timeout=10.0)` | `WiFiDevice` | Asynchronous; the same `send_command()` as `ClipDevice` |
| `WiFiSync(host="192.168.4.1", port=8089, timeout=120.0)` | `WiFiSync` | Blocking |
| `connect()` / `disconnect()` | `bool` / — | |
| `download_session(session_id, output_dir, convert_ogg=True, start_file=None, delete_after=False, progress_callback=None, cancel_after=None)` | `bool` | CRC32 per file; press `c` to cancel |
| `list_sessions()` / `delete_session(id)` | list / `bool` | |

### Exceptions

All derive from `ClipError`: `ConnectionError`, `DisconnectedError`,
`CommandError` (with the command in `.command`), `TransferError`,
`TimeoutError`, `ResponseError`, `StateError`.

## When something does not work

- **Commands hang after connecting.** The command characteristic needs an
  encrypted link; confirm the pairing dialog of the operating system, or
  remove an old bond and reconnect.
- **A command timed out.** The device will still answer it, and that reply
  must not be taken as the answer to the next command. The library waits for
  it first (`device.resync_timeout`, 30 s) and discards it; if it never
  comes, further commands raise `ConnectionError` until
  `disconnect()` and `connect()`. An empty command is refused on the spot:
  nothing on the device answers a zero-length write.
- **A command sent during a BLE download is slow to arrive** (firmware
  before 1.0.0: it waited for the download to end). The file stream held
  the BLE buffers. On 1.0.0 the reply comes while the download runs; on an
  older device avoid commands while `download_session()` runs.
- **CRC mismatch or zero files.** Bluetooth stacks sometimes drop
  notifications under load. Reconnect and sync again — `SessionSync` resumes.
- **Slow downloads.** Use Wi-Fi for large sessions.
- **A session stays on the device after `delete_after=True`.** It did not
  arrive whole, so it was kept: over BLE the result says `status:
  "incomplete"`, over UDP `download_session()` returned `False`. The device
  ended the transfer before the last file — a cancel, or a file it could not
  read; its `TRANSFER_DONE` frame is the same one a complete transfer sends.
  Sync again to resume from the files already there; only a whole session is
  deleted.

More examples — configuration, bookmarks, pause and resume, progress
callbacks — are in the repository:
[EXAMPLES.md](https://github.com/Seeed-Studio/reSpeaker_Clip/blob/main/applications/clip/tests/EXAMPLES.md)
and [README.md](https://github.com/Seeed-Studio/reSpeaker_Clip/blob/main/applications/clip/tests/README.md).
