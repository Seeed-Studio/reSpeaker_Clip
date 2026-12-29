"""
File transfer over BLE: what AT+DOWNLOAD sends, AT+CANCEL, and the legacy
library's download and sync on top of them.

Every session comes from a fixture that records it for the test (nothing
depends on what is on the card). The frames are checked against
docs/protocol/ble-file-transfer.md through the log the device fixture keeps
(``device.file_frames``), and against the bytes the library reassembled from
them.
"""

import asyncio
import json
import time
import zlib
from unittest.mock import AsyncMock
from pathlib import Path

import pytest

from clip import ClipCommands, ClipDevice, FileTransfer, SessionSync
from clip.commands import SessionInfo
from clip.exceptions import TransferError
from clip.transfer import LOST_DONE_QUIET_S

from .at_reply import data, opus_frames, refused

# A BLE download runs at ~9.5 KB/s with MTU 23 on the bench.
DONE_TIMEOUT_S = 60


async def transfer_ends(device: ClipDevice, timeout: float = DONE_TIMEOUT_S) -> bool:
    """True once the device sent TRANSFER_DONE."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if device._transfer_complete:
            return True
        await asyncio.sleep(0.05)
    return False


async def download(device: ClipDevice, command: str) -> list:
    """Run one AT+DOWNLOAD from a standstill: the frames it produced, decoded."""
    device._clear_file_state()
    device.file_frames.clear()
    reply = data(await device.send_command(command, timeout=30))
    assert await transfer_ends(device), f"{command}: no TRANSFER_DONE within {DONE_TIMEOUT_S} s"
    return device.file_frames.decoded()


def body_of(frames: list) -> bytes:
    """The file bytes of a single-file download, from its DATA frames."""
    payload = b"".join(f["payload"] for f in frames if f["type"] == "DATA")
    assert all(f["length"] == len(f["payload"]) for f in frames if f["type"] == "DATA")
    return payload


def is_one_clean_file(frames: list, session_id: str, name: str, size: int) -> bytes:
    """FILE_START, DATA 0..n in sequence, FILE_END with the CRC of exactly
    those bytes, TRANSFER_DONE for the session: nothing lost, nothing twice."""
    assert frames[0]["type"] == "FILE_START" and frames[-2]["type"] == "FILE_END"
    assert frames[-1] == {"type": "TRANSFER_DONE", "session": session_id, "files": 1}
    assert all(f["type"] == "DATA" for f in frames[1:-2])

    assert frames[0] == {"type": "FILE_START", "name": name, "size": size}
    data_frames = frames[1:-2]
    assert [f["seq"] for f in data_frames] == list(range(len(data_frames)))
    body = body_of(frames)
    assert len(body) == size
    assert frames[-2] == {"type": "FILE_END", "crc32": zlib.crc32(body)}
    return body


@pytest.mark.slow
class TestDownload:
    async def test_one_file_frame_by_frame(self, device: ClipDevice, commands: ClipCommands,
                                           recording_session):
        """The frames are the file: announced size, sequence without a gap,
        CRC over what was sent, one TRANSFER_DONE."""
        session_id, size = recording_session.id, recording_session.size
        frames = await download(device, f"AT+DOWNLOAD={session_id}")

        body = is_one_clean_file(frames, session_id, "0001.opus", size)
        assert device._session_files == {"0001.opus": body}      # the library kept the same bytes
        assert (await commands.get_session_info(session_id)).synced_files == 1

    async def test_the_just_stopped_recording_is_not_a_live_recording(
            self, device: ClipDevice, commands: ClipCommands, recording_session):
        """AT+DOWNLOAD must see a finished session as finished. The id of the
        last recording outlives its stop, and the transfer took that as "still
        recording": the reply said total 0 and the download waited ~2 s for a
        next file that could never come."""
        session_id, size = recording_session.id, recording_session.size
        device._clear_file_state()
        device.file_frames.clear()
        sent = time.monotonic()
        reply = data(await device.send_command(f"AT+DOWNLOAD={session_id}", timeout=30))
        assert time.monotonic() - sent < 1.0, "the reply waited behind the file stream"
        assert reply == {"state": "transmitting", "session": session_id, "total": 1,
                         "bytes": size}
        assert await transfer_ends(device)

        stamps = [stamp for stamp, _ in device.file_frames.items]
        frames = device.file_frames.decoded()
        assert frames[-1]["type"] == "TRANSFER_DONE" and frames[-2]["type"] == "FILE_END"
        assert stamps[-1] - stamps[-2] < 1.0, "TRANSFER_DONE waited after the last FILE_END"

    async def test_the_bytes_are_the_recording(self, device: ClipDevice,
                                               recording_session):
        """Length-prefixed Opus packets: 20 ms each, about as long as the
        recording (the fixture records 3 s), at the 32 kbps target."""
        session_id = recording_session.id
        packets = opus_frames(body_of(await download(device, f"AT+DOWNLOAD={session_id}")))

        seconds = len(packets) * 0.02
        assert 2.5 <= seconds <= 6.0, f"{len(packets)} packets = {seconds:.2f} s"
        sizes = [len(packet) for packet in packets]
        assert 1 <= min(sizes) and max(sizes) <= 400
        kbps = (recording_session.size * 8) / seconds / 1000
        assert 16 <= kbps <= 64, f"{kbps:.1f} kbps"

    async def test_downloading_again_gives_the_same_bytes(self, device: ClipDevice,
                                                          recording_session):
        session_id = recording_session.id
        first = body_of(await download(device, f"AT+DOWNLOAD={session_id}"))
        second = body_of(await download(device, f"AT+DOWNLOAD={session_id}"))

        assert first == second and len(first) == recording_session.size

    async def test_tail_resume_cannot_sync_a_missing_prefix(self, device, commands):
        from .test_combinations import recording

        async with recording(commands) as sid:
            data(await device.send_command("AT+PAUSE"))
            await asyncio.sleep(0.5)
            data(await device.send_command("AT+RESUME"))
            await asyncio.sleep(1.5)

        try:
            before = await commands.get_session_info(sid)
            assert before.files == 2 and before.synced_files == 0
            await download(device, f"AT+DOWNLOAD={sid}:0002.opus")
            assert set(device._session_files) == {"0002.opus"}
            tail = device._session_files["0002.opus"]
            assert tail and (await commands.get_session_info(sid)).synced_files == 0
            await download(device, f"AT+DOWNLOAD={sid}")
            assert set(device._session_files) == {"0001.opus", "0002.opus"}
            assert device._session_files["0002.opus"] == tail
            assert (await commands.get_session_info(sid)).synced_files == 2
        finally:
            await commands.delete_session(sid)

    async def test_resume_inside_file(self, device: ClipDevice, recording_session):
        sid = recording_session.id
        name = "0001.opus"
        full = await download(device, f"AT+DOWNLOAD={sid}")
        raw = is_one_clean_file(full, sid, name, recording_session.size)
        cmd = f"AT+DOWNLOAD={sid}:{name}:"
        offset = len(raw) // 2 + 1
        crc = zlib.crc32(raw[:offset])
        for bad in ("-1:00000000", "4294967296:00000000", "5:xyz",
                    f"{len(raw)}:00000000", f"{offset}:{crc ^ 1:08x}"):
            refused(await device.send_command(cmd + bad))
        frames = await download(device, cmd + f"{offset}:{crc:08x}")
        assert frames[0] == full[0]
        assert frames[-2:] == full[-2:]
        assert [f["seq"] for f in frames[1:-2]] == list(range(len(frames) - 3))
        assert body_of(frames) == raw[offset:]

    async def test_resume_from_a_file(self, device: ClipDevice, recording_session):
        """``AT+DOWNLOAD=<session>:<file>`` sends that file and the rest."""
        session_id, size = recording_session.id, recording_session.size
        device._clear_file_state()
        device.file_frames.clear()
        reply = data(await device.send_command(f"AT+DOWNLOAD={session_id}:0001.opus", timeout=30))
        assert reply == {"state": "transmitting", "session": session_id, "file": "0001.opus",
                         "total": 1, "bytes": size}
        assert await transfer_ends(device)
        is_one_clean_file(device.file_frames.decoded(), session_id, "0001.opus", size)

    async def test_a_start_file_the_session_does_not_have(self, device: ClipDevice,
                                                          recording_session):
        """Falls back to the last file the session has instead of failing."""
        session_id, size = recording_session.id, recording_session.size
        frames = await download(device, f"AT+DOWNLOAD={session_id}:0002.opus")

        is_one_clean_file(frames, session_id, "0001.opus", size)

    async def test_the_session_of_a_running_recording_is_downloaded_as_a_live_one(
            self, device: ClipDevice, commands: ClipCommands):
        """Live sync: the file count is unknown until the recording stops, and
        nothing is sent while the file is still open."""
        session_id = await commands.start_recording("normal")
        assert await commands.wait_for_recording_to_start(8)
        try:
            device._clear_file_state()
            device.file_frames.clear()
            sent = time.monotonic()
            reply = data(await device.send_command(f"AT+DOWNLOAD={session_id}", timeout=30))
            assert time.monotonic() - sent < 1.0
            assert reply["state"] == "transmitting" and reply["total"] == 0
            await asyncio.sleep(3)
            assert device.file_frames.items == []
        finally:
            await commands.stop_recording()
            assert await commands.wait_for_recording_to_stop(10)

        assert await transfer_ends(device)
        info = await commands.get_session_info(session_id)
        is_one_clean_file(device.file_frames.decoded(), session_id, "0001.opus", info.size)
        await commands.delete_session(session_id)


@pytest.mark.slow
class TestCancel:
    async def test_cancel_stops_the_download(self, device: ClipDevice, commands: ClipCommands,
                                             long_session):
        before = await commands.get_session_info(long_session)
        device._clear_file_state()
        device.file_frames.clear()
        ok_reply = data(await device.send_command(f"AT+DOWNLOAD={long_session}", timeout=30))
        assert ok_reply["state"] == "transmitting"

        received = 0
        for _ in range(100):
            progress = device.get_transfer_progress()
            received = progress["current_file_bytes"]
            if received > 20000:
                break
            await asyncio.sleep(0.1)
        assert 0 < received < before.size, "the download finished before it could be stopped"

        assert data(await device.send_command("AT+CANCEL", timeout=30)) == {"canceled": True}
        assert await transfer_ends(device, 10), "no TRANSFER_DONE after the cancel"

        await asyncio.sleep(1.0)
        idle = device.get_transfer_progress()
        await asyncio.sleep(1.0)
        assert device.get_transfer_progress() == idle            # nothing arrives any more

        kinds = [f["type"] for f in device.file_frames.decoded()]
        assert "FILE_START" in kinds and "FILE_END" not in kinds
        assert "TRANSFER_DONE" in kinds
        assert device._session_files == {}                         # the partial file is not kept
        assert (await commands.get_session_info(long_session)).synced_files == before.synced_files

    async def test_cancel_then_download_again(self, device: ClipDevice, commands: ClipCommands,
                                              long_session, tmp_path: Path):
        device._clear_file_state()
        device.file_frames.clear()
        data(await device.send_command(f"AT+DOWNLOAD={long_session}", timeout=30))
        await asyncio.sleep(1.0)
        assert data(await device.send_command("AT+CANCEL", timeout=30)) == {"canceled": True}
        assert await transfer_ends(device, 10)

        result = await FileTransfer(device, commands).download_session(long_session, tmp_path)

        assert result["file_count"] == 1                           # the whole file, from the start
        assert Path(result["files"][0]["path"]).stat().st_size == result["files"][0]["size"]
        assert result["files"][0]["size"] > 60 * 1024

    async def test_the_library_raises_when_a_download_is_canceled(self, device: ClipDevice,
                                                                  commands: ClipCommands,
                                                                  long_session, tmp_path: Path):
        transfer = FileTransfer(device, commands)
        task = asyncio.ensure_future(transfer.download_session(long_session, tmp_path))
        try:
            for _ in range(100):
                if device.get_transfer_progress()["current_file_bytes"] > 20000:
                    break
                await asyncio.sleep(0.1)
            else:
                pytest.fail("the download did not start")
            await transfer.cancel()
            with pytest.raises(TransferError, match="canceled"):
                await task
        finally:
            if not task.done():
                task.cancel()
                try:
                    await task
                except (asyncio.CancelledError, TransferError):
                    pass
            await device.send_command("AT+CANCEL", timeout=30)
        assert await transfer_ends(device, 10)
        # session.json is written up front; a partial file never reaches the disk
        assert sorted(p.name for p in tmp_path.iterdir()) == ["session.json"]


@pytest.mark.slow
class TestLibraryDownload:
    async def test_download_session(self, device: ClipDevice, commands: ClipCommands,
                                    recording_session, tmp_path: Path):
        session_id, size = recording_session.id, recording_session.size
        seen = []
        result = await FileTransfer(device, commands).download_session(
            recording_session.id, tmp_path, progress_callback=lambda *args: seen.append(args))

        assert result["session_id"] == session_id
        assert result["file_count"] == 1 and result["total_size"] == size
        [file] = result["files"]
        assert (file["name"], file["size"]) == ("0001.opus", size)
        assert (result["channels"], result["sample_rate"], result["audio_mode"]) == (1, 16000, "mono")

        raw = (tmp_path / "0001.opus").read_bytes()
        assert len(raw) == size == Path(file["path"]).stat().st_size
        assert Path(result["merged_file"]).read_bytes() == raw
        assert Path(result["merged_file"]).name == f"{session_id}.opus"
        assert json.loads(Path(result["session_json"]).read_text()) == {
            "session_id": session_id, "mode": "mono", "channels": 1, "sample_rate": 16000}
        assert json.loads(Path(result["bookmarks_path"]).read_text()) == []
        assert result["bookmarks"] == []
        assert seen == [("0001.opus", 1, size)]

    async def test_an_unknown_session_raises(self, device: ClipDevice, commands: ClipCommands,
                                             tmp_path: Path):
        with pytest.raises(TransferError, match="not found"):
            await FileTransfer(device, commands).download_session("00000000000000", tmp_path)

        assert list(tmp_path.iterdir()) == []

    async def test_the_library_convert_makes_a_playable_ogg(self, device: ClipDevice,
                                                            commands: ClipCommands,
                                                            recording_session, tmp_path: Path):
        """The downloaded bytes converted with the library's own writer."""
        from clip import convert_to_ogg_opus

        result = await FileTransfer(device, commands).download_session(
            recording_session.id, tmp_path)
        target = tmp_path / "recording.ogg"

        assert convert_to_ogg_opus(Path(result["merged_file"]), target, 16000, 1) is True

        raw = target.read_bytes()
        assert raw[:4] == b"OggS" and raw[28:36] == b"OpusHead"
        assert len(raw) > recording_session.size            # page headers on top of the packets


