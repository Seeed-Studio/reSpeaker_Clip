from __future__ import annotations

import asyncio
import struct
import zlib
from pathlib import Path

import pytest

import clip.transfer
from clip import ClipClient
from clip.exceptions import TransferError, TransferTimeoutError
from clip.transfer import FileReceiver

from conftest import FakeTransport

SID = "20260716022113"


def _start(name: str, size: int) -> bytes:
    encoded = name.encode()
    return b"\x10" + bytes((len(encoded),)) + encoded + struct.pack("<I", size)


def _data(sequence: int, payload: bytes, *, udp: bool = False) -> bytes:
    if udp:
        return b"\x01" + struct.pack("<HHI", sequence, len(payload), zlib.crc32(payload)) + payload
    return b"\x01" + struct.pack("<HH", sequence, len(payload)) + payload


def _end(payload: bytes) -> bytes:
    return b"\x11" + struct.pack("<I", zlib.crc32(payload) & 0xFFFFFFFF)


def _done(count: int) -> bytes:
    encoded = SID.encode()
    return b"\x12" + bytes((len(encoded),)) + encoded + struct.pack("<I", count)


@pytest.mark.asyncio
async def test_receiver_streams_to_part_then_atomically_publishes(tmp_path: Path) -> None:
    transport = FakeTransport()
    payload = b"streamed recording data"
    receiver = FileReceiver(transport, SID, tmp_path, udp=False)
    receiver.feed(_start("0001.opus", len(payload)))
    receiver.feed(_data(0, payload[:8]))
    receiver.feed(_data(1, payload[8:]))
    assert not (tmp_path / "0001.opus").exists()
    receiver.feed(_end(payload))
    receiver.feed(_done(1))
    await receiver.wait(0.1)
    assert (tmp_path / "0001.opus").read_bytes() == payload
    assert not (tmp_path / "0001.opus.part").exists()
    assert receiver.files[0].size_bytes == len(payload)


@pytest.mark.asyncio
async def test_udp_crc_failure_is_nacked_then_retransmitted(tmp_path: Path) -> None:
    class AckTransport(FakeTransport):
        def __init__(self) -> None:
            super().__init__()
            self.acks: list[bool] = []

        def send_file_ack(self, success: bool) -> None:
            self.acks.append(success)

    transport = AckTransport()
    payload = b"retry me"
    receiver = FileReceiver(transport, SID, tmp_path, udp=True)
    receiver.feed(_start("0001.opus", len(payload)))
    receiver.feed(_data(1, payload, udp=True))  # sequence 0 was lost
    receiver.feed(_end(payload))
    assert transport.acks == [False]
    assert not (tmp_path / "0001.opus").exists()

    receiver.feed(_start("0001.opus", len(payload)))
    receiver.feed(_data(0, payload, udp=True))
    receiver.feed(_end(payload))
    receiver.feed(_done(1))
    await receiver.wait(0.1)
    assert transport.acks == [False, True]
    assert (tmp_path / "0001.opus").read_bytes() == payload


@pytest.mark.asyncio
async def test_corrupt_udp_data_waits_for_file_end_then_nacks(tmp_path: Path) -> None:
    class AckTransport(FakeTransport):
        def __init__(self) -> None:
            super().__init__()
            self.acks: list[bool] = []

        def send_file_ack(self, success: bool) -> None:
            self.acks.append(success)

    transport = AckTransport()
    payload = b"crc"
    receiver = FileReceiver(transport, SID, tmp_path, udp=True)
    receiver.feed(_start("0001.opus", len(payload)))
    corrupt = _data(0, payload, udp=True)[:-1] + b"!"
    receiver.feed(corrupt)
    assert receiver.error is None
    receiver.feed(_end(payload))
    assert transport.acks == [False]


# --- Completion without TRANSFER_DONE (UDP) ---------------------------------
#
# TRANSFER_DONE is one datagram the firmware never repeats.  Over UDP every
# file is CRC-checked and acknowledged, so once the expected number of files
# is in the transfer is complete whether or not that datagram arrives.


class _AckTransport(FakeTransport):
    def __init__(self, responses: list[dict] | None = None) -> None:
        super().__init__(responses)
        self.acks: list[bool] = []

    @property
    def uses_udp_file_frames(self) -> bool:
        return True

    def send_file_ack(self, success: bool) -> None:
        self.acks.append(success)


def _file(transport: _AckTransport, receiver: FileReceiver, name: str, payload: bytes) -> None:
    receiver.feed(_start(name, len(payload)))
    receiver.feed(_data(0, payload, udp=True))
    receiver.feed(_end(payload))


