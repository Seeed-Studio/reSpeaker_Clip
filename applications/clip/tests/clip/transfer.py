"""
File transfer handling for reSpeaker Clip device.

Provides high-level file download and session sync functionality.
"""

import asyncio
import json
import logging
import re
import time
from pathlib import Path
from typing import Optional, Callable, Dict, List, Any

from .client import ClipDevice
from .commands import ClipCommands
from .exceptions import TransferError, TimeoutError, StateError
from .utils import error_message

# TRANSFER_DONE is sent once; after the last expected file, wait this long
# for it before declaring the transfer complete without it.
LOST_DONE_QUIET_S = 5.0


class FileTransfer:
    """
    Handle file transfer operations for reSpeaker Clip.

    Provides methods for downloading individual files and syncing sessions.

    Example:
        >>> async with ClipDevice() as device:
        ...     transfer = FileTransfer(device)
        ...     await transfer.download_session("20240101120000", Path("./downloads"))
    """

    def __init__(self, device: ClipDevice, commands: Optional[ClipCommands] = None):
        """
        Initialize file transfer handler.

        Args:
            device: Connected ClipDevice instance
            commands: Optional ClipCommands instance (will create if None)
        """
        self.device = device
        self.commands = commands or ClipCommands(device)
        self._canceled = False

    async def download_session(
        self,
        session_id: str,
        output_dir: Path,
        progress_callback: Optional[Callable[[str, int, int], None]] = None,
        stop_recording: bool = False,
        continuous: bool = False,
        timeout: float = 300.0,
        start_file: Optional[str] = None,
        session_info: Optional[Any] = None,
    ) -> Dict[str, Any]:
        """
        Download all files from a recording session.

        Args:
            session_id: Session ID to download
            output_dir: Directory to save files
            progress_callback: Optional callback(filename, received, total)
            stop_recording: Stop recording after starting download
            continuous: Keep waiting for new files (for active recordings)
            timeout: Maximum wait time in seconds
            start_file: Optional filename to start from (e.g., "0012.opus")
            session_info: Optional pre-fetched session info (avoids redundant AT+LIST call)

        Returns:
            Dict with download results including file count and paths
        """
        output_dir = Path(output_dir)
        output_dir.mkdir(parents=True, exist_ok=True)

        # Clear state
        self.device._clear_file_state()
        self.device._downloading = True
        self.device._transfer_complete = False
        self._canceled = False

        # Get session info with audio format details (if not provided)
        if session_info is None:
            try:
                session_info = await self.commands.get_session_info(session_id)
            except Exception:
                # Fallback to list_sessions if get_session_info fails
                sessions = await self.commands.list_sessions()
                session_info = None
                for s in sessions:
                    if s.id == session_id:
                        session_info = s
                        break

        # Save session.json immediately (so format info is available even if sync is interrupted)
        if session_info:
            session_json = {
                "session_id": session_id,
                "mode": session_info.mode,
                "channels": session_info.channels,
                "sample_rate": session_info.sample_rate,
            }
            session_json_path = output_dir / "session.json"
            session_json_path.write_text(json.dumps(session_json, indent=2))

        # Start download
        if start_file:
            response = await self.device.send_command(f"AT+DOWNLOAD={session_id}:{start_file}")
        else:
            response = await self.device.send_command(f"AT+DOWNLOAD={session_id}")
        if not response.get("ok"):
            raise TransferError(error_message(response, "Failed to start download"))

        # Wait for download to start
        await asyncio.sleep(0.5)

        # Optionally stop recording
        if stop_recording:
            await asyncio.sleep(1.0)
            state = await self.commands.get_state()
            if state.state == "RECORDING":
                await self.commands.stop_recording()

        # How many files this download should deliver: the session total,
        # minus the ones a start_file skips. Unknown (None) when the session
        # could not be read from the card.
        expected_files = None
        if session_info and session_info.files:
            expected_files = session_info.files
            if start_file and start_file[:4].isdigit():
                expected_files = max(0, session_info.files - (int(start_file[:4]) - 1))

        # Wait for files
        result = await self._wait_for_session_files(
            session_id,
            output_dir,
            progress_callback,
            continuous,
            timeout,
            expected_files,
        )

        # Merge files (use all local chunk files to handle resume correctly)
        local_opus = self._chunk_files(output_dir)
        if local_opus:
            merged_path = output_dir / f"{session_id}.opus"
            await self._merge_all_opus_files(output_dir, merged_path)
            result["merged_file"] = str(merged_path)

        # Add session.json path to result (already saved at start)
        if session_info:
            result["session_json"] = str(output_dir / "session.json")
            # Include format info in result to avoid redundant get_session_info call
            result["channels"] = session_info.channels
            result["sample_rate"] = session_info.sample_rate
            result["audio_mode"] = session_info.mode

        return result

    async def _wait_for_session_files(
        self,
        session_id: str,
        output_dir: Path,
        progress_callback: Optional[Callable[[str, int, int], None]],
        continuous: bool,
        timeout: float,
        expected_files: Optional[int] = None,
    ) -> Dict[str, Any]:
        """Wait for all session files to be received.

        Ends on TRANSFER_DONE. That frame is sent once and never repeated,
        so when every expected file is in and nothing new arrives for a few
        seconds, the transfer is complete all the same.
        """
        start_time = time.time()
        last_file_time = time.time()
        complete_since = None
        # In continuous mode, use longer timeout to accommodate long segment durations
        # (segment duration can be up to 300 seconds when not syncing)
        no_file_timeout = 120.0 if continuous else 300.0

        files_received = []

        while time.time() - start_time < timeout:
            await asyncio.sleep(0.5)

            # Check for cancellation
            if self._canceled:
                raise TransferError("Transfer canceled")

            # Check for completed files
            for filename, data in list(self.device._session_files.items()):
                if filename not in [f["name"] for f in files_received]:
                    # Save file
                    file_path = output_dir / filename

                    # Skip if already exists with same size
                    if file_path.exists():
                        existing_size = file_path.stat().st_size
                        if existing_size == len(data):
                            files_received.append({
                                "name": filename,
                                "path": str(file_path),
                                "size": len(data),
                            })
                            last_file_time = time.time()

                            if progress_callback:
                                total_size = sum(f["size"] for f in files_received)
                                progress_callback(filename, len(files_received), total_size)
                            continue

                    # File doesn't exist or size differs, write it
                    file_path.write_bytes(data)
                    files_received.append({
                        "name": filename,
                        "path": str(file_path),
                        "size": len(data),
                    })
                    last_file_time = time.time()
                    start_time = time.time()  # Reset timeout when receiving files

                    if progress_callback:
                        total_size = sum(f["size"] for f in files_received)
                        progress_callback(filename, len(files_received), total_size)

            # Check if transfer is complete (check device flag, not FileTransfer flag)
            if self.device._transfer_complete:
                # Before breaking, check one more time for any pending files
                for filename, data in list(self.device._session_files.items()):
                    if filename not in [f["name"] for f in files_received]:
                        # Save file
                        file_path = output_dir / filename

                        # Skip if already exists with same size
                        if file_path.exists():
                            existing_size = file_path.stat().st_size
                            if existing_size == len(data):
                                files_received.append({
                                    "name": filename,
                                    "path": str(file_path),
                                    "size": len(data),
                                })
                                last_file_time = time.time()

                                if progress_callback:
                                    total_size = sum(f["size"] for f in files_received)
                                    progress_callback(filename, len(files_received), total_size)
                                continue

                        # File doesn't exist or size differs, write it
                        file_path.write_bytes(data)
                        files_received.append({
                            "name": filename,
                            "path": str(file_path),
                            "size": len(data),
                        })
                        last_file_time = time.time()

                        if progress_callback:
                            total_size = sum(f["size"] for f in files_received)
                            progress_callback(filename, len(files_received), total_size)
                break

            # Exit conditions
            if not continuous:
                # Every expected file is in but TRANSFER_DONE was lost.
                if expected_files is not None and len(files_received) >= expected_files:
                    if complete_since is None:
                        complete_since = time.time()
                    elif time.time() - complete_since > LOST_DONE_QUIET_S:
                        logging.getLogger(__name__).info(
                            "TRANSFER_DONE not received; all %d expected files are in",
                            expected_files)
                        break
                # Non-continuous mode: exit after timeout with no new files
                if time.time() - last_file_time > no_file_timeout:
                    break
            # Continuous mode: only exit on transfer_complete from device
            # (device sets _transfer_complete when recording stops)

        # Final check for any remaining files before returning
        for filename, data in list(self.device._session_files.items()):
            if filename not in [f["name"] for f in files_received]:
                # Save file
                file_path = output_dir / filename

                # Skip if already exists with same size
                if file_path.exists():
                    existing_size = file_path.stat().st_size
                    if existing_size == len(data):
                        files_received.append({
                            "name": filename,
                            "path": str(file_path),
                            "size": len(data),
                        })
                        continue

                # File doesn't exist or size differs, write it
                file_path.write_bytes(data)
                files_received.append({
                    "name": filename,
                    "path": str(file_path),
                    "size": len(data),
                })

        # Fetch bookmarks after all files are downloaded and save as JSON
        bookmarks = []
        bookmarks_path = output_dir / "bookmarks.json"
        try:
            bookmarks = await self.commands.get_bookmarks(session_id)
        except Exception as e:
            # Don't fail sync if bookmarks fetch fails
            pass

        # Always create bookmarks.json (empty if no bookmarks)
        # Simplified format: only offset in seconds
        bookmarks_data = [
            {"offset": b.offset}
            for b in bookmarks
        ]
        bookmarks_path.write_text(json.dumps(bookmarks_data, indent=2))

        return {
            "session_id": session_id,
            "files": files_received,
            "total_size": sum(f["size"] for f in files_received),
            "file_count": len(files_received),
            "bookmarks": bookmarks,
            "bookmarks_path": str(bookmarks_path),
        }

    @staticmethod
    def _chunk_files(output_dir: Path) -> List[Path]:
        """The device's NNNN.opus files in output_dir, in order: what a merge
        concatenates (for a resume that includes files received earlier)."""
        return sorted((p for p in output_dir.glob("*.opus") if re.fullmatch(r"\d{4}", p.stem)),
                      key=lambda p: p.name)

    async def _merge_all_opus_files(self, output_dir: Path, output_path: Path) -> None:
        """Concatenate the chunk files into output_path. A merged file from an
        earlier download (<session>.opus) is not a chunk and is left out."""
        with open(output_path, "wb") as outfile:
            for chunk in self._chunk_files(output_dir):
                outfile.write(chunk.read_bytes())

    async def cancel(self) -> None:
        """Cancel the current transfer."""
        self._canceled = True
        try:
            await self.commands.cancel_transfer()
        except Exception:
            pass


