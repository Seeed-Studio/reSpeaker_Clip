"""
Identity, status, time, battery and pairing: what the library's getters read
from AT+VERSION, AT+DEVICE?, AT+SN?, AT+GSTAT, AT+TIME?, AT+BATT? and
AT+PAIR?, and what the library does with a refusal.

The raw reply of every command is checked in test_at_protocol.py; this module
checks that the getters hand those replies on.
"""

import asyncio
import re
import time
from datetime import datetime, timezone
from pathlib import Path

import pytest

from clip import ClipCommands, ClipDevice
from clip.exceptions import CommandError

from .at_reply import ISO_RE, MAC_RE, data, refused

VERSION_FILE = Path(__file__).resolve().parents[2] / "VERSION"


def expected_version():
    """What applications/clip/VERSION says, when that file is next to the
    test tree (a bench copy carries only the sources the tests read)."""
    if not VERSION_FILE.exists():
        return None
    fields = dict(re.findall(
        r"(VERSION_MAJOR|VERSION_MINOR|PATCHLEVEL|VERSION_TWEAK)\s*=\s*(\d+)",
        VERSION_FILE.read_text()))
    version = ".".join(fields.get(key, "0")
                       for key in ("VERSION_MAJOR", "VERSION_MINOR", "PATCHLEVEL"))
    if fields.get("VERSION_TWEAK", "0") != "0":
        version += "." + fields["VERSION_TWEAK"]
    return version


def top_level(reply: dict) -> dict:
    """VERSION and DEVICE put their fields beside ``ok``, with no data object."""
    assert isinstance(reply, dict) and reply.get("ok") is True, reply
    return reply


def utc(text: str) -> datetime:
    return datetime.strptime(text, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=timezone.utc)


class TestVersionAndIdentity:
    async def test_firmware_version(self, device: ClipDevice, commands: ClipCommands):
        reply = top_level(await device.send_command("AT+VERSION", timeout=20))
        version = await commands.get_version()

        assert set(reply) == {"ok", "firmware"}
        assert re.fullmatch(r"\d+\.\d+\.\d+(\.\d+)?", reply["firmware"])
        assert version.firmware == reply["firmware"]
        if expected_version():
            assert version.firmware == expected_version()

    async def test_name_and_ids_agree(self, device: ClipDevice, commands: ClipCommands):
        """The BLE name is "Clip " + the last four digits of the device id:
        that is what the user matches on the app's scan list."""
        identity = top_level(await device.send_command("AT+DEVICE?", timeout=20))
        serial = data(await device.send_command("AT+SN?", timeout=20))

        assert set(identity) == {"ok", "device", "dev", "sn"}
        assert re.fullmatch(r"[0-9a-f]{16}", identity["dev"])
        assert identity["device"] == "Clip " + identity["dev"][-4:].upper()
        assert identity["sn"] == serial["sn"]
        assert serial["sn"] is None or re.fullmatch(r"[A-Za-z0-9._-]{1,32}", serial["sn"])
        assert MAC_RE.match(serial["mac"])
        assert serial["mac"].upper() == device.address.upper()

        assert await commands.get_device_name() == identity["device"]


class TestState:
    async def test_idle(self, device: ClipDevice, commands: ClipCommands):
        await commands.ensure_idle()
        reply = data(await device.send_command("AT+GSTAT", timeout=20))
        state = await commands.get_state()

        assert set(reply) == {"state", "recording", "session", "duration", "battery",
                              "charging", "temp", "voltage", "mode", "bitrate",
                              "free_space", "device"}
        assert reply["state"] == "IDLE" and reply["recording"] is False
        assert reply["session"] is None and reply["duration"] == 0
        assert 0 <= reply["battery"] <= 100 and isinstance(reply["charging"], bool)
        assert 0 < reply["temp"] < 80 and 3000 < reply["voltage"] < 4500
        assert reply["mode"] in ("normal", "enhanced")
        assert reply["bitrate"] > 0 and reply["bitrate"] % 1000 == 0
        assert reply["free_space"] > 0

        assert state.state == "IDLE" and state.recording is False
        assert state.session_id is None and state.duration == 0
        assert state.battery == reply["battery"] and state.charging == reply["charging"]
        assert state.mode == reply["mode"] and state.bitrate == reply["bitrate"]

    async def test_recording_then_stopped(self, device: ClipDevice, commands: ClipCommands):
        session_id = await commands.start_recording("normal")
        try:
            assert await commands.wait_for_recording_to_start(8)
            for _ in range(30):
                state = await commands.get_state()
                if (state.duration or 0) >= 1:
                    break
                await asyncio.sleep(0.25)

            assert state.state == "RECORDING" and state.recording is True
            assert state.session_id == session_id
            assert 1 <= state.duration <= 10
        finally:
            await commands.stop_recording()
            assert await commands.wait_for_recording_to_stop(10)

        # The session id outlives its recording (AT+DOWNLOAD needs it), but
        # GSTAT must not make it look as if it were still running.
        after = await commands.get_state()
        assert after.state == "IDLE" and after.recording is False
        assert after.session_id is None and after.duration == 0
        await commands.delete_session(session_id)

    async def test_mode_follows_at_mode(self, device: ClipDevice, commands: ClipCommands):
        original = await commands.get_mode()
        try:
            for mode in ("enhanced", "normal"):
                assert await commands.set_mode(mode) is True
                state = await commands.get_state()
                assert state.mode == mode
                assert data(await device.send_command("AT+MODE?")) == {"mode": mode}
        finally:
            await commands.set_mode(original)