@pytest.mark.asyncio
async def test_udp_completes_when_the_last_transfer_done_is_lost(tmp_path: Path, monkeypatch) -> None:
    monkeypatch.setattr("clip.transfer.TRANSFER_DONE_GRACE_S", 0.05)
    transport = _AckTransport()
    receiver = FileReceiver(transport, SID, tmp_path, udp=True, expected_files=2)
    _file(transport, receiver, "0001.opus", b"first")
    assert not receiver.done.is_set()
    _file(transport, receiver, "0002.opus", b"second")
    await receiver.wait(1.0)
    assert transport.acks == [True, True]
    assert receiver.error is None
    assert [f.name for f in receiver.files] == ["0001.opus", "0002.opus"]
    assert receiver.transferred_file_count == 2


@pytest.mark.asyncio
async def test_udp_transfer_done_still_ends_the_transfer_at_once(tmp_path: Path, monkeypatch) -> None:
    monkeypatch.setattr("clip.transfer.TRANSFER_DONE_GRACE_S", 30.0)
    transport = _AckTransport()
    receiver = FileReceiver(transport, SID, tmp_path, udp=True, expected_files=2)
    _file(transport, receiver, "0001.opus", b"first")
    _file(transport, receiver, "0002.opus", b"second")
    receiver.feed(_done(2))
    await receiver.wait(1.0)
    assert receiver.transferred_file_count == 2


@pytest.mark.asyncio
async def test_udp_still_waits_for_a_file_that_never_arrives(tmp_path: Path, monkeypatch) -> None:
    monkeypatch.setattr("clip.transfer.TRANSFER_DONE_GRACE_S", 0.05)
    transport = _AckTransport()
    receiver = FileReceiver(transport, SID, tmp_path, udp=True, expected_files=2)
    _file(transport, receiver, "0001.opus", b"first")
    with pytest.raises(TransferTimeoutError):
        await receiver.wait(0.3)
    assert [f.name for f in receiver.files] == ["0001.opus"]


@pytest.mark.asyncio
async def test_udp_completes_after_a_retransmitted_file(tmp_path: Path, monkeypatch) -> None:
    monkeypatch.setattr("clip.transfer.TRANSFER_DONE_GRACE_S", 0.05)
    transport = _AckTransport()
    receiver = FileReceiver(transport, SID, tmp_path, udp=True, expected_files=1)
    payload = b"retry me"
    receiver.feed(_start("0001.opus", len(payload)))
    receiver.feed(_data(1, payload, udp=True))  # sequence 0 was lost
    receiver.feed(_end(payload))
    assert transport.acks == [False]
    assert not receiver.done.is_set()
    _file(transport, receiver, "0001.opus", payload)
    await receiver.wait(1.0)
    assert transport.acks == [False, True]
    assert receiver.transferred_file_count == 1


@pytest.mark.asyncio
async def test_a_repeated_file_does_not_count_twice(tmp_path: Path, monkeypatch) -> None:
    # The ACK of the first file was lost, so the firmware sent it again.
    monkeypatch.setattr("clip.transfer.TRANSFER_DONE_GRACE_S", 0.05)
    transport = _AckTransport()
    receiver = FileReceiver(transport, SID, tmp_path, udp=True, expected_files=2)
    _file(transport, receiver, "0001.opus", b"first")
    _file(transport, receiver, "0001.opus", b"first")
    with pytest.raises(TransferTimeoutError):
        await receiver.wait(0.3)
    assert len(receiver.files) == 2


@pytest.mark.asyncio
async def test_a_file_sent_again_is_finished_before_the_transfer(tmp_path: Path, monkeypatch) -> None:
    # The ACK of the only file was lost, so the device sends it once more
    # during the grace.  Leaving in the middle of it would leave the device
    # waiting for an acknowledgement that never comes.
    monkeypatch.setattr("clip.transfer.TRANSFER_DONE_GRACE_S", 0.05)
    transport = _AckTransport()
    receiver = FileReceiver(transport, SID, tmp_path, udp=True, expected_files=1)
    _file(transport, receiver, "0001.opus", b"first")
    receiver.feed(_start("0001.opus", 5))
    await asyncio.sleep(0.2)
    assert not receiver.done.is_set()
    receiver.feed(_data(0, b"first", udp=True))
    receiver.feed(_end(b"first"))
    await receiver.wait(1.0)
    assert transport.acks == [True, True]
    assert receiver.transferred_file_count == 1


