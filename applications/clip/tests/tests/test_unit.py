"""
Unit tests that don't require a physical device.

Tests utility functions, dataclasses, and library internals.
"""

import binascii
import json
import socket
import struct
import time
from pathlib import Path

import pytest
from unittest.mock import AsyncMock

from clip.utils import (
    parse_session_id,
    format_session_id,
    format_bytes,
    format_duration,
    validate_session_id,
    merge_opus_files,
    error_message,
)
from clip.commands import (
    VersionInfo,
    DeviceState,
    SessionInfo,
    BookmarkInfo,
    BatteryStatus,
)
from clip.exceptions import ClipError, ConnectionError, CommandError, TransferError
from clip.wifi import (
    UDP_FRAME_DATA,
    UDP_FRAME_FILE_ACK,
    UDP_FRAME_FILE_START,
    UDP_FRAME_FILE_END,
    UDP_FRAME_AT_RESP,
)


@pytest.mark.unit
class TestUtilityFunctions:
    """Test utility functions."""

    def test_parse_session_id(self):
        """Should parse session ID into components."""
        session_id = "20240101120000"      # the device's format: YYYYMMDDHHMMSS
        result = parse_session_id(session_id)

        assert result['year'] == 2024
        assert result['month'] == 1
        assert result['day'] == 1
        assert result['hour'] == 12
        assert result['minute'] == 0
        assert result['second'] == 0

    def test_parse_invalid_session_id(self):
        """Should return empty dict for invalid session ID."""
        assert parse_session_id("invalid") == {}
        assert parse_session_id("") == {}
        assert parse_session_id("20240101_120000") == {}   # underscore form never existed
        assert parse_session_id("2024010112000") == {}    # 13 digits
        assert parse_session_id("20241301125960")['month'] == 13   # shape only, no calendar check

    def test_format_session_id_default(self):
        """Should format current time as session ID."""
        session_id = format_session_id()

        assert isinstance(session_id, str)
        assert len(session_id) == 14  # YYYYMMDDHHMMSS
        assert validate_session_id(session_id)
        assert parse_session_id(session_id)["year"] >= 2026

    def test_format_session_id_timestamp(self):
        """Should format specific timestamp as session ID."""
        timestamp = 1704067200  # 2024-01-01 00:00:00 UTC
        session_id = format_session_id(timestamp)

        # Same answer on every host, whatever its time zone
        assert session_id == "20240101000000"
        assert validate_session_id(session_id)
        assert format_session_id(timestamp + 1) == "20240101000001"
        assert format_session_id(1704153599) == "20240101235959"

    def test_format_bytes(self):
        """Should format byte counts correctly."""
        assert format_bytes(0) == "0.0 B"
        assert format_bytes(500) == "500.0 B"
        assert format_bytes(1024) == "1.0 KB"
        assert format_bytes(1536) == "1.5 KB"
        assert format_bytes(1024 * 1024) == "1.0 MB"
        assert format_bytes(1024 * 1024 * 1024) == "1.0 GB"

    def test_format_duration(self):
        """Should format duration correctly."""
        assert format_duration(0) == "0s"
        assert format_duration(30) == "30s"
        assert format_duration(60) == "1:00"
        assert format_duration(90) == "1:30"
        assert format_duration(3600) == "1:00:00"
        assert format_duration(3661) == "1:01:01"

    def test_validate_session_id(self):
        """Should validate session ID format."""
        assert validate_session_id("20240101120000") is True
        assert validate_session_id("20261210024656") is True
        assert validate_session_id("2024010112000") is False   # Too short
        assert validate_session_id("202401011200000") is False  # Too long
        assert validate_session_id("20240101_120000") is False  # Underscore form never existed
        assert validate_session_id("2024-01-01T12:00:00") is False
        assert validate_session_id("20240101T120000") is False
        assert validate_session_id("2024010112000a") is False
        assert validate_session_id("invalid") is False
        assert validate_session_id("") is False

    def test_error_message(self):
        """Should read the reason the firmware put in a failed response."""
        assert error_message({"ok": False, "msg": "Cannot start WiFi in current state"}) == \
            "Cannot start WiFi in current state"
        assert error_message({"ok": False, "error": "old key"}) == "old key"
        assert error_message({"ok": False}, "Nothing said") == "Nothing said"
        assert error_message({}) == "Command failed"

    async def test_failed_command_carries_device_message(self, mock_device):
        """The device answers {"ok":false,"msg":...}; the error should say so."""
        from clip import ClipCommands

        mock_device.send_command = AsyncMock(
            return_value={"ok": False, "msg": "Cannot start WiFi in current state"})
        commands = ClipCommands(mock_device)

        with pytest.raises(CommandError) as refused:
            await commands.wifi_on()

        assert "current state" in str(refused.value)
        assert refused.value.command == "AT+WIFI=on"

    async def test_list_all_sessions_follows_the_page_size_served(self, mock_device):
        """15 per page asked, 12 served: the loop must go by the served size.

        With the asked-for size the stop check ended the listing at page 5
        (60 of 69) and the oldest recordings were never returned."""
        from clip import ClipCommands

        served = 12
        total = 69
        ids = [f"2026120{i:05d}" for i in range(total)]

        def page_response(cmd, *_args):
            """The device pages with the size it serves, as AT+LIST does."""
            if cmd == "AT+LIST":
                number = 1
            else:
                number = int(cmd[len("AT+LIST?"):].split("&")[0])
            start = (number - 1) * served
            return {"ok": True, "data": {"total": total, "page": number, "per_page": served,
                                         "sessions": [{"id": i, "files": 1, "size": 1000}
                                                      for i in ids[start:start + served]]}}

        mock_device.send_command = AsyncMock(side_effect=page_response)
        commands = ClipCommands(mock_device)

        sessions = await commands.list_all_sessions(per_page=15)

        assert [s.id for s in sessions] == ids
        assert mock_device.send_command.await_count == 6


