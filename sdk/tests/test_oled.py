from random import Random

import pytest

from clip.oled import oled_packets


@pytest.mark.parametrize("limit", [20, 100, 182])
@pytest.mark.parametrize("pixels,encoding", [
    (bytes(528), 0x11),
    (bytes(range(128)) + b"x" * 400, 0x11),
    (Random(7).randbytes(528), 0x10),
    ((b"aabbb" * 106)[:528], 0x10),
])
def test_frame_roundtrip(limit, pixels, encoding):
    packets = oled_packets(pixels, 60, 35, write_size=limit)
    for seq, packet in enumerate(packets):
        assert 6 < len(packet) <= limit
        final = 128 if seq == len(packets) - 1 else 0
        assert packet[:6] == bytes([0x89, 79, encoding, 35, final | seq, 60])
    payload = b"".join(p[6:] for p in packets)
    assert len(payload) <= 528
    if encoding == 0x10:
        assert payload == pixels
        return
    result = bytearray()
    while payload:
        token, payload = payload[0], payload[1:]
        count = (token & 127) + 1
        if token & 128:
            result.extend(payload[:1] * count)
            payload = payload[1:]
        else:
            result.extend(payload[:count])
            payload = payload[count:]
    assert result == pixels


@pytest.mark.parametrize("length,seconds,limit", [(527, 1, 182), (529, 1, 182), (528, 0, 182),
                                                  (528, 61, 182), (528, 10, 19)])
def test_invalid_frame(length, seconds, limit):
    with pytest.raises(ValueError):
        oled_packets(bytes(length), seconds, 0, write_size=limit)


def test_delta_offsets_and_crc():
    from zlib import crc32
    base = Random(3).randbytes(528)
    changed = bytearray(base)
    changed[527] ^= 1
    packet, = oled_packets(bytes(changed), 10, 1, previous=base)
    assert packet == (b"\x89O\x12\x01\x80\x0a" + crc32(base).to_bytes(4, "little")
                      + b"\x0f\x02\x01" + changed[-1:])
    assert len(oled_packets(base, 10, 1, previous=base)[0]) == 10


@pytest.mark.asyncio
async def test_client_recovers_and_clears():
    from clip import ClipClient, BleTransport

    class TestTransport(BleTransport):
        sent = []

        async def _exchange(self, payload, command, timeout):
            self.sent.append(payload)
            if payload[2] == 0x12:
                return {"ok": False, "msg": "OLED base mismatch"}
            return {"ok": True}

    t = TestTransport()
    client = ClipClient(t)
    frame = Random(1).randbytes(528)
    await client.show_bitmap(frame)
    await client.show_bitmap(frame)
    assert [p[2] for p in t.sent] == [16, 16, 16, 18, 16, 16, 16]
    await client.clear_display()
    await client.show_bitmap(frame)
    assert t.sent[-4] == b"AT+CLEAR"
    assert len(t.sent) == 11
    await client.show_text("One\nTwo", 12)
    assert t.sent[-1] == b"AT+TEXTFOR=12,One|Two"
    await client.show_text("Live", 8, priority=True)
    assert t.sent[-1] == b"AT+TEXTFOR=8:1,Live"
    await client.show_bitmap(frame, 8, priority=True)
    assert all(packet[5] == 136 for packet in t.sent[-3:])
