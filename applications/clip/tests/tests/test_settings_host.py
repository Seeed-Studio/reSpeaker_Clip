"""Exercise boot settings policy without erasing a physical device."""
import shutil
import subprocess
from pathlib import Path

import pytest


@pytest.mark.unit
def test_settings_startup(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    src = (Path(__file__).parents[2] / "src/config.c").read_text()
    mount = src[src.index("#define LFS_SUPERBLOCK_BYTES"):src.index("/* Set default configuration")]
    load = src[src.index("int config_load_subtree("):src.index("int config_init(void)")]
    (tmp_path / "settings.inc").write_text(mount + load)
    binary = tmp_path / "test"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Werror", "-I", str(tmp_path),
                    str(Path(__file__).with_suffix(".c")), "-o", str(binary)], check=True)
    subprocess.run([binary], check=True, timeout=10)
