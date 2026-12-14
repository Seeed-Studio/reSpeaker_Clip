"""Unit tests for clip.dfu (pure-Python MCUboot serial recovery SMP client & CLI)."""

from __future__ import annotations

import base64
import json
import struct
import zipfile
from pathlib import Path
from typing import Any

import pytest

from clip.dfu import (
    GROUP_DEFAULT,
    GROUP_IMAGE,
    GROUP_PERUSER,
    ID_CLIP_ERASE_SD,
    ID_CLIP_ERASE_SETTINGS,
    ID_DEFAULT_RESET,
    ID_IMAGE_STATE,
    ID_IMAGE_UPLOAD,
    MAX_APP_IMAGE_BYTES,
    MCUBOOT_IMAGE_MAGIC,
    OP_READ,
    OP_READ_RSP,
    OP_WRITE,
    OP_WRITE_RSP,
    PID_APP,
    PID_BOOTLOADER,
    VID_SEEED,
    ClipUsbPort,
    DfuError,
    SerialDfuClient,
    _NlipDecoder,
    cbor_decode,
    cbor_encode,
    crc16_ccitt,
    encode_nlip_packet,
    flash_serial,
    resolve_recovery_port,
    smp_header,
)
from clip.tools import dfu as dfu_cli


class FakeMcubootSerial:
    """In-memory simulator of MCUboot's boot_serial.c NLIP + SMP state machine."""

    def __init__(self, *, fail_rc: int = 0) -> None:
        self.fail_rc = fail_rc
        self.rx_buf = bytearray()
        self.tx_buf = bytearray()
        self.uploaded: dict[int, bytearray] = {}
        self.current_image = 0
        self.reset_called = False
        self.erased_settings = False
        self.erased_sd = False
        self._dec = _NlipDecoder()

    @property
    def in_waiting(self) -> int:
        return len(self.tx_buf)

    def write(self, data: bytes) -> int:
        # Enforce MCUboot CONFIG_BOOT_MAX_LINE_INPUT_LEN = 128 on every NLIP line.
        for line in data.splitlines(keepends=True):
            assert len(line) < 128, f"NLIP line too long ({len(line)} >= 128)"
            assert line[:2] in (b"\x06\x09", b"\x04\x14")
            # Every line must independently base64-decode (boot_serial_in_dec).
            base64.b64decode(line[2:].strip())
        self.rx_buf.extend(data)
        raw = self._dec.feed(data)
        if raw is not None:
            self._handle_smp(raw)
        return len(data)

    def flush(self) -> None:
        pass

    def read(self, n: int = 1) -> bytes:
        out = bytes(self.tx_buf[:n])
        del self.tx_buf[:n]
        return out

    def _send_rsp(self, op: int, group: int, cmd_id: int, seq: int, payload: bytes) -> None:
        hdr = smp_header(op, group, cmd_id, len(payload), seq)
        self.tx_buf.extend(encode_nlip_packet(hdr + payload))

    def _handle_smp(self, raw: bytes) -> None:
        op, _, length, group, seq, cmd_id = struct.unpack(">BBHHBB", raw[:8])
        req = cbor_decode(raw[8 : 8 + length])

        if self.fail_rc:
            self._send_rsp(op + 1, group, cmd_id, seq, cbor_encode({"rc": self.fail_rc}))
            return

        if group == GROUP_IMAGE and cmd_id == ID_IMAGE_UPLOAD and op == OP_WRITE:
            off = req["off"]
            chunk = req["data"]
            if off == 0:
                self.current_image = req.get("image", 0)
                self.uploaded[self.current_image] = bytearray()
            buf = self.uploaded[self.current_image]
            assert off == len(buf), f"expected off={len(buf)}, got {off}"
            buf.extend(chunk)
            self._send_rsp(OP_WRITE_RSP, group, cmd_id, seq, cbor_encode({"rc": 0, "off": len(buf)}))
        elif group == GROUP_IMAGE and cmd_id == ID_IMAGE_STATE and op == OP_READ:
            # Emit indefinite-length map & array (0xBF / 0x9F ... 0xFF) just like zcbor!
            img_entries = b"".join(
                b"\xbf"
                + cbor_encode("image") + cbor_encode(idx)
                + cbor_encode("slot") + cbor_encode(0)
                + cbor_encode("version") + cbor_encode("1.0.0")
                + cbor_encode("hash") + cbor_encode(b"\xaa" * 32)
                + b"\xff"
                for idx in sorted(self.uploaded or {0: bytearray()})
            )
            indef_cbor = b"\xbf" + cbor_encode("images") + b"\x9f" + img_entries + b"\xff\xff"
            self._send_rsp(OP_READ_RSP, group, cmd_id, seq, indef_cbor)
        elif group == GROUP_DEFAULT and cmd_id == ID_DEFAULT_RESET and op == OP_WRITE:
            self.reset_called = True
            self._send_rsp(OP_WRITE_RSP, group, cmd_id, seq, cbor_encode({"rc": 0}))
        elif group == GROUP_PERUSER and cmd_id == ID_CLIP_ERASE_SETTINGS and op == OP_WRITE:
            self.erased_settings = True
            self._send_rsp(OP_WRITE_RSP, group, cmd_id, seq, cbor_encode({"rc": 0}))
        elif group == GROUP_PERUSER and cmd_id == ID_CLIP_ERASE_SD and op == OP_WRITE:
            self.erased_sd = True
            self._send_rsp(OP_WRITE_RSP, group, cmd_id, seq, cbor_encode({"rc": 0}))
        else:
            self._send_rsp(op + 1, group, cmd_id, seq, cbor_encode({"rc": 8}))


