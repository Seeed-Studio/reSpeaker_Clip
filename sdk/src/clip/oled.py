"""Pack the Clip's 88 by 48 page-ordered monochrome OLED buffer for BLE."""

from itertools import groupby
from zlib import crc32


def _rle(pixels: bytes) -> bytes:
    encoded = bytearray()
    literals = bytearray()

    def flush() -> None:
        if literals:
            encoded.append(len(literals) - 1)
            encoded.extend(literals)
            literals.clear()

    for value, group in groupby(pixels):
        count = len(list(group))
        while count >= 3:
            flush()
            run = min(count, 128)
            encoded.extend((0x80 | (run - 1), value))
            count -= run
        for _ in range(count):
            literals.append(value)
            if len(literals) == 128:
                flush()
    flush()
    return bytes(encoded)


def _delta(previous: bytes, pixels: bytes) -> bytes:
    """Join nearby changes when a gap costs no more than another header."""
    result = bytearray(crc32(previous).to_bytes(4, "little"))
    start = header = end = 0
    for pos, value in enumerate(pixels):
        if value == previous[pos]:
            continue
        if not end or pos - end > 3 or pos - start >= 255:
            start = pos
            header = len(result)
            result.extend(start.to_bytes(2, "little") + b"\0")
            end = start
        result.extend(pixels[end:pos + 1])
        end = pos + 1
        result[header + 2] = end - start
    return bytes(result)


def oled_packets(pixels: bytes, seconds: int, frame_id: int, *, write_size: int = 182,
                 previous: bytes | None = None, priority: bool = False) -> list[bytes]:
    """Use the shorter encoding. write_size is the ATT payload limit (MTU minus 3)."""
    if len(pixels) != 528 or not 1 <= seconds <= 60 or not 20 <= write_size <= 182:
        raise ValueError("expected 528 bytes, 1-60 seconds and write_size 20-182")
    choices = [(0x10, pixels), (0x11, _rle(pixels))]
    if previous is not None:
        if len(previous) != 528:
            raise ValueError("expected a 528-byte base frame")
        choices.append((0x12, _delta(previous, pixels)))
    mode, data = min(choices, key=lambda pair: len(pair[1]))
    step = write_size - 6
    packets = []
    for seq, offset in enumerate(range(0, len(data), step)):
        final = offset + step >= len(data)
        header = bytes((0x89, 0x4F, mode, frame_id,
                        seq | (0x80 if final else 0), seconds | (128 if priority else 0)))
        packets.append(header + data[offset:offset + step])
    return packets
