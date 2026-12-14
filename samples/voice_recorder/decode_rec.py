#!/usr/bin/env python3
"""Decode a length-prefixed .opus file from samples/voice_recorder to WAV.

Usage:
    pip install opuslib
    python3 samples/voice_recorder/decode_rec.py rec_001.opus out.wav
"""

from __future__ import annotations

import struct
import sys
import wave
from pathlib import Path

import opuslib

SAMPLE_RATE = 16000
CHANNELS = 1
FRAME_SAMPLES = 320


def decode_file(src: Path, dst: Path) -> int:
    data = src.read_bytes()
    dec = opuslib.Decoder(SAMPLE_RATE, CHANNELS)
    off = 0
    frames = 0
    with wave.open(str(dst), "wb") as wf:
        wf.setnchannels(CHANNELS)
        wf.setsampwidth(2)
        wf.setframerate(SAMPLE_RATE)
        while off + 2 <= len(data):
            (pkt_len,) = struct.unpack_from("<H", data, off)
            off += 2
            if pkt_len == 0 or off + pkt_len > len(data):
                break
            pkt = data[off : off + pkt_len]
            off += pkt_len
            wf.writeframes(dec.decode(pkt, FRAME_SAMPLES))
            frames += 1
    return frames


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(f"Usage: {sys.argv[0]} <input.opus> [output.wav]", file=sys.stderr)
        sys.exit(2)
    src = Path(sys.argv[1])
    dst = Path(sys.argv[2]) if len(sys.argv) >= 3 else src.with_suffix(".wav")
    n = decode_file(src, dst)
    print(f"Decoded {n} frames ({n * 0.02:.2f} s) -> {dst}")
