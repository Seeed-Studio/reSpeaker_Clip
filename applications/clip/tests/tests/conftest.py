"""
Pytest fixtures for reSpeaker Clip tests.

This module provides shared fixtures for all test modules.
"""

import asyncio
import os
import pytest
import tempfile
import time
from pathlib import Path
from typing import AsyncGenerator, Generator
from unittest.mock import AsyncMock, MagicMock, Mock

import sys
sys.path.insert(0, str(Path(__file__).parent.parent))

from clip import ClipDevice, ClipCommands, FileTransfer
from clip.exceptions import ConnectionError

from .at_reply import decode_frame


# Device address from environment or None for auto-discovery
_DEVICE_ADDRESS = os.getenv("CLIP_DEVICE_ADDRESS")

# Check if we should skip device tests
_SKIP_DEVICE_TESTS = os.getenv("CLIP_SKIP_DEVICE_TESTS", "").lower() in ("1", "true", "yes")

# Tests marked `destructive` erase the card, the bonds or the settings. They
# run only when explicitly asked for, on a board whose card may be wiped.
_DESTRUCTIVE = os.getenv("CLIP_TEST_DESTRUCTIVE", "").lower() in ("1", "true", "yes")


def _can_connect_to_device():
    """Check if we can connect to a device."""
    if _SKIP_DEVICE_TESTS:
        return False
    return True


@pytest.fixture
def skip_if_no_device():
    """Skip test if no device is available."""
    if not _can_connect_to_device():
        pytest.skip("No device available (set CLIP_DEVICE_ADDRESS or enable device)")


# Session-scoped device - connects once at start, disconnects at end
class FrameLog:
    """Every File Data notification as the device sent it, with its arrival
    time. The device tests check the transfer frames
    (docs/protocol/ble-file-transfer.md) against the bytes the library
    reassembled from them."""

    def __init__(self, device: ClipDevice):
        # The device's own handler, bound before the log takes its place:
        # reading it back off the device would call this log again.
        self._handler = device._file_data_handler
        self.items: list = []          # (monotonic time, raw frame)

    def __call__(self, sender, data: bytearray):
        self.items.append((time.monotonic(), bytes(data)))
        self._handler(sender, data)

    def clear(self) -> None:
        self.items.clear()

    def decoded(self) -> list:
        return [decode_frame(raw) for _, raw in self.items]


@pytest.hookimpl(hookwrapper=True, tryfirst=True)
def pytest_runtest_makereport(item, call):
    """Keep the call report on the item: the fixture below reads it."""
    outcome = yield
    setattr(item, "rep_" + outcome.get_result().when, outcome.get_result())


@pytest.fixture(autouse=True)
async def a_failure_fails_alone(request):
    """Put the device back after a failed device test: Wi-Fi off, the
    recording stopped, IDLE. A test that died on a reply that never came
    left the AP up, and the tests after it failed on WIFI_SYNC before they
    reached their own point (four of them, 2026-12-10)."""
    yield
    report = getattr(request.node, "rep_call", None)
    if (report is None or not report.failed or request.node.get_closest_marker("unit")
            or not _DEVICE_ADDRESS):
        return
    try:
        device = request.getfixturevalue("device_session")
        # A reply that never came leaves the link out of step: rebuild it.
        if device._unsynced or device._outstanding:
            await device.disconnect()
            await device.connect()
        commands = ClipCommands(device)
        state = await commands.get_state()
        if state.state == "WIFI_SYNC":
            await device.send_command("AT+WIFI=off", timeout=30)
        elif state.state != "IDLE":
            try:
                await commands.stop_recording()
            except Exception:  # noqa: BLE001
                pass
        for _ in range(40):
            if (await commands.get_state()).state == "IDLE":
                break
            await asyncio.sleep(0.25)
    except Exception:  # noqa: BLE001
        pass


