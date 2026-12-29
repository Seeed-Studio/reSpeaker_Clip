"""Async UDP LAN sync server for phone-less reSpeaker Clip fleets.

Listens on a UDP port for device online announcements (frame type ``0x40``,
emitted by firmware 1.0.0+ when ``AT+UDP=<ip>,<port>`` is configured) and
pulls recordings from each announcing Clip over the standard UDP protocol via
:class:`clip.ClipClient` and :class:`clip.UdpTransport`.
"""

from __future__ import annotations

import asyncio
from collections.abc import Awaitable, Callable
from dataclasses import dataclass
import inspect
from pathlib import Path
import re
import time
from typing import Any

from .client import ClipClient
from .exceptions import ProtocolError
from .models import DownloadResult, Session
from .protocol import decode_udp_event_frame
from .transports.udp import DEFAULT_PORT, UdpTransport
from .validation import ipv4_address, session_id

_SAFE_DEVICE_ID = re.compile(r"^[A-Za-z0-9_-]{1,32}$")

AnnouncementCallback = Callable[["DeviceAnnouncement"], Awaitable[None] | None]
SyncCallback = Callable[["SyncOutcome"], Awaitable[None] | None]
ClientFactory = Callable[[str, int], ClipClient]


@dataclass(frozen=True)
class DeviceAnnouncement:
    """One ``0x40`` Wi-Fi status announcement sent by a Clip."""

    dev: str
    sn: str
    fw: str
    mode: str
    status: str
    ip: str
    port: int
    sessions: int | None
    battery_percent: int | None
    source_ip: str

    @property
    def target_ip(self) -> str:
        """IPv4 address to pull from (falls back to the UDP packet source)."""
        if self.ip and self.ip != "0.0.0.0":
            try:
                return ipv4_address(self.ip)
            except ValueError:
                pass
        return self.source_ip

    @classmethod
    def from_payload(cls, payload: dict[str, Any], source_ip: str) -> "DeviceAnnouncement | None":
        if payload.get("event") != "wifi":
            return None
        status = payload.get("status")
        if status not in ("on", "off"):
            return None
        raw_port = payload.get("port", DEFAULT_PORT)
        port = raw_port if isinstance(raw_port, int) and not isinstance(raw_port, bool) and 1 <= raw_port <= 65535 else DEFAULT_PORT
        raw_sessions = payload.get("sessions")
        sessions = raw_sessions if isinstance(raw_sessions, int) and not isinstance(raw_sessions, bool) and raw_sessions >= 0 else None
        raw_bat = payload.get("bat")
        bat = raw_bat if isinstance(raw_bat, int) and not isinstance(raw_bat, bool) else None
        dev = str(payload.get("dev") or "").strip()
        if not dev:
            dev = source_ip.replace(".", "_")
        return cls(
            dev=dev,
            sn=str(payload.get("sn") or "").strip(),
            fw=str(payload.get("fw") or "").strip(),
            mode=str(payload.get("mode") or "sta").strip(),
            status=status,
            ip=str(payload.get("ip") or "").strip(),
            port=port,
            sessions=sessions,
            battery_percent=bat,
            source_ip=source_ip,
        )


@dataclass(frozen=True)
class SyncOutcome:
    """Result of one pull pass against a single Clip."""

    dev: str
    ip: str
    pulled: tuple[DownloadResult, ...]
    skipped: tuple[str, ...]
    deleted: tuple[str, ...]
    errors: tuple[str, ...]
    closed_wifi: bool = False


class _ListenerProtocol(asyncio.DatagramProtocol):
    def __init__(self, owner: "LanSyncServer") -> None:
        self.owner = owner

    def datagram_received(self, data: bytes, addr: tuple[str, int]) -> None:
        self.owner._handle_datagram(data, addr[0])


def _default_client_factory(host: str, port: int) -> ClipClient:
    return ClipClient(UdpTransport(host=host, port=port))


def _safe_dir_name(dev: str, source_ip: str) -> str:
    if _SAFE_DEVICE_ID.match(dev):
        return dev
    fallback = re.sub(r"[^A-Za-z0-9_-]", "_", source_ip)
    return fallback or "unknown"


def _complete_copy(dev_dir: Path, item: Session, result: DownloadResult | None = None) -> bool:
    """Count only the expected chunks. A merged recording cannot fill a gap."""
    if not 0 < item.files <= 9999 or item.size_bytes <= 0:
        return False
    folder = dev_dir / session_id(item.id)
    if folder.is_symlink() or not folder.is_dir():
        return False
    # A UDP retry may deliver the same filename twice. Only its last copy survives.
    received = {f.name: f for f in result.files} if result else {}
    if result and (result.session_id != item.id or len(received) != item.files):
        return False
    total = 0
    for index in range(1, item.files + 1):
        path = folder / f"{index:04d}.opus"
        if path.is_symlink() or not path.is_file():
            return False
        size = path.stat().st_size
        if not size:
            return False
        total += size
        if result:
            # Never let stale files from an earlier pass authorize deletion.
            chunk = received.get(path.name)
            if not chunk or chunk.size_bytes != size or Path(chunk.path).resolve() != path.resolve():
                return False
            with path.open("rb") as stream:
                while header := stream.read(2):
                    length = int.from_bytes(header, "little")
                    if len(header) != 2 or not 0 < length <= 4000 or len(stream.read(length)) != length:
                        return False
    return total == item.size_bytes