class SessionSync(FileTransfer):
    """
    Enhanced session synchronization with resume support.

    Provides intelligent sync that:
    - Detects existing local files
    - Resumes from last downloaded file
    - Deletes sessions from device after successful sync
    - Shows progress with optional tqdm integration

    Example:
        >>> async with ClipDevice() as device:
        ...     sync = SessionSync(device)
        ...     await sync.sync("20240101120000", Path("./downloads"))
    """

    def __init__(self, device: ClipDevice, commands: Optional[ClipCommands] = None):
        super().__init__(device, commands)

    @staticmethod
    def _local_prefix(chunks: List[Path]) -> int:
        """Only nonempty numbered regular files can support a resume."""
        for index, chunk in enumerate(chunks, 1):
            if (chunk.name != f"{index:04d}.opus" or chunk.is_symlink()
                    or not chunk.is_file() or not chunk.stat().st_size):
                return index - 1
        return len(chunks)

    @classmethod
    def _matches_session(cls, chunks: List[Path], info: Any) -> bool:
        return bool(info and 0 < info.files == len(chunks)
                    and cls._local_prefix(chunks) == info.files
                    and (not info.size or sum(p.stat().st_size for p in chunks) == info.size))

    @staticmethod
    def _whole_frames(chunk: Path) -> bool:
        with chunk.open("rb") as stream:
            while header := stream.read(2):
                length = int.from_bytes(header, "little")
                if len(header) != 2 or not 0 < length <= 4000 or len(stream.read(length)) != length:
                    return False
            return stream.tell() > 0

    @classmethod
    def _all_frames_complete(cls, chunks: List[Path]) -> bool:
        return all(not p.is_symlink() and p.is_file() and cls._whole_frames(p)
                   for p in chunks)

    async def _delete_verified(self, session_id: str, output_dir: Path, result: dict) -> None:
        """Recheck both copies before deleting, including the already-synced path."""
        try:
            chunks = self._chunk_files(output_dir)
            # Long recordings must not block the BLE event loop during verification.
            valid = await asyncio.get_running_loop().run_in_executor(
                None, self._all_frames_complete, chunks)
            current = await self.commands.get_session_info(session_id)
            if (not valid or current.id != session_id or current.size <= 0
                    or not self._matches_session(chunks, current)):
                result.update(status="incomplete", complete=False)
                return
        except Exception as exc:
            result.update(status="incomplete", complete=False)
            logging.getLogger(__name__).warning("%s: verification failed: %s", session_id, exc)
            return
        try:
            await self.commands.delete_session(session_id)
        except Exception as exc:
            logging.getLogger(__name__).warning("%s: deletion unconfirmed: %s", session_id, exc)

    async def sync(
        self,
        session_id: str,
        output_dir: Path,
        delete_after: bool = False,
        continuous: bool = False,
        force: bool = False,
        progress_callback: Optional[Callable[[str, int, int], None]] = None,
        session_info: Optional[Any] = None,
        start_file: Optional[str] = None,
    ) -> Dict[str, Any]:
        """
        Sync a session with resume support.

        Args:
            session_id: Session ID to sync
            output_dir: Directory to save files
            delete_after: Delete session from device after successful sync
            continuous: Keep waiting for new files
            force: Force re-sync from beginning (ignore synced status)
            progress_callback: Optional callback(filename, file_count, total_size)
            session_info: Optional pre-fetched session info (avoids redundant AT+LIST call)
            start_file: Override start file (e.g., "0015.opus"), ignores auto-detected resume

        Returns:
            Dict with sync results
        """
        output_dir = Path(output_dir)
        output_dir.mkdir(parents=True, exist_ok=True)

        # Check for existing files. Only the device's NNNN.opus chunks: the
        # merged <session>.opus a previous download left beside them is not a
        # chunk, and as one it padded the "already_synced" result.
        existing_files = self._chunk_files(output_dir)

        # Get session info from device (includes synced_files count)
        # Use provided session_info if available to avoid redundant AT+LIST call
        if session_info is None:
            try:
                session_info = await self.commands.get_session_info(session_id)
            except Exception:
                # Fallback to list_sessions if get_session_info fails
                sessions = await self.commands.list_sessions()
                for s in sessions:
                    if s.id == session_id:
                        session_info = s
                        break

        if session_info:
            total_files = session_info.files
            synced_files = getattr(session_info, 'synced_files', 0)
        else:
            total_files = 0
            synced_files = 0

        # Check if already synced (all files exist locally)
        # Skip this check in continuous mode or when force=True - always check for new files
        # Do this check BEFORE calculating start_file to avoid incorrect resumption
        # The device's synced count alone is not enough: a session synced
        # once and since removed from this disk is not here, so it is
        # downloaded again below instead of being deleted as already synced.
        if (not force and not continuous and total_files > 0
                and synced_files >= total_files
                and start_file is None and self._matches_session(existing_files, session_info)):
            merged_path = output_dir / f"{session_id}.opus"
            result = {
                "session_id": session_id,
                "files": [{"name": f.name, "path": str(f), "size": f.stat().st_size}
                         for f in existing_files],
                "file_count": len(existing_files),
                "total_size": sum(f.stat().st_size for f in existing_files),
                "status": "already_synced",
            }
            if merged_path.exists():
                result["merged_file"] = str(merged_path)
            else:
                # Need to merge files even if already synced
                await self._merge_all_opus_files(output_dir, merged_path)
                if merged_path.exists():
                    result["merged_file"] = str(merged_path)
            if delete_after:
                await self._delete_verified(session_id, output_dir, result)
            return result

        # A different client may have advanced the device counter. Never
        # skip a gap on this disk, even when a later chunk is present.
        if start_file is None and not force and not continuous:
            prefix = self._local_prefix(existing_files)
            if 0 < prefix < total_files:
                next_num = min(prefix, synced_files) + 1 if synced_files else prefix + 1
                start_file = f"{next_num:04d}.opus"

        # Log sync info (use logging to avoid interfering with progress bar)
        logger = logging.getLogger(__name__)
        if force:
            logger.info(f"Force re-sync from beginning ({total_files} files total)")
        elif start_file:
            logger.debug(f"Resuming from: {start_file} (synced: {synced_files}/{total_files})")
        else:
            logger.debug(f"Starting from beginning ({total_files} files total)")

        # Download with merge (start_file is calculated above)
        # In continuous mode, use a very long timeout since recording may be long
        # Pass session_info to avoid redundant AT+LIST call
        result = await self.download_session(
            session_id,
            output_dir,
            progress_callback=progress_callback,
            continuous=continuous,
            start_file=start_file,
            timeout=86400.0 if continuous else 300.0,  # 24 hours for continuous, 5 min otherwise
            session_info=session_info,
        )
        result["status"] = "synced"

        chunks = self._chunk_files(output_dir)
        result["complete"] = self._matches_session(chunks, session_info)
        if not continuous and total_files > 0 and not result["complete"]:
            result["status"] = "incomplete"
            logger.warning("%s: local chunks do not match the session, kept on device", session_id)

        if delete_after and not continuous and result["complete"]:
            await self._delete_verified(session_id, output_dir, result)

        return result

    async def sync_all(
        self,
        output_dir: Path,
        delete_after: bool = False,
        progress_callback: Optional[Callable[[str, int, int], None]] = None,
    ) -> List[Dict[str, Any]]:
        """
        Sync all sessions from device.

        Args:
            output_dir: Base directory for downloads
            delete_after: Delete sessions after successful sync
            progress_callback: Optional callback(filename, file_count, total_size)

        Every session on the card, over every page. This used to list the
        default page only, so "all" stopped at the newest ten recordings.

        Returns:
            List of sync results for each session
        """
        sessions = await self.commands.list_all_sessions()
        results = []

        for session in sessions:
            session_dir = output_dir / session.id
            try:
                result = await self.sync(
                    session.id,
                    session_dir,
                    delete_after,
                    continuous=False,
                    progress_callback=progress_callback,
                )
                results.append(result)
            except Exception as e:
                results.append({
                    "session_id": session.id,
                    "error": str(e),
                    "status": "failed",
                })

        return results
