"""
USB mass storage (AT+USB=on): the card as a drive on the host, and the card
back afterwards.

The rest of the suite checks the command and what it refuses. These tests
check what the host actually sees: the Clip enumerates with Seeed VID
0x2886 PID 0x0069 as a CDC serial port and a mass-storage drive ("Seeed
Clip SD" with its FAT partition), and after AT+USB=off the drive leaves the
host, the device mounts its card again, and a new recording works. When the
user has read/write permission on the CDC port, an AT command is also sent
over USB CDC as the third transport.

They run when CLIP_TEST_USB_MSC=1 is set and the Clip sits on its charging
base, connected to the computer that runs pytest with a USB data cable.
No mounting is done by the host (the suite needs no root): the drive and
its partition are checked through sysfs, and the recorded session is read
back over BLE after AT+USB=off so the test cannot corrupt a mounted volume.
"""

import asyncio
import os
import subprocess
import time
from pathlib import Path

import pytest

from clip import ClipCommands, ClipDevice

from .at_reply import data

USB_MSC_TESTS = os.getenv("CLIP_TEST_USB_MSC", "").lower() in ("1", "true", "yes")
SEEED_VID = "2886"
SEEED_PID_APP = "0069"
SEEED_VID_PID_APP = f"{SEEED_VID}:{SEEED_PID_APP}"
SEEED_VID_PID_BOOTLOADER = f"{SEEED_VID}:8069"
ENUMERATE_S = 10.0


def _run(cmd: list[str], timeout: float = 10.0) -> str:
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout).stdout
    except (FileNotFoundError, subprocess.TimeoutExpired):
        return ""


def _usb_ancestor_vid_pid(sysfs_path: Path) -> str | None:
    """Return 'vid:pid' of the nearest USB device ancestor (works behind hubs)."""
    for parent in (sysfs_path, *sysfs_path.parents):
        vid_f = parent / "idVendor"
        pid_f = parent / "idProduct"
        if vid_f.is_file() and pid_f.is_file():
            try:
                return f"{vid_f.read_text().strip()}:{pid_f.read_text().strip()}"
            except OSError:
                return None
    return None


def lsusb_clip() -> list[str]:
    """lsusb lines for every Seeed Clip USB device currently enumerated."""
    out = _run(["lsusb"])
    return [line for line in out.splitlines()
            if SEEED_VID_PID_APP in line or SEEED_VID_PID_BOOTLOADER in line]


def sysfs_scsi_disks() -> list[str]:
    """SCSI disk names (sda, sdb, ...) whose USB device is the Clip (2886:0069)."""
    disks = []
    scsi_root = Path("/sys/class/scsi_disk")
    if not scsi_root.exists():
        return disks
    for host in scsi_root.glob("*"):
        dev = (host / "device").resolve()
        if not dev.exists():
            continue
        if _usb_ancestor_vid_pid(dev) == SEEED_VID_PID_APP:
            for block in dev.glob("block/sd*"):
                disks.append(block.name)
    return sorted(set(disks))


def sysfs_usb_cdc_ports() -> list[str]:
    """ttyACM names whose USB device is the Clip (2886:0069)."""
    ports = []
    tty_root = Path("/sys/class/tty")
    if not tty_root.exists():
        return ports
    for tty in tty_root.glob("ttyACM*"):
        link = tty.resolve()
        if _usb_ancestor_vid_pid(link) == SEEED_VID_PID_APP:
            ports.append(tty.name)
    return sorted(ports)


def wait_for(pred, timeout: float, what: str):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        last = pred()
        if last:
            return last
        time.sleep(0.5)
    raise AssertionError(f"{what} did not appear within {timeout:.0f} s (last={last})")


def wait_for_none(pred, timeout: float, what: str):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if not pred():
            return
        time.sleep(0.5)
    raise AssertionError(f"{what} still present after {timeout:.0f} s")