async def _maybe_await(result: Awaitable[Any] | Any) -> None:
    if inspect.isawaitable(result):
        await result


class LanSyncServer:
    """Listen for Clip UDP ``0x40`` announcements and pull recordings over LAN.

    Each announcing device gets its own output subdirectory ``<output_dir>/<dev>/``.
    The firmware sends three staggered copies of each announcement; per-device
    locking and a short cooldown turn a burst into a single pull pass.
    """

    def __init__(
        self,
        output_dir: str | Path = Path("recordings"),
        *,
        bind: str = "0.0.0.0",
        port: int = DEFAULT_PORT,
        delete_after: bool = False,
        close_wifi: bool = False,
        allowed_devices: set[str] | frozenset[str] | None = None,
        cooldown_seconds: float = 10.0,
        poll_interval: float = 0.0,
        session_timeout: float = 300.0,
        on_announcement: AnnouncementCallback | None = None,
        on_sync: SyncCallback | None = None,
        client_factory: ClientFactory = _default_client_factory,
    ) -> None:
        if not isinstance(port, int) or isinstance(port, bool) or not 0 <= port <= 65535:
            raise ValueError("port must be in range 0..65535")
        if cooldown_seconds < 0:
            raise ValueError("cooldown_seconds must be non-negative")
        if poll_interval < 0:
            raise ValueError("poll_interval must be non-negative")
        if session_timeout <= 0:
            raise ValueError("session_timeout must be positive")
        self.output_dir = Path(output_dir)
        self.bind = bind
        self.port = port
        self.delete_after = delete_after
        self.close_wifi = close_wifi
        self.allowed_devices = frozenset(allowed_devices) if allowed_devices else None
        self.cooldown_seconds = cooldown_seconds
        self.poll_interval = poll_interval
        self.session_timeout = session_timeout
        self.on_announcement = on_announcement
        self.on_sync = on_sync
        self._client_factory = client_factory

        self._transport: asyncio.DatagramTransport | None = None
        self._bound_port: int | None = None
        self._locks: dict[str, asyncio.Lock] = {}
        self._last_sync_at: dict[str, float] = {}
        self._known_devices: dict[str, tuple[str, int]] = {}
        self._tasks: set[asyncio.Task[Any]] = set()
        self._poll_task: asyncio.Task[None] | None = None
        self._outcomes: asyncio.Queue[SyncOutcome] = asyncio.Queue()

    @property
    def bound_port(self) -> int | None:
        """Actual UDP port bound by the listener (useful when ``port=0``)."""
        return self._bound_port

    @property
    def known_devices(self) -> dict[str, tuple[str, int]]:
        """Devices last seen online: ``{dev: (ip, port)}``."""
        return dict(self._known_devices)

    async def start(self) -> None:
        if self._transport is not None:
            return
        self.output_dir.mkdir(parents=True, exist_ok=True)
        loop = asyncio.get_running_loop()
        transport, _ = await loop.create_datagram_endpoint(
            lambda: _ListenerProtocol(self),
            local_addr=(self.bind, self.port),
        )
        self._transport = transport
        sockname = transport.get_extra_info("sockname")
        self._bound_port = int(sockname[1]) if sockname else self.port
        if self.poll_interval > 0:
            self._poll_task = asyncio.create_task(self._poll_loop())

    async def stop(self) -> None:
        if self._poll_task is not None:
            self._poll_task.cancel()
            try:
                await self._poll_task
            except asyncio.CancelledError:
                pass
            self._poll_task = None
        if self._transport is not None:
            self._transport.close()
            self._transport = None
        self._bound_port = None
        if self._tasks:
            pending = list(self._tasks)
            for task in pending:
                task.cancel()
            await asyncio.gather(*pending, return_exceptions=True)
            self._tasks.clear()

    async def __aenter__(self) -> "LanSyncServer":
        await self.start()
        return self

    async def __aexit__(self, *_exc: object) -> None:
        await self.stop()

    async def wait_next_sync(self, timeout: float | None = None) -> SyncOutcome:
        """Wait for the next completed sync pass."""
        if timeout is None:
            return await self._outcomes.get()
        return await asyncio.wait_for(self._outcomes.get(), timeout=timeout)

    async def serve_forever(self) -> None:
        """Run until cancelled."""
        await self.start()
        try:
            await asyncio.Future()
        finally:
            await self.stop()

    def _allowed(self, ann: DeviceAnnouncement) -> bool:
        if self.allowed_devices is None:
            return True
        return ann.dev in self.allowed_devices or (bool(ann.sn) and ann.sn in self.allowed_devices)

    def _handle_datagram(self, data: bytes, source_ip: str) -> None:
        try:
            payload = decode_udp_event_frame(data)
        except ProtocolError:
            return
        ann = DeviceAnnouncement.from_payload(payload, source_ip)
        if ann is None or not self._allowed(ann):
            return
        if ann.status == "off":
            self._known_devices.pop(ann.dev, None)
            if self.on_announcement is not None:
                self._spawn(self._notify_announcement(ann))
            return
        target_ip = ann.target_ip
        self._known_devices[ann.dev] = (target_ip, ann.port)
        if self.on_announcement is not None:
            self._spawn(self._notify_announcement(ann))
        self._spawn(self._sync_if_due(ann.dev, target_ip, ann.port, ann.source_ip))

    def _spawn(self, coro: Awaitable[Any]) -> None:
        task = asyncio.create_task(coro)  # type: ignore[arg-type]
        self._tasks.add(task)
        task.add_done_callback(self._tasks.discard)

    async def _notify_announcement(self, ann: DeviceAnnouncement) -> None:
        assert self.on_announcement is not None
        await _maybe_await(self.on_announcement(ann))

    async def _poll_loop(self) -> None:
        while True:
            await asyncio.sleep(self.poll_interval)
            for dev, (ip, port) in list(self._known_devices.items()):
                self._spawn(self._sync_if_due(dev, ip, port, ip, ignore_cooldown=True))

    async def _sync_if_due(
        self,
        dev: str,
        ip: str,
        port: int,
        source_ip: str,
        *,
        ignore_cooldown: bool = False,
    ) -> SyncOutcome | None:
        lock = self._locks.setdefault(dev, asyncio.Lock())
        if lock.locked():
            return None
        async with lock:
            now = time.monotonic()
            last = self._last_sync_at.get(dev)
            if not ignore_cooldown and last is not None and (now - last) < self.cooldown_seconds:
                return None
            outcome = await self.sync_device(dev, ip, port, source_ip=source_ip)
            self._last_sync_at[dev] = time.monotonic()
            await self._outcomes.put(outcome)
            if self.on_sync is not None:
                await _maybe_await(self.on_sync(outcome))
            return outcome

    async def sync_device(
        self,
        dev: str,
        ip: str,
        port: int = DEFAULT_PORT,
        *,
        source_ip: str | None = None,
    ) -> SyncOutcome:
        """Connect to one Clip over UDP and pull all pending sessions."""
        dev_dir = self.output_dir / _safe_dir_name(dev, source_ip or ip)
        dev_dir.mkdir(parents=True, exist_ok=True)
        pulled: list[DownloadResult] = []
        skipped: list[str] = []
        deleted: list[str] = []
        errors: list[str] = []
        closed_wifi = False

        try:
            async with self._client_factory(ip, port) as client:
                sessions = await client.list_all_sessions()
                for item in sessions:
                    try:
                        if not self.delete_after and await asyncio.to_thread(_complete_copy, dev_dir, item):
                            skipped.append(item.id)
                            continue
                        result = await client.download_session(
                            item.id,
                            dev_dir,
                            timeout=self.session_timeout,
                        )
                    except Exception as exc:
                        errors.append(f"{item.id}: {exc}")
                        continue
                    pulled.append(result)
                    if self.delete_after:
                        try:
                            if not await asyncio.to_thread(_complete_copy, dev_dir, item, result):
                                raise ProtocolError("download does not contain every complete segment")
                            current = await client.session_details(item.id)
                            if (current.session_id, current.files, current.size_bytes) != (
                                item.id, item.files, item.size_bytes
                            ):
                                raise ProtocolError("session changed during download")
                            await client.delete_session(item.id, confirm=True)
                            deleted.append(item.id)
                        except Exception as exc:
                            errors.append(f"delete {item.id}: {exc}")

                if self.close_wifi and not errors:
                    try:
                        await client.leave_router()
                        closed_wifi = True
                        self._known_devices.pop(dev, None)
                    except Exception as exc:
                        errors.append(f"close_wifi: {exc}")
        except Exception as exc:
            errors.append(f"connect: {exc}")

        return SyncOutcome(
            dev=dev,
            ip=ip,
            pulled=tuple(pulled),
            skipped=tuple(skipped),
            deleted=tuple(deleted),
            errors=tuple(errors),
            closed_wifi=closed_wifi,
        )
