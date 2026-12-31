"""Pack the Clip's 88 by 48 page-ordered monochrome OLED buffer for BLE."""

from itertools import groupby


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


def oled_packets(pixels: bytes, seconds: int, frame_id: int, *, write_size: int = 182) -> list[bytes]:
    """Use the shorter encoding. write_size is the ATT payload limit (MTU minus 3)."""
    if len(pixels) != 528 or not 1 <= seconds <= 60 or not 20 <= write_size <= 182:
        raise ValueError("expected 528 bytes, 1-60 seconds and write_size 20-182")
    encoded = _rle(pixels)
    compressed = len(encoded) < len(pixels)
    data = encoded if compressed else pixels
    step = write_size - 6
    packets = []
    for seq, offset in enumerate(range(0, len(data), step)):
        final = offset + step >= len(data)
        header = bytes((0x89, 0x4F, 0x11 if compressed else 0x10, frame_id,
                        seq | (0x80 if final else 0), seconds))
        packets.append(header + data[offset:offset + step])
    return packets