@pytest.mark.slow
class TestUsbMassStorage:
    async def _require(self, device: ClipDevice):
        if not USB_MSC_TESTS:
            pytest.skip("set CLIP_TEST_USB_MSC=1 to run the USB mass-storage tests")
        if not Path("/sys/class/tty").exists():
            pytest.skip("needs a Linux host with sysfs")
        vbus = data(await device.send_command("AT+BATT?"))["vbus"]
        if not vbus:
            pytest.skip("the Clip is not on USB power: seat it on the charging base")

    async def _record_session(self, commands: ClipCommands) -> str:
        await commands.ensure_idle()
        session_id = await commands.start_recording("normal")
        assert await commands.wait_for_recording_to_start(8)
        await asyncio.sleep(2)
        await commands.stop_recording()
        assert await commands.wait_for_recording_to_stop(10)
        return session_id

    async def test_the_card_is_a_drive_on_the_host_and_comes_back(
            self, device: ClipDevice, commands: ClipCommands):
        await self._require(device)
        await commands.ensure_idle()
        await device.send_command("AT+USB=off", timeout=15)
        session_id = await self._record_session(commands)
        before = await commands.get_session_info(session_id)
        assert before.files >= 1 and before.size > 0, before

        assert data(await device.send_command("AT+USB=on", timeout=30)) == {"status": "on"}
        try:
            wait_for(lambda: SEEED_VID_PID_APP in "".join(lsusb_clip()),
                     ENUMERATE_S, "the Clip's USB device (2886:0069)")
            disks = wait_for(sysfs_scsi_disks, ENUMERATE_S + 10, "the mass-storage disk")
            acms = wait_for(sysfs_usb_cdc_ports, ENUMERATE_S, "the CDC ACM console port")

            disk_sys = Path(f"/sys/block/{disks[0]}")
            vendor = (disk_sys / "device/vendor").read_text().strip()
            model = (disk_sys / "device/model").read_text().strip()
            sectors = int((disk_sys / "size").read_text().strip())
            parts = sorted(p.name for p in disk_sys.glob(f"{disks[0]}[0-9]*"))
            print(f"\n[USB MSC] host sees disk={disks[0]} ({vendor} {model}, "
                  f"{sectors * 512 // (1024 * 1024)} MB, parts={parts}) cdc={acms}")
            assert vendor == "Seeed", vendor
            assert "Clip SD" in model, model
            assert sectors > 0, sectors

            body = data(await device.send_command("AT+GSTAT"))
            assert body["state"] == "IDLE", body
            refusal = await device.send_command("AT+START=normal")
            assert not refusal.get("ok"), refusal
            assert "USB MSC active" in refusal.get("msg", ""), refusal

            port = f"/dev/{acms[0]}"
            if os.access(port, os.R_OK | os.W_OK):
                import serial  # noqa: PLC0415

                with serial.Serial(port, 115200, timeout=5) as ser:
                    ser.reset_input_buffer()
                    ser.write(b"AT+GSTAT\n")
                    ser.flush()
                    line = wait_for(lambda: (ser.readline().decode(errors="replace").strip()
                                             or None), 5.0, "an answer over USB CDC")
                    assert '"ok":true' in line and '"device"' in line, line
            else:
                print(f"[USB MSC] skipping CDC AT write check ({port} needs dialout/root)")
        finally:
            assert data(await device.send_command("AT+USB=off", timeout=30)) == {"status": "off"}

        wait_for_none(sysfs_scsi_disks, ENUMERATE_S, "the mass-storage disk")

        await commands.ensure_idle()
        listed = await commands.list_sessions(page=1, per_page=10)
        assert any(s.id == session_id for s in listed), [s.id for s in listed]
        after = await commands.get_session_info(session_id)
        assert after.files == before.files and after.size == before.size, (before, after)
        again = await self._record_session(commands)
        await commands.delete_session(again)
        await commands.delete_session(session_id)

    async def test_usb_mode_turns_off_cleanly_without_the_host_mounting(
            self, device: ClipDevice, commands: ClipCommands):
        """Five rapid on/off cycles right as the host probes the disk:
        no fault/reboot, and the card comes back every time."""
        await self._require(device)
        await commands.ensure_idle()
        for i in range(5):
            assert data(await device.send_command("AT+USB=on", timeout=30)) == {"status": "on"}
            wait_for(sysfs_scsi_disks, ENUMERATE_S, f"cycle {i + 1} mass-storage disk")
            assert data(await device.send_command("AT+USB=off", timeout=30)) == {"status": "off"}
            wait_for_none(sysfs_scsi_disks, ENUMERATE_S, f"cycle {i + 1} disk removal")
            state = await commands.get_state()
            assert state.state == "IDLE", (i, state)
            sessions = await commands.list_sessions(page=1, per_page=5)
            print(f"\n[USB MSC] cycle {i + 1}: {len(sessions)} sessions listed after off")
        diag = data(await device.send_command("AT+WSTA=diag", timeout=15))
        assert diag.get("fault", "") == "", diag