@pytest.fixture(scope="session")
async def device_session() -> AsyncGenerator[ClipDevice, None]:
    """
    Provide a connected device for all tests (session-scoped).

    This fixture connects once at the start of the test session and
    disconnects at the end, avoiding repeated connect/disconnect cycles.
    """
    if not _can_connect_to_device():
        pytest.skip("No device available (set CLIP_DEVICE_ADDRESS to run device tests)")

    dev = ClipDevice(address=_DEVICE_ADDRESS)
    dev.file_frames = FrameLog(dev)
    dev._file_data_handler = dev.file_frames      # connect() subscribes this
    try:
        await dev.connect()
        print(f"\n[TEST] Connected to device: {dev.address}")
        yield dev
    except ConnectionError as e:
        pytest.skip(f"Cannot connect to device: {e}")
    finally:
        try:
            await dev.disconnect()
            print(f"\n[TEST] Disconnected from device")
        except Exception:
            pass


# Function-scoped device for backward compatibility
@pytest.fixture
async def device(device_session: ClipDevice) -> AsyncGenerator[ClipDevice, None]:
    """
    Function-scoped device that reuses the session connection.

    Tests can use this fixture without triggering reconnects. One exception:
    a command the device never answered leaves the link refusing further
    commands on purpose (``ClipDevice.send_command``), so the link is rebuilt
    after such a test -- it fails alone instead of taking the suite with it.
    """
    yield device_session
    if device_session._unsynced or device_session._outstanding:
        try:
            await device_session.disconnect()
            await device_session.connect()
        except Exception:
            pass


@pytest.fixture
def mock_device():
    """Provide a mock device for unit tests."""
    mock = MagicMock(spec=ClipDevice)
    mock.is_connected = True
    mock.address = "00:11:22:33:44:55"
    mock.send_command = AsyncMock(return_value={"ok": True, "data": {}})
    mock._clear_file_state = Mock()
    return mock


@pytest.fixture
def mock_commands(mock_device):
    """Provide mock commands for unit tests."""
    mock = MagicMock(spec=ClipCommands)
    mock.device = mock_device
    mock.get_version = AsyncMock()
    mock.get_state = AsyncMock()
    mock.get_time = AsyncMock(return_value=1700000000)
    mock.set_time = AsyncMock(return_value=True)
    mock.get_mode = AsyncMock(return_value="normal")
    mock.set_mode = AsyncMock(return_value=True)
    mock.ensure_idle = AsyncMock()
    mock.wait_for_recording_to_start = AsyncMock(return_value=True)
    mock.wait_for_recording_to_stop = AsyncMock(return_value=True)
    mock.wait_for_state = AsyncMock(return_value=True)
    # Session ID format: YYYYMMDDHHMMSS (14 digits, no underscore)
    mock.start_recording = AsyncMock(return_value="20240101120000")
    mock.stop_recording = AsyncMock(return_value={"duration": 5.0})
    mock.add_bookmark = AsyncMock()
    return mock


@pytest.fixture
async def commands(device: ClipDevice) -> ClipCommands:
    """
    Provide a ClipCommands instance for tests.

    Automatically ensures device is in IDLE state after each test.
    """
    cmds = ClipCommands(device)
    yield cmds

    # Cleanup: ensure device is back to IDLE state
    try:
        await cmds.ensure_idle()
    except Exception:
        # Ignore cleanup errors, device may already be disconnected
        pass


@pytest.fixture
async def recording_session(commands: ClipCommands):
    """A short recording made for the test and deleted after it.

    Tests that need a session on the card must not depend on what happens
    to be there: an empty card made every transfer test skip.
    """
    await commands.ensure_idle()
    session_id = await commands.start_recording("normal")
    assert await commands.wait_for_recording_to_start(8)
    await asyncio.sleep(3)
    await commands.stop_recording()
    assert await commands.wait_for_recording_to_stop(10)
    info = await commands.get_session_info(session_id)
    yield info
    try:
        await commands.ensure_idle()
        await commands.delete_session(session_id)
    except Exception:
        pass