def test_crc16_xmodem_vector() -> None:
    assert crc16_ccitt(b"123456789") == 0x31C3


def test_cbor_roundtrip_and_indefinite_containers() -> None:
    sample = {
        "off": 1024,
        "len": 927492,
        "neg": -5,
        "flag": True,
        "none": None,
        "data": b"\x00\x01\xfe\xff",
        "nested": [1, "clip", {"k": False}],
    }
    assert cbor_decode(cbor_encode(sample)) == sample

    # Indefinite map containing indefinite array (zcbor output shape)
    indef = b"\xbf" + cbor_encode("arr") + b"\x9f" + cbor_encode(1) + cbor_encode("two") + b"\xff\xff"
    assert cbor_decode(indef) == {"arr": [1, "two"]}


def test_nlip_multiline_roundtrip_respects_128_byte_limit() -> None:
    payload = smp_header(OP_WRITE, GROUP_IMAGE, ID_IMAGE_UPLOAD, 550, 7) + (b"\x5a" * 550)
    wire = encode_nlip_packet(payload)
    lines = wire.splitlines(keepends=True)
    assert len(lines) > 5
    assert lines[0].startswith(b"\x06\x09")
    for cont in lines[1:]:
        assert cont.startswith(b"\x04\x14")
    for line in lines:
        assert len(line) <= 127

    dec = _NlipDecoder()
    # Feed byte-by-byte with leading non-NLIP boot chatter.
    got = None
    for b in b"booting...\n" + wire:
        res = dec.feed(bytes([b]))
        if res is not None:
            got = res
    assert got == payload


def test_upload_image_multi_chunk_and_list_reset() -> None:
    fake = FakeMcubootSerial()
    client = SerialDfuClient(fake)
    image = MCUBOOT_IMAGE_MAGIC + bytes(i & 0xFF for i in range(2500))
    seen: list[tuple[int, int]] = []

    client.upload_image(image, progress=lambda d, t: seen.append((d, t)))
    assert bytes(fake.uploaded[0]) == image
    assert seen[-1] == (len(image), len(image))

    slots = client.list_images()
    assert len(slots) == 1
    assert slots[0].image == 0
    assert slots[0].version == "1.0.0"
    assert slots[0].hash == "aa" * 32

    client.reset()
    assert fake.reset_called


