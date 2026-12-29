"""Streaming, integrity-checked Clip recording downloads."""

from __future__ import annotations

import asyncio
import json
import os
from pathlib import Path
from typing import TYPE_CHECKING, Callable
import zlib

from .exceptions import CommandError, ProtocolError, TransferError, TransferTimeoutError
from .models import DownloadResult, DownloadedFile, SessionDetails
from .protocol import DataFrame, FileEndFrame, FileStartFrame, TransferDoneFrame, decode_file_frame
from .transports.base import BaseTransport
from .validation import chunk_name, session_id

if TYPE_CHECKING:
    from .client import ClipClient

ProgressCallback = Callable[[str, int, int], None]

# TRANSFER_DONE is one datagram that the firmware never repeats.  Over UDP a
# transfer in which every expected file arrived and passed its CRC32 is
# complete without it: wait this long for it, then finish.
TRANSFER_DONE_GRACE_S = 3.0
UDP_PACKET_BYTES = 1024
UDP_MAX_SEQUENCES = 4096


class FileReceiver:
    """Consumes binary frames and writes one file at a time to disk.

    A successful file is never exposed at its final path until the total byte
    count and FILE_END CRC32 both match.  UDP failures are NACKed so firmware
    can retransmit the file; BLE failures become terminal because BLE frames
    are link-layer reliable.
    """

    def __init__(
        self,
        transport: BaseTransport,
        session: str,
        output_dir: Path,
        *,
        udp: bool,
        progress: ProgressCallback | None = None,
        expected_files: int | None = None,
        resume_file: str | None = None,
        prefix_size: int = 0,
    ) -> None:
        self._resume_file = resume_file
        self._prefix_size = prefix_size
        self._base = 0
        self.transport = transport
        self.session_id = session_id(session)
        self.output_dir = output_dir
        self.udp = udp
        self.progress = progress
        # How many files this run is sent (a resume starts later in the
        # session).  Over UDP that is all it takes to know the transfer is
        # complete; over BLE a session that is still being recorded grows
        # while it is read, so there TRANSFER_DONE is the only end.  On both
        # TRANSFER_DONE before the last expected file ends the transfer with
        # an error: the device sends it after a cancel or a failure too.
        self.expected_files = expected_files
        self._all_files_in = asyncio.Event()
        self.done = asyncio.Event()
        self.error: Exception | None = None
        self._handle = None
        self._part_path: Path | None = None
        self._final_path: Path | None = None
        self._filename: str | None = None
        self._expected_size = 0
        self._received = 0
        self._crc32 = 0
        self._expected_sequence = 0
        self._file_invalid = False
        self._files: list[DownloadedFile] = []
        self._verified_names: set[str] = set()
        self.transferred_file_count = 0
        self._udp_blocks: set[int] | None = None
        self._repair_pending = False
        self._udp_end_reply: tuple[int, bool] | None = None

    @property
    def files(self) -> tuple[DownloadedFile, ...]:
        return tuple(self._files)

    def feed(self, raw_frame: bytes) -> None:
        if self.error is not None or self.done.is_set():
            return
        try:
            frame = decode_file_frame(raw_frame, udp=self.udp)
            if isinstance(frame, FileStartFrame):
                self._on_file_start(frame)
            elif isinstance(frame, DataFrame):
                self._on_data(frame)
            elif isinstance(frame, FileEndFrame):
                self._on_file_end(frame)
            elif isinstance(frame, TransferDoneFrame):
                self._on_transfer_done(frame)
        except ProtocolError as exc:
            # UDP packet loss/corruption is recoverable at FILE_END: retain
            # state, discard this DATA frame, and NACK once the full-file CRC
            # arrives so firmware retransmits the file.
            if self.udp and raw_frame and raw_frame[0] == 0x01 and self._handle is not None:
                if self._udp_blocks is None:
                    self._file_invalid = True
                return
            self._fail(TransferError(str(exc)))
        except Exception as exc:
            self._fail(exc if isinstance(exc, TransferError) else TransferError(str(exc)))

    async def wait(self, timeout: float) -> None:
        try:
            await asyncio.wait_for(self._wait_for_end(), timeout=timeout)
        except asyncio.TimeoutError as exc:
            self._close_current(remove_part=True)
            raise TransferTimeoutError(f"transfer of session {self.session_id} timed out") from exc
        if self.error is not None:
            raise self.error

    async def _wait_for_end(self) -> None:
        if not self.udp or not self.expected_files:
            await self.done.wait()
            return
        while True:
            all_in = asyncio.ensure_future(self._all_files_in.wait())
            done = asyncio.ensure_future(self.done.wait())
            try:
                await asyncio.wait({done, all_in}, return_when=asyncio.FIRST_COMPLETED)
                if self.done.is_set():
                    return
                # Every expected file is in.  Give TRANSFER_DONE its moment; a
                # lost one must not turn a complete download into a timeout.
                try:
                    await asyncio.wait_for(self.done.wait(), TRANSFER_DONE_GRACE_S)
                    return
                except asyncio.TimeoutError:
                    if self._all_files_in.is_set():
                        break
                    # A file is being sent again (the ACK of its first copy was
                    # lost).  The device is not done until that one ends.
            finally:
                all_in.cancel()
                done.cancel()
        self.transferred_file_count = len(self._verified_names)
        self.done.set()

    def close(self) -> None:
        self._close_current(remove_part=True)

    def _on_file_start(self, frame: FileStartFrame) -> None:
        if self._handle is not None:
            # Older firmware may answer a selective NACK with a full restart.
            if not self._repair_pending or frame.filename != self._filename:
                raise TransferError("received FILE_START before previous file ended")
            self._close_current(remove_part=True)
        self.output_dir.mkdir(parents=True, exist_ok=True)
        # `decode_file_frame` validated the logical name.  Resolve anyway so a
        # future protocol extension cannot turn a filename into path traversal.
        final_path = (self.output_dir / frame.filename).resolve()
        root = self.output_dir.resolve()
        if final_path.parent != root:
            raise TransferError("firmware supplied a filename outside the output directory")
        part_path = final_path.with_name(final_path.name + ".part")
        try:
            self._base = self._prefix_size if frame.filename == self._resume_file else 0
            if self._base:
                if (part_path.is_symlink() or part_path.stat().st_nlink != 1
                        or part_path.stat().st_size < self._base
                        or self._base >= frame.size):
                    raise TransferError("invalid local resume prefix")
                handle = part_path.open("r+b")
                try:
                    handle.truncate(self._base)
                    handle.seek(self._base)
                except Exception:
                    handle.close()
                    raise
            else:
                part_path.unlink(missing_ok=True)
                handle = part_path.open("x+b")
        except OSError as exc:
            raise TransferError(f"cannot open {part_path}: {exc}") from exc
        self._udp_end_reply = None
        self._repair_pending = False
        selective = (self.udp and callable(getattr(self.transport, "send_missing", None))
                     and 0 < frame.size - self._base <= UDP_PACKET_BYTES * UDP_MAX_SEQUENCES)
        self._udp_blocks = set() if selective else None
        self._handle = handle
        self._part_path = part_path
        self._final_path = final_path
        self._filename = frame.filename
        self._expected_size = frame.size
        self._received = self._base
        self._crc32 = 0
        self._expected_sequence = 0
        self._file_invalid = False
        # A file that is sent again is not finished with: its first copy's
        # ACK was lost, and the device waits for this one.
        self._all_files_in.clear()

    def _on_data(self, frame: DataFrame) -> None:
        if self._handle is None or self._filename is None:
            raise TransferError("received DATA without FILE_START")
        if self._udp_blocks is not None:
            offset = self._base + frame.sequence * UDP_PACKET_BYTES
            length = min(UDP_PACKET_BYTES, self._expected_size - offset)
            if length > 0 and len(frame.payload) == length:
                if frame.sequence in self._udp_blocks:
                    return
                self._handle.seek(offset)
                self._handle.write(frame.payload)
                self._udp_blocks.add(frame.sequence)
                self._received += length
                if self.progress is not None:
                    self.progress(self._filename, self._received, self._expected_size)
                return
            # A legacy sender may use smaller chunks. Keep its sequential path.
            if self._udp_blocks or frame.sequence:
                return
            self._udp_blocks = None
        if frame.sequence != self._expected_sequence:
            self._file_invalid = True
        sequence_mask = 0x0FFF if self.udp else 0xFFFF
        self._expected_sequence = (frame.sequence + 1) & sequence_mask
        self._handle.write(frame.payload)
        self._received += len(frame.payload)
        self._crc32 = zlib.crc32(frame.payload, self._crc32) & 0xFFFFFFFF
        if self.progress is not None:
            self.progress(self._filename, self._received, self._expected_size)

    def _on_file_end(self, frame: FileEndFrame) -> None:
        if self._handle is None or self._filename is None:
            # Firmware retries FILE_END alone if our reply was lost.
            # Only replay the decision for the last CRC before another START.
            if self.udp and self._udp_end_reply and frame.crc32 == self._udp_end_reply[0]:
                self.transport.send_file_ack(self._udp_end_reply[1])
                return
            raise TransferError("received FILE_END without FILE_START")
        if self._udp_blocks is not None:
            count = (self._expected_size - self._base + UDP_PACKET_BYTES - 1) // UDP_PACKET_BYTES
            if len(self._udp_blocks) < count:
                missing = bytearray((count + 7) // 8)
                for seq in range(count):
                    if seq not in self._udp_blocks:
                        missing[seq // 8] |= 1 << (seq % 8)
                self._repair_pending = True
                getattr(self.transport, "send_missing")(count, bytes(missing))
                return
        if self._udp_blocks is not None or self._base:
            # Verify the bytes actually being published, even if the local
            # prefix changed while the resume command was in flight.
            self._handle.seek(0)
            self._crc32 = 0
            while block := self._handle.read(65536):
                self._crc32 = zlib.crc32(block, self._crc32) & 0xFFFFFFFF
        success = (
            not self._file_invalid
            and self._received == self._expected_size
            and self._crc32 == frame.crc32
        )
        if not success:
            self._file_invalid = True
            self._close_current(remove_part=True)
            if self.udp:
                self._udp_end_reply = (frame.crc32, False)
                self.transport.send_file_ack(False)
                return
            raise TransferError("BLE file failed length, sequence, or CRC32 validation")

        assert self._handle is not None and self._part_path is not None and self._final_path is not None
        self._handle.flush()
        os.fsync(self._handle.fileno())
        self._handle.close()
        self._handle = None
        os.replace(self._part_path, self._final_path)
        downloaded = DownloadedFile(
            name=self._filename,
            path=str(self._final_path),
            size_bytes=self._received,
        )
        self._files.append(downloaded)
        self._part_path = None
        self._final_path = None
        self._filename = None
        # Names, not arrivals: a file whose ACK was lost is sent again.
        self._verified_names.add(downloaded.name)
        if self.udp:
            self._udp_end_reply = (frame.crc32, True)
            self.transport.send_file_ack(True)
            if self.expected_files and len(self._verified_names) >= self.expected_files:
                self._all_files_in.set()

    def _on_transfer_done(self, frame: TransferDoneFrame) -> None:
        if self._handle is not None:
            raise TransferError("received TRANSFER_DONE before FILE_END")
        if frame.session_id != self.session_id:
            raise TransferError(
                f"TRANSFER_DONE belongs to {frame.session_id}, not requested {self.session_id}"
            )
        # The firmware sends this same frame after AT+CANCEL and after every
        # failed file, with no status in it.  A session that lists its files
        # is over only when each one is verified here: "some files arrived"
        # must not read as success to a caller that deletes afterwards.
        received = len(self._verified_names)
        if self.expected_files is not None and received < self.expected_files:
            raise TransferError(
                f"transfer of session {self.session_id} ended after "
                f"{received} of {self.expected_files} files"
            )
        self.transferred_file_count = frame.file_count
        self.done.set()

    def _close_current(self, *, remove_part: bool) -> None:
        if self._handle is not None:
            try:
                if self._resume_file is not None:
                    # Never persist UDP holes or a known-bad sequence as a prefix.
                    keep = self._received
                    if self._file_invalid:
                        keep = self._base
                    elif self._udp_blocks is not None:
                        seq = 0
                        while seq in self._udp_blocks:
                            seq += 1
                        keep = self._base + seq * UDP_PACKET_BYTES
                    # With no final CRC, re-request at least the last byte.
                    keep = min(keep, max(0, self._expected_size - 1))
                    self._handle.truncate(keep)
                    remove_part = not keep
            finally:
                self._handle.close()
                self._handle = None
        if remove_part and self._part_path is not None:
            self._part_path.unlink(missing_ok=True)
        self._part_path = None
        self._final_path = None
        self._filename = None

    def _fail(self, error: Exception) -> None:
        self._close_current(remove_part=True)
        self.error = error
        self.done.set()


async def download_session(
    client: "ClipClient",
    details: SessionDetails,
    destination: Path,
    *,
    start_file: str | None = None,
    resume: bool = False,
    timeout: float = 300.0,
    progress: ProgressCallback | None = None,
) -> DownloadResult:
    """Download a session through an already connected client.

    Metadata is saved before transfer starts.  This makes interrupted syncs
    inspectable and permits a later resume without losing audio parameters.
    """
    output_dir = (Path(destination) / details.session_id).resolve()
    output_dir.mkdir(parents=True, exist_ok=True)
    metadata = {
        "session_id": details.session_id,
        "files": details.files,
        "size_bytes": details.size_bytes,
        "bookmarks": details.bookmarks,
        "channels": details.channels,
        "sample_rate_hz": details.sample_rate_hz,
        "mode": details.mode,
    }
    (output_dir / "session.json").write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")

    resume_file = (start_file or "0001.opus") if resume else None
    prefix_size = prefix_crc = 0
    if resume_file:
        part = output_dir / (chunk_name(resume_file) + ".part")
        if part.is_symlink():
            raise TransferError("refusing a symlink as a resume prefix")
        if part.is_file():
            with part.open("rb") as prefix:
                while block := prefix.read(65536):
                    prefix_crc = zlib.crc32(block, prefix_crc)
                    prefix_size += len(block)
    expected_files = details.files
    if start_file is not None:
        expected_files -= int(start_file[:4]) - 1
    receiver = FileReceiver(
        client.transport,
        details.session_id,
        output_dir,
        udp=client.transport.uses_udp_file_frames,
        progress=progress,
        expected_files=expected_files if expected_files > 0 else None,
        resume_file=resume_file,
        prefix_size=prefix_size,
    )
    client.transport.set_file_frame_handler(receiver.feed)
    try:
        if prefix_size:
            await client.start_download(details.session_id, start_file=resume_file,
                                        offset=prefix_size, prefix_crc32=prefix_crc)
        else:
            await client.start_download(details.session_id, start_file=start_file)
        await receiver.wait(timeout)
    except CommandError:
        # A rejected request might belong to another active transfer.
        raise
    except (Exception, asyncio.CancelledError):
        if client.transport.is_connected:
            try:
                await client.cancel_download()
            except Exception:
                pass
        raise
    finally:
        client.transport.set_file_frame_handler(None)
        receiver.close()

    return DownloadResult(
        session_id=details.session_id,
        files=receiver.files,
        expected_files=receiver.transferred_file_count,
        output_dir=str(output_dir),
    )
