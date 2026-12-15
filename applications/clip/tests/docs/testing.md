# Testing Guide for reSpeaker Clip

This guide covers testing the reSpeaker Clip device using the Python test framework.

## Quick Start

```bash
cd applications/clip/tests

# Install dependencies
pip install -r requirements.txt

# Run unit tests only (no device required)
pytest tests/ -m unit -v

# Run everything against a device over BLE (it must be paired with this host);
# the device tests skip when no device answers
export CLIP_DEVICE_ADDRESS=AA:BB:CC:DD:EE:FF
pytest tests/ -m "not stress" -v

# Run specific test file
pytest tests/test_basic.py -v

# The tests that erase the card / bonds / settings, on a disposable board
CLIP_TEST_DESTRUCTIVE=1 pytest tests/test_at_protocol.py -m destructive -v

# The same, with the computer pairing the device again by itself after the
# factory reset (the script is the verified bluetoothctl recipe of the bench)
CLIP_TEST_DESTRUCTIVE=1 CLIP_BENCH_REPAIR=/path/to/pair-again.sh \
    pytest tests/test_at_protocol.py -m destructive -v

# Run with coverage report
pytest tests/ --cov=clip --cov-report=html
```

## Running Tests Without a Device

When no reSpeaker Clip device is available:

```bash
# Run only unit tests (no device required)
pytest tests/test_unit.py -v

# Run with marker to skip device tests
pytest tests/ -m unit -v

# Skip device tests explicitly
pytest tests/ -m "not device" -v

# Set environment variable to skip all device tests
export CLIP_SKIP_DEVICE_TESTS=1
pytest tests/ -v
```

To run tests that require a device:

```bash
# Set device address to skip discovery
export CLIP_DEVICE_ADDRESS=AA:BB:CC:DD:EE:FF

# Run all tests (device tests will use the address)
pytest tests/ -v

# Run only device tests
pytest tests/ -m device -v
```

## Test Organization

### Directory Structure

```
applications/clip/tests/
├── clip/                    # Python library (device control)
│   ├── __init__.py
│   ├── client.py            # BLE client class
│   ├── commands.py          # AT command wrappers
│   ├── transfer.py          # File transfer handling
│   ├── codec.py             # OGG Opus encoding/decoding
│   ├── wifi.py              # WiFi UDP transport
│   ├── progress.py          # Unified progress display
│   ├── exceptions.py        # Custom exceptions
│   └── utils.py             # Utility functions
├── tests/                   # pytest test cases
│   ├── __init__.py
│   ├── conftest.py          # pytest fixtures (device session, recordings)
│   ├── at_reply.py          # Reply and file-frame checks the tests share
│   ├── test_at_protocol.py  # Every AT command, every form (table from the firmware)
│   ├── test_combinations.py # Commands in RECORDING / PAUSED / RTC / transfer / WiFi
│   ├── test_recording.py    # Recording control and bookmarks
│   ├── test_storage.py      # Listing, paging, delete, storage info
│   ├── test_transfer.py     # Downloads frame by frame, cancel, sync
│   ├── test_config.py       # Settings through the library
│   ├── test_basic.py        # Identity, status, time, battery, pairing
│   ├── test_udp.py          # The UDP transport: AT and a download over Wi-Fi (opt-in)
│   ├── test_reply_pairing.py # The client against a fake device (no device)
│   └── test_unit.py         # Unit tests (no device required)
├── tools/                   # Utility scripts
│   ├── ble_terminal.py      # Interactive BLE terminal
│   ├── clip-cli.py          # Unified CLI (BLE + WiFi)
│   ├── clip-web.py          # Web interface
│   ├── record.py            # Record + real-time sync
│   ├── serial_terminal.py   # USB CDC serial terminal
│   ├── sync.py              # BLE session sync
│   ├── udp_sync.py          # WiFi UDP session sync
│   ├── udp_terminal.py      # UDP AT terminal
│   └── decode_opus.py       # Opus to WAV converter
├── audio_test/              # Audio quality test corpus + results
├── docs/                    # Documentation
├── requirements.txt         # Python dependencies
└── pytest.ini               # pytest configuration
```

### Test Categories

- **Unit tests** (`unit`): the library against a fake device — no Clip needed
- **Device tests** (`device`, most also `slow`): real commands over BLE. They
  record what they need and delete it afterwards, so nothing depends on what
  is on the card