@pytest.mark.unit
class TestDataClasses:
    """Test dataclasses."""

    def test_version_info_from_the_firmware_reply(self):
        """AT+VERSION carries the version at the top level: no data object,
        no hardware / SDK / build fields."""
        version = VersionInfo.from_response({'ok': True, 'firmware': '1.0.0'})

        assert version.firmware == '1.0.0'

    def test_version_info_from_an_empty_reply(self):
        assert VersionInfo.from_response({}).firmware == ''

    def test_device_state_from_a_gstat_reply(self):
        """A GSTAT reply as the firmware builds it while recording."""
        response = {
            'ok': True,
            'data': {
                'state': 'RECORDING',
                'recording': True,
                'session': '20261210120000',
                'duration': 125,
                'battery': 85,
                'charging': False,
                'temp': 26,
                'voltage': 4223,
                'mode': 'normal',
                'bitrate': 32000,
                'free_space': 1842,
                'device': 'Clip 828B',
            }
        }

        state = DeviceState.from_response(response)

        assert (state.state, state.recording, state.session_id) == \
            ('RECORDING', True, '20261210120000')
        assert (state.battery, state.charging, state.mode, state.bitrate) == \
            (85, False, 'normal', 32000)
        assert (state.free_space, state.duration) == (1842, 125)

    def test_device_state_from_an_idle_gstat_reply(self):
        """IDLE: no session, and `recording` is false although a start may
        already say RECORDING in its own window."""
        response = {
            'ok': True,
            'data': {
                'state': 'IDLE',
                'recording': False,
                'session': None,
                'duration': 0,
                'battery': 50,
                'charging': False,
                'temp': 26,
                'voltage': 4223,
                'mode': 'enhanced',
                'bitrate': 32000,
                'free_space': 1842,
                'device': 'Clip 828B',
            }
        }

        state = DeviceState.from_response(response)

        assert (state.state, state.recording, state.session_id) == ('IDLE', False, None)
        assert (state.battery, state.mode, state.duration) == (50, 'enhanced', 0)

    def test_device_state_from_a_minimal_reply(self):
        """A reply with only the state: the rest falls back, recording false."""
        state = DeviceState.from_response({'ok': True, 'data': {'state': 'RECORDING',
                                                                'battery': 50}})

        assert (state.state, state.battery, state.recording) == ('RECORDING', 50, False)
        assert (state.charging, state.mode, state.bitrate, state.free_space) == \
            (False, 'normal', 32000, 0)
        assert state.session_id is None and state.duration is None

    def test_session_info_from_dict(self):
        """Should create SessionInfo from dict."""
        data = {
            'id': '20261210120000',
            'files': 5,
            'size': 1024000,
        }

        session = SessionInfo.from_dict(data)

        assert session.id == '20261210120000'
        assert session.files == 5
        assert session.size == 1024000

    def test_bookmark_info_from_response(self):
        """Should create BookmarkInfo from response."""
        response = {
            'ok': True,
            'data': {
                'offset': 10.5,
                'file': '00001.opus',
                'note': 'Test bookmark',
            }
        }

        bookmark = BookmarkInfo.from_response(response)

        # A bookmark is its offset only; the other keys are ignored.
        assert bookmark.offset == 10.5

    def test_battery_status_from_response(self):
        """Should create BatteryStatus from response."""
        response = {
            'ok': True,
            'data': {
                'percent': 75,
                'charging': True,
                'voltage': 4100,
            }
        }

        battery = BatteryStatus.from_response(response)

        assert battery.percent == 75
        assert battery.charging is True
        assert battery.voltage == 4.1      # volts (firmware reports mV)

    def test_battery_status_from_flat_response(self):
        """Should handle flat response structure."""
        response = {
            'ok': True,
            'battery': 60,
            'charging': False,
        }

        battery = BatteryStatus.from_response(response)

        assert battery.percent == 60
        assert battery.charging is False
        assert battery.voltage is None


