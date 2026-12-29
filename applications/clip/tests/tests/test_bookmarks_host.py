"""Exercise the actual marks.bin reader/writer with deterministic I/O faults."""
import shutil
import subprocess
from pathlib import Path

import pytest


@pytest.mark.unit
def test_bookmark_commit_and_recovery(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    src = (Path(__file__).parents[2] / "src/storage.c").read_text()
    start = src.index("#define BOOKMARK_MAGIC")
    end = src.index("/* File writing state tracking", start)
    (tmp_path / "marks.inc").write_text(src[start:end])
    binary = tmp_path / "marks"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Werror", "-I", str(tmp_path),
                    str(Path(__file__).with_name("bookmark_io.c")), "-o", str(binary)],
                   check=True)
    subprocess.run([binary], check=True, timeout=5)