@pytest.mark.slow
class TestSessionSync:
    async def test_sync_then_already_synced(self, device: ClipDevice, commands: ClipCommands,
                                            recording_session, tmp_path: Path):
        session_id = recording_session.id
        sync = SessionSync(device, commands)
        first = await sync.sync(session_id, tmp_path)

        assert first["status"] == "synced" and first["file_count"] == 1
        assert (await commands.get_session_info(session_id)).synced_files == 1

        device.file_frames.clear()
        second = await sync.sync(session_id, tmp_path)

        assert second["status"] == "already_synced"
        assert [f["name"] for f in second["files"]] == ["0001.opus"]    # not the merged copy
        assert device.file_frames.items == []                            # nothing was sent again

    async def test_force_downloads_again(self, device: ClipDevice, commands: ClipCommands,
                                         recording_session, tmp_path: Path):
        session_id = recording_session.id
        sync = SessionSync(device, commands)
        assert (await sync.sync(session_id, tmp_path))["status"] == "synced"
        device.file_frames.clear()

        again = await sync.sync(session_id, tmp_path, force=True)

        assert again["status"] == "synced" and again["file_count"] == 1
        is_one_clean_file(device.file_frames.decoded(), session_id, "0001.opus",
                          recording_session.size)

    async def test_delete_after(self, device: ClipDevice, commands: ClipCommands,
                                recording_session, tmp_path: Path):
        session_id = recording_session.id

        result = await SessionSync(device, commands).sync(session_id, tmp_path, delete_after=True)

        assert result["status"] == "synced"
        assert (tmp_path / "0001.opus").stat().st_size == recording_session.size
        refused(await device.send_command(f"AT+LIST={session_id}", timeout=20),
                "Session not found")

    async def test_sync_all(self, device: ClipDevice, commands: ClipCommands,
                            recording_session, tmp_path: Path):
        """Every session on the card, whichever page it is on. sync_all used
        to list the default page only, so on a card that holds recordings
        with ids in the future (a clock once set ahead) it never reached
        anything made since."""
        on_card = [s.id for s in await commands.list_all_sessions()]
        results = await SessionSync(device, commands).sync_all(tmp_path)

        assert recording_session.id in on_card
        by_id = {r["session_id"]: r for r in results}
        assert set(by_id) <= set(on_card)                 # a husk removed on the way only shrinks it
        assert by_id[recording_session.id]["status"] == "synced"
        assert by_id[recording_session.id]["file_count"] == 1
        assert all(r["status"] in ("synced", "already_synced", "failed") for r in results)