@pytest.mark.unit
class TestExceptions:
    """Test custom exceptions."""

    def test_clip_error(self):
        """Base exception should work."""
        error = ClipError("Test error")
        assert str(error) == "Test error"
        assert isinstance(error, Exception)

    def test_connection_error(self):
        """ConnectionError should be ClipError."""
        error = ConnectionError("Connection failed")
        assert isinstance(error, ClipError)
        assert str(error) == "Connection failed"

    def test_command_error(self):
        """CommandError should be ClipError."""
        error = CommandError("Command failed")
        assert isinstance(error, ClipError)
        assert str(error) == "Command failed"

    def test_transfer_error(self):
        """TransferError should be ClipError."""
        error = TransferError("Transfer failed")
        assert isinstance(error, ClipError)
        assert str(error) == "Transfer failed"


@pytest.mark.unit
class TestMergeOpusFiles:
    """Test Opus file merging."""

    def test_merge_opus_files(self, temp_dir):
        """Should merge multiple Opus files."""
        # Create test files
        file1 = temp_dir / "0001.opus"
        file2 = temp_dir / "002.opus"
        output = temp_dir / "merged.opus"

        file1.write_bytes(b"OGG_OPUS_DATA_1")
        file2.write_bytes(b"OGG_OPUS_DATA_2")

        # Merge
        result = merge_opus_files([file1, file2], output)

        assert result is True
        assert output.exists()
        assert output.read_bytes() == b"OGG_OPUS_DATA_1OGG_OPUS_DATA_2"

    def test_merge_opus_files_sorted(self, temp_dir):
        """Should merge files in the given order, not sorted by name."""
        # Create test files in non-sorted order
        file3 = temp_dir / "003.opus"
        file1 = temp_dir / "0001.opus"
        file2 = temp_dir / "002.opus"
        output = temp_dir / "merged.opus"

        file1.write_bytes(b"A")
        file2.write_bytes(b"B")
        file3.write_bytes(b"C")

        # Merge with unsorted list
        result = merge_opus_files([file3, file1, file2], output)

        assert result is True
        # Files are written in the order of the list (file3, file1, file2)
        assert output.read_bytes() == b"CAB"

    def test_merge_nonexistent_file(self, temp_dir):
        """Should handle nonexistent files gracefully."""
        output = temp_dir / "merged.opus"

        # Create one existing, one nonexistent
        file1 = temp_dir / "0001.opus"
        file1.write_bytes(b"DATA")

        result = merge_opus_files([file1, temp_dir / "nonexistent.opus"], output)

        # Should succeed (skips missing files)
        assert result is True
        assert output.read_bytes() == b"DATA"

    def test_merge_empty_list(self, temp_dir):
        """Should handle empty file list."""
        output = temp_dir / "merged.opus"

        result = merge_opus_files([], output)

        assert result is True
        assert not output.exists()


@pytest.mark.unit
class TestRecordingModes:
    """Test recording mode constants."""

    def test_recording_modes(self):
        """Should have all expected modes."""
        from clip.commands import ClipCommands

        assert hasattr(ClipCommands, 'MODE_NORMAL')
        assert hasattr(ClipCommands, 'MODE_ENHANCED')
        assert hasattr(ClipCommands, 'MODE_STEREO')
        assert hasattr(ClipCommands, 'MODE_MERGE')

        assert ClipCommands.MODE_NORMAL == "normal"
        assert ClipCommands.MODE_ENHANCED == "enhanced"
        assert ClipCommands.MODE_STEREO == "stereo"
        assert ClipCommands.MODE_MERGE == "merge"

    def test_recording_modes_list(self):
        """Recording modes list should contain all modes."""
        from clip.commands import ClipCommands

        assert "normal" in ClipCommands.RECORDING_MODES
        assert "enhanced" in ClipCommands.RECORDING_MODES
        assert "stereo" in ClipCommands.RECORDING_MODES
        assert "merge" in ClipCommands.RECORDING_MODES


