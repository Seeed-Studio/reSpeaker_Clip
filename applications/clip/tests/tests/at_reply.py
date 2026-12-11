"""What an AT reply looks like, and the checks the device test modules share.

Every handler in ``at_commands.c`` answers ``{"ok":true,...}`` or
``{"ok":false,"msg":"..."}``: a success carries ``data`` (an object) or its
fields at the top level, a refusal carries a non-empty ``msg``.

The file frames (``docs/protocol/ble-file-transfer.md``) are decoded here too:
the device fixture logs every File Data notification in ``device.file_frames``.
"""

import re
import struct

MAC_RE = re.compile(r"^([0-9A-F]{2}:){5}[0-9A-F]{2}$")
ISO_RE = re.compile(r"^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$")

# The card is powered down after CONFIG_CLIP_SD_IDLE_DELAY_MS (45 s) without an
# access. A sleep this long guarantees that it happened.
IDLE_POWEROFF_S = 50

FILE_START, DATA, FILE_END, TRANSFER_DONE = 0x10, 0x01, 0x11, 0x12
STREAM_START, STREAM_DATA, STREAM_END = 0x13, 0x14, 0x15

FRAME_TYPES = {
    FILE_START: "FILE_START", DATA: "DATA", FILE_END: "FILE_END",
    TRANSFER_DONE: "TRANSFER_DONE", STREAM_START: "STREAM_START",
    STREAM_DATA: "STREAM_DATA", STREAM_END: "STREAM_END",
}


def ok(reply: dict) -> dict:
    """A success reply: ok is exactly true."""
    assert isinstance(reply, dict), reply
    assert reply.get("ok") is True, reply
    assert "msg" not in reply or isinstance(reply["msg"], str)
    return reply


def data(reply: dict) -> dict:
    """The data object of a success reply."""
    body = ok(reply).get("data")
    assert isinstance(body, dict), reply
    return body


def refused(reply: dict, *words: str) -> str:
    """A refusal: ok is exactly false and msg says why."""
    assert isinstance(reply, dict), reply
    assert reply.get("ok") is False, reply
    message = reply.get("msg")
    assert isinstance(message, str) and message, reply
    for word in words:
        assert word in message, f"{message!r} does not mention {word!r}"
    return message


def refused_saying(reply: dict, *messages: str) -> str:
    """A refusal whose msg is one of the listed texts.

    AT+STOP and AT+MARK in IDLE name the last recording: "No active session"
    until the first recording of a boot, "Not recording" (STOP) or "Not
    recording" (MARK) after it.
    """
    assert isinstance(reply, dict), reply
    assert reply.get("ok") is False, reply
    assert reply.get("msg") in messages, reply
    return reply["msg"]


def decode_frame(raw: bytes) -> dict:
    """One File Data notification."""
    assert raw, "empty frame"
    kind = raw[0]
    assert kind in FRAME_TYPES, f"unknown frame type 0x{kind:02x}"

    if kind == FILE_START:
        name_len = raw[1]
        name = raw[2:2 + name_len].decode("ascii")
        size = struct.unpack_from("<I", raw, 2 + name_len)[0]
        return {"type": "FILE_START", "name": name, "size": size}

    if kind in (DATA, STREAM_DATA):
        seq, length = struct.unpack_from("<HH", raw, 1)
        return {"type": FRAME_TYPES[kind], "seq": seq, "length": length,
                "payload": raw[5:]}

    if kind == FILE_END:
        return {"type": "FILE_END", "crc32": struct.unpack_from("<I", raw, 1)[0]}

    if kind == TRANSFER_DONE:
        sid_len = raw[1]
        session = raw[2:2 + sid_len].decode("ascii")
        return {"type": "TRANSFER_DONE", "session": session,
                "files": struct.unpack_from("<I", raw, 2 + sid_len)[0]}

    if kind == STREAM_START:
        return {"type": "STREAM_START", "session": raw[2:2 + raw[1]].decode("ascii")}

    return {"type": "STREAM_END", "reason": raw[1]}


def opus_frames(raw: bytes) -> list[bytes]:
    """The Opus packets of a file as the device stores it: each one behind a
    little-endian u16 length (20 ms of audio per packet). Every byte must be
    consumed."""
    packets, offset = [], 0
    while offset < len(raw):
        (length,) = struct.unpack_from("<H", raw, offset)
        offset += 2
        assert 1 <= length <= 1275 and offset + length <= len(raw), \
            f"frame length {length} at offset {offset - 2} of {len(raw)}"
        packets.append(raw[offset:offset + length])
        offset += length
    return packets


async def back_advertising(address, started, within=90.0):
    """Seconds after `started` when the device advertised again after a gap of
    more than two seconds: it advertises briefly before a reset that reboots
    it, is gone while it wipes and boots, and is back after that."""
    import time

    from bleak import BleakScanner

    last_seen = gap_start = time.monotonic()

    while time.monotonic() - started < within:
        seen = await BleakScanner.find_device_by_address(address, timeout=0.4)
        now = time.monotonic()
        if seen is not None:
            if gap_start is not None and now - gap_start > 2.0:
                return now - started
            last_seen, gap_start = now, None
        elif gap_start is None:
            gap_start = last_seen
    return None