class FakeDevice:
    """Only what FileTransfer._wait_for_session_files reads."""

    def __init__(self, files: dict):
        self._session_files = files
        self._transfer_complete = False
        self._downloading = False
        self._canceled = False

    def _clear_file_state(self):
        self._session_files.clear()
        self._transfer_complete = False


class FakeCommands:
    async def get_bookmarks(self, session_id, fetch_all=True):
        return []


@pytest.mark.unit
class TestLostTransferDone:
    async def test_all_expected_files_in_ends_the_wait_without_transfer_done(
            self, tmp_path: Path, monkeypatch):
        """TRANSFER_DONE is sent once. Lost, it used to cost the whole 300 s
        timeout although every expected file was on the disk."""
        monkeypatch.setattr("clip.transfer.LOST_DONE_QUIET_S", 0.3)
        device = FakeDevice({"0001.opus": b"\x02\x03audio"})
        transfer = FileTransfer(device, FakeCommands())
        started = time.monotonic()

        result = await transfer._wait_for_session_files(
            "20261210120000", tmp_path, None, False, 60.0, expected_files=1)

        assert time.monotonic() - started < LOST_DONE_QUIET_S * 10
        assert result["file_count"] == 1
        assert (tmp_path / "0001.opus").read_bytes() == b"\x02\x03audio"
        assert json.loads((tmp_path / "bookmarks.json").read_text()) == []


