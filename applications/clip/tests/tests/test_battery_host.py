"""Check the recorder's raw battery lockout independently of the display."""
import shutil
import subprocess
from pathlib import Path

import pytest


@pytest.mark.unit
def test_recording_lockout(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    source = (Path(__file__).parents[2] / "src/battery.c").read_text()
    thresholds = source[source.index("#define BATTERY_REC_MIN_SOC"):source.index("static atomic_t rec_lockout")]
    start = source.index("static bool recording_lockout(")
    function = source[start:source.index("\n}", start) + 2]
    test = tmp_path / "battery.c"
    test.write_text("#include <stdbool.h>\n#include <assert.h>\n" + thresholds + function + """
int main(void)
{
    assert(!recording_lockout(false, false, 4, 3451));
    assert(recording_lockout(false, false, 3, 3700));
    assert(recording_lockout(false, false, 80, 3450));
    assert(recording_lockout(true, false, 80, 3450));
    assert(recording_lockout(true, false, 7, 3700));
    assert(!recording_lockout(true, false, 8, 3451));
    assert(!recording_lockout(true, true, 2, 3300));
    assert(!recording_lockout(false, true, 2, 3300));
}
""")
    binary = tmp_path / "battery"
    subprocess.run([cc, "-Wall", "-Werror", str(test), "-o", str(binary)], check=True)
    subprocess.run([binary], check=True, timeout=5)


@pytest.mark.unit
def test_shutdown_retry_requires_fresh_low_voltage(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    source = (Path(__file__).parents[2] / "src/battery.c").read_text()
    start = source.index("#if CONFIG_CLIP_BATTERY_SHUTDOWN_ENABLE\n/* Time-based")
    functions = source[start:source.index("static uint32_t fg_model_crc", start)]
    test = tmp_path / "shutdown_retry.c"
    test.write_text("""
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#define CONFIG_CLIP_BATTERY_SHUTDOWN_ENABLE 1
#define CONFIG_CLIP_BATTERY_SHUTDOWN_MV 3100
#define CONFIG_CLIP_BATTERY_SHUTDOWN_CONFIRM_MS 120000
typedef int atomic_t;
#define atomic_set(p,v) (*(p) = (v))
static int atomic_clear(int *p) { int prev = *p; *p = 0; return prev; }
""" + functions + """
int main(void)
{
    assert(!shutdown_due(3100, false, 1000));
    assert(!shutdown_due(3100, false, 120999));
    assert(shutdown_due(3100, false, 121000));
    assert(!shutdown_due(3000, false, 250000));
    battery_shutdown_failed();
    assert(!shutdown_due(3000, false, 250001));
    assert(!shutdown_due(3000, false, 370000));
    assert(shutdown_due(3000, false, 370001));
    battery_shutdown_failed();
    assert(!shutdown_due(3000, false, 380000));
    assert(!shutdown_due(3000, true, 500000));
    assert(!shutdown_due(3000, false, 510000));
    assert(!shutdown_due(3101, false, 630000));
    assert(!shutdown_due(3100, false, 640000));
    assert(shutdown_due(3100, false, 760000));
}
""")
    binary = tmp_path / "shutdown_retry"
    subprocess.run([cc, "-Wall", "-Werror", str(test), "-o", str(binary)], check=True)
    subprocess.run([binary], check=True, timeout=5)
