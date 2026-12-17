"""
Configuration through the library: mode, OLED brightness, device name and SD
log level, and the config dict that saves and restores them.

Every test puts the original value back, whatever else happens: the settings
live in flash and outlive the test run. The raw command forms are checked in
test_at_protocol.py.
"""

import statistics
import time

import pytest

from clip import ClipCommands, ClipDevice
from clip.exceptions import CommandError

from .at_reply import back_advertising, data, refused


class TestMode:
    async def test_both_modes_round_trip(self, device: ClipDevice, commands: ClipCommands):
        original = await commands.get_mode()
        assert original in ("normal", "enhanced")
        try:
            for mode in ("enhanced", "normal"):
                assert await commands.set_mode(mode) is True
                assert await commands.get_mode() == mode
                assert data(await device.send_command("AT+MODE?")) == {"mode": mode}
                assert (await commands.get_state()).mode == mode
        finally:
            await commands.set_mode(original)

    async def test_the_firmware_lowercases_the_argument(self, device: ClipDevice,
                                                        commands: ClipCommands):
        original = await commands.get_mode()
        other = "ENHANCED" if original == "normal" else "NORMAL"
        try:
            assert data(await device.send_command(f"AT+MODE={other}")) == \
                {"mode": other.lower()}
            assert await commands.get_mode() == other.lower()
        finally:
            await commands.set_mode(original)

    async def test_what_the_device_refuses(self, device: ClipDevice):
        for command, word in (("AT+MODE=", "Missing mode value"),
                              ("AT+MODE=stereo", "Mode must be normal or enhanced"),
                              ("AT+MODE=merge", "Mode must be normal or enhanced"),
                              ("AT+MODE=3", "Mode must be normal or enhanced")):
            refused(await device.send_command(command, timeout=20), word)

    async def test_the_library_refuses_what_the_device_refuses(self, device: ClipDevice,
                                                               commands: ClipCommands):
        """Sent anyway it would only be refused -- and stereo and merge are
        AT+START arguments, not modes."""
        for mode in ("stereo", "merge", "invalid_mode", ""):
            with pytest.raises(ValueError):
                await commands.set_mode(mode)


class TestBrightness:
    async def test_round_trip_over_the_range(self, device: ClipDevice,
                                             commands: ClipCommands):
        original = await commands.get_brightness()
        try:
            for level in (0, 1, 64, 255):
                assert await commands.set_brightness(level) is True
                assert await commands.get_brightness() == level
                assert data(await device.send_command("AT+BRIGHTNESS?")) == \
                    {"brightness": level}
        finally:
            await commands.set_brightness(original)
        assert await commands.get_brightness() == original

    async def test_it_is_the_only_thing_that_changes(self, device: ClipDevice,
                                                     commands: ClipCommands):
        """The setter shows the status bar for a moment; the device stays
        where it was."""
        await commands.ensure_idle()
        before = data(await device.send_command("AT+GSTAT"))
        original = await commands.get_brightness()
        try:
            assert data(await device.send_command("AT+BRIGHTNESS=7")) == {"brightness": 7}
            after = data(await device.send_command("AT+GSTAT"))
        finally:
            await commands.set_brightness(original)

        assert after["state"] == before["state"] == "IDLE"
        assert after["mode"] == before["mode"]
        assert after["recording"] is False

    async def test_what_the_device_refuses(self, device: ClipDevice):
        for command, word in (("AT+BRIGHTNESS=", "Missing brightness value"),
                              ("AT+BRIGHTNESS=abc", "Invalid brightness"),
                              ("AT+BRIGHTNESS=256", "Brightness must be 0-255"),
                              ("AT+BRIGHTNESS=-1", "Brightness must be 0-255")):
            refused(await device.send_command(command, timeout=20), word)