@pytest.mark.asyncio
async def test_ble_never_completes_without_transfer_done(tmp_path: Path, monkeypatch) -> None:
    monkeypatch.setattr("clip.transfer.TRANSFER_DONE_GRACE_S", 0.05)
    receiver = FileReceiver(FakeTransport(), SID, tmp_path, udp=False, expected_files=1)
    payload = b"still recording"
    receiver.feed(_start("0001.opus", len(payload)))
    receiver.feed(_data(0, payload))
    receiver.feed(_end(payload))
    with pytest.raises(TransferTimeoutError):
        await receiver.wait(0.3)


@pytest.mark.asyncio
async def test_transfer_done_before_the_last_file_is_not_a_complete_transfer(tmp_path: Path) -> None:
    # AT+CANCEL, or a file the device could not read, ends the transfer with
    # the same TRANSFER_DONE a success sends.  Two of three files on the
    # disk is not the session, whatever the frame says.
    transport = _AckTransport()
    receiver = FileReceiver(transport, SID, tmp_path, udp=True, expected_files=3)
    _file(transport, receiver, "0001.opus", b"first")
    _file(transport, receiver, "0002.opus", b"second")
    receiver.feed(_done(2))
    with pytest.raises(TransferError, match="2 of 3"):
        await receiver.wait(1.0)
    assert receiver.transferred_file_count == 0
    assert [f.name for f in receiver.files] == ["0001.opus", "0002.opus"]


@pytest.mark.asyncio
async def test_ble_transfer_done_before_the_last_file_is_not_complete_either(tmp_path: Path) -> None:
    receiver = FileReceiver(FakeTransport(), SID, tmp_path, udp=False, expected_files=2)
    receiver.feed(_start("0001.opus", 5))
    receiver.feed(_data(0, b"first"))
    receiver.feed(_end(b"first"))
    receiver.feed(_done(1))
    with pytest.raises(TransferError, match="1 of 2"):
        await receiver.wait(1.0)


@pytest.mark.asyncio
async def test_a_session_without_a_file_count_ends_on_transfer_done(tmp_path: Path) -> None:
    # A recording that is still running lists no file count to compare with.
    receiver = FileReceiver(FakeTransport(), SID, tmp_path, udp=False, expected_files=None)
    receiver.feed(_start("0001.opus", 5))
    receiver.feed(_data(0, b"first"))
    receiver.feed(_end(b"first"))
    receiver.feed(_done(1))
    await receiver.wait(1.0)
    assert receiver.transferred_file_count == 1


def _details(files: int, *, synced: int = 0) -> dict:
    return {"ok": True, "data": {"files": files, "size": 24, "synced": synced, "bookmarks": 0,
                                 "channels": 1, "sample_rate": 16000, "mode": "normal"}}


class _UdpDevice(_AckTransport):
    """Answers AT+LIST and AT+DOWNLOAD, then streams the session's files.

    Like the firmware, it starts at the file the command names and skips the
    numbers in ``missing`` (files that never reached the card).  The final
    TRANSFER_DONE is left out: it is one datagram the firmware does not repeat.
    """

    def __init__(self, files: int, *, missing: set[int] | None = None) -> None:
        super().__init__([_details(files), {"ok": True, "data": {"state": "transmitting", "total": files}}])
        self._files = files
        self._missing = missing or set()

    async def send_command(self, command: str, *, timeout: float) -> dict:
        response = await super().send_command(command, timeout=timeout)
        if command.startswith("AT+DOWNLOAD="):
            _, _, start_file = command.partition(":")
            first = int(start_file[:4]) if start_file else 1
            for number in range(first, self._files + 1):
                if number in self._missing:
                    continue
                self._emit_file_frame(_start(f"{number:04d}.opus", 6))
                self._emit_file_frame(_data(0, b"opus!!", udp=True))
                self._emit_file_frame(_end(b"opus!!"))
        return response


@pytest.mark.asyncio
async def test_download_session_over_udp_ends_without_the_last_frame(tmp_path: Path, monkeypatch) -> None:
    monkeypatch.setattr("clip.transfer.TRANSFER_DONE_GRACE_S", 0.05)
    transport = _UdpDevice(files=2)
    async with ClipClient(transport) as client:
        result = await client.download_session(SID, tmp_path, timeout=5.0)
    assert transport.commands == [f"AT+LIST={SID}", f"AT+DOWNLOAD={SID}"]
    assert [f.name for f in result.files] == ["0001.opus", "0002.opus"]
    assert result.expected_files == 2
    assert transport.acks == [True, True]


