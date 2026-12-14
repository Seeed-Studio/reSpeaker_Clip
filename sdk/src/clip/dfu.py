"""USB serial DFU for the reSpeaker Clip over MCUboot serial recovery.

The Clip's bootloader exposes mcumgr SMP over a USB CDC-ACM port. This module
speaks that protocol directly in pure Python (no ``nrfutil`` or ``mcumgr``
required; only ``pyserial`` is needed for real serial ports):

1. find the Clip's CDC-ACM port by USB id — the running app is ``2886:0069``,
   the bootloader's recovery port is ``2886:8069``;
2. if the app port is present, open it at **1200 baud** so the app reboots
   into serial recovery (the official Clip app gates USB behind ``AT+USB=on``
   over BLE or ``AT+DFU``; samples and custom apps enable USB at boot);
3. wait for the recovery port (``2886:8069``) to appear;
4. upload a signed ``zephyr.signed.bin`` or a multi-image ``dfu_application.zip``
   (app + network core); and
5. reset the device so MCUboot boots the newly uploaded image.

Also wraps the bootloader's custom recovery commands (MCUboot patch 0004):
``erase_settings`` (group 64, id 1 — wipes LittleFS bonds/settings) and
``erase_sd`` (group 64, id 0 — wipes the SD card FAT header).
"""

from __future__ import annotations

import base64
import binascii
import json
import os
import struct
import time
import zipfile
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Optional

VID_SEEED = 0x2886
PID_APP = 0x0069
PID_BOOTLOADER = 0x8069

TRIGGER_BAUD = 1200

# MCUboot image header magic (little-endian 0x96f3b83d).
MCUBOOT_IMAGE_MAGIC = b"\x3d\xb8\xf3\x96"

# Hard size limit for app-core image 0 so it never overruns the factory SN
# backup page at 0xFE000 (see applications/clip/linker/sn_reserve.ld).
MAX_APP_IMAGE_BYTES = 950272

# MCUboot boot_serial.c framing:
#   SHELL_NLIP_PKT_START = (6, 9), SHELL_NLIP_DATA = (4, 20)
#   CONFIG_BOOT_MAX_LINE_INPUT_LEN = 128 -> max 124 base64 chars/line (+2 +1 = 127)
#   CONFIG_BOOT_SERIAL_MAX_RECEIVE_SIZE = 1024 -> 512-byte raw upload chunks fit easily
_NLIP_START = b"\x06\x09"
_NLIP_DATA = b"\x04\x14"
_NLIP_LINE_B64_CHARS = 124  # multiple of 4 so every line independently base64-decodes
CHUNK_BYTES = 512

# mcumgr SMP opcodes / groups / command IDs (boot_serial_priv.h)
OP_READ = 0
OP_READ_RSP = 1
OP_WRITE = 2
OP_WRITE_RSP = 3

GROUP_DEFAULT = 0
GROUP_IMAGE = 1
GROUP_PERUSER = 64

ID_DEFAULT_RESET = 5
ID_IMAGE_STATE = 0
ID_IMAGE_UPLOAD = 1
ID_CLIP_ERASE_SD = 0
ID_CLIP_ERASE_SETTINGS = 1

MGMT_ERR = {
    0: "OK",
    1: "unknown error",
    2: "no memory",
    3: "invalid value",
    5: "no such entry",
    8: "not supported",
    10: "busy",
}


class DfuError(Exception):
    """A USB serial DFU operation failed."""


@dataclass(frozen=True)
class ClipUsbPort:
    """One detected Seeed reSpeaker Clip USB CDC-ACM serial port."""

    device: str
    kind: str  # "app" or "bootloader"
    vid: int
    pid: int
    description: str = ""


@dataclass(frozen=True)
class ImageSlot:
    """One image entry returned by MCUboot's image-list command."""

    image: int
    slot: int
    version: str
    hash: str
    bootable: bool = False
    pending: bool = False
    confirmed: bool = False
    active: bool = False
    permanent: bool = False


@dataclass(frozen=True)
class DfuResult:
    """Summary returned after a serial DFU flash."""

    port: str
    images: list[ImageSlot]
    bytes_uploaded: int
    seconds: float


ProgressFn = Callable[[int, int], None]


# --- USB port discovery & 1200-baud trigger ------------------------------------


