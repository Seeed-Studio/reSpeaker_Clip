---
description: "The Python SDK for the reSpeaker Clip (respeaker-clip-sdk): a typed asyncio client over Bluetooth LE or Wi-Fi, its command-line tools, and how to install it."
---

# Python SDK

The `sdk/` directory holds the Python SDK (`respeaker-clip-sdk`): a typed,
asynchronous client for the Clip over Bluetooth LE or Wi-Fi, plus command-line
tools for the everyday tasks. The Wi-Fi transport needs nothing but the
standard library; for Bluetooth it uses `bleak`.

<figure>
  <img src="../assets/diagrams/python-sdk.svg" alt="Your code and the clip.* commands use ClipClient, which sends commands over BleTransport or UdpTransport to the Clip; downloads stream to a .part file; StreamReceiver and a jitter buffer handle the live stream">
  <figcaption>One client, two transports. Downloads stream to a `.part` file, are checked with CRC32 and renamed.</figcaption>
</figure>

## Install

```sh
cd sdk
python -m pip install -e '.[dev,ble]'   # development install with Bluetooth
pytest                                   # no hardware needed
```

| Extra | Installs |
|-------|----------|
| `ble` | `bleak`, for `BleTransport` |
| `dfu` | `pyserial`, for `clip.dfu` (USB serial-recovery flashing) |
| `web` | FastAPI and uvicorn, for the `clip.web` browser panel |
| `wifi` | nothing to install — `clip.wifi` drives the host's own network tool (`nmcli`, `networksetup`, `netsh`) |
| `examples` | what the RTC examples need (an Opus decoder, NumPy) |
| `dev` | pytest |

Python 3.10 or newer is required.

## First contact over Bluetooth

```python
import asyncio
from clip import BleTransport, ClipClient

async def main() -> None:
    async with ClipClient(BleTransport(name="Clip")) as clip:
        print(await clip.status())          # state, battery, session, free space
        print(await clip.battery())
        print(await clip.firmware_version())

asyncio.run(main())
```

`BleTransport(address=None, *, name="Clip", connect_timeout=15.0)` scans for a
device whose name contains `Clip` when no address is given; pass an address to
skip the scan. Pairing is Just Works — no PIN.

## Record, list, download

```python
async with ClipClient(BleTransport(name="Clip")) as clip:
    await clip.set_time(datetime.now(timezone.utc))   # from datetime import datetime, timezone — an int Unix timestamp works too
    session_id = await clip.start_recording(mode="enhanced")
    await asyncio.sleep(30)
    await clip.stop_recording()

    sessions = await clip.list_all_sessions()    # newest first
    result = await clip.download_session(sessions[0].id, "recordings")
    print(result.files)                          # the downloaded file paths
```

Large sessions download much faster over Wi-Fi:

```python
from clip import ClipClient, UdpTransport

async with ClipClient(UdpTransport()) as clip:   # 192.168.4.1:8089
    print(await clip.storage())
```

`UdpTransport(host="192.168.4.1", port=8089)` expects the host to be on the
Clip's network: the access point it creates (the password comes from
`AT+WIFI?`) or, in router mode, the same LAN. `clip.wifi.handoff_to_wifi(clip)`
does the whole hand-off from a Bluetooth connection: it switches the Clip's
access point on, joins the host with `nmcli`, `networksetup` or `netsh`, and
verifies the device over UDP.

## Command-line tools

Installing the SDK registers these commands:

| Command | What it does |
|---------|--------------|
| `clip-sdk --transport ble status` | One-shot JSON output for a single command |
| `clip.terminal --transport ble` | Interactive AT terminal over Bluetooth or UDP |
| `clip.sync --transport udp --all --output recordings` | Downloads the newest, a selected, or all sessions; optional delete after success |
| `clip.record --transport ble --mode enhanced --duration 60` | Starts and stops a recording, with optional periodic bookmarks |
| `clip.stream --transport ble --duration 30` | [RTC live streaming](rtc-streaming.md) over BLE or Wi-Fi UDP (`--transport udp --host <ip>`): captures packets to a log |
| `clip.sync-server --output recordings --delete --close-wifi` | LAN sync server (`LanSyncServer`): listens for `0x40` announcements and pulls sessions from every Clip that joins the router |
| `clip.wifi --address AA:BB:CC:DD:EE:FF` | Bluetooth-to-Wi-Fi hand-off |
| `clip.web --transport udp` | A local browser panel; needs the `web` extra |
| `clip.dfu clip-1.0.0-production-signed.bin` | Flashes a signed image or `ota.zip` over the charging base USB cable through the bootloader's serial recovery (1200-baud trigger, upload, reset); `--ports`, `--list`, `--reset`, `--erase-settings --confirm`, `--erase-sd --confirm`; needs the `dfu` extra. See [Firmware Update](../guide/firmware-update.md#usb-serial-recovery) |

