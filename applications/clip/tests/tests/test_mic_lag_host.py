"""Compare firmware microphone alignment with unbounded integer correlation."""
import ctypes
import math
from pathlib import Path
import random
import shutil
import subprocess

import pytest


@pytest.mark.unit
def test_mic_lag_preserves_quiet_and_loud_alignment(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    source = (Path(__file__).parents[2] / "src/audio.c").read_text()
    start = source.index("static int estimate_mic_lag(")
    code = source[start:source.index("\n}", start) + 2]
    driver = tmp_path / "lag.c"
    driver.write_text("#include <stdint.h>\n" + code.removeprefix("static "))
    lib = tmp_path / "lag.so"
    subprocess.run([cc, "-std=gnu11", "-O2", "-shared", "-fPIC", str(driver),
                    "-o", str(lib)], check=True)
    lag = ctypes.CDLL(str(lib)).estimate_mic_lag
    lag.argtypes = [ctypes.POINTER(ctypes.c_int16), ctypes.c_int]

    def check(left, right):
        samples = [v for pair in zip(left, right) for v in pair]
        pcm = (ctypes.c_int16 * len(samples))(*samples)
        scores = {k: sum(left[i] * right[i-k] for i in range(1, 79))
                  for k in (0, -1, 1)}
        result = lag(pcm, len(left))
        assert result == max(scores, key=scores.get)
        return result

    for amplitude in (0, 500, 5000, 7500, 16000, 32767):
        tone = [round(amplitude * math.sin(math.pi * i / 8)) for i in range(320)]
        assert check(tone, tone) == 0
    assert check([-32768] * 320, [-32768] * 320) == 0
    rng = random.Random(313)
    for peak in (1024, 32768):
        for _ in range(100):
            x = [rng.randrange(-peak, peak) for _ in range(320)]
            assert check(x, x[1:] + [0]) == 1
            assert check(x, [0] + x[:-1]) == -1
            check(x, [rng.randrange(-peak, peak) for _ in x])