def test_upload_image_rejects_bad_magic_and_oversize() -> None:
    fake = FakeMcubootSerial()
    client = SerialDfuClient(fake)

    with pytest.raises(DfuError, match="magic"):
        client.upload_image(b"\x00" * 64)

    oversize = MCUBOOT_IMAGE_MAGIC + b"\x00" * MAX_APP_IMAGE_BYTES
    with pytest.raises(DfuError, match="SN backup page"):
        client.upload_image(oversize)


def test_upload_package_multi_image_zip(tmp_path: Path) -> None:
    app_img = MCUBOOT_IMAGE_MAGIC + b"\x11" * 1200
    net_img = MCUBOOT_IMAGE_MAGIC + b"\x22" * 700
    zpath = tmp_path / "dfu_application.zip"
    manifest = {
        "format-version": 1,
        "files": [
            {"image_index": "1", "file": "ipc_radio.bin"},
            {"image_index": "0", "file": "clip.signed.bin"},
        ],
    }
    with zipfile.ZipFile(zpath, "w") as zf:
        zf.writestr("manifest.json", json.dumps(manifest))
        zf.writestr("clip.signed.bin", app_img)
        zf.writestr("ipc_radio.bin", net_img)

    fake = FakeMcubootSerial()
    client = SerialDfuClient(fake)
    total = client.upload_package(zpath)
    assert total == len(app_img) + len(net_img)
    assert bytes(fake.uploaded[0]) == app_img
    assert bytes(fake.uploaded[1]) == net_img


def test_custom_recovery_commands_and_error_rc() -> None:
    fake = FakeMcubootSerial()
    client = SerialDfuClient(fake)
    client.erase_settings()
    client.erase_sd()
    assert fake.erased_settings
    assert fake.erased_sd

    bad = FakeMcubootSerial(fail_rc=3)
    with pytest.raises(DfuError, match="rc=3"):
        SerialDfuClient(bad).erase_settings()


def test_resolve_recovery_port_auto_detects_bootloader_and_app(monkeypatch: pytest.MonkeyPatch) -> None:
    triggered: list[str] = []
    monkeypatch.setattr("clip.dfu.trigger_1200", lambda p: triggered.append(p))
    monkeypatch.setattr("clip.dfu.wait_for_port", lambda kind, timeout=20.0: "/dev/ttyACM9")

    # Already in bootloader -> no 1200-baud trigger
    monkeypatch.setattr("clip.dfu.find_ports", lambda: {"app": None, "bootloader": "/dev/ttyACM2"})
    assert resolve_recovery_port() == "/dev/ttyACM2"
    assert triggered == []

    # App port present -> triggers 1200 baud and waits for bootloader
    monkeypatch.setattr("clip.dfu.find_ports", lambda: {"app": "/dev/ttyACM1", "bootloader": None})
    assert resolve_recovery_port() == "/dev/ttyACM9"
    assert triggered == ["/dev/ttyACM1"]


def test_cli_destructive_requires_confirm_and_ports_mode(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    assert dfu_cli.main(["--erase-settings"]) == 1
    assert "confirm" in capsys.readouterr().err.lower()

    monkeypatch.setattr(
        dfu_cli,
        "list_clip_ports",
        lambda: [ClipUsbPort("/dev/ttyACM1", "bootloader", VID_SEEED, PID_BOOTLOADER, "reSpeaker Clip DFU")],
    )
    assert dfu_cli.main(["--ports"]) == 0
    out = capsys.readouterr().out
    assert "/dev/ttyACM1" in out and "8069" in out


def test_flash_serial_end_to_end_mocked(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    img_path = tmp_path / "app.signed.bin"
    img_bytes = MCUBOOT_IMAGE_MAGIC + b"\x42" * 900
    img_path.write_bytes(img_bytes)

    fake = FakeMcubootSerial()
    monkeypatch.setattr("clip.dfu.resolve_recovery_port", lambda **kw: "/dev/fake")
    monkeypatch.setattr("clip.dfu.SerialDfuClient", lambda port: SerialDfuClient(fake))

    res = flash_serial(img_path)
    assert res.port == "/dev/fake"
    assert res.bytes_uploaded == len(img_bytes)
    assert bytes(fake.uploaded[0]) == img_bytes
    assert fake.reset_called
