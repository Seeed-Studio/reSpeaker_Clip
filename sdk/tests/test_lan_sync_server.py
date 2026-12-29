"""Tests for the SDK's async LAN UDP sync server (0x40 announcements + auto-pull)."""

from __future__ import annotations

import asyncio
import json
from pathlib import Path
import socket
import struct
from typing import Any

import pytest

from clip import DeviceAnnouncement, LanSyncServer, ProtocolError, SyncOutcome
from clip.models import DownloadResult, DownloadedFile, Session, SessionDetails
from clip.protocol import FRAME_EVENT, decode_udp_event_frame
from clip.tools.sync_server import build_parser


def make_event_frame(payload: dict[str, Any]) -> bytes:
    raw = json.dumps(payload).encode("utf-8")
    return struct.pack("<BH", FRAME_EVENT, len(raw)) + raw


def send_udp(port: int, data: bytes) -> None:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.sendto(data, ("127.0.0.1", port))


class FakeSyncClient:
    """In-memory ClipClient double for deterministic LanSyncServer tests."""

    def __init__(
        self,
        sessions: list[Session],
        *,
        fail_ids: set[str] | None = None,
        connect_error: Exception | None = None,
    ) -> None:
        self._sessions = list(sessions)
        self._fail_ids = set(fail_ids or ())
        self._connect_error = connect_error
        self.downloaded: list[str] = []
        self.deleted: list[str] = []
        self.left_router = False

    async def __aenter__(self) -> "FakeSyncClient":
        if self._connect_error is not None:
            raise self._connect_error
        return self

    async def __aexit__(self, *_exc: object) -> None:
        return None

    async def list_all_sessions(self) -> list[Session]:
        return list(self._sessions)

    async def download_session(
        self,
        session_id: str,
        destination: Path,
        *,
        timeout: float = 300.0,
    ) -> DownloadResult:
        del timeout
        if session_id in self._fail_ids:
            raise RuntimeError("simulated download failure")
        session_dir = Path(destination) / session_id
        session_dir.mkdir(parents=True, exist_ok=True)
        path = session_dir / "0001.opus"
        path.write_bytes(b"\x01\x00\xaa")
        self.downloaded.append(session_id)
        return DownloadResult(
            session_id=session_id,
            files=(DownloadedFile(name="0001.opus", path=str(path), size_bytes=3),),
            expected_files=1,
            output_dir=str(session_dir),
        )

    async def session_details(self, session_id: str) -> SessionDetails:
        item = next(item for item in self._sessions if item.id == session_id)
        return SessionDetails(session_id, item.files, item.size_bytes, item.files, 0, 1, 16000, "mono")

    async def delete_session(self, session_id: str, *, confirm: bool = False) -> None:
        assert confirm is True
        self.deleted.append(session_id)

    async def leave_router(self) -> None:
        self.left_router = True


def test_decode_udp_event_frame_round_trip() -> None:
    payload = {"event": "wifi", "status": "on", "dev": "3eb6080ea47a828b", "ip": "192.168.199.215", "port": 8089}
    assert decode_udp_event_frame(make_event_frame(payload)) == payload


@pytest.mark.parametrize(
    "bad",
    [
        b"",
        b"\x20\x02\x00{}",
        b"\x40\x00\x00",
        b"\x40\x05\x00{}",
        b"\x40\x02\x00[]",
        b"\x40\x02\x00{!",
    ],
)
def test_decode_udp_event_frame_rejects_malformed(bad: bytes) -> None:
    with pytest.raises(ProtocolError):
        decode_udp_event_frame(bad)


def test_announcement_target_ip_falls_back_to_source_ip() -> None:
    ann = DeviceAnnouncement.from_payload(
        {"event": "wifi", "status": "on", "dev": "abcd1234", "ip": "0.0.0.0", "port": 8089},
        "192.168.199.50",
    )
    assert ann is not None
    assert ann.target_ip == "192.168.199.50"


@pytest.mark.asyncio
async def test_three_staggered_announcements_trigger_one_pull_and_delete(tmp_path: Path) -> None:
    sessions = [
        Session(id="20261213010101", files=1, size_bytes=3, bookmarks=0),
        Session(id="20261213010202", files=1, size_bytes=3, bookmarks=1),
    ]
    created: list[tuple[str, int, FakeSyncClient]] = []

    def factory(host: str, port: int) -> Any:
        client = FakeSyncClient(sessions)
        created.append((host, port, client))
        return client

    seen_announcements: list[DeviceAnnouncement] = []
    server = LanSyncServer(
        tmp_path,
        bind="127.0.0.1",
        port=0,
        delete_after=True,
        close_wifi=True,
        cooldown_seconds=10.0,
        on_announcement=seen_announcements.append,
        client_factory=factory,
    )
    async with server:
        assert server.bound_port is not None
        frame = make_event_frame(
            {
                "event": "wifi",
                "status": "on",
                "dev": "3eb6080ea47a828b",
                "sn": "100020126987654321",
                "fw": "1.0.0",
                "mode": "sta",
                "ip": "127.0.0.1",
                "port": 8089,
                "sessions": 2,
                "bat": 95,
            }
        )
        for _ in range(3):
            send_udp(server.bound_port, frame)
            await asyncio.sleep(0.02)

        outcome: SyncOutcome = await server.wait_next_sync(timeout=3.0)
        await asyncio.sleep(0.05)

    assert len(created) == 1
    assert created[0][0] == "127.0.0.1"
    assert created[0][1] == 8089
    assert created[0][2].left_router is True
    assert [item.session_id for item in outcome.pulled] == ["20261213010101", "20261213010202"]
    assert outcome.deleted == ("20261213010101", "20261213010202")
    assert outcome.closed_wifi is True
    assert outcome.errors == ()
    assert (tmp_path / "3eb6080ea47a828b" / "20261213010101" / "0001.opus").is_file()
    assert len(seen_announcements) == 3