def list_clip_ports(
    vid: int = VID_SEEED,
    pid_app: int = PID_APP,
    pid_bootloader: int = PID_BOOTLOADER,
) -> list[ClipUsbPort]:
    """Return all connected reSpeaker Clip USB CDC ports (app and bootloader)."""
    try:
        from serial.tools import list_ports
    except ImportError as exc:
        raise DfuError("pyserial is required for USB serial DFU (pip install 'respeaker-clip-sdk[dfu]')") from exc

    found: list[ClipUsbPort] = []
    for p in list_ports.comports():
        if p.vid != vid:
            continue
        if p.pid == pid_bootloader:
            kind = "bootloader"
        elif p.pid == pid_app:
            kind = "app"
        else:
            continue
        found.append(
            ClipUsbPort(
                device=p.device,
                kind=kind,
                vid=p.vid,
                pid=p.pid,
                description=p.description or "",
            )
        )
    return found


def find_ports(
    vid: int = VID_SEEED,
    pid_app: int = PID_APP,
    pid_bootloader: int = PID_BOOTLOADER,
) -> dict[str, Optional[str]]:
    """Return ``{"app": port | None, "bootloader": port | None}`` by USB id."""
    found: dict[str, Optional[str]] = {"app": None, "bootloader": None}
    for port in list_clip_ports(vid=vid, pid_app=pid_app, pid_bootloader=pid_bootloader):
        # Prefer the first matching port (or one labeled DFU on Windows multi-VCOM).
        if found[port.kind] is None or "dfu" in port.description.lower():
            found[port.kind] = port.device
    return found


def wait_for_port(kind: str, timeout: float = 20.0, poll: float = 0.25) -> str:
    """Wait until the ``"app"`` or ``"bootloader"`` port appears and return it."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        port = find_ports().get(kind)
        if port:
            # Brief settle delay so the OS finishes binding the CDC-ACM device.
            time.sleep(0.35)
            return port
        time.sleep(poll)
    pid = PID_APP if kind == "app" else PID_BOOTLOADER
    raise DfuError(
        f"no {kind} port (USB {VID_SEEED:04x}:{pid:04x}) appeared within {timeout:.0f} s"
    )


def trigger_1200(port: str) -> None:
    """Open the app's CDC-ACM port at 1200 baud to reboot into MCUboot recovery."""
    try:
        import serial
    except ImportError as exc:
        raise DfuError("pyserial is required for USB serial DFU (pip install 'respeaker-clip-sdk[dfu]')") from exc

    try:
        s = serial.Serial(port, TRIGGER_BAUD, timeout=1.0)
    except serial.SerialException as exc:
        raise DfuError(_port_open_hint(port, exc)) from exc
    try:
        s.dtr = True
        time.sleep(0.05)
        s.dtr = False
    except Exception:
        pass
    finally:
        s.close()


def _port_open_hint(port: str, exc: Exception) -> str:
    text = str(exc)
    if "Permission denied" in text or "Errno 13" in text:
        return (
            f"permission denied opening {port}: add your user to the 'dialout' group "
            "(sudo usermod -aG dialout $USER, then log out and back in) or run with sudo"
        )
    if "No such file" in text or "Errno 2" in text:
        return f"{port} disappeared — the device may have re-enumerated; run clip.dfu --ports"
    return f"could not open {port}: {text}"


# --- Wire format: CRC-16/XMODEM + multi-line NLIP ------------------------------


def crc16_ccitt(data: bytes, crc: int = 0) -> int:
    """CRC-16/XMODEM matching Zephyr ``crc16_itu_t(0, data, len)`` (poly 0x1021)."""
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def encode_nlip_packet(payload: bytes) -> bytes:
    """Encode an SMP message (header + CBOR) into MCUboot multi-line NLIP frames.

    Each line carries at most 124 base64 characters (a multiple of 4, so
    MCUboot's ``boot_serial_in_dec`` decodes each line independently) plus the
    2-byte NLIP marker and ``\\n`` (127 bytes max < ``BOOT_MAX_LINE_INPUT_LEN``).
    """
    crc = crc16_ccitt(payload)
    body = struct.pack(">H", len(payload) + 2) + payload + struct.pack(">H", crc)
    b64 = base64.b64encode(body)
    lines = []
    for off in range(0, len(b64), _NLIP_LINE_B64_CHARS):
        prefix = _NLIP_START if off == 0 else _NLIP_DATA
        lines.append(prefix + b64[off : off + _NLIP_LINE_B64_CHARS] + b"\n")
    return b"".join(lines)