@pytest.mark.unit
class TestClipDeviceInit:
    """Test ClipDevice initialization."""

    def test_init_with_address(self):
        """Should initialize with address."""
        from clip import ClipDevice

        device = ClipDevice(address="AA:BB:CC:DD:EE:FF")

        assert device.address == "AA:BB:CC:DD:EE:FF"
        assert device.name_filter == "Clip"   # the device advertises "Clip XXXX"

    def test_init_without_address(self):
        """Should initialize without address."""
        from clip import ClipDevice

        device = ClipDevice()

        assert device.address is None
        assert device.name_filter == "Clip"   # the device advertises "Clip XXXX"

    def test_init_with_custom_filter(self):
        """Should initialize with custom name filter."""
        from clip import ClipDevice

        device = ClipDevice(name_filter="MyDevice")

        assert device.name_filter == "MyDevice"

    def test_initially_not_connected(self):
        """Device should not be connected initially."""
        from clip import ClipDevice

        device = ClipDevice()
        assert device.is_connected is False


@pytest.mark.unit
class TestCommandsInit:
    """Test ClipCommands initialization."""

    def test_init_with_device(self, mock_device):
        """Should initialize with device."""
        from clip import ClipCommands

        commands = ClipCommands(mock_device)

        assert commands.device is mock_device


class FakeUdpSocket:
    """Replays queued datagrams from `recvfrom()`; records what is sent.

    An exhausted queue (or a `None` entry) is a receive timeout, exactly
    what the library sees when the device sends nothing more.
    """

    def __init__(self, replies):
        self.replies = list(replies)
        self.sent = []

    def settimeout(self, timeout_s):
        self.timeout = timeout_s

    def sendto(self, data, addr):
        self.sent.append(bytes(data))

    def recvfrom(self, bufsize):
        if not self.replies:
            raise socket.timeout
        reply = self.replies.pop(0)
        if reply is None:
            raise socket.timeout
        return reply, ("192.168.4.1", 8089)

    def close(self):
        pass


def _at_resp(payload) -> bytes:
    body = json.dumps(payload).encode()
    return bytes([UDP_FRAME_AT_RESP, len(body) & 0xFF, len(body) >> 8]) + body


def _data_frame(seq: int, payload: bytes) -> bytes:
    return (bytes([UDP_FRAME_DATA, seq & 0xFF, seq >> 8])
            + struct.pack("<H", len(payload))
            + struct.pack("<I", binascii.crc32(payload) & 0xFFFFFFFF)
            + payload)