The same tools can be run from the source tree without installing:
`python sdk/tools/terminal.py`, and so on.

## API at a glance

| Area | Methods |
|------|---------|
| Status and information | `status()`, `battery()`, `storage()`, `device_name()`, `firmware_version()`, `get_time()`, `set_time()`, `request("AT+...")` |
| Configuration | `mode()`, `set_mode()`, `brightness()`, `set_brightness()`, `configured_name()`, `set_name()`, `log_mode()`, `pairing_status()` |
| Recording | `start_recording(mode=None)`, `stop_recording()`, `pause_recording()`, `resume_recording()`, `bookmark()` |
| Sessions and files | `list_sessions()`, `list_all_sessions()`, `session_details()`, `list_files()`, `list_bookmarks()`, `delete_session(id, confirm=True)`, `cleanup_storage(confirm=True)`, `purge_sessions(confirm=True)` |
| Download | `start_download()`, `cancel_download()`, `download_session()` |
| Wi-Fi and USB | `wifi()`, `start_wifi()`, `stop_wifi()`, `wifi_config()`, `set_wifi_config()`, `usb_enabled()`, `set_usb_enabled()` |
| Router mode | `scan_networks()`, `router()`, `join_router(ssid, password)`, `rejoin_router()`, `leave_router()` |
| Sync server | `sync_server()`, `set_sync_server(host, port)`, `set_unattended_sync(enabled)`, `clear_sync_server()`, plus `LanSyncServer` / `clip.sync-server` for unattended LAN pulls |
| Factory tooling | `device_identity()`, `write_serial_number(sn, mac=None)` |
| Power and maintenance | `reboot()`, `enter_dfu()`, `power_off(confirm=True)`, `format_storage(confirm=True)`, `reset_pairing(confirm=True)`, `factory_reset(confirm=True)` |
| Live stream | `start_rtc()`, `stream_rtc()`; the receiver and the playback buffer live in their own modules, `clip.stream.StreamReceiver` and `clip.jitter.JitterBuffer` — see [RTC live streaming](rtc-streaming.md) |

The complete reference, with every model and exception, lives with the SDK:

- [Quick start](https://github.com/Seeed-Studio/reSpeaker_Clip/blob/main/sdk/docs/quickstart.md)
- [API reference](https://github.com/Seeed-Studio/reSpeaker_Clip/blob/main/sdk/docs/api.md)
- [File transfers](https://github.com/Seeed-Studio/reSpeaker_Clip/blob/main/sdk/docs/transfers.md) — streaming, CRC32, resume, cancel
- [Wi-Fi](https://github.com/Seeed-Studio/reSpeaker_Clip/blob/main/sdk/docs/wifi.md) — the hand-off, channel and regulatory domain
- [Troubleshooting](https://github.com/Seeed-Studio/reSpeaker_Clip/blob/main/sdk/docs/troubleshooting.md)

## Things to know

- **One command at a time.** The protocol has no request id, so the client
  serialises commands. After a timeout the transport is out of step until you
  disconnect and reconnect.
- **Errors are exceptions.** A firmware error raises `CommandError`; a
  timeout `CommandTimeoutError`; a failed transfer `TransferError` or
  `TransferTimeoutError`. All derive from `ClipError`.
- **Destructive calls need `confirm=True`.** Formatting, factory reset,
  power-off and unpairing refuse to run otherwise.
- **The HTTP panel is local.** `clip.web` binds to `127.0.0.1` on purpose; it
  can record and delete sessions.
- **Router mode is three calls — and experimental in 1.0.0**, like the sync
  server below ([release notes](../release_notes/v1.0.0.md#experimental)). The Clip joins the user's router instead of
  hosting an access point, so the phone or the computer keeps its internet
  connection. List the networks in range, join one, and talk UDP to the
  address the router leased:

  ```python
  networks = await clip.scan_networks()          # strongest first
  router = await clip.join_router(networks[0].ssid, "the password")
  async with ClipClient(UdpTransport(host=router.host, port=router.port)) as lan:
      print(await lan.status())
  await clip.leave_router()                      # the network stays saved
  ```

  `WifiNetwork.joinable` says whether the firmware can join a network (open
  and WPA2-personal; WPA3-only, WEP and enterprise are listed but cannot be
  joined), `needs_password` whether to ask for one. A scan is refused while
  the device's Wi-Fi is up, a recording runs or the battery is low.
- **Unattended LAN sync is built in.** Configure the device with
  `set_sync_server(host, port)` and `set_unattended_sync(True)`, and run
  `clip.sync-server` (or embed `LanSyncServer`) on a host on the same LAN.
  `auto_delete_days()` works (`AT+AUTODEL` is accepted again), but the
  firmware only stores that policy; nothing is deleted automatically.

## OLED control

See [Custom OLED content](oled.md) for messages, priorities, bitmap layout and differential updates.
