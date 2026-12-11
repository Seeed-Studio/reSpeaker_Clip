"""Typed values returned by the public Clip client API."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any, Literal


def _data(response: dict[str, Any]) -> dict[str, Any]:
    value = response.get("data", {})
    return value if isinstance(value, dict) else {}


@dataclass(frozen=True)
class Status:
    state: str
    recording: bool
    session_id: str | None
    duration_seconds: int
    battery_percent: int
    charging: bool
    temperature_c: int | None
    voltage_mv: int | None
    mode: str
    bitrate: int
    free_space_mb: int
    device_name: str

    @classmethod
    def from_response(cls, response: dict[str, Any]) -> "Status":
        data = _data(response)
        return cls(
            state=str(data.get("state", "UNKNOWN")),
            recording=bool(data.get("recording", False)),
            session_id=data.get("session") if isinstance(data.get("session"), str) else None,
            duration_seconds=int(data.get("duration", 0)),
            battery_percent=int(data.get("battery", 0)),
            charging=bool(data.get("charging", False)),
            temperature_c=_int_or_none(data.get("temp")),
            voltage_mv=_int_or_none(data.get("voltage")),
            mode=str(data.get("mode", "normal")),
            bitrate=int(data.get("bitrate", 0)),
            free_space_mb=int(data.get("free_space", 0)),
            device_name=str(data.get("device", "Unknown")),
        )


@dataclass(frozen=True)
class Battery:
    percent: int
    charging: bool
    voltage_mv: int
    temperature_c: int

    @classmethod
    def from_response(cls, response: dict[str, Any]) -> "Battery":
        data = _data(response)
        return cls(
            percent=int(data.get("battery", 0)),
            charging=bool(data.get("charging", False)),
            voltage_mv=int(data.get("voltage", 0)),
            temperature_c=int(data.get("temp", 0)),
        )


@dataclass(frozen=True)
class Storage:
    total_mb: int
    free_mb: int
    used_mb: int
    used_percent: int
    recorded_mb: int
    unsynced: bool = False    # the card holds recordings not downloaded yet

    @classmethod
    def from_response(cls, response: dict[str, Any]) -> "Storage":
        data = _data(response)
        return cls(
            total_mb=int(data.get("total_mb", 0)),
            free_mb=int(data.get("free_mb", 0)),
            used_mb=int(data.get("used_mb", 0)),
            used_percent=int(data.get("used_pct", 0)),
            recorded_mb=int(data.get("recorded_mb", 0)),
            unsynced=bool(data.get("unsynced", False)),
        )


@dataclass(frozen=True)
class Session:
    id: str
    files: int
    size_bytes: int
    bookmarks: int

    @classmethod
    def from_data(cls, data: dict[str, Any]) -> "Session":
        return cls(
            id=str(data.get("id", "")),
            files=int(data.get("files", 0)),
            size_bytes=int(data.get("size", 0)),
            bookmarks=int(data.get("bookmarks", 0)),
        )


@dataclass(frozen=True)
class SessionDetails:
    session_id: str
    files: int
    size_bytes: int
    synced_files: int
    bookmarks: int
    channels: int
    sample_rate_hz: int
    mode: str

    @classmethod
    def from_response(cls, session_id: str, response: dict[str, Any]) -> "SessionDetails":
        data = _data(response)
        return cls(
            session_id=session_id,
            files=int(data.get("files", 0)),
            size_bytes=int(data.get("size", 0)),
            synced_files=int(data.get("synced", 0)),
            bookmarks=int(data.get("bookmarks", 0)),
            channels=int(data.get("channels", 0)),
            sample_rate_hz=int(data.get("sample_rate", 0)),
            mode=str(data.get("mode", "")),
        )


@dataclass(frozen=True)
class Bookmark:
    offset_seconds: int

    @classmethod
    def from_data(cls, data: dict[str, Any]) -> "Bookmark":
        return cls(offset_seconds=int(data.get("offset", 0)))


@dataclass(frozen=True)
class WifiAccessPoint:
    running: bool
    ssid: str | None = None
    password: str | None = None
    host: str | None = None
    port: int | None = None
    connected: bool | None = None

    @classmethod
    def from_response(cls, response: dict[str, Any]) -> "WifiAccessPoint":
        data = _data(response)
        return cls(
            running=bool(data.get("running", data.get("wifi") != "off")),
            ssid=_str_or_none(data.get("ssid")),
            password=_str_or_none(data.get("password")),
            host=_str_or_none(data.get("ip")),
            port=_int_or_none(data.get("port")),
            connected=_bool_or_none(data.get("connected")),
        )


@dataclass(frozen=True)
class WifiNetwork:
    """One network of the scan list (AT+WSCAN): its strongest BSS.

    A network that broadcasts on both bands appears once, as the stronger BSS.
    """

    ssid: str
    band: str
    channel: int
    rssi_dbm: int
    security: str

    @classmethod
    def from_data(cls, data: dict[str, Any]) -> "WifiNetwork":
        return cls(
            ssid=str(data.get("ssid", "")),
            band=str(data.get("band", "")),
            channel=int(data.get("ch", 0)),
            rssi_dbm=int(data.get("rssi", 0)),
            security=str(data.get("sec", "")),
        )

    @property
    def joinable(self) -> bool:
        """What this firmware joins: open, or WPA2 with a password (a
        WPA2/WPA3 network included). WPA3-only, WPA, WEP and enterprise are not."""
        return self.security in ("open", "wpa2")

    @property
    def needs_password(self) -> bool:
        return self.security != "open"


@dataclass(frozen=True)
class RouterConnection:
    """The router session (AT+WSTA): the Clip is a station on a LAN."""

    running: bool
    ssid: str | None = None
    host: str | None = None
    port: int | None = None

    @classmethod
    def from_response(cls, response: dict[str, Any]) -> "RouterConnection":
        data = _data(response)
        return cls(
            running=bool(data.get("running", data.get("mode") == "sta")),
            ssid=_str_or_none(data.get("ssid")),
            host=_str_or_none(data.get("ip")),
            port=_int_or_none(data.get("port")),
        )


@dataclass(frozen=True)
class SyncServer:
    """The phone-less sync target (AT+UDP): a server on the LAN.

    ``host`` is ``None`` when no server is named. ``auto`` on, the device
    joins its saved router by itself to be synced -- after a recording stops,
    at boot and after the router dropped it -- and keeps the Wi-Fi up for
    ``window_seconds`` after the last transfer.
    """

    host: str | None
    port: int
    auto: bool
    window_seconds: int

    @classmethod
    def from_response(cls, response: dict[str, Any]) -> "SyncServer":
        data = _data(response)
        return cls(
            host=_str_or_none(data.get("host")) or None,
            port=int(data.get("port", 0)),
            auto=bool(data.get("auto", False)),
            window_seconds=int(data.get("window_s", 0)),
        )


@dataclass(frozen=True)
class CleanupResult:
    """What one run of AT+GC removed: ``empty`` sessions that held no audio
    and ``synced`` ones whose every file was downloaded."""

    removed: int
    empty: int
    synced: int

    @classmethod
    def from_response(cls, response: dict[str, Any]) -> "CleanupResult":
        data = _data(response)
        return cls(
            removed=int(data.get("removed", 0)),
            empty=int(data.get("empty", 0)),
            synced=int(data.get("synced", 0)),
        )


@dataclass(frozen=True)
class PurgeResult:
    """What one run of AT+PURGE did: ``purged`` sessions deleted, ``failed``
    ones the device could not delete (the card is empty only while it is 0)."""

    purged: int
    failed: int

    @classmethod
    def from_response(cls, response: dict[str, Any]) -> "PurgeResult":
        data = _data(response)
        return cls(purged=int(data.get("purged", 0)), failed=int(data.get("failed", 0)))


@dataclass(frozen=True)
class DeviceIdentity:
    """What a factory station reads before it writes the serial number
    (AT+SN?): the BLE identity address and the product serial number."""

    mac: str | None
    serial_number: str | None

    @classmethod
    def from_response(cls, response: dict[str, Any]) -> "DeviceIdentity":
        data = _data(response)
        return cls(
            mac=_str_or_none(data.get("mac")) or None,
            serial_number=_str_or_none(data.get("sn")) or None,
        )


@dataclass(frozen=True)
class PairingStatus:
    paired: bool
    peer_address: str | None


@dataclass(frozen=True)
class DownloadedFile:
    name: str
    path: str
    size_bytes: int


@dataclass(frozen=True)
class DownloadResult:
    session_id: str
    files: tuple[DownloadedFile, ...]
    expected_files: int
    output_dir: str


def _int_or_none(value: Any) -> int | None:
    return None if value is None else int(value)


def _str_or_none(value: Any) -> str | None:
    return value if isinstance(value, str) else None


def _bool_or_none(value: Any) -> bool | None:
    return value if isinstance(value, bool) else None