class _NlipDecoder:
    """Incremental line-by-line decoder matching MCUboot's ``boot_serial_output``."""

    def __init__(self) -> None:
        self._line_buf = bytearray()
        self._pkt_buf = bytearray()
        self._in_pkt = False

    def feed(self, chunk: bytes) -> Optional[bytes]:
        """Feed raw serial bytes; return a complete verified SMP payload when ready."""
        self._line_buf.extend(chunk)
        while True:
            nl = self._line_buf.find(b"\n")
            if nl == -1:
                return None
            line = bytes(self._line_buf[:nl]).rstrip(b"\r")
            del self._line_buf[: nl + 1]
            result = self._process_line(line)
            if result is not None:
                return result

    def _process_line(self, line: bytes) -> Optional[bytes]:
        if len(line) < 2:
            return None
        marker = line[:2]
        if marker == _NLIP_START:
            self._pkt_buf.clear()
            self._in_pkt = True
        elif marker == _NLIP_DATA:
            if not self._in_pkt:
                return None
        else:
            # Ignore non-NLIP boot chatter if any.
            return None

        try:
            self._pkt_buf.extend(base64.b64decode(line[2:].strip()))
        except (binascii.Error, ValueError) as exc:
            self._in_pkt = False
            self._pkt_buf.clear()
            raise DfuError(f"corrupt base64 in bootloader response: {exc}") from exc

        if len(self._pkt_buf) < 2:
            return None
        (total,) = struct.unpack(">H", self._pkt_buf[:2])
        if len(self._pkt_buf) < 2 + total:
            return None

        body = bytes(self._pkt_buf[2 : 2 + total])
        self._in_pkt = False
        self._pkt_buf.clear()
        if total < 10:
            raise DfuError(f"short response from bootloader ({total} bytes)")
        if crc16_ccitt(body) != 0:
            raise DfuError("CRC mismatch in bootloader response")
        return body[:-2]  # SMP header(8) + CBOR payload


# --- Minimal RFC 8949 CBOR codec (definite + indefinite maps/arrays) -----------


def _cbor_head(major: int, value: int) -> bytes:
    if value < 24:
        return bytes([(major << 5) | value])
    if value < 0x100:
        return bytes([(major << 5) | 24, value])
    if value < 0x10000:
        return bytes([(major << 5) | 25]) + struct.pack(">H", value)
    if value < 0x100000000:
        return bytes([(major << 5) | 26]) + struct.pack(">I", value)
    return bytes([(major << 5) | 27]) + struct.pack(">Q", value)


def cbor_encode(obj: Any) -> bytes:
    """Encode Python dicts/lists/ints/bytes/str/bool/None to deterministic CBOR."""
    if obj is None:
        return b"\xf6"
    if isinstance(obj, bool):
        return b"\xf5" if obj else b"\xf4"
    if isinstance(obj, int):
        if obj >= 0:
            return _cbor_head(0, obj)
        return _cbor_head(1, -1 - obj)
    if isinstance(obj, (bytes, bytearray)):
        raw = bytes(obj)
        return _cbor_head(2, len(raw)) + raw
    if isinstance(obj, str):
        raw = obj.encode("utf-8")
        return _cbor_head(3, len(raw)) + raw
    if isinstance(obj, (list, tuple)):
        return _cbor_head(4, len(obj)) + b"".join(cbor_encode(item) for item in obj)
    if isinstance(obj, dict):
        parts = [_cbor_head(5, len(obj))]
        for k, v in obj.items():
            parts.append(cbor_encode(k))
            parts.append(cbor_encode(v))
        return b"".join(parts)
    raise DfuError(f"unsupported CBOR encode type: {type(obj).__name__}")


def cbor_decode(data: bytes) -> Any:
    """Decode CBOR emitted by MCUboot (supports zcbor indefinite maps/arrays)."""
    if not data:
        return {}
    value, _ = _cbor_decode_item(data, 0)
    return value