class TestName:
    async def test_set_read_restore(self, device: ClipDevice, commands: ClipCommands):
        original = await commands.get_user_name()
        try:
            assert await commands.set_device_name("Clip Test") is True
            assert await commands.get_user_name() == "Clip Test"
            assert data(await device.send_command("AT+NAME?")) == {"name": "Clip Test"}

            assert data(await device.send_command('AT+NAME="Clip Quoted"')) == \
                {"name": "Clip Quoted"}
            assert await commands.get_user_name() == "Clip Quoted"
        finally:
            if original:
                await commands.set_device_name(original)
            else:
                await device.send_command("AT+NAME=CLEAR", timeout=20)

        assert await commands.get_user_name() == original

    async def test_the_ble_name_does_not_follow(self, device: ClipDevice,
                                                 commands: ClipCommands):
        """AT+NAME is the name the user sees in the list; the BLE name and
        the Wi-Fi SSID come from the chip id."""
        identity = (await device.send_command("AT+DEVICE?"))["device"]
        original = await commands.get_user_name()
        try:
            await commands.set_device_name("Clip Another")
            assert (await device.send_command("AT+DEVICE?"))["device"] == identity
        finally:
            if original:
                await commands.set_device_name(original)
            else:
                await device.send_command("AT+NAME=CLEAR", timeout=20)

    async def test_what_the_device_refuses(self, device: ClipDevice):
        for command, word in (("AT+NAME=", "Missing name"),
                              ('AT+NAME=""', "Name cannot be empty"),
                              ("AT+NAME=bad\x01name", "Invalid characters")):
            refused(await device.send_command(command, timeout=20), word)

    async def test_the_library_passes_an_empty_name_to_the_device(
            self, device: ClipDevice, commands: ClipCommands):
        with pytest.raises(CommandError) as failure:
            await commands.set_device_name("")

        assert "Missing name" in str(failure.value)


class TestLogLevel:
    async def test_round_trip(self, device: ClipDevice, commands: ClipCommands):
        original = await commands.get_log_level()
        try:
            for level in ("info", "off"):
                assert await commands.set_log_level(level) is True
                assert await commands.get_log_level() == level
                assert data(await device.send_command("AT+LOG?")) == {"log": level}
        finally:
            if original != "debug":                        # not on a production image
                await commands.set_log_level(original)

    async def test_debug_depends_on_the_build(self, device: ClipDevice,
                                              commands: ClipCommands):
        """The debug image logs DBG to the card; production is compiled at
        INF and says so instead of accepting a level it cannot emit."""
        original = await commands.get_log_level()
        try:
            reply = await device.send_command("AT+LOG=debug", timeout=20)
            if reply.get("ok"):
                assert data(reply) == {"log": "debug"}
                assert await commands.get_log_level() == "debug"
            else:
                refused(reply, "Debug log not available in this build")
                assert await commands.get_log_level() == original
        finally:
            if original != "debug":
                await commands.set_log_level(original)

    async def test_what_the_device_refuses(self, device: ClipDevice):
        for command, word in (("AT+LOG=", "Missing log mode"),
                              ("AT+LOG=loud", "Log mode must be off, info or debug")):
            refused(await device.send_command(command, timeout=20), word)

    async def test_the_library_refuses_before_sending(self, device: ClipDevice,
                                                      commands: ClipCommands):
        with pytest.raises(ValueError):
            await commands.set_log_level("loud")
        assert await commands.get_log_level() in ("off", "info", "debug")


