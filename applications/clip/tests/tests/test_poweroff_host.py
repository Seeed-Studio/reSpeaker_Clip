"""Check shutdown waits without consuming the recorder's STOP semaphore."""
from pathlib import Path
import shutil
import subprocess

import pytest


@pytest.mark.unit
def test_wait_for_pending_start_and_final_close(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    source = (Path(__file__).parents[2] / "src/audio.c").read_text()
    start = source.index("int audio_prepare_poweroff(void)")
    functions = source[start:source.index("int audio_stop_recording(void)", start)]
    test = tmp_path / "shutdown.c"
    test.write_text("""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#define k_mutex_lock(m,t) ((void)0)
#define k_mutex_unlock(m) ((void)0)
#define atomic_get(x) (*(x))
#define k_uptime_get() now
static int64_t now;
static bool poweroff_pending, start_pending, start_in_init, recording_active;
static bool finalizing, stop_requested, stuck;

static void k_msleep(int ms)
{
    assert(poweroff_pending);
    now += ms;
    if (stuck) return;
    if (start_pending && now >= 1000) {
        start_pending = false;
        recording_active = true;
    } else if (recording_active && stop_requested) {
        recording_active = false;
        finalizing = true;
    } else if (now >= 24000) {
        finalizing = false;
    }
}
""" + functions + """
int main(void)
{
    assert(audio_prepare_poweroff() == 0 && now == 0 && poweroff_pending);
    audio_cancel_poweroff();
    assert(!poweroff_pending);
    start_pending = true;
    assert(audio_prepare_poweroff() == 0 && now == 24000 && stop_requested);
    finalizing = true;
    now = 0;
    assert(!audio_prepare_poweroff() && now == 24000);
    stuck = start_in_init = true;
    assert(audio_prepare_poweroff() == -ETIMEDOUT && now == 54000);
    audio_cancel_poweroff();
    assert(!poweroff_pending);
}
""")
    binary = tmp_path / "shutdown"
    subprocess.run([cc, "-Wall", "-Werror", str(test), "-o", str(binary)], check=True)
    subprocess.run([binary], check=True, timeout=5)