def _cbor_decode_item(data: bytes, off: int) -> tuple[Any, int]:
    if off >= len(data):
        raise DfuError("truncated CBOR response")
    ib = data[off]
    major = ib >> 5
    info = ib & 0x1F
    off += 1

    # Indefinite-length arrays (major 4) and maps (major 5), terminated by 0xFF.
    if info == 31:
        if major == 4:
            arr = []
            while off < len(data) and data[off] != 0xFF:
                item, off = _cbor_decode_item(data, off)
                arr.append(item)
            if off >= len(data):
                raise DfuError("unterminated indefinite CBOR array")
            return arr, off + 1
        if major == 5:
            mapping: dict[Any, Any] = {}
            while off < len(data) and data[off] != 0xFF:
                key, off = _cbor_decode_item(data, off)
                val, off = _cbor_decode_item(data, off)
                mapping[key] = val
            if off >= len(data):
                raise DfuError("unterminated indefinite CBOR map")
            return mapping, off + 1
        raise DfuError(f"unsupported indefinite CBOR major type {major}")

    if major == 7:
        if ib == 0xF4:
            return False, off
        if ib == 0xF5:
            return True, off
        if ib == 0xF6 or ib == 0xF7:
            return None, off
        raise DfuError(f"unsupported CBOR simple value 0x{ib:02x}")

    if info < 24:
        val = info
    elif info == 24:
        val = data[off]
        off += 1
    elif info == 25:
        (val,) = struct.unpack(">H", data[off : off + 2])
        off += 2
    elif info == 26:
        (val,) = struct.unpack(">I", data[off : off + 4])
        off += 4
    elif info == 27:
        (val,) = struct.unpack(">Q", data[off : off + 8])
        off += 8
    else:
        raise DfuError(f"unsupported CBOR additional info {info}")

    if major == 0:
        return val, off
    if major == 1:
        return -1 - val, off
    if major == 2:
        if off + val > len(data):
            raise DfuError("truncated CBOR byte string")
        return data[off : off + val], off + val
    if major == 3:
        if off + val > len(data):
            raise DfuError("truncated CBOR text string")
        return data[off : off + val].decode("utf-8", errors="replace"), off + val
    if major == 4:
        arr = []
        for _ in range(val):
            item, off = _cbor_decode_item(data, off)
            arr.append(item)
        return arr, off
    if major == 5:
        mapping = {}
        for _ in range(val):
            key, off = _cbor_decode_item(data, off)
            v, off = _cbor_decode_item(data, off)
            mapping[key] = v
        return mapping, off
    if major == 6:
        # Semantic tag: unwrap and return tagged value.
        return _cbor_decode_item(data, off)
    raise DfuError(f"unsupported CBOR major type {major}")


# --- SMP serial client ---------------------------------------------------------


def smp_header(op: int, group: int, cmd_id: int, length: int, seq: int = 0) -> bytes:
    return struct.pack(">BBHHBB", op & 0x07, 0, length, group, seq & 0xFF, cmd_id)