class TestConfigDict:
    async def test_it_holds_what_the_device_can_be_asked_for(self, device: ClipDevice,
                                                             commands: ClipCommands):
        config = await commands.get_config_dict()

        assert set(config) == {"mode", "brightness"}
        assert config["mode"] in ("normal", "enhanced")
        assert 0 <= config["brightness"] <= 255

    async def test_set_then_restore(self, device: ClipDevice, commands: ClipCommands):
        # The dict read back is mode and brightness only, so the name is
        # saved and checked apart (AT+NAME?; get_device_name() reads the
        # Bluetooth name, which does not follow AT+NAME).
        before = await commands.get_config_dict()
        name_before = data(await device.send_command("AT+NAME?"))["name"]
        try:
            await commands.set_config_dict({
                "mode": "enhanced" if before["mode"] == "normal" else "normal",
                "brightness": (before["brightness"] + 1) % 256,
                "name": "Clip Dict",
            })
            after = await commands.get_config_dict()
            assert after != before and after["brightness"] == (before["brightness"] + 1) % 256
            assert data(await device.send_command("AT+NAME?")) == {"name": "Clip Dict"}
        finally:
            await commands.set_config_dict(before)
            if name_before:
                await commands.set_device_name(name_before)
            else:
                # A factory-fresh device has an empty name, and AT+NAME=
                # refuses an empty value: AT+NAME=CLEAR puts it back.
                await device.send_command("AT+NAME=CLEAR", timeout=20)

        assert await commands.get_config_dict() == before
        assert data(await device.send_command("AT+NAME?")) == {"name": name_before}

    async def test_keys_from_older_saves_are_ignored(self, device: ClipDevice,
                                                     commands: ClipCommands):
        """A config saved by an older SDK still carries bitrate, complexity
        and auto_delete: nothing is sent for them."""
        before = await commands.get_config_dict()
        await commands.set_config_dict({"bitrate": 24000, "complexity": 1,
                                        "auto_delete": 3, "noise_suppress": 2})
        assert await commands.get_config_dict() == before

    async def test_a_bad_value_is_skipped_or_raised(self, device: ClipDevice,
                                                     commands: ClipCommands):
        before = await commands.get_config_dict()
        try:
            await commands.set_config_dict({"mode": "stereo", "brightness": 300})
            assert await commands.get_config_dict() == before          # ignored

            with pytest.raises(ValueError):
                await commands.set_config_dict({"brightness": 300}, ignore_errors=False)
        finally:
            await commands.set_config_dict(before)


class TestSaveLatency:
    async def test_a_setter_answers_before_its_write(self, device: ClipDevice):
        """A setter answers in a fraction of a second.

        Its write goes to the external flash after the reply, on the system
        workqueue. The reply used to wait for it: about a second, and the 5 s
        of a compaction about once in forty saves (3.5-4.8 s for every changed
        value while the settings file was compacted on each save). Twelve in a
        row, so that one of them may land on a compaction."""
        base = int(time.time())
        samples = []
        try:
            for n in range(12):
                sent = time.monotonic()
                data(await device.send_command(f"AT+TIME={base + n}", timeout=20))
                samples.append(time.monotonic() - sent)
        finally:
            # Leave the clock right: the next session id is built from it.
            await device.send_command(f"AT+TIME={int(time.time())}", timeout=20)

        slow = [s for s in samples if s >= 1.0]
        print(f"\nsetter round trips: median {statistics.median(samples):.2f} s, "
              f"max {max(samples):.2f} s, {len(slow)} of 1.0 s or more")
        # Measured: 0.11-0.22 s, with one in twelve at 1.3 s (bench). Before
        # the reply went first every one took about a second.
        assert statistics.median(samples) < 0.8, samples
        assert len(slow) <= 2, samples


class TestPersisted:
    async def test_a_setting_set_right_before_a_reboot_survives(
            self, device: ClipDevice, commands: ClipCommands):
        """A setter answers before its write. A reboot that follows at once
        waits for that write; it must not take the value with it."""
        original = await commands.get_user_name()
        try:
            name = "Clip Flush"
            assert await commands.set_device_name(name) is True

            started = time.monotonic()
            try:
                await device.send_command("AT+REBOOT", timeout=5)
            except Exception:  # noqa: BLE001
                pass            # the link goes down while the reply is on its way
            assert await back_advertising(device.address, started) is not None, \
                "the device did not advertise again"
            await device.disconnect()
            await device.connect()
            assert await commands.get_user_name() == name
        finally:
            try:
                if not device.is_connected:
                    await device.connect()
                if original:
                    await commands.set_device_name(original)
                else:
                    await device.send_command("AT+NAME=CLEAR", timeout=20)
                await commands.ensure_idle()
            except Exception:  # noqa: BLE001
                pass

        assert await commands.get_user_name() == original