@pytest.mark.unit
class TestWiFiSync:
    """UDP library behaviour that does not need a device on the air."""

    def test_download_completes_without_transfer_done(self, temp_dir):
        """Every file received and acknowledged is a complete download.

        The device sends TRANSFER_DONE once; when that datagram is lost the
        download used to sit out the full 60 s stall timeout and fail."""
        from clip.wifi import WiFiSync

        sid = "20261208112000"
        audio = bytes(range(256)) * 5
        sync = WiFiSync()
        sync.sock = FakeUdpSocket([
            _at_resp({"ok": True, "data": {"files": 1, "size": len(audio)}}),  # LIST
            _at_resp({"ok": True, "data": {"files": 1, "size": len(audio)}}),  # DOWNLOAD
            bytes([UDP_FRAME_FILE_START, len("0001.opus")]) + b"0001.opus"
            + struct.pack("<I", len(audio)),
            _data_frame(0, audio[:1024]),
            _data_frame(1, audio[1024:]),
            bytes([UDP_FRAME_FILE_END])
            + struct.pack("<I", binascii.crc32(audio) & 0xFFFFFFFF),
            # ... and no TRANSFER_DONE
        ])
        sync._connected = True

        started = time.time()
        ok = sync.download_session(sid, temp_dir, convert_ogg=False)

        assert ok is True
        assert time.time() - started < 10
        assert (temp_dir / "Clip" / sid / "0001.opus").read_bytes() == audio
        # one FILE_ACK, CRC OK
        acks = [f for f in sync.sock.sent if f[:1] == bytes([UDP_FRAME_FILE_ACK])]
        assert acks == [bytes([UDP_FRAME_FILE_ACK, 0x00])]

    def test_download_fails_while_a_file_is_missing(self, temp_dir, monkeypatch):
        """Two files announced, one received: not complete, so it still fails
        (with the stall timeout shortened for the test)."""
        from clip import wifi as wifi_module

        monkeypatch.setattr(wifi_module, "DOWNLOAD_STALL_TIMEOUT_S", 0.0)
        sync = wifi_module.WiFiSync()
        sync.sock = FakeUdpSocket([
            _at_resp({"ok": True, "data": {"files": 2, "size": 2048}}),
            _at_resp({"ok": True, "data": {"files": 2, "size": 2048}}),
            bytes([UDP_FRAME_FILE_START, 9]) + b"0001.opus" + struct.pack("<I", 1024),
            _data_frame(0, bytes(1024)),
            bytes([UDP_FRAME_FILE_END]) + struct.pack("<I", binascii.crc32(bytes(1024))),
        ])
        sync._connected = True

        assert sync.download_session("20261208112001", temp_dir, convert_ogg=False) is False

    def test_transfer_done_after_one_of_two_files_keeps_the_session(self, temp_dir, monkeypatch):
        """The device sends TRANSFER_DONE after AT+CANCEL and after a file it
        could not read, with nothing in the frame that says so. One file of
        two used to count as a sync, and ``--delete`` then removed the
        session together with the file that never arrived."""
        from clip.wifi import UDP_FRAME_TRANSFER_DONE, WiFiSync

        sid = "20261208112002"
        sid_bytes = sid.encode()
        audio = bytes(range(256)) * 4
        sync = WiFiSync()
        sync.sock = FakeUdpSocket([
            _at_resp({"ok": True, "data": {"files": 2, "size": 2048}}),
            _at_resp({"ok": True, "data": {"files": 2, "size": 2048}}),
            bytes([UDP_FRAME_FILE_START, 9]) + b"0001.opus" + struct.pack("<I", len(audio)),
            _data_frame(0, audio[:1024]),
            _data_frame(1, audio[1024:]),
            bytes([UDP_FRAME_FILE_END]) + struct.pack("<I", binascii.crc32(audio) & 0xFFFFFFFF),
            bytes([UDP_FRAME_TRANSFER_DONE, len(sid_bytes)]) + sid_bytes + struct.pack("<I", 1),
        ])
        sync._connected = True
        deleted = []
        monkeypatch.setattr(sync, "delete_session", deleted.append)

        ok = sync.download_session(sid, temp_dir, convert_ogg=False, delete_after=True)

        assert ok is False
        assert deleted == []
        assert (temp_dir / "Clip" / sid / "0001.opus").read_bytes() == audio

    def test_list_sessions_asks_for_a_lost_page_again(self):
        from clip.wifi import WiFiSync

        page = {"ok": True, "data": {"total": 14, "page": 1, "per_page": 12,
                                     "sessions": [{"id": str(i)} for i in range(12)]}}
        last = {"ok": True, "data": {"total": 14, "page": 2, "per_page": 12,
                                     "sessions": [{"id": "12"}, {"id": "13"}]}}
        answers = {"LIST?1&50": [page], "LIST?2&50": [{"ok": False}, last]}
        sync = WiFiSync()
        asked = []

        def answer(cmd):
            asked.append(cmd)
            return answers[cmd].pop(0)

        sync._send_at_command = answer
        sessions = sync.list_sessions()

        assert [s["id"] for s in sessions] == [str(i) for i in range(14)]
        assert asked == ["LIST?1&50", "LIST?2&50", "LIST?2&50"]

    def test_list_sessions_says_when_it_fell_back_to_the_default_page(self, capsys):
        """A lost first page must not pass the default page of 10 off as the
        whole card: the oldest sessions are named as missing."""
        from clip.wifi import WiFiSync

        def listing(cmd):
            if cmd == "LIST":
                return {"ok": True, "data": {"total": 68, "page": 1, "per_page": 10,
                                             "sessions": [{"id": str(i)} for i in range(10)]}}
            return {"ok": False}

        sync = WiFiSync()
        sync._send_at_command = listing
        sessions = sync.list_sessions()

        assert len(sessions) == 10
        assert "the oldest 58 of 68 session(s)" in capsys.readouterr().err