@pytest.mark.asyncio
async def test_resumed_download_waits_for_the_files_from_the_start_file_on(tmp_path: Path, monkeypatch) -> None:
    monkeypatch.setattr("clip.transfer.TRANSFER_DONE_GRACE_S", 0.05)
    transport = _UdpDevice(files=3)
    async with ClipClient(transport) as client:
        result = await client.download_session(SID, tmp_path, start_file="0003.opus", timeout=5.0)
    assert transport.commands == [f"AT+LIST={SID}", f"AT+DOWNLOAD={SID}:0003.opus"]
    assert [f.name for f in result.files] == ["0003.opus"]
    assert result.expected_files == 1


@pytest.mark.asyncio
async def test_download_with_a_file_missing_from_the_card_still_times_out(tmp_path: Path, monkeypatch) -> None:
    # Fewer files arrive than the session lists: only TRANSFER_DONE can say
    # that the device has reached the end, so this is the old behaviour.
    monkeypatch.setattr("clip.transfer.TRANSFER_DONE_GRACE_S", 0.05)
    transport = _UdpDevice(files=2, missing={2})
    async with ClipClient(transport) as client:
        with pytest.raises(TransferTimeoutError):
            await client.download_session(SID, tmp_path, timeout=0.5)
    assert transport.acks == [True]
    assert transport.commands[-1] == "AT+CANCEL"


class _EarlyEndDevice(_UdpDevice):
    """Ends the transfer with TRANSFER_DONE once the files are streamed,
    the way the firmware does after AT+CANCEL or a failed file."""

    def __init__(self, files: int, sent: int) -> None:
        super().__init__(files, missing=set(range(sent + 1, files + 1)))
        self._sent = sent

    async def send_command(self, command: str, *, timeout: float) -> dict:
        response = await super().send_command(command, timeout=timeout)
        if command.startswith("AT+DOWNLOAD="):
            self._emit_file_frame(_done(self._sent))
        return response


@pytest.mark.asyncio
async def test_download_session_fails_when_the_device_ends_before_the_last_file(tmp_path: Path) -> None:
    # What `clip.sync --delete` and `clip.sync-server --delete` stand on: a
    # session that did not arrive whole raises, so nothing deletes it.
    transport = _EarlyEndDevice(files=3, sent=2)
    async with ClipClient(transport) as client:
        with pytest.raises(TransferError, match="2 of 3"):
            await client.download_session(SID, tmp_path, timeout=5.0)
    assert transport.commands[-1] == "AT+CANCEL"
    assert sorted(p.name for p in tmp_path.rglob("*.opus")) == ["0001.opus", "0002.opus"]


@pytest.mark.asyncio
@pytest.mark.parametrize("ok", [False, True])
async def test_udp_lost_reply_repeats_same_decision_without_second_file(tmp_path: Path, ok: bool) -> None:
    transport = _AckTransport()
    receiver = FileReceiver(transport, SID, tmp_path, udp=True, expected_files=2)
    receiver.feed(_start("0001.opus", 3))
    receiver.feed(_data(0, b"abc" if ok else b"bad", udp=True))
    receiver.feed(_end(b"abc"))
    receiver.feed(_end(b"abc"))
    assert transport.acks == [ok, ok]
    assert len(receiver.files) == int(ok)
    if not ok:
        _file(transport, receiver, "0001.opus", b"abc")
    _file(transport, receiver, "0002.opus", b"def")
    receiver.feed(_done(2))
    await receiver.wait(1)
    assert len(receiver.files) == 2


def test_udp_unrelated_end_is_not_acknowledged(tmp_path: Path) -> None:
    transport = _AckTransport()
    receiver = FileReceiver(transport, SID, tmp_path, udp=True, expected_files=2)
    _file(transport, receiver, "0001.opus", b"abc")
    receiver.feed(_end(b"xyz"))
    assert receiver.error and transport.acks == [True]


class _RepairTransport(_AckTransport):
    def __init__(self) -> None:
        super().__init__()
        self.requests: list[tuple[int, bytes]] = []

    def send_missing(self, total: int, bitmap: bytes) -> None:
        self.requests.append((total, bitmap))


@pytest.mark.asyncio
async def test_udp_repairs_gaps_and_ignores_duplicate_sequences(tmp_path: Path) -> None:
    transport = _RepairTransport()
    receiver = FileReceiver(transport, SID, tmp_path, udp=True, expected_files=1)
    chunks = [bytes([i]) * 1024 for i in range(9)] + [b"end"]
    original = b"".join(chunks)
    receiver.feed(_start("0001.opus", len(original)))
    for seq in [3, 1, 4, 5, 1, 6, 7, 8]:
        receiver.feed(_data(seq, chunks[seq], udp=True))
    receiver.feed(_end(original))
    assert transport.requests == [(10, b"\x05\x02")]
    assert not receiver.files and not transport.acks
    receiver.feed(_data(0, chunks[0], udp=True))
    receiver.feed(_data(9, chunks[9], udp=True))
    receiver.feed(_end(original))
    assert transport.requests[-1] == (10, b"\x04\x00")
    receiver.feed(_data(2, chunks[2], udp=True))
    receiver.feed(_end(original))
    receiver.feed(_done(1))
    await receiver.wait(1)
    assert transport.acks == [True]
    assert (tmp_path / "0001.opus").read_bytes() == original


