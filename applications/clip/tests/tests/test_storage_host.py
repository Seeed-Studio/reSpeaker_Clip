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
    header = (Path(__file__).parents[2] / "include/audio.h").read_text()
    limit = re.search(r"^#define AUDIO_MAX_PACKET_SIZE\s+\d+", header, re.M)
    scan = (Path(__file__).parents[2] / "include/opus_frame_scan.h").read_text()
    cadence = [re.search(rf"^#define {name}\s+.+$", source, re.M).group()
               for name, source in (("AUDIO_FRAME_MS", header),
                                    ("RECORDING_SYNC_FRAMES", src),
                                    ("RECORDING_SPACE_FRAMES", src))]
    routines = [*cadence, limit.group(), scan[scan.index("struct opus_frame_scan {"):]]
    for name in ("storage_is_full", "recording_space_status", "flush_write_buffer",
                 "storage_write_frame", "storage_close_file", "metadata_recording",
                 "storage_get_session_info", "add_session_id", "storage_list_id_page", "session_reclaimable",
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


@pytest.mark.unit
def test_fat32_work_buffer(tmp_path):
    """Use the NCS FatFs implementation with only an in-memory disk."""
    import os

    cc = shutil.which("cc")
    base = os.environ.get("ZEPHYR_BASE")
    if not cc or not base:
        pytest.skip("requires a host C compiler and ZEPHYR_BASE")
    fat = Path(base).parent / "modules/fs/fatfs"
    if not (fat / "ff.c").is_file():
        pytest.skip("FatFs module unavailable")
    src = (Path(__file__).parents[2] / "src/storage.c").read_text()
    start = src.index("static int format_fat32(void)")
    (tmp_path / "format.inc").write_text(src[start:src.index("\n}", start) + 2])
    for name in ("ff.h", "diskio.h", "ffconf.h"):
        shutil.copyfile(fat / "include" / name, tmp_path / name)
    shutil.copyfile(fat / "ff.c", tmp_path / "ff.c")
    with (tmp_path / "ffconf.h").open("a") as conf:
        for key, value in (("FF_USE_MKFS", 1), ("FF_FS_NORTC", 1),
                           ("FF_STR_VOLUME_ID", 1), ("FF_VOLUME_STRS", '"SD"')):
            conf.write(f"\n#undef {key}\n#define {key} {value}\n")
    binary = tmp_path / "fat32"
    subprocess.run([cc, "-std=gnu11", "-DFS_FATFS_WINDOW_ALIGNMENT=4", "-I", str(tmp_path),
                    str(Path(__file__).with_name("format_ramdisk.c")), str(tmp_path / "ff.c"),
                    "-o", str(binary)], check=True)
    subprocess.run([binary], check=True, timeout=10)


@pytest.mark.unit
def test_recording_metadata_errors(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    src = (Path(__file__).parents[2] / "src/storage.c").read_text()
    routines = []
    for name in ("storage_note_sd_result", "write_metadata_and_close",
                 "create_marks_file", "create_session_json"):
        match = re.search(rf"^static (?:int|void) {name}\([^;{{}}]*\)\s*\n{{.*?^}}",
                          src, re.M | re.S)
        assert match, name
        routines.append(match.group())
    (tmp_path / "metadata.inc").write_text("\n".join(routines))
    binary = tmp_path / "metadata"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Werror", "-I", str(tmp_path),
                    str(Path(__file__).with_name("metadata_errors.c")), "-o", str(binary)],
                   check=True)
    subprocess.run([binary], check=True, timeout=5)


@pytest.mark.unit
def test_interrupted_recording_duration(tmp_path):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("host C compiler required")
    app = Path(__file__).parents[2]
    src = (app / "src/storage.c").read_text()
    scan = (app / "include/opus_frame_scan.h").read_text()
    audio = (app / "include/audio.h").read_text()
    constants = re.findall(r"^#define AUDIO_(?:MAX_PACKET_SIZE|FRAME_MS)\s+\d+", audio, re.M)
    (tmp_path / "duration.inc").write_text(
        "\n".join(constants) + "\n" + scan[scan.index("struct opus_frame_scan {"):] +
        src[src.index("#define RECOVERY_SCAN_BYTES"):src.index("int storage_get_session_info(")]
    )
    binary = tmp_path / "duration"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Werror", "-I", str(tmp_path),
                    str(Path(__file__).with_name("duration_host.c")), "-o", str(binary)],
                   check=True)
    subprocess.run([binary], check=True, timeout=5)