class TestBattery:
    async def test_reply(self, device: ClipDevice, commands: ClipCommands):
        reply = data(await device.send_command("AT+BATT?", timeout=20))
        status = await commands.get_battery_status()

        assert set(reply) == {"battery", "soc_raw", "charging", "voltage", "temp", "vbus",
                              "chg_status", "chg_error", "err_boot", "trickle", "cc", "cv",
                              "complete", "thermal_off", "i2c_fail"}
        assert 0 <= reply["battery"] <= 100 and 0 <= reply["soc_raw"] <= 100
        assert 3000 < reply["voltage"] < 4500
        for key in ("charging", "vbus", "trickle", "cc", "cv", "complete", "thermal_off"):
            assert isinstance(reply[key], bool), key
        assert isinstance(reply["i2c_fail"], int)

        assert status.percent == reply["battery"] and status.charging == reply["charging"]
        assert status.voltage_mv == reply["voltage"]
        assert status.voltage == reply["voltage"] / 1000
        assert status.temp_c == reply["temp"]

    async def test_charging_needs_vbus(self, device: ClipDevice):
        reply = data(await device.send_command("AT+BATT?", timeout=20))

        if not reply["vbus"]:
            assert reply["charging"] is False


class TestTime:
    async def test_the_clock_is_set_and_keeps_running(self, device: ClipDevice,
                                                      commands: ClipCommands):
        """connect() synced the clock (AT+TIME); it advances with uptime."""
        first = await commands.get_time()
        assert ISO_RE.match(first["time"]) and first["restored"] is False
        assert first["uptime"] >= 0

        await asyncio.sleep(2.2)
        second = await commands.get_time()

        assert second["uptime"] - first["uptime"] >= 2
        assert (utc(second["time"]) - utc(first["time"])).total_seconds() >= 2

    async def test_set_then_read_back(self, device: ClipDevice, commands: ClipCommands):
        """``AT+TIME=<ts>`` answers with the number it took; ``AT+TIME?`` then
        reads <ts> plus whatever has elapsed since. The clock starts when the
        command arrives, not when it is answered: a setter that saves a
        changed setting takes ~3.5 s on this board (the write to the settings
        file), so the read-back is compared with the time the test saw."""
        try:
            assert data(await device.send_command("AT+TIME=1900000000", timeout=20)) == \
                {"time": 1900000000}
            # Written again: the same value is already stored, so this one
            # only answers.
            sent = time.monotonic()
            assert data(await device.send_command("AT+TIME=1900000000", timeout=20)) == \
                {"time": 1900000000}
            read = data(await device.send_command("AT+TIME?", timeout=20))
            elapsed = time.monotonic() - sent
            assert read["restored"] is False
            offset = utc(read["time"]).timestamp() - 1900000000
            assert 0 <= offset <= elapsed + 1, f"{offset:.0f} s after a {elapsed:.1f} s round trip"

            now = int(time.time())
            sent = time.monotonic()
            assert await commands.set_time(now) is True
            read = await commands.get_time()
            elapsed = time.monotonic() - sent
            offset = utc(read["time"]).timestamp() - now
            assert -1 <= offset <= elapsed + 1, f"{offset:.0f} s after a {elapsed:.1f} s round trip"
        finally:
            # Leave the clock right: the next session id is built from it.
            await commands.set_time(int(time.time()))

    async def test_bad_arguments(self, device: ClipDevice):
        for command, word in (("AT+TIME=", "Missing timestamp"),
                              ("AT+TIME=abc", "Invalid timestamp"),
                              ("AT+TIME=1x", "Invalid timestamp")):
            refused(await device.send_command(command, timeout=20), word)


class TestPairingStatus:
    async def test_paired_with_the_host(self, device: ClipDevice, commands: ClipCommands):
        """A command just arrived over this BLE link, so it is bonded."""
        reply = data(await device.send_command("AT+PAIR?", timeout=20))
        status = await commands.get_pairing_status()

        assert reply["value"] == "paired" and MAC_RE.match(reply["addr"])
        assert status == {"status": "paired", "paired": True, "address": reply["addr"]}

    async def test_anything_but_reset_is_refused(self, device: ClipDevice):
        """AT+PAIR=reset clears the bonds and the card: never sent here."""
        for command in ("AT+PAIR=", "AT+PAIR=on", "AT+PAIR=off", "AT+PAIR=Reset"):
            refused(await device.send_command(command, timeout=20), "Use AT+PAIR=reset")


class TestLibraryErrors:
    """What the library does with a refusal, and what it refuses to send."""

    async def test_a_refusal_is_a_command_error(self, device: ClipDevice,
                                                commands: ClipCommands):
        with pytest.raises(CommandError) as failure:
            await commands.set_device_name("")              # AT+NAME= : "Missing name"

        assert "Missing name" in str(failure.value)

    async def test_out_of_range_arguments_are_not_sent(self, device: ClipDevice,
                                                       commands: ClipCommands):
        brightness = await commands.get_brightness()
        mode = await commands.get_mode()
        try:
            for value in (256, -1):
                with pytest.raises(ValueError):
                    await commands.set_brightness(value)
            with pytest.raises(ValueError):
                await commands.set_mode("stereo")
        finally:
            assert await commands.get_brightness() == brightness
            assert await commands.get_mode() == mode
