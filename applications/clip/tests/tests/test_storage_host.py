"""Exercise the firmware's C storage routines with deterministic host I/O."""
import re
import shutil
import subprocess
from pathlib import Path

import pytest


@pytest.mark.unit
def test_storage_faults_and_paging(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    src = (Path(__file__).parents[2] / "src/storage.c").read_text()
    src += (Path(__file__).parents[2] / "src/transfer.c").read_text()
    start = src.index("struct opus_frame_scan {")
    header = (Path(__file__).parents[2] / "include/audio.h").read_text()
    limit = re.search(r"^#define AUDIO_MAX_PACKET_SIZE\s+\d+", header, re.M)
    routines = [limit.group(), src[start:src.index("};", start) + 2]]
    for name in ("scan_opus_chunk", "opus_frames_complete",
                 "storage_is_full", "recording_space_status", "flush_write_buffer",
                 "storage_write_frame", "storage_close_file", "metadata_recording",
                 "add_session_id", "storage_list_id_page", "session_reclaimable",
                 "note_completed_file", "update_sync_count", "transfer_read_valid"):
        match = re.search(
            rf"^(?:static )?(?:bool|void|int) {name}\([^;{{}}]*\)\s*\n{{.*?^}}",
            src, re.M | re.S,
        )
        assert match, name
        routines.append(match.group())
    at = (Path(__file__).parents[2] / "src/at_commands.c").read_text()
    start = at.index("static char list_ids[")
    routines.append(at[start:at.index("static int parse_pagination(", start)])
    (tmp_path / "storage.inc").write_text("\n".join(routines))
    binary = tmp_path / "test"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Werror", "-I", str(tmp_path),
                    str(Path(__file__).with_suffix(".c")), "-o", str(binary)], check=True)
    subprocess.run([binary], check=True, timeout=10)


@pytest.mark.unit
def test_recording_prefix_order_and_errors(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    src = (Path(__file__).parents[2] / "src/audio.c").read_text()
    start = src.index("static int capture_prefix(void)\n{")
    end = src.index("\n}", start) + 2
    (tmp_path / "prefix.inc").write_text(src[start:end])
    binary = tmp_path / "prefix"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Werror", "-I", str(tmp_path),
                    str(Path(__file__).with_name("recording_prefix.c")), "-o", str(binary)],
                   check=True)
    subprocess.run([binary], check=True, timeout=5)


@pytest.mark.unit
def test_sd_mount_retry_policy(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    src = (Path(__file__).parents[2] / "src/storage.c").read_text()
    offsets = src.index("static const uint16_t sd_settle_ms")
    start = src.index("static int mount_card(bool boot, bool refresh)\n{")
    end = src.index("\n}", start) + 2
    routines = []
    for name in ("storage_recovery_pending", "storage_note_sd_result", "storage_idle_poweroff"):
        match = re.search(
            rf"^(?:static )?(?:bool|void|int) {name}\([^;{{}}]*\)\s*\n{{.*?^}}",
            src, re.M | re.S,
        )
        assert match, name
        routines.append(match.group())
    (tmp_path / "mount.inc").write_text(
        "\n".join(routines) + "\n" + src[offsets:src.index("static int mount_card", offsets)] + src[start:end])
    binary = tmp_path / "mount"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Werror", "-I", str(tmp_path),
                    str(Path(__file__).with_name("mount_retry.c")), "-o", str(binary)],
                   check=True)
    subprocess.run([binary], check=True, timeout=5)


@pytest.mark.unit
def test_segment_rollover(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    src = (Path(__file__).parents[2] / "src/audio.c").read_text()
    start = src.index("static int persist_packet(")
    (tmp_path / "rollover.inc").write_text(src[start:src.index("\n}", start) + 2])
    binary = tmp_path / "rollover"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Werror", "-I", str(tmp_path),
                    str(Path(__file__).with_name("rollover.c")), "-o", str(binary)], check=True)
    subprocess.run([binary], check=True, timeout=5)


@pytest.mark.unit
def test_sd_packet_writer(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    src = (Path(__file__).parents[2] / "src/audio.c").read_text()
    start = src.index("static struct ring_buf sd_packets;")
    end = src.index("/* Internal stop function */", start)
    (tmp_path / "writer.inc").write_text(src[start:end])
    binary = tmp_path / "writer"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Werror", "-pthread", "-I", str(tmp_path),
                    str(Path(__file__).with_name("packet_writer.c")), "-o", str(binary)],
                   check=True)
    subprocess.run([binary], check=True, timeout=5)