- **UDP transport tests** (`test_udp.py`, opt-in): AT commands and a
  download over UDP, the replies to `AT+WSTA=off` and `AT+WIFI=off` sent over
  UDP, and who is obeyed when a sync server is configured. They need the
  computer that runs pytest to be on the LAN the device is on, so they run
  only with `CLIP_TEST_UDP=1` and STA credentials on the device
  (`AT+WSTA=<ssid>,<psk>`): the device joins the saved router, the tests talk
  to the address it reports and take it off the router again. The router's
  credentials never appear in the tests. AP mode is left to a bench
  procedure: `AT+WIFI=on` over BLE, join `ClipAP_…` on the computer by hand,
  then send AT commands to `192.168.4.1:8089` — among them `AT+WIFI=off`,
  which has to be answered before the access point goes down.
- **Stress tests** (`stress`): long-running
- **Destructive tests** (`destructive`): erase the card, the bonds or the
  settings; skipped unless `CLIP_TEST_DESTRUCTIVE=1`. `TestDestructive` in
  `test_at_protocol.py` runs them in one order: `AT+FORMAT`, `AT+GC`,
  `AT+FACTORY=confirm`, then `AT+PAIR=reset`. The last two unbond the
  device. With `CLIP_BENCH_REPAIR` set to a script that pairs this computer
  with the device again, the test after the factory reset runs it and checks
  what the reset left (an empty card and the defaults); without it that test
  is skipped. After `AT+PAIR=reset` the device is unbonded and its settings
  are whatever the reset left: pair again and restore them by hand.

### Test Markers

```bash
# Run only unit tests
pytest tests/ -m unit

# Run only slow tests
pytest tests/ -m slow

# Skip stress tests
pytest tests/ -m "not stress"

# List all markers
pytest --markers
```

### What the device tests assume

- A paired host: the suite never pairs, so it never changes the bonds.
- The card may gain and lose recordings (`AT+DELETE` of the sessions it made)
  but is never formatted — unless `CLIP_TEST_DESTRUCTIVE=1` is set.
- `AT+USB=on` is not sent while USB power is present (`AT+BATT?` `vbus`).
```

## Using the clip Library

### Basic Usage

```python
import asyncio
from clip import ClipDevice, ClipCommands

async def main():
    # Connect to device
    async with ClipDevice() as device:
        cmds = ClipCommands(device)

        # Get device state
        state = await cmds.get_state()
        print(f"State: {state.state}")
        print(f"Battery: {state.battery}%")

        # Get version
        version = await cmds.get_version()
        print(f"Firmware: {version.firmware}")

asyncio.run(main())
```

### Recording Control

```python
from clip import ClipDevice, ClipCommands

async def record_audio():
    async with ClipDevice() as device:
        cmds = ClipCommands(device)

        # Start recording
        session_id = await cmds.start_recording("normal")
        print(f"Recording: {session_id}")

        # Wait 5 seconds
        await asyncio.sleep(5)

        # Add bookmark
        await cmds.add_bookmark("Interesting part")

        # Stop recording
        result = await cmds.stop_recording()
        print(f"Duration: {result['duration']}s")

asyncio.run(record_audio())
```

### File Transfer

```python
from clip import ClipDevice, FileTransfer
from pathlib import Path

async def download_session():
    async with ClipDevice() as device:
        transfer = FileTransfer(device)

        # Download all files from a session
        result = await transfer.download_session(
            "20240101120000",
            Path("./downloads"),
        )

        print(f"Downloaded {result['file_count']} files")
        print(f"Merged: {result.get('merged_file')}")

asyncio.run(download_session())
```

### Session Sync

```python
from clip import ClipDevice, SessionSync

async def sync_all():
    async with ClipDevice() as device:
        sync = SessionSync(device)

        # Sync all sessions
        results = await sync.sync_all(Path("./downloads"))

        for result in results:
            print(f"{result['session_id']}: {result['status']}")