@pytest.fixture(scope="session")
async def long_session(device_session: ClipDevice):
    """30 s of audio (~110 KB): a BLE download of it runs for ~11 s, long
    enough to interrupt or to send a command into.

    Recorded once per test session and left on the card until the end, so a
    test must not assume it is unsynced: compare ``synced_files`` before and
    after. The tests that erase the card (test_at_protocol.py, destructive)
    run before any user of this fixture."""
    commands = ClipCommands(device_session)
    await commands.ensure_idle()
    session_id = await commands.start_recording("normal")
    assert await commands.wait_for_recording_to_start(8)
    await asyncio.sleep(30)
    await commands.stop_recording()
    assert await commands.wait_for_recording_to_stop(15)
    info = await commands.get_session_info(session_id)
    assert info.size > 60 * 1024, f"recording too short to be interrupted: {info.size} B"
    yield session_id
    try:
        await commands.ensure_idle()
        await commands.delete_session(session_id)
    except Exception:
        pass


@pytest.fixture
def temp_dir() -> Generator[Path, None, None]:
    """Provide a temporary directory for file operations."""
    with tempfile.TemporaryDirectory() as tmpdir:
        yield Path(tmpdir)


@pytest.fixture
def temp_file(temp_dir: Path) -> Path:
    """Provide a path for a temporary file."""
    return temp_dir / "test_output.opus"


@pytest.fixture
def output_dir(temp_dir: Path) -> Path:
    """Provide an output directory for downloads."""
    out = temp_dir / "output"
    out.mkdir(parents=True, exist_ok=True)
    return out


class SavedState:
    """Helper to save and restore device state."""
    def __init__(self, commands: ClipCommands):
        self._commands = commands
        self._original_config = None

    async def __aenter__(self):
        # Save original configuration
        self._original_config = await self._commands.get_config_dict()
        return self

    async def __aexit__(self, *args):
        # Restore original configuration
        if self._original_config:
            await self._commands.set_config_dict(self._original_config)


@pytest.fixture
async def saved_state(commands: ClipCommands) -> SavedState:
    """
    Fixture that saves and restores device config around a test.

    Usage:
        @pytest.mark.asyncio
        async def test_something(commands, saved_state):
            async with saved_state:
                # Modify config here
                await commands.set_mode("enhanced")
            # Config is automatically restored
    """
    return SavedState(commands)


# Marks configuration
def pytest_configure(config):
    """Configure custom pytest markers."""
    config.addinivalue_line(
        "markers", "stress: mark test as stress test (long-running)"
    )
    config.addinivalue_line(
        "markers", "slow: mark test as slow (requires device interaction)"
    )
    config.addinivalue_line(
        "markers", "unit: mark test as unit test (no device required)"
    )
    config.addinivalue_line(
        "markers", "device: mark test as requiring a physical device"
    )
    config.addinivalue_line(
        "markers",
        "destructive: erases the card, the bonds or the settings; runs only with "
        "CLIP_TEST_DESTRUCTIVE=1, on a board whose card may be wiped",
    )


def pytest_collection_modifyitems(items):
    """
    Modify test collection to add skip markers for device tests.

    This allows tests to be collected even when no device is available.
    """
    for item in items:
        if any(mark.name == "destructive" for mark in item.iter_markers()) and not _DESTRUCTIVE:
            item.add_marker(pytest.mark.skip(
                reason="erases the card / bonds / settings: "
                       "set CLIP_TEST_DESTRUCTIVE=1 on a disposable board"))
            continue
        # Check if test uses device or commands fixture
        if "device" in item.fixturenames or "commands" in item.fixturenames:
            # Add device marker if not already marked
            if not any(mark.name == "unit" for mark in item.iter_markers()):
                if not any(mark.name == "device" for mark in item.iter_markers()):
                    item.add_marker(pytest.mark.device)