class SerialDfuClient:
    """mcumgr SMP client over MCUboot's NLIP-over-CDC-ACM serial transport."""

    def __init__(
        self,
        port: str | Any,
        *,
        baudrate: int = 115200,
        timeout: float = 0.2,
    ) -> None:
        if isinstance(port, str):
            try:
                import serial
            except ImportError as exc:
                raise DfuError(
                    "pyserial is required for USB serial DFU (pip install 'respeaker-clip-sdk[dfu]')"
                ) from exc
            try:
                self._serial = serial.Serial(port, baudrate, timeout=timeout)
            except serial.SerialException as exc:
                raise DfuError(_port_open_hint(port, exc)) from exc
            self._owns_serial = True
            self._serial.reset_input_buffer()
        else:
            self._serial = port
            self._owns_serial = False
        self._seq = 0

    def close(self) -> None:
        if self._owns_serial:
            self._serial.close()

    def __enter__(self) -> "SerialDfuClient":
        return self

    def __exit__(self, *exc: object) -> None:
        self.close()

    def request(
        self,
        op: int,
        group: int,
        cmd_id: int,
        payload: Optional[dict[str, Any]] = None,
        *,
        timeout: float = 5.0,
    ) -> dict[str, Any]:
        cbor_body = cbor_encode(payload) if payload is not None else cbor_encode({})
        seq = self._seq
        self._seq = (self._seq + 1) & 0xFF
        frame = encode_nlip_packet(smp_header(op, group, cmd_id, len(cbor_body), seq) + cbor_body)
        self._serial.write(frame)
        if hasattr(self._serial, "flush"):
            self._serial.flush()
        return self._read_response(timeout=timeout, expected_group=group, expected_id=cmd_id)

    def _read_response(
        self,
        *,
        timeout: float,
        expected_group: int,
        expected_id: int,
    ) -> dict[str, Any]:
        decoder = _NlipDecoder()
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            waiting = getattr(self._serial, "in_waiting", 0)
            chunk = self._serial.read(max(1, waiting))
            if not chunk:
                continue
            raw = decoder.feed(chunk)
            if raw is None:
                continue
            _, _, length, group, _, cmd_id = struct.unpack(">BBHHBB", raw[:8])
            if group != expected_group or cmd_id != expected_id:
                continue
            decoded = cbor_decode(raw[8 : 8 + length])
            if not isinstance(decoded, dict):
                raise DfuError(f"unexpected CBOR response (not a map): {decoded!r}")
            return decoded
        raise DfuError("bootloader did not respond (timeout)")

    def list_images(self) -> list[ImageSlot]:
        rsp = self.request(OP_READ, GROUP_IMAGE, ID_IMAGE_STATE, timeout=5.0)
        _check_rc(rsp)
        return _parse_image_list(rsp)

    def upload_image(
        self,
        data: bytes,
        *,
        image: int = 0,
        chunk_size: int = CHUNK_BYTES,
        allow_oversize: bool = False,
        progress: Optional[ProgressFn] = None,
    ) -> None:
        if len(data) < 32 or not data.startswith(MCUBOOT_IMAGE_MAGIC):
            raise DfuError(
                "not a signed MCUboot image (missing 0x96f3b83d header magic — "
                "use zephyr.signed.bin or dfu_application.zip)"
            )
        if image == 0 and not allow_oversize and len(data) > MAX_APP_IMAGE_BYTES:
            raise DfuError(
                f"app image is {len(data)} bytes, exceeding the {MAX_APP_IMAGE_BYTES}-byte "
                "SN backup page limit (pass allow_oversize=True to override)"
            )

        total = len(data)
        off = 0
        while off < total:
            chunk = data[off : off + chunk_size]
            body: dict[str, Any] = {"off": off, "data": chunk}
            if off == 0:
                body["len"] = total
                if image != 0:
                    body["image"] = image
            # First chunk triggers a full-slot flash erase in MCUboot (~2-5 s).
            chunk_timeout = 20.0 if off == 0 else 5.0
            rsp = self.request(OP_WRITE, GROUP_IMAGE, ID_IMAGE_UPLOAD, body, timeout=chunk_timeout)
            _check_rc(rsp)
            next_off = rsp.get("off")
            if isinstance(next_off, int) and next_off > off:
                off = next_off
            else:
                off += len(chunk)
            if progress:
                progress(min(off, total), total)

    def upload_package(
        self,
        package: str | os.PathLike[str],
        *,
        allow_oversize: bool = False,
        progress: Optional[ProgressFn] = None,
    ) -> int:
        """Upload every image listed in a ``dfu_application.zip`` manifest."""
        total_bytes = 0
        with zipfile.ZipFile(package) as zf:
            try:
                manifest = json.loads(zf.read("manifest.json").decode("utf-8"))
            except KeyError as exc:
                raise DfuError(f"{package} has no manifest.json (not a valid OTA zip)") from exc
            files = sorted(manifest.get("files", []), key=lambda f: int(f.get("image_index", 0)))
            if not files:
                raise DfuError(f"{package} manifest lists no images")
            for entry in files:
                img_idx = int(entry.get("image_index", 0))
                raw = zf.read(entry["file"])
                self.upload_image(
                    raw,
                    image=img_idx,
                    allow_oversize=allow_oversize,
                    progress=progress,
                )
                total_bytes += len(raw)
        return total_bytes

    def reset(self) -> None:
        rsp = self.request(OP_WRITE, GROUP_DEFAULT, ID_DEFAULT_RESET, timeout=3.0)
        _check_rc(rsp)

    def erase_settings(self) -> None:
        """Erase LittleFS superblock (BLE bonds + app settings): group 64, id 1."""
        rsp = self.request(OP_WRITE, GROUP_PERUSER, ID_CLIP_ERASE_SETTINGS, timeout=10.0)
        _check_rc(rsp)

    def erase_sd(self) -> None:
        """Erase SD card FAT header (all recordings): group 64, id 0."""
        rsp = self.request(OP_WRITE, GROUP_PERUSER, ID_CLIP_ERASE_SD, timeout=30.0)
        _check_rc(rsp)


