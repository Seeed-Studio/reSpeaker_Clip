"""Replay file replies inside sendto, before the transfer thread can wait."""
import re
import shutil
import subprocess
from pathlib import Path

import pytest


@pytest.mark.unit
def test_udp_file_ack_window(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    source = (Path(__file__).parents[2] / "src/transport_udp.c").read_text()
    routines = []
    for name in ("arm_file_ack", "wait_for_file_ack", "transport_udp_notify_file_ack",
                 "udp_send_file_end_impl"):
        match = re.search(
            rf"^(?:static )?(?:void|int) {name}\([^;{{}}]*\)\s*\n{{.*?^}}",
            source, re.M | re.S,
        )
        assert match, name
        routines.append(match.group())
    (tmp_path / "ack.inc").write_text("\n".join(routines))
    binary = tmp_path / "ack"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Werror", "-I", str(tmp_path),
                    str(Path(__file__).with_suffix(".c")), "-o", str(binary)], check=True)
    subprocess.run([binary], check=True, timeout=5)
