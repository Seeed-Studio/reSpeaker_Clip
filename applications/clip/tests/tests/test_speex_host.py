"""Fixed-point SpeexDSP regression against Clip firmware before heap compaction."""
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys

import pytest


@pytest.mark.unit
def test_enhanced_preprocessor_pcm(tmp_path):
    cc = shutil.which("cc")
    if not cc or sys.byteorder != "little":
        pytest.skip("requires a little-endian host with a C compiler")
    src = Path(__file__).resolve().parents[4] / "lib/speexdsp/speexdsp/libspeexdsp"
    (tmp_path / "zephyr").mkdir()
    (tmp_path / "zephyr/types.h").write_text("#include <stdint.h>\n")
    driver = tmp_path / "check.c"
    driver.write_text("""
#include <stdint.h>
#include <stdio.h>
#include <speex/speex_preprocess.h>

int main(void)
{
    uint32_t seed = 313;
    int16_t frame[320];
    SpeexPreprocessState *st = speex_preprocess_state_init(320, 16000);

    for (int i = 0; i < 500; ++i) {
        for (int j = 0; j < 320; ++j) {
            seed = 1664525u * seed + 1013904223u;
            frame[j] = i < 10 ? 0 : (int16_t)(seed >> 16) / (1 + (i % 31));
        }
        speex_preprocess_run(st, frame);
        fwrite(frame, sizeof(frame), 1, stdout);
    }
    speex_preprocess_state_destroy(st);
    return 0;
}
""")
    binary = tmp_path / "check"
    subprocess.run([cc, "-std=gnu11", "-O2", "-fwrapv", "-DFIXED_POINT=0",
                    "-DUSE_KISS_FFT=1", "-DEXPORT=", "-DRANDOM_PREFIX=speex",
                    "-I../include", "-I", str(tmp_path), "-I.", str(driver),
                    "preprocess.c", "filterbank.c", "fftwrap.c", "kiss_fft.c",
                    "kiss_fftr.c", "mdf.c", "-lm", "-o", str(binary)], cwd=src, check=True)
    pcm = subprocess.check_output([binary], timeout=10)
    assert len(pcm) == 500 * 320 * 2
    # Generated with the original SpeexDSP sources at a65be43.
    assert hashlib.sha256(pcm).hexdigest() == (
        "a5fb69793005ef0fde44020361d22d68ea76ad2dfd6cf6f67786dacd9bc961f9"
    )