@pytest.mark.asyncio
async def test_udp_legacy_sender_restarts_after_bitmap(tmp_path: Path) -> None:
    transport = _RepairTransport()
    receiver = FileReceiver(transport, SID, tmp_path, udp=True, expected_files=1)
    original = b"x" * 1025
    receiver.feed(_start("0001.opus", len(original)))
    receiver.feed(_data(1, b"x", udp=True))
    receiver.feed(_end(original))
    assert transport.requests == [(2, b"\x01")]
    receiver.feed(_start("0001.opus", len(original)))
    for seq, chunk in enumerate((original[:512], original[512:])):
        receiver.feed(_data(seq, chunk, udp=True))
    receiver.feed(_end(original))
    receiver.feed(_done(1))
    await receiver.wait(1)
    assert transport.acks == [True]
    assert (tmp_path / "0001.opus").read_bytes() == original


def test_udp_repair_still_requires_whole_file_crc(tmp_path: Path) -> None:
    transport = _RepairTransport()
    receiver = FileReceiver(transport, SID, tmp_path, udp=True, expected_files=1)
    receiver.feed(_start("0001.opus", 1025))
    receiver.feed(_data(0, b"a" * 1024, udp=True))
    receiver.feed(_end(b"a" * 1025))
    receiver.feed(_data(1, b"b", udp=True))
    receiver.feed(_end(b"a" * 1025))
    assert transport.acks == [False]
    assert not receiver.files and not list(tmp_path.iterdir())


@pytest.mark.asyncio
@pytest.mark.parametrize("udp", [False, True])
async def test_resume_inside_file_and_continue_next_file(tmp_path: Path, udp: bool) -> None:
    prefix = b"prefix!"
    folder = tmp_path / SID
    folder.mkdir()
    (folder / "0001.opus.part").write_bytes(prefix)

    class Device(_RepairTransport):
        @property
        def uses_udp_file_frames(self) -> bool:
            return udp

        async def send_command(self, command: str, *, timeout: float) -> dict:
            if command == f"AT+LIST={SID}":
                return _details(2)
            assert command == f"AT+DOWNLOAD={SID}:0001.opus:7:{zlib.crc32(prefix):08x}"
            for index, head in [(1, prefix), (2, b"")]:
                self._emit_file_frame(_start(f"{index:04d}.opus", len(head) + 4))
                self._emit_file_frame(_data(0, b"tail", udp=udp))
                self._emit_file_frame(_end(head + b"tail"))
            self._emit_file_frame(_done(2))
            return {"ok": True, "data": {"offset": len(prefix)}}

    async with ClipClient(Device()) as client:
        result = await client.download_session(SID, tmp_path, resume=True, timeout=1)
    assert [Path(f.path).read_bytes() for f in result.files] == [prefix + b"tail", b"tail"]
    assert not list(folder.glob("*.part"))


@pytest.mark.asyncio
async def test_resume_keeps_only_contiguous_udp_bytes(tmp_path: Path) -> None:
    receiver = FileReceiver(_RepairTransport(), SID, tmp_path, udp=True, resume_file="0001.opus")
    receiver.feed(_start("0001.opus", 3072))
    receiver.feed(_data(0, b"a" * 1024, udp=True))
    receiver.feed(_data(2, b"c" * 1024, udp=True))
    with pytest.raises(TransferTimeoutError):
        await receiver.wait(0.01)
    assert (tmp_path / "0001.opus.part").read_bytes() == b"a" * 1024
    assert not receiver.files


@pytest.mark.asyncio
async def test_resume_rejects_changed_prefix(tmp_path: Path) -> None:
    part = tmp_path / "0001.opus.part"
    part.write_bytes(b"bad")
    receiver = FileReceiver(FakeTransport(), SID, tmp_path, udp=False,
                            resume_file="0001.opus", prefix_size=3)
    receiver.feed(_start("0001.opus", 7))
    receiver.feed(_data(0, b"tail"))
    receiver.feed(_end(b"oldtail"))
    with pytest.raises(TransferError, match="CRC32"):
        await receiver.wait(1)
    assert part.read_bytes() == b"bad"
    assert not (tmp_path / "0001.opus").exists()