asyncio.run(sync_all())
```

## Tool Scripts

### ble_terminal.py - Interactive Terminal

```bash
# Auto-discover and connect (pass a BLE address to skip discovery)
python tools/ble_terminal.py
python tools/ble_terminal.py AA:BB:CC:DD:EE:FF
```

Shortcut commands in terminal:
- `version` - Get version info
- `gstat` - Get device status
- `start` - Start recording
- `stop` - Stop recording
- `pause` / `resume` - Pause and resume recording
- `mark` - Add bookmark
- `quit` / `exit` - Exit terminal

Anything else is sent as an AT command — an `AT+` prefix is added
automatically if missing (e.g. `LIST` → `AT+LIST`, or type `AT+LIST` directly).

### sync.py - File Sync Tool

```bash
# Sync latest session
python tools/sync.py

# Sync specific session
python tools/sync.py --session 20240101120000

# Sync all sessions
python tools/sync.py --all-sessions

# Show status only
python tools/sync.py --status

# Delete sessions from the device after syncing
# (by default synced sessions are kept on the device)
python tools/sync.py --delete

# Force re-sync from the beginning (ignore synced status)
python tools/sync.py --session 20240101120000 --resync

# Exit after no new files are found (instead of monitoring)
python tools/sync.py --oneshot

# Custom output directory
python tools/sync.py -o /path/to/downloads
```

### decode_opus.py - Opus Decoder

```bash
# Decode Opus to WAV
python tools/decode_opus.py recording.opus recording.wav

# Decode stereo
python tools/decode_opus.py recording.opus recording.wav --channels 2

# Different sample rate
python tools/decode_opus.py recording.opus recording.wav --sample-rate 48000
```

## Environment Variables

```bash
# Set device address for auto-discovery
export CLIP_DEVICE_ADDRESS=AA:BB:CC:DD:EE:FF

# Run tests - will use the device address
pytest tests/ -v
```

## Writing New Tests

### Test Template

```python
import pytest
from clip import ClipCommands

@pytest.mark.asyncio
class TestMyFeature:
    """Test my feature."""

    async def test_basic_operation(self, commands: ClipCommands):
        """Should do basic operation."""
        result = await commands.some_command()
        assert result is not None

    async def test_with_fixture(self, commands: ClipCommands, saved_state):
        """Test with state restoration."""
        async with saved_state:
            # Modify config here
            await commands.set_mode("enhanced")
            # Config is automatically restored
```

### Best Practices

1. **Use fixtures**: Leverage `device`, `commands`, and `saved_state` fixtures
2. **Clean up**: Always restore device state after tests
3. **Use markers**: Mark slow tests with `@pytest.mark.slow`
4. **Handle errors**: Use `pytest.raises()` for expected errors
5. **Skip gracefully**: Use `pytest.skip()` when tests can't run

### Example Test

```python
import pytest
from clip import ClipCommands
from clip.exceptions import CommandError

@pytest.mark.asyncio
@pytest.mark.slow
class TestRecording:
    """Test recording functionality."""

    async def test_start_stop_recording(self, commands: ClipCommands):
        """Should start and stop recording."""
        await commands.ensure_idle()

        # Start recording
        session_id = await commands.start_recording("normal")
        assert session_id is not None

        # Verify state
        state = await commands.get_state()
        assert state.state == "RECORDING"

        # Wait and stop
        await asyncio.sleep(2)
        result = await commands.stop_recording()

        assert result["duration"] >= 2
```

## Troubleshooting

### Connection Issues

```bash
# Scan for device
python tools/ble_terminal.py

# If device not found, check Bluetooth is on
# On Linux: sudo systemctl start bluetooth
```

### Test Failures

```bash
# Run with verbose output
pytest tests/ -vv

# Run with pdb on error
pytest tests/ --pdb

# Run specific test
pytest tests/test_basic.py::TestBasicCommands::test_get_version -v
```

### Dependency Issues

```bash
# Reinstall dependencies
pip install -r requirements.txt --force-reinstall

# Check versions
pip list | grep -E "(bleak|pytest)"
```

## Continuous Integration

Example GitHub Actions workflow:

```yaml
name: Tests
on: [push, pull_request]
jobs:
  test:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v3
      - uses: actions/setup-python@v4
        with:
          python-version: '3.10'
      - run: pip install -r applications/clip/tests/requirements.txt
      - run: pytest applications/clip/tests/tests/ -m "not stress"
```

## Additional Resources

- [Protocol Documentation](../../../../docs/protocol/index.md)
- [Architecture Documentation](../../../../docs/firmware/architecture/index.md)
- [Development Notes](../../../../docs/firmware/development-log.md)
