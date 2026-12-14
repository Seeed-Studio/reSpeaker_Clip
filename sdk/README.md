# reSpeaker Clip SDK

The new Python SDK for the current reSpeaker Clip firmware.  It is intentionally
independent from `applications/clip/tests`: that directory remains the legacy
test/tool collection and is neither imported nor modified by this package.

The SDK provides:

- an asynchronous, typed AT-command API;
- BLE transport (`pip install -e '.[ble]'`) and dependency-free Wi-Fi/UDP transport;
- `clip.dfu`, a pure-Python USB serial-recovery (mcumgr SMP over CDC) flasher for the
  bootloader — triggers the 1200-baud reboot itself, uploads `signed.bin` / `ota.zip`,
  lists images, erases settings or the SD card (`pip install -e '.[dfu]'`, pyserial only);
- sequential command dispatch, so concurrent callers cannot consume one another's
  command responses;
- streaming file download to `*.part` files, with length and CRC32 checks before an
  atomic rename;
- live RTC audio streaming (`AT+START=rtc`), with sequence-gap accounting; and
- an intentionally small CLI for common inspection and download tasks.

## Install for development

```sh
cd /path/to/reSpeaker_Clip/sdk
python -m pip install -e '.[dev,ble]'
pytest
```

BLE is optional.  Wi-Fi/UDP needs only the Python standard library.  `clip.dfu`
needs only `pyserial` (the `dfu` extra): `clip.dfu --ports` lists the Clip ports,
`clip.dfu <image.signed.bin | ota.zip>` flashes and resets, `clip.dfu --list` shows
the installed images, `clip.dfu --erase-settings --confirm` / `--erase-sd --confirm`
run the bootloader's recovery commands.

Installation registers these commands on `PATH`:

```sh
clip.terminal --transport ble --address AA:BB:CC:DD:EE:FF
clip.sync --transport udp --all --output recordings
clip.record --transport ble --mode enhanced --duration 60
clip.stream --transport ble --address AA:BB:CC:DD:EE:FF
clip.stream --transport udp --host 192.168.199.242 --duration 30
clip.sync-server --output recordings --delete --close-wifi
clip.wifi --address AA:BB:CC:DD:EE:FF
clip.web --transport udp
clip.dfu build/clip/zephyr/zephyr.signed.bin   # flash over the charging base USB cable
```

`clip-sdk` remains the compact JSON-oriented CLI; the `clip.*` commands are the
interactive and workflow-oriented tools. `clip.web` is always registered but
requires the `web` extra when run: `pip install -e '.[web]'` (or `.[web,ble]`
when it controls a BLE device).

## RTC live streaming

`AT+START=rtc` runs the microphone pipeline without touching the SD card;
`AT+DOWNLOAD=<session>` then streams live Opus frames over **BLE** or **Wi-Fi
UDP** (when Wi-Fi is up, the firmware runs normal non-enhanced Opus so the
encoder fits beside the Wi-Fi stack). The device produces; your code consumes.

**`clip.stream`** streams and captures — nothing else:

```sh
clip.stream --transport ble --address AA:BB:CC:DD:EE:FF
clip.stream --transport udp --host 192.168.199.242 --duration 30
```

Frames are written as a received-packet log — 2-byte little-endian length +
raw Opus packet (`rtc-<session>.bin.part` while streaming, atomically renamed
to `rtc-<session>.bin` on a normal stream end). It is not a standard media
container: parse the length-prefixed records and feed each packet to a
packet-level Opus decoder.
Without `--duration`, streaming continues until `Ctrl-C`; specify, for
example, `--duration 30` for a bounded run. `Ctrl-C` sends `AT+STOP`.

The Python API mirrors the CLI; see
[docs/api.md](docs/api.md#consuming-stream-data) for the three ways to
consume stream data (frame callback, chunk/stack push, complete `.bin`):

```python
from clip.stream import StreamReceiver

def handle_opus_frame(opus_packet: bytes) -> None:
    # One real-time Opus packet per call (nominally 20 ms of audio).
    # This payload excludes the STREAM_DATA type, sequence and length fields.
    process(opus_packet)

receiver = StreamReceiver(on_frame=handle_opus_frame)  # sync, non-blocking
session = await clip.start_rtc()
token = await clip.stream_rtc(session, receiver)
try:
    await receiver.wait_start(timeout=10)
    ...
    await clip.stop_recording()                    # ends the RTC stream
    await receiver.wait_end(timeout=5)
finally:
    # always release the handler slot, even on error paths
    clip.transport.detach_file_frame_handler(token)
```

`receiver.add_sink(capture.feed)` registers another consumer of the same Opus
payload; `capture.feed` writes each packet to the `.bin` log but is not the
source of the real-time frames. Do not replace the transport's single
file-frame handler—use `on_frame` or `add_sink()` to consume live packets.

## Quick start

```python
import asyncio
from pathlib import Path

from clip import ClipClient, BleTransport


async def main() -> None:
    async with ClipClient(BleTransport(name="Clip")) as clip:
        print(await clip.status())
        sessions = await clip.list_all_sessions()
        if sessions:
            result = await clip.download_session(sessions[0].id, Path("recordings"))
            print(result.files)


asyncio.run(main())
```

For Wi-Fi after enabling the Clip AP:

```python
from clip import ClipClient, UdpTransport

async with ClipClient(UdpTransport()) as clip:
    print(await clip.storage())
```

## Documentation

- [Quick start](docs/quickstart.md) — install, first connection, record & download
- [API reference](docs/api.md) — every client method, model, and exception
- [File transfers](docs/transfers.md) — streaming, CRC32, resume, cancel
- [Wi-Fi](docs/wifi.md) — credentials, channel/regdomain, BLE → Wi-Fi handoff, router mode
- [Troubleshooting](docs/troubleshooting.md) — desync, pairing, UDP, recovery
- [Architecture](docs/architecture.md) — design notes; direct-run utilities in
  [tools/README.md](tools/README.md)
