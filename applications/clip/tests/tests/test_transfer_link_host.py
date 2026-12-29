"""Exercise transfer admission and disconnects with both transports available."""
from pathlib import Path
import shutil
import subprocess

import pytest


@pytest.mark.unit
def test_transfer_link_ownership(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    src = (Path(__file__).parents[2] / "src/transfer.c").read_text()
    start = src.index("static atomic_val_t current_generation;")
    end = src.index("static int send_file_complete_event(", start)
    (tmp_path / "link.inc").write_text(src[start:end])
    binary = tmp_path / "link"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Werror", "-I", str(tmp_path),
                    str(Path(__file__).with_suffix(".c")), "-o", str(binary)], check=True)
    subprocess.run([binary], check=True, timeout=5)