def _check_rc(rsp: dict[str, Any]) -> None:
    rc = rsp.get("rc", 0)
    if rc != 0:
        raise DfuError(f"bootloader returned rc={rc} ({MGMT_ERR.get(rc, 'unknown')})")


def _parse_image_list(rsp: dict[str, Any]) -> list[ImageSlot]:
    images = rsp.get("images")
    if not isinstance(images, list):
        raise DfuError(f"unexpected image-list response: {rsp!r}")
    out: list[ImageSlot] = []
    for entry in images:
        if not isinstance(entry, dict):
            continue
        # Support both flat MCUboot serial recovery entries and nested "slots" shape.
        slots = entry.get("slots")
        if isinstance(slots, list):
            for slot in slots:
                out.append(_slot_from_dict(slot, default_image=int(entry.get("image", 0))))
        else:
            out.append(_slot_from_dict(entry, default_image=int(entry.get("image", 0))))
    return out


def _slot_from_dict(d: dict[str, Any], *, default_image: int) -> ImageSlot:
    raw_hash = d.get("hash", b"")
    hex_hash = binascii.hexlify(raw_hash).decode("ascii") if isinstance(raw_hash, (bytes, bytearray)) else str(raw_hash)
    return ImageSlot(
        image=int(d.get("image", default_image)),
        slot=int(d.get("slot", 0)),
        version=str(d.get("version", "?")),
        hash=hex_hash,
        bootable=bool(d.get("bootable", False)),
        pending=bool(d.get("pending", False)),
        confirmed=bool(d.get("confirmed", False)),
        active=bool(d.get("active", False)),
        permanent=bool(d.get("permanent", False)),
    )


# --- High-level convenience functions ------------------------------------------


def resolve_recovery_port(
    *,
    port: Optional[str] = None,
    bootloader: bool = False,
    timeout: float = 20.0,
) -> str:
    """Return the MCUboot recovery port, triggering 1200 baud if the app is running."""
    if bootloader:
        return port or wait_for_port("bootloader", timeout=timeout)

    if port:
        # If the user explicitly passed the app port, trigger 1200 baud; if it's
        # already the bootloader port, use it directly.
        ports = list_clip_ports()
        matched = next((p for p in ports if p.device == port), None)
        if matched and matched.kind == "app":
            trigger_1200(port)
            return wait_for_port("bootloader", timeout=timeout)
        return port

    detected = find_ports()
    if detected["bootloader"]:
        return detected["bootloader"]
    if detected["app"]:
        trigger_1200(detected["app"])
        return wait_for_port("bootloader", timeout=timeout)

    raise DfuError(
        f"no Clip USB port found (app {VID_SEEED:04x}:{PID_APP:04x} or "
        f"recovery {VID_SEEED:04x}:{PID_BOOTLOADER:04x}). "
        "On the official Clip app, send AT+USB=on (or AT+DFU) over BLE first; "
        "for samples/custom apps, plug the charging base with a USB data cable; "
        "for bricked devices, power off, hold the Action Button while placing on "
        "the USB base until 'Recovery Mode' appears, then re-run."
    )


def flash_serial(
    firmware: str | os.PathLike[str],
    *,
    port: Optional[str] = None,
    bootloader: bool = False,
    image: int = 0,
    reset_after: bool = True,
    allow_oversize: bool = False,
    progress: Optional[ProgressFn] = None,
    timeout: float = 20.0,
) -> DfuResult:
    """Flash a signed ``.bin`` or ``dfu_application.zip`` over USB serial DFU."""
    path = Path(firmware)
    if not path.is_file():
        raise DfuError(f"firmware file not found: {path}")

    started = time.monotonic()
    recovery_port = resolve_recovery_port(port=port, bootloader=bootloader, timeout=timeout)

    with SerialDfuClient(recovery_port) as client:
        if path.suffix.lower() == ".zip":
            uploaded = client.upload_package(
                path, allow_oversize=allow_oversize, progress=progress
            )
        else:
            raw = path.read_bytes()
            client.upload_image(
                raw, image=image, allow_oversize=allow_oversize, progress=progress
            )
            uploaded = len(raw)
        images = client.list_images()
        if reset_after:
            client.reset()

    return DfuResult(
        port=recovery_port,
        images=images,
        bytes_uploaded=uploaded,
        seconds=time.monotonic() - started,
    )
