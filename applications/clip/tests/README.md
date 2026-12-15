# reSpeaker Clip Python library and tools

The first Python library for controlling the reSpeaker Clip over BLE and WiFi,
with its command-line tools and test suite. For new code prefer the newer
[Python SDK](../../../sdk/README.md) in `sdk/`; the two do not share code.

## Installation

```bash
cd applications/clip/tests
pip install -r requirements.txt            # the library and the tools
pip install pytest pytest-asyncio          # only for the test suite
```

## Quick Start

```bash
# CLI (BLE)
python tools/clip-cli.py status

# CLI (WiFi - connect to device AP first)
python tools/clip-cli.py --transport wifi status

# Web UI
python tools/clip-web.py --transport wifi
```

## Running the tests

```bash
pytest -m unit              # no device needed
pytest -m "not stress"      # against a paired Clip (CLIP_DEVICE_ADDRESS, or auto-discovery)
```

The device tests record what they need and delete it afterwards. The tests
that erase the card, the bonds or the settings (`AT+FORMAT`, `AT+GC`,
`AT+PURGE`, `AT+PAIR=reset`, `AT+FACTORY=confirm`) are marked
`destructive` and run only with `CLIP_TEST_DESTRUCTIVE=1`; the UDP
transport tests need `CLIP_TEST_UDP=1` and the USB mass-storage tests
`CLIP_TEST_USB_MSC=1`. Markers, fixtures and the conventions for a new test:
[docs/testing.md](docs/testing.md).

## File Structure

```
applications/clip/tests/
├── clip/                  # The library
│   ├── __init__.py        # Public exports
│   ├── client.py          # BLE client (ClipDevice)
│   ├── commands.py        # AT command API (ClipCommands)
│   ├── transfer.py        # File transfer (SessionSync, FileTransfer)
│   ├── codec.py           # OGG Opus encoding/decoding
│   ├── wifi.py            # WiFi UDP transport (WiFiDevice, WiFiSync)
│   ├── progress.py        # Unified progress display (SyncProgress)
│   ├── utils.py           # Shared utilities
│   └── exceptions.py      # Exception classes
├── tools/                 # CLI tools
│   ├── clip-cli.py        # Unified CLI (BLE + WiFi)
│   ├── clip-web.py        # Web interface backend (static/index.html: the frontend)
│   ├── record.py          # Record and real-time sync
│   ├── sync.py            # BLE session sync
│   ├── udp_sync.py        # WiFi session sync
│   ├── udp_sync_server.py # LAN sync server: listens for the device's announcements and pulls
│   ├── ble_terminal.py    # Interactive BLE terminal
│   ├── udp_terminal.py    # Interactive terminal over WiFi
│   ├── serial_terminal.py # Interactive terminal over the USB serial port
│   ├── erase_settings.py  # Erases the settings partition through the bootloader
│   ├── decode_opus.py     # Opus to WAV converter
│   ├── stress_round.py    # A stress round: recording, Wi-Fi, storage and the idle power-off, every check counted
│   └── test_cancel_handoff.py # Cancel hand-off between download and recording
├── tests/                 # pytest suite (unit tests and device tests)
├── docs/testing.md        # Markers, fixtures, test conventions
├── audio_test/            # The audio quality benchmark (ASR word error rates) and its reports
├── corpus/                # The speech corpus the benchmark uses
├── pytest.ini
├── requirements.txt
├── README.md
└── EXAMPLES.md
```

## Library Usage

```python
import asyncio
from clip import ClipDevice, ClipCommands, SessionSync

async def main():
    async with ClipDevice() as device:
        cmds = ClipCommands(device)

        state = await cmds.get_state()
        print(f"Battery: {state.battery}%")

        session = await cmds.start_recording("normal")
        await asyncio.sleep(10)
        await cmds.stop_recording()

asyncio.run(main())
```

## Environment Variables

| Variable | Description |
|----------|-------------|
| `CLIP_DEVICE_ADDRESS` | BLE MAC address (skips auto-discovery) |

## See Also

- [EXAMPLES.md](EXAMPLES.md) - Detailed usage examples
- [docs/testing.md](docs/testing.md) - Testing guide (pytest, markers, fixtures)
- [docs/protocol/index.md](../../../docs/protocol/index.md) - AT command protocol