@pytest.mark.asyncio
async def test_allowlist_and_wifi_off_tracking(tmp_path: Path) -> None:
    calls: list[str] = []

    def factory(host: str, port: int) -> Any:
        del host, port
        calls.append("called")
        return FakeSyncClient([])

    server = LanSyncServer(
        tmp_path,
        bind="127.0.0.1",
        port=0,
        allowed_devices={"SN-OK"},
        cooldown_seconds=0.0,
        client_factory=factory,
    )
    async with server:
        assert server.bound_port is not None
        send_udp(
            server.bound_port,
            make_event_frame({"event": "wifi", "status": "on", "dev": "other", "sn": "SN-NO", "ip": "127.0.0.1"}),
        )
        await asyncio.sleep(0.05)
        assert calls == []
        assert server.known_devices == {}

        send_udp(
            server.bound_port,
            make_event_frame({"event": "wifi", "status": "on", "dev": "allowed1", "sn": "SN-OK", "ip": "127.0.0.1"}),
        )
        outcome = await server.wait_next_sync(timeout=3.0)
        assert outcome.dev == "allowed1"
        assert "allowed1" in server.known_devices

        send_udp(
            server.bound_port,
            make_event_frame({"event": "wifi", "status": "off", "dev": "allowed1", "sn": "SN-OK", "ip": "127.0.0.1"}),
        )
        await asyncio.sleep(0.05)
        assert "allowed1" not in server.known_devices


@pytest.mark.asyncio
async def test_already_downloaded_is_skipped_and_partial_failure_does_not_close_wifi(tmp_path: Path) -> None:
    dev_dir = tmp_path / "dev01" / "20261213010101"
    dev_dir.mkdir(parents=True)
    (dev_dir / "0001.opus").write_bytes(b"existing")

    sessions = [
        Session(id="20261213010101", files=1, size_bytes=8, bookmarks=0),
        Session(id="20261213010202", files=1, size_bytes=200, bookmarks=0),
        Session(id="20261213010303", files=1, size_bytes=300, bookmarks=0),
    ]
    client = FakeSyncClient(sessions, fail_ids={"20261213010202"})
    server = LanSyncServer(
        tmp_path,
        bind="127.0.0.1",
        port=0,
        delete_after=False,
        close_wifi=True,
        client_factory=lambda _h, _p: client,
    )
    outcome = await server.sync_device("dev01", "127.0.0.1", 8089)
    assert outcome.skipped == ("20261213010101",)
    assert [item.session_id for item in outcome.pulled] == ["20261213010303"]
    assert len(outcome.errors) == 1
    assert "20261213010202" in outcome.errors[0]
    assert outcome.closed_wifi is False
    assert client.left_router is False


@pytest.mark.asyncio
async def test_unsafe_device_id_cannot_escape_output_dir(tmp_path: Path) -> None:
    client = FakeSyncClient([Session(id="20261213010101", files=1, size_bytes=10, bookmarks=0)])
    server = LanSyncServer(tmp_path, client_factory=lambda _h, _p: client)
    outcome = await server.sync_device("../../etc", "127.0.0.1", 8089, source_ip="127.0.0.1")
    assert outcome.errors == ()
    assert len(outcome.pulled) == 1
    assert Path(outcome.pulled[0].output_dir).resolve().is_relative_to(tmp_path.resolve())


def test_cli_parser_defaults() -> None:
    args = build_parser().parse_args(["--port", "9000", "--out", "/tmp/rec", "--delete", "--close-wifi", "--once"])
    assert args.port == 9000
    assert args.output == Path("/tmp/rec")
    assert args.delete is True
    assert args.close_wifi is True
    assert args.once is True

@pytest.mark.asyncio
@pytest.mark.parametrize("other", ["20261213010101.opus", "0003.opus", "0002.opus"])
async def test_missing_or_short_chunk_is_pulled_again(tmp_path: Path, other: str) -> None:
    sid = "20261213010101"
    folder = tmp_path / "dev01" / sid
    folder.mkdir(parents=True)
    (folder / "0001.opus").write_bytes(b"abc")
    (folder / other).write_bytes(b"ab" if other == "0002.opus" else b"abc")
    client = FakeSyncClient([Session(sid, 2, 6, 0)])
    server = LanSyncServer(tmp_path, client_factory=lambda _h, _p: client)
    outcome = await server.sync_device("dev01", "127.0.0.1", 8089)
    assert not outcome.skipped and client.downloaded == [sid]


@pytest.mark.asyncio
@pytest.mark.parametrize("failure", ["missing", "truncated", "changed"])
async def test_delete_keeps_unverified_recording(tmp_path: Path, failure: str) -> None:
    sid = "20261213010101"

    class UnsafeDownload(FakeSyncClient):
        async def download_session(self, *args: Any, **kwargs: Any) -> DownloadResult:
            result = await super().download_session(*args, **kwargs)
            if failure == "truncated":
                Path(result.files[0].path).write_bytes(b"\x02\x00a")
            elif failure == "changed":
                self._sessions = [Session(sid, 2, 6, 0)]
            else:
                (Path(result.output_dir) / "0002.opus").write_bytes(b"\x01\x00a")
            return result

    count = 2 if failure == "missing" else 1
    client = UnsafeDownload([Session(sid, count, count * 3, 0)])
    server = LanSyncServer(tmp_path, delete_after=True, close_wifi=True,
                           client_factory=lambda _h, _p: client)
    outcome = await server.sync_device("dev01", "127.0.0.1", 8089)
    assert outcome.errors and not outcome.deleted and not client.deleted
    assert not outcome.closed_wifi
