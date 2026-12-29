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