class SyncedCommands:
    """The device says the session is fully synced; no transfer will run."""

    def __init__(self, session_id: str):
        self.session_id = session_id

    async def get_session_info(self, session_id: str):
        return SessionInfo(id=session_id, files=1, size=5, synced_files=1)


@pytest.mark.unit
class TestAlreadySynced:
    async def test_the_merged_copy_is_not_counted_as_a_chunk(self, tmp_path: Path):
        """A previous download leaves 0001.opus and <session>.opus in the
        folder. The merged copy counted as a second file in the result."""
        session_id = "20261210120000"
        (tmp_path / "0001.opus").write_bytes(b"audio")
        (tmp_path / f"{session_id}.opus").write_bytes(b"audio")

        result = await SessionSync(FakeDevice({}), SyncedCommands(session_id)).sync(
            session_id, tmp_path)

        assert result["status"] == "already_synced"
        assert result["file_count"] == 1
        assert [f["name"] for f in result["files"]] == ["0001.opus"]
        assert Path(result["merged_file"]).name == f"{session_id}.opus"

    async def test_a_synced_session_missing_from_this_disk_is_downloaded_not_deleted(
            self, tmp_path: Path, monkeypatch):
        """The device says the session is synced, but this disk does not
        hold it (synced elsewhere, or the files were removed). ``--delete``
        used to erase the device copy as "already synced"."""
        monkeypatch.setattr("clip.transfer.LOST_DONE_QUIET_S", 0.1)
        session_id = "20261210120000"
        commands = DeletableSyncedCommands(session_id)
        device = OkDevice({"0001.opus": b"\x03\x00abc"})

        result = await SessionSync(device, commands).sync(
            session_id, tmp_path, delete_after=True)

        assert result["status"] == "synced" and result["complete"] is True
        assert (tmp_path / "0001.opus").read_bytes() == b"\x03\x00abc"
        assert commands.deleted == [session_id]


class DeletableSyncedCommands(SyncedCommands):
    def __init__(self, session_id: str):
        super().__init__(session_id)
        self.deleted: list[str] = []

    async def delete_session(self, session_id: str):
        self.deleted.append(session_id)


class RecordingCommands(DeletableSyncedCommands):
    """The session lists ``files`` chunks, none of them synced yet."""

    def __init__(self, session_id: str, files: int):
        super().__init__(session_id)
        self.files = files

    async def get_session_info(self, session_id: str):
        return SessionInfo(id=session_id, files=self.files, size=5, synced_files=0)


class OkDevice(FakeDevice):
    """AT+DOWNLOAD is accepted; the files arrive as the fake lists them."""

    async def send_command(self, command: str, **kwargs):
        return {"ok": True}

    def _clear_file_state(self):
        # The real device drops its buffers here; the fake is the buffers.
        self._canceled = False


class EndedDevice(OkDevice):
    """TRANSFER_DONE is already there when the download looks: what the
    device shows after AT+CANCEL or after a file it could not read."""

    @property
    def _transfer_complete(self):
        return True

    @_transfer_complete.setter
    def _transfer_complete(self, value):
        pass


@pytest.mark.unit
class TestIncompleteSync:
    """The device ends a cancelled or a failed transfer with the same
    TRANSFER_DONE a complete one sends. That used to count as a sync, and
    ``--delete`` then removed the session with the files that never came."""

    async def test_a_transfer_that_ends_early_is_incomplete_and_kept(
            self, tmp_path: Path, monkeypatch):
        monkeypatch.setattr("clip.transfer.LOST_DONE_QUIET_S", 0.1)
        session_id = "20261210120000"
        commands = RecordingCommands(session_id, files=2)
        device = EndedDevice({"0001.opus": b"\x02\x03audio"})

        result = await SessionSync(device, commands).sync(
            session_id, tmp_path, delete_after=True)

        assert result["status"] == "incomplete"
        assert result["complete"] is False
        assert result["file_count"] == 1
        assert (tmp_path / "0001.opus").read_bytes() == b"\x02\x03audio"
        assert commands.deleted == []

    async def test_a_whole_transfer_is_deleted_after(self, tmp_path: Path, monkeypatch):
        monkeypatch.setattr("clip.transfer.LOST_DONE_QUIET_S", 0.1)
        session_id = "20261210120000"
        commands = RecordingCommands(session_id, files=1)
        device = OkDevice({"0001.opus": b"\x03\x00abc"})

        result = await SessionSync(device, commands).sync(
            session_id, tmp_path, delete_after=True)

        assert result["status"] == "synced" and result["complete"] is True
        assert commands.deleted == [session_id]

    @pytest.mark.parametrize("name,raw", [
        ("0002.opus", b"\x03\x00abc"),  # missing number one
        ("0001.opus", b""),             # empty placeholder
        ("0001.opus", b"\x02\x00ab"),   # valid framing, wrong size
        ("0001.opus", b"\x04\x00abc"),  # correct size, truncated payload
        ("0001.opus", b"\x02\x00ab\x01"),  # split length
    ])
    async def test_invalid_download_never_deletes(self, tmp_path, name, raw):
        sid = "20261210120000"
        commands = RecordingCommands(sid, files=1)
        result = await SessionSync(EndedDevice({name: raw}), commands).sync(
            sid, tmp_path, delete_after=True)
        assert result["status"] == "incomplete"
        assert not result["complete"] and not commands.deleted

    async def test_already_synced_bad_tail_keeps_device_copy(self, tmp_path):
        sid = "20261210120000"
        commands = DeletableSyncedCommands(sid)
        (tmp_path / "0001.opus").write_bytes(b"\x04\x00abc")
        result = await SessionSync(FakeDevice({}), commands).sync(sid, tmp_path, delete_after=True)
        assert result["status"] == "incomplete" and not commands.deleted

    async def test_resume_fills_gap_even_if_device_progress_is_ahead(self, tmp_path):
        sid = "20261210120000"
        commands = RecordingCommands(sid, files=3)
        info = SessionInfo(id=sid, files=3, size=15, synced_files=2)
        (tmp_path / "0001.opus").write_bytes(b"\x03\x00abc")
        (tmp_path / "0003.opus").write_bytes(b"\x03\x00xyz")
        device = EndedDevice({"0002.opus": b"\x03\x00def", "0003.opus": b"\x03\x00xyz"})
        device.send_command = AsyncMock(return_value={"ok": True})
        result = await SessionSync(device, commands).sync(sid, tmp_path, session_info=info)
        device.send_command.assert_awaited_once_with(f"AT+DOWNLOAD={sid}:0002.opus")
        assert result["complete"]

    async def test_new_segment_during_download_blocks_delete(self, tmp_path):
        sid = "20261210120000"
        commands = RecordingCommands(sid, files=2)
        initial = SessionInfo(id=sid, files=1, size=5)
        device = EndedDevice({"0001.opus": b"\x03\x00abc"})
        result = await SessionSync(device, commands).sync(
            sid, tmp_path, session_info=initial, delete_after=True)
        assert result["status"] == "incomplete" and not commands.deleted
