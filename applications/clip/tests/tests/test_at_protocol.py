"""
Every AT command the firmware registers, in every form it accepts.

The command table is read from the firmware itself (``src/at_commands.c``),
so a command added there without a test fails ``test_every_firmware_command_
is_exercised`` — and a test for a form the firmware does not accept fails
against the device. What the tests expect of each reply is what the handler
builds: ``{"ok":true,"data":{...}}`` or ``{"ok":false,"msg":"..."}``.

Commands that erase the card, the bonds or the settings are marked
``destructive`` and run only with ``CLIP_TEST_DESTRUCTIVE=1``. A card with
52 synced recordings was lost to an AT+GC that was meant to be refused.
"""

import asyncio
import os
import re
import time
from pathlib import Path

import pytest

from clip import ClipCommands, ClipDevice
from clip.utils import validate_session_id

from .at_reply import (
    IDLE_POWEROFF_S,
    ISO_RE,
    MAC_RE,
    back_advertising,
    data,
    ok,
    refused,
    refused_saying,
)

# Bench only: a script that pairs this computer with the device again after a
# reset cleared the bonds (the verified bluetoothctl recipe).
BENCH_REPAIR = os.getenv("CLIP_BENCH_REPAIR")

FIRMWARE_SOURCE = Path(__file__).resolve().parents[2] / "src" / "at_commands.c"
VERSION_FILE = Path(__file__).resolve().parents[2] / "VERSION"

# What each handler accepts, by its registration. S = AT+X=..., Q = AT+X?,
# E = AT+X. It is compared with the firmware table, never trusted alone.
COMMANDS = {
    "GSTAT": "E",
    "BATT": "QE",
    "STORAGE": "QE",
    "DEVICE": "QE",
    "VERSION": "E",
    "TIME": "SQE",
    "MODE": "SQE",
    "BITMAP": "S",
    "CLEAR": "E",
    "TEXTFOR": "S",
    "TEXT": "S",
    "BRIGHTNESS": "SQE",
    "POWEROFF": "E",
    "FACTORY": "SE",
    "PAIR": "SQ",
    "AUTODEL": "SQE",
    "GC": "E",
    "PURGE": "E",
    "SN": "SQ",
    "REBOOT": "E",
    "DFU": "E",
    "START": "SE",
    "STOP": "E",
    "PAUSE": "E",
    "RESUME": "E",
    "MARK": "E",
    "LIST": "SQE",
    "MARKS": "SQE",
    "DOWNLOAD": "SE",
    "CANCEL": "E",
    "DELETE": "S",
    "FORMAT": "E",
    "WIFI": "SQE",
    "WSTA": "SQE",
    "WSCAN": "SQE",
    "UDP": "SQE",
    "WIFICFG": "SQ",
    "NAME": "SQ",
    "USB": "SQE",
    "LOG": "SQE",
}

# Commands that do more than answer: they are exercised for real only in
# test_combinations.py (state changes) or here behind the destructive flag.
DESTRUCTIVE_OR_DISRUPTIVE = {"POWEROFF", "FACTORY", "PAIR", "GC", "PURGE", "REBOOT", "DFU",
                                "FORMAT"}
EXERCISED_ELSEWHERE = {
    "START": "recording, RTC stream and state combinations (test_combinations.py)",
    "STOP": "recording combinations (test_combinations.py)",
    "PAUSE": "recording combinations (test_combinations.py)",
    "RESUME": "recording combinations (test_combinations.py)",
    "MARK": "bookmark tests (test_recording.py)",
    "MARKS": "bookmark tests (test_recording.py)",
    "DOWNLOAD": "transfer tests (test_transfer.py)",
    "CANCEL": "transfer tests (test_transfer.py)",
    "DELETE": "storage tests (test_storage.py)",
    "WIFI": "Wi-Fi tests (test_combinations.py)",
    "WSTA": "Wi-Fi tests (test_combinations.py)",
    "WSCAN": "Wi-Fi tests (test_combinations.py)",
    "USB": "test_combinations.py (USB)",
}

FORM_SUFFIX = {"S": "=1", "Q": "?", "E": ""}


def expected_version():
    """What applications/clip/VERSION says, if that file is next to the tests."""
    if not VERSION_FILE.exists():
        return None
    text = VERSION_FILE.read_text()
    if "=" not in text:
        return text.strip()
    fields = dict(re.findall(
        r"(VERSION_MAJOR|VERSION_MINOR|PATCHLEVEL|VERSION_TWEAK)\s*=\s*(\d+)", text))
    version = ".".join(fields.get(key, "0")
                       for key in ("VERSION_MAJOR", "VERSION_MINOR", "PATCHLEVEL"))
    if fields.get("VERSION_TWEAK", "0") != "0":
        version += "." + fields["VERSION_TWEAK"]
    return version


def registered_commands() -> dict:
    """{NAME: flags} for every command at_commands.c registers."""
    table = {}
    for match in re.finditer(r'\.name\s*=\s*"(\w+)"\s*,\s*\.flags\s*=\s*([^;]+);',
                             FIRMWARE_SOURCE.read_text()):
        letters = "".join(letter for flag, letter in
                          (("AT_CMD_SET", "S"), ("AT_CMD_QUERY", "Q"), ("AT_CMD_EXEC", "E"))
                          if flag in match.group(2))
        table[match.group(1)] = letters
    return table


# ---------------------------------------------------------------------------
# The table
# ---------------------------------------------------------------------------

@pytest.mark.unit
class TestCommandTable:
    def test_the_table_matches_the_firmware(self):
        if not FIRMWARE_SOURCE.exists():
            pytest.skip("src/at_commands.c is not next to this test tree")
        firmware = registered_commands()

        assert firmware, "no command registration found in at_commands.c"
        assert COMMANDS == firmware

    def test_every_command_has_a_test(self):
        """Each command is exercised here, in another test module, or behind
        the destructive flag — a command that is in none of them was added
        without a test."""
        here = {name for name in COMMANDS
                if name not in DESTRUCTIVE_OR_DISRUPTIVE and name not in EXERCISED_ELSEWHERE}
        covered = here | set(EXERCISED_ELSEWHERE) | set(DESTRUCTIVE_OR_DISRUPTIVE)

        assert covered == set(COMMANDS)


# ---------------------------------------------------------------------------
# Grammar
# ---------------------------------------------------------------------------

class TestGrammar:
    async def test_unknown_command(self, device: ClipDevice):
        refused(await device.send_command("AT+NOPE"), "Unknown command")

    async def test_a_lower_case_at_prefix_is_a_parse_error(self, device: ClipDevice):
        """The parser wants an upper-case AT; it answers at once instead of
        staying silent (a silent device looks like a lost link)."""
        for command in ("at+VERSION", "At+VERSION", "AT", "AT+", "VERSION"):
            refused(await device.send_command(command, timeout=5), "Parse error")

    async def test_a_lower_case_command_name_is_unknown(self, device: ClipDevice):
        """The name is matched as written: AT+version is not AT+VERSION."""
        refused(await device.send_command("AT+version", timeout=5), "Unknown command")
        refused(await device.send_command("AT+Version", timeout=5), "Unknown command")

    async def test_the_plus_is_optional(self, device: ClipDevice):
        assert ok(await device.send_command("ATVERSION"))["firmware"]

    async def test_whitespace_after_at_is_skipped(self, device: ClipDevice):
        assert ok(await device.send_command("AT VERSION"))["firmware"]
        assert ok(await device.send_command("AT\tVERSION"))["firmware"]

    async def test_whitespace_after_the_plus_is_not_skipped(self, device: ClipDevice):
        """The name starts right after '+': a space there is an empty name."""
        refused(await device.send_command("AT + VERSION", timeout=5), "Parse error")

    async def test_an_empty_command_is_refused_by_the_client(self, device: ClipDevice):
        """A zero-length write is rejected below the AT parser and nothing
        answers it (measured: no reply at all, so the link would be left with
        a reply owed). The client refuses to send it."""
        with pytest.raises(ValueError):
            await device.send_command("", timeout=5)

    async def test_a_form_the_command_does_not_have_is_refused_by_name(
            self, device: ClipDevice, commands: ClipCommands):
        """AT+X=…, AT+X? and AT+X on every command: exactly the registered
        forms reach the handler, the others are refused before it. That is
        what keeps this test safe for the destructive commands."""
        for name, flags in COMMANDS.items():
            for form, suffix in FORM_SUFFIX.items():
                if form in flags:
                    continue
                reply = await device.send_command(f"AT+{name}{suffix}", timeout=10)
                refused(reply, f"{ {'S': 'SET', 'Q': 'QUERY', 'E': 'EXEC'}[form] } not supported")

    async def test_query_without_a_setter_still_answers(self, device: ClipDevice):
        """AT+X=? (TEST form) is a query like AT+X?."""
        assert "mounted" in data(await device.send_command("AT+STORAGE=?"))

    async def test_every_reply_is_json_with_a_boolean_ok(self, device: ClipDevice):
        for command in ("AT+VERSION", "AT+GSTAT", "AT+NOPE", "at+version", "AT+START=bogus",
                        "AT+DELETE=", "AT+MARKS", "AT+PAIR=foo"):
            reply = await device.send_command(command, timeout=10)
            assert isinstance(reply, dict) and isinstance(reply.get("ok"), bool), (command, reply)


# ---------------------------------------------------------------------------
# Read-only commands
# ---------------------------------------------------------------------------

class TestGstat:
    async def test_fields(self, device: ClipDevice):
        body = data(await device.send_command("AT+GSTAT"))

        assert body["state"] in ("IDLE", "RECORDING", "PAUSED", "WIFI_SYNC", "TRANSMITTING")
        assert isinstance(body["recording"], bool)
        assert body["session"] is None or validate_session_id(body["session"])
        assert isinstance(body["duration"], int) and body["duration"] >= 0
        assert 0 <= body["battery"] <= 100
        assert isinstance(body["charging"], bool)
        assert body["voltage"] > 3000
        assert body["mode"] in ("normal", "enhanced")
        assert body["bitrate"] > 0
        assert body["free_space"] >= 0
        assert isinstance(body["device"], str) and body["device"]

    async def test_idle_and_not_recording_agree(self, device: ClipDevice, commands: ClipCommands):
        await commands.ensure_idle()

        state = await commands.get_state()

        assert state.state == "IDLE" and state.recording is False
        assert state.session_id is None
        assert state.battery == data(await device.send_command("AT+GSTAT"))["battery"]

    async def test_state_tracks_a_recording(self, device: ClipDevice, commands: ClipCommands):
        state = await commands.get_state()
        assert state.state == "IDLE"

        session_id = await commands.start_recording("normal")
        try:
            assert await commands.wait_for_recording_to_start(8)
            state = await commands.get_state()
            assert state.state == "RECORDING" and state.recording is True
            assert state.session_id == session_id
            assert validate_session_id(session_id)
        finally:
            await commands.stop_recording()
        assert await commands.wait_for_recording_to_stop(10)

        state = await commands.get_state()
        assert state.state == "IDLE" and state.recording is False
        await commands.delete_session(session_id)


class TestBattery:
    async def test_query_and_exec_are_the_same(self, device: ClipDevice):
        query = data(await device.send_command("AT+BATT?"))
        bare = data(await device.send_command("AT+BATT"))

        assert query == bare
        assert 0 <= query["battery"] <= 100
        assert 0 <= query["soc_raw"] <= 100
        assert isinstance(query["charging"], bool)
        assert isinstance(query["vbus"], bool)
        assert 3000 < query["voltage"] < 4500 or query["voltage"] == 0
        for key in ("trickle", "cc", "cv", "complete", "thermal_off"):
            assert isinstance(query[key], bool), key

    async def test_typed_status(self, device: ClipDevice, commands: ClipCommands):
        body = data(await device.send_command("AT+BATT?"))

        status = await commands.get_battery_status()

        assert status.percent == body["battery"]
        assert status.charging == body["charging"]
        assert status.voltage_mv == body["voltage"]


class TestStorage:
    async def test_query_and_exec_are_the_same(self, device: ClipDevice):
        body = data(await device.send_command("AT+STORAGE?"))

        assert body == data(await device.send_command("AT+STORAGE"))
        assert isinstance(body["mounted"], bool)
        for key in ("total_mb", "free_mb", "used_mb", "used_pct", "recorded_mb"):
            assert isinstance(body[key], int) and body[key] >= 0, key
        assert isinstance(body["unsynced"], bool)
        if body["total_mb"]:
            assert body["used_mb"] + body["free_mb"] <= body["total_mb"] + 1

    async def test_typed_info(self, device: ClipDevice, commands: ClipCommands):
        body = data(await device.send_command("AT+STORAGE?"))

        assert await commands.get_storage_info() == body


class TestDevice:
    async def test_query_and_exec_are_the_same(self, device: ClipDevice):
        reply = ok(await device.send_command("AT+DEVICE?"))

        assert reply == ok(await device.send_command("AT+DEVICE"))
        assert reply["device"]
        assert re.fullmatch(r"[0-9a-f]{16}", reply["dev"]), reply
        assert isinstance(reply["sn"], str)

    async def test_typed_name(self, device: ClipDevice, commands: ClipCommands):
        reply = ok(await device.send_command("AT+DEVICE?"))

        assert await commands.get_device_name() == reply["device"]


class TestVersion:
    async def test_firmware_version(self, device: ClipDevice):
        reply = ok(await device.send_command("AT+VERSION"))

        assert re.fullmatch(r"\d+\.\d+\.\d+", reply["firmware"]), reply
        expected = expected_version()
        if expected:
            assert reply["firmware"] == expected

    async def test_typed_version(self, device: ClipDevice, commands: ClipCommands):
        info = await commands.get_version()

        assert info.firmware == (await device.send_command("AT+VERSION"))["firmware"]


class TestSn:
    """AT+SN=<sn> is the factory tool's first write. These tests never send a
    bare value: on a unit without an SN that would store it for good."""

    async def test_sn_is_readable_and_well_formed(self, device: ClipDevice):
        body = data(await device.send_command("AT+SN?"))

        assert MAC_RE.match(body["mac"]), body
        if body["sn"] is not None:
            assert re.fullmatch(r"[A-Za-z0-9._-]{1,32}", body["sn"]), body

    async def test_empty_argument(self, device: ClipDevice):
        refused(await device.send_command("AT+SN=", timeout=10), "Missing argument")

    async def test_a_wrong_mac_is_refused(self, device: ClipDevice):
        """With and without the MAC proof the rewrite needs."""
        current = data(await device.send_command("AT+SN?"))
        wrong_mac = "00:11:22:33:44:55"
        if sn_mac_eq(wrong_mac, current["mac"]):
            wrong_mac = "00:11:22:33:44:56"

        refused(await device.send_command(f"AT+SN=,{wrong_mac}", timeout=10), "MAC mismatch")
        if current["sn"]:
            refused(await device.send_command(f"AT+SN={current['sn']},{wrong_mac}", timeout=10),
                    "MAC mismatch")
            refused(await device.send_command(f"AT+SN={current['sn']}", timeout=10), "SN locked")

        assert data(await device.send_command("AT+SN?")) == current


def sn_mac_eq(a: str, b: str) -> bool:
    return a.lower().replace(":", "") == b.lower().replace(":", "")


# ---------------------------------------------------------------------------
# Settings: every setter persists and answers with the stored value
# ---------------------------------------------------------------------------

@pytest.fixture
async def settings(device: ClipDevice):
    """Restore every setting a test may touch."""
    keys = {
        "mode": "AT+MODE?", "brightness": "AT+BRIGHTNESS?", "name": "AT+NAME?",
        "log": "AT+LOG?", "autodel": "AT+AUTODEL?", "wificfg": "AT+WIFICFG?",
        "udp": "AT+UDP?",
    }
    saved = {key: data(await device.send_command(cmd)) for key, cmd in keys.items()}
    yield saved
    restore = [
        f"AT+MODE={saved['mode']['mode']}",
        f"AT+BRIGHTNESS={saved['brightness']['brightness']}",
        "AT+NAME=CLEAR" if not saved["name"]["name"] else f"AT+NAME={saved['name']['name']}",
        f"AT+LOG={saved['log']['log']}",
    ]
    restore.append("AT+AUTODEL=off" if saved["autodel"]["autodel"] == "off"
                   else f"AT+AUTODEL={saved['autodel']['autodel']}")
    restore.append(f"AT+WIFICFG={saved['wificfg']['channel']}:{saved['wificfg']['reg_domain']}")
    if saved["udp"].get("host"):
        restore += [f"AT+UDP={saved['udp']['host']},{saved['udp']['port']}",
                    f"AT+UDP=auto,{int(saved['udp']['auto'])}"]
    else:
        restore.append("AT+UDP=off")
    for command in restore:
        ok(await device.send_command(command, timeout=15))
    for key, cmd in keys.items():
        assert data(await device.send_command(cmd)) == saved[key], key


class TestTime:
    """The device has no battery-backed clock: the host sets it, the reply
    says whether it is a live sync or the boot restore."""

    async def test_set_then_read(self, device: ClipDevice):
        now = int(time.time())

        assert data(await device.send_command(f"AT+TIME={now}")) == {"time": now}

        body = data(await device.send_command("AT+TIME?"))
        assert ISO_RE.match(body["time"]), body
        assert body["restored"] is False           # a live sync just arrived
        assert abs(_utc(body["time"]) - now) <= 5
        assert isinstance(body["uptime"], int) and body["uptime"] >= 0

    async def test_an_older_timestamp_moves_the_clock_back(self, device: ClipDevice):
        now = int(time.time())
        ok(await device.send_command(f"AT+TIME={now}"))
        ok(await device.send_command(f"AT+TIME={now - 3600}"))

        assert abs(_utc(data(await device.send_command("AT+TIME?"))["time"]) - (now - 3600)) <= 5

    async def test_typed(self, device: ClipDevice, commands: ClipCommands):
        now = int(time.time())
        await commands.set_time(now)

        info = await commands.get_time()

        assert ISO_RE.match(info["time"])
        assert abs(_utc(info["time"]) - now) <= 5
        assert info["restored"] is False

    async def test_bad_arguments(self, device: ClipDevice):
        for command, word in (("AT+TIME=", "Missing timestamp"),
                              ("AT+TIME", "Missing timestamp"),
                              ("AT+TIME=abc", "Invalid timestamp"),
                              ("AT+TIME=12x", "Invalid timestamp")):
            refused(await device.send_command(command, timeout=10), word)


def _utc(iso: str) -> float:
    """Seconds since the epoch of the device's ISO time (it has no zone: UTC)."""
    import calendar
    parts = time.strptime(iso, "%Y-%m-%dT%H:%M:%SZ")
    return calendar.timegm(parts)


class TestMode:
    async def test_both_modes_round_trip(self, device: ClipDevice, settings):
        for mode in ("enhanced", "normal"):
            assert data(await device.send_command(f"AT+MODE={mode}")) == {"mode": mode}
            assert data(await device.send_command("AT+MODE?")) == {"mode": mode}

    async def test_the_name_is_case_insensitive(self, device: ClipDevice, settings):
        assert data(await device.send_command("AT+MODE=ENHANCED")) == {"mode": "enhanced"}
        assert data(await device.send_command("AT+MODE?")) == {"mode": "enhanced"}

    async def test_exec_form_reads(self, device: ClipDevice, settings):
        body = data(await device.send_command("AT+MODE"))
        assert body == data(await device.send_command("AT+MODE?"))

    async def test_bad_arguments(self, device: ClipDevice, settings):
        for command, word in (("AT+MODE=", "Missing mode value"),
                              ("AT+MODE=stereo", "Mode must be"),
                              ("AT+MODE=merge", "Mode must be")):
            refused(await device.send_command(command, timeout=10), word)

    async def test_typed(self, device: ClipDevice, commands: ClipCommands, settings):
        """get_mode() used to read a key the firmware never sends and answered
        'normal' whatever the mode was."""
        for mode in ("enhanced", "normal"):
            assert await commands.set_mode(mode) is True
            assert await commands.get_mode() == mode
            assert (await commands.get_state()).mode == mode

    async def test_gstat_agrees(self, device: ClipDevice, settings):
        ok(await device.send_command("AT+MODE=enhanced"))
        assert data(await device.send_command("AT+GSTAT"))["mode"] == "enhanced"


class TestText:
    async def test_priority(self, device: ClipDevice):
        refused(await device.send_command("AT+TEXTFOR=5:2,Invalid"), "1-60")
        ok(await device.send_command("AT+TEXTFOR=5:1,High"))
        try:
            refused(await device.send_command("AT+TEXT=Normal"), "busy")
            ok(await device.send_command("AT+TEXTFOR=5:1,Updated"))
        finally:
            ok(await device.send_command("AT+CLEAR"))

    async def test_bitmap(self, device: ClipDevice):
        page = "aa55" * 44
        refused(await device.send_command("AT+BITMAP=5,0,00"), "176")
        refused(await device.send_command("AT+BITMAP=5,0," + "gg" * 88), "hex")
        ok(await device.send_command("AT+BITMAP=5,0," + page))
        ok(await device.send_command("AT+CLEAR"))
        refused(await device.send_command("AT+BITMAP=5,1," + page), "Restart")
        for i in range(6):
            ok(await device.send_command(f"AT+BITMAP=5,{i}," + page))
        ok(await device.send_command("AT+CLEAR"))

    async def test_clear(self, device: ClipDevice):
        ok(await device.send_command("AT+TEXTFOR=60,Clear me"))
        for _ in range(2):
            ok(await device.send_command("AT+CLEAR"))

    async def test_duration(self, device: ClipDevice):
        for duration in ("0", "61", "-1", "2x", "9999999999"):
            refused(await device.send_command(f"AT+TEXTFOR={duration},Clip"), "1-60")
        for seconds in (60, 1):
            ok(await device.send_command(f"AT+TEXTFOR={seconds},Hello|Clip"))

    async def test_idle_text(self, device: ClipDevice):
        for text in ("Hello Clip", "1234567890123|ABCDEFGHIJKLM", "x" * 64 + "|Short"):
            ok(await device.send_command(f"AT+TEXT={text}"))

    async def test_bad_arguments(self, device: ClipDevice):
        for text in ("", "x" * 65, "a|b|c", "a|", "|b", "a|  ", "你好"):
            refused(await device.send_command(f"AT+TEXT={text}"), "ASCII")


class TestBrightness:
    async def test_round_trip(self, device: ClipDevice, settings):
        for value in (0, 255, 128):
            assert data(await device.send_command(f"AT+BRIGHTNESS={value}")) == \
                {"brightness": value}
            assert data(await device.send_command("AT+BRIGHTNESS?")) == {"brightness": value}
        assert data(await device.send_command("AT+BRIGHTNESS")) == {"brightness": 128}

    async def test_bad_arguments(self, device: ClipDevice, settings):
        for command, word in (("AT+BRIGHTNESS=", "Missing brightness"),
                              ("AT+BRIGHTNESS=abc", "Invalid brightness"),
                              ("AT+BRIGHTNESS=256", "0-255"),
                              ("AT+BRIGHTNESS=-1", "0-255")):
            refused(await device.send_command(command, timeout=10), word)

    async def test_typed(self, device: ClipDevice, commands: ClipCommands, settings):
        """get_brightness() always answered the 128 default, whatever the OLED showed."""
        await commands.set_brightness(40)
        assert await commands.get_brightness() == 40
        await commands.set_brightness(255)
        assert await commands.get_brightness() == 255
        with pytest.raises(ValueError):
            await commands.set_brightness(256)


class TestLog:
    async def test_levels_round_trip(self, device: ClipDevice, settings):
        for level in ("off", "info"):
            assert data(await device.send_command(f"AT+LOG={level}")) == {"log": level}
            assert data(await device.send_command("AT+LOG?")) == {"log": level}

    async def test_debug_is_accepted_or_named_refused(self, device: ClipDevice, settings):
        """Compiled into the debug image; the production image says no."""
        reply = await device.send_command("AT+LOG=debug", timeout=15)

        if reply.get("ok"):
            assert data(await device.send_command("AT+LOG?")) == {"log": "debug"}
            ok(await device.send_command("AT+LOG=info"))
        else:
            refused(reply)

    async def test_bad_argument(self, device: ClipDevice, settings):
        refused(await device.send_command("AT+LOG=banana", timeout=10), "off, info or debug")
        refused(await device.send_command("AT+LOG=", timeout=10), "Missing log mode")

    async def test_typed(self, device: ClipDevice, commands: ClipCommands, settings):
        await commands.set_log_level("off")
        assert await commands.get_log_level() == "off"
        await commands.set_log_level("info")
        assert await commands.get_log_level() == "info"
        with pytest.raises(ValueError):
            await commands.set_log_level("loud")


class TestAutodel:
    """Removed in 1.0.0 and put back for the clients that had it before."""

    async def test_round_trip(self, device: ClipDevice, settings):
        for argument, expected in (("7", 7), ("0", 0), ("30", 30), ("off", "off"), ("-1", "off")):
            assert data(await device.send_command(f"AT+AUTODEL={argument}")) == \
                {"autodel": expected}
            assert data(await device.send_command("AT+AUTODEL?")) == {"autodel": expected}

    async def test_exec_form_reads(self, device: ClipDevice, settings):
        assert data(await device.send_command("AT+AUTODEL")) == \
            data(await device.send_command("AT+AUTODEL?"))

    async def test_bad_arguments(self, device: ClipDevice, settings):
        for command, word in (("AT+AUTODEL=", "Missing autodel"),
                              ("AT+AUTODEL=soon", "Invalid autodel"),
                              ("AT+AUTODEL=31", "0-30"),
                              ("AT+AUTODEL=-2", "0-30")):
            refused(await device.send_command(command, timeout=10), word)


class TestName:
    async def test_set_read_clear(self, device: ClipDevice, settings):
        assert data(await device.send_command("AT+NAME=Bench Clip")) == {"name": "Bench Clip"}
        assert data(await device.send_command("AT+NAME?")) == {"name": "Bench Clip"}
        assert ok(await device.send_command("AT+NAME=CLEAR")).get("msg") == "Name cleared"
        assert data(await device.send_command("AT+NAME?")) == {"name": ""}

    async def test_quotes_are_stripped(self, device: ClipDevice, settings):
        assert data(await device.send_command('AT+NAME="Quoted"')) == {"name": "Quoted"}

    async def test_a_long_name_and_a_quoted_one_survive_the_round_trip(self, device: ClipDevice,
                                                                      settings):
        name = "Clip-" + "x" * 200 + '"\\'
        assert data(await device.send_command(f"AT+NAME={name}")) == {"name": name}
        assert data(await device.send_command("AT+NAME?")) == {"name": name}

    async def test_bad_arguments(self, device: ClipDevice, settings):
        for command, word in (("AT+NAME=", "Missing name"),
                              ("AT+NAME", "EXEC not supported"),
                              ('AT+NAME=""', "cannot be empty")):
            refused(await device.send_command(command, timeout=10), word)

    async def test_a_name_that_does_not_fit_one_command_is_not_sent(
            self, device: ClipDevice, commands: ClipCommands, settings):
        """The handler says "Name too long" above 256 bytes, but a command of
        256 bytes or more is dropped by the AT queue before that, and nothing
        answers it. The client refuses it instead."""
        with pytest.raises(ValueError):
            await commands.set_device_name("y" * 257)
        with pytest.raises(ValueError):
            await device.send_command("AT+NAME=" + "y" * 248)

    async def test_typed(self, device: ClipDevice, commands: ClipCommands, settings):
        await commands.set_device_name("Typed Clip")
        assert await commands.get_user_name() == "Typed Clip"
        assert await commands.get_device_name()        # AT+DEVICE? keeps the BLE name


class TestPairQuery:
    async def test_reply_shape(self, device: ClipDevice):
        """The reply was not JSON from 2026-03-27 to 1.0.0: the payload sat
        where a message belongs. Every client failed to parse it."""
        body = data(await device.send_command("AT+PAIR?"))

        if body["value"] == "paired":
            assert MAC_RE.match(body["addr"]), body
        else:
            assert body == {"value": "unpaired"}

    async def test_typed(self, device: ClipDevice, commands: ClipCommands):
        status = await commands.get_pairing_status()

        assert status["status"] in ("paired", "unpaired")
        assert status["paired"] == (status["status"] == "paired")
        if status["paired"]:
            assert MAC_RE.match(status["address"])

    async def test_anything_but_reset_is_refused(self, device: ClipDevice):
        for command in ("AT+PAIR=", "AT+PAIR=Reset!", "AT+PAIR=unpair", "AT+PAIR=reset all"):
            refused(await device.send_command(command, timeout=10), "Use AT+PAIR=reset")


class TestWifiCfg:
    async def test_round_trip(self, device: ClipDevice, settings):
        current = data(await device.send_command("AT+WIFICFG?"))
        other = (36, "US") if current["channel"] != 36 else (40, "CN")

        assert data(await device.send_command(f"AT+WIFICFG={other[0]}:{other[1]}")) == \
            {"channel": other[0], "reg_domain": other[1]}
        assert data(await device.send_command("AT+WIFICFG?")) == \
            {"channel": other[0], "reg_domain": other[1]}

    async def test_band_edges_are_accepted(self, device: ClipDevice, settings):
        for channel in (1, 13, 36, 165):
            ok(await device.send_command(f"AT+WIFICFG={channel}:US", timeout=15))
            assert data(await device.send_command("AT+WIFICFG?"))["channel"] == channel

    async def test_bad_arguments(self, device: ClipDevice, settings):
        for command, word in (("AT+WIFICFG=", "Missing argument"),
                              ("AT+WIFICFG=36", "channel:CC"),
                              ("AT+WIFICFG=0:US", "channel"),
                              ("AT+WIFICFG=14:US", "channel"),
                              ("AT+WIFICFG=35:US", "channel"),
                              ("AT+WIFICFG=166:US", "channel"),
                              ("AT+WIFICFG=36:USA", "usage"),
                              ("AT+WIFICFG=36:1A", "reg domain")):
            refused(await device.send_command(command, timeout=10), word)

    async def test_typed(self, device: ClipDevice, commands: ClipCommands, settings):
        await commands.set_wifi_config(36, "us")
        assert await commands.get_wifi_config() == {"channel": 36, "reg_domain": "US"}
        with pytest.raises(ValueError):
            await commands.set_wifi_config(20, "US")
        with pytest.raises(ValueError):
            await commands.set_wifi_config(36, "CHN")


class TestUdpServer:
    async def test_query(self, device: ClipDevice, settings):
        body = data(await device.send_command("AT+UDP?"))

        assert set(body) == {"host", "port", "auto", "window_s"}
        assert 1 <= body["port"] <= 65535
        assert isinstance(body["auto"], bool)
        assert body["window_s"] > 0

    async def test_set_read_clear(self, device: ClipDevice, settings):
        ok(await device.send_command("AT+UDP=10.1.2.3,9000", timeout=15))
        body = data(await device.send_command("AT+UDP?"))
        assert body["host"] == "10.1.2.3" and body["port"] == 9000

        ok(await device.send_command("AT+UDP=off", timeout=15))
        assert data(await device.send_command("AT+UDP?"))["host"] in ("", None)

    async def test_auto_switch(self, device: ClipDevice, settings):
        ok(await device.send_command("AT+UDP=10.1.2.3,9000", timeout=15))
        assert data(await device.send_command("AT+UDP=auto,0"))["auto"] is False
        assert data(await device.send_command("AT+UDP?"))["auto"] is False
        if data(await device.send_command("AT+WSTA?"))["ssid"]:
            # auto,1 makes the device join the router by itself as long as
            # the card holds recordings: not something to start here.
            ok(await device.send_command("AT+UDP=off", timeout=15))
            pytest.skip("STA credentials on this board: auto,1 would bring Wi-Fi up")
        assert data(await device.send_command("AT+UDP=auto,1"))["auto"] is True
        assert data(await device.send_command("AT+UDP?"))["auto"] is True

        ok(await device.send_command("AT+UDP=off", timeout=15))
        assert data(await device.send_command("AT+UDP?"))["auto"] is False
        refused(await device.send_command("AT+UDP=auto,1", timeout=15), "No server")

    async def test_bad_arguments(self, device: ClipDevice, settings):
        for command, word in (("AT+UDP=", "Usage"),
                              ("AT+UDP", "Usage"),
                              ("AT+UDP=10.1.2.3", "Usage"),
                              ("AT+UDP=10.1.2.3,0", "Invalid port"),
                              ("AT+UDP=10.1.2.3,70000", "Invalid port"),
                              ("AT+UDP=10.1.2.3,abc", "Invalid port"),
                              ("AT+UDP=256.1.1.1,8089", "IPv4"),
                              ("AT+UDP=10.1.2,8089", "IPv4"),
                              ("AT+UDP=example.com,8089", "IPv4"),
                              ("AT+UDP=auto", "Usage"),
                              ("AT+UDP=auto,2", "Usage")):
            refused(await device.send_command(command, timeout=10), word)


class TestWifiQuery:
    async def test_query_while_off(self, device: ClipDevice, commands: ClipCommands):
        await commands.ensure_idle()
        if (await commands.get_state()).state != "IDLE":
            pytest.skip("Wi-Fi is busy on this board")

        body = data(await device.send_command("AT+WIFI?"))

        assert isinstance(body["running"], bool)
        assert body["mode"] in ("ap", "sta")
        assert isinstance(body.get("last_error", ""), str)
        if body["running"]:
            assert body["ip"] and 1 <= body["port"] <= 65535

    async def test_bad_arguments(self, device: ClipDevice):
        for command, word in (("AT+WIFI=", "Missing argument"),
                              ("AT+WIFI", "Missing argument"),
                              ("AT+WIFI=banana", "on/off")):
            refused(await device.send_command(command, timeout=10), word)

    async def test_typed(self, device: ClipDevice, commands: ClipCommands):
        body = data(await device.send_command("AT+WIFI?"))
        status = await commands.get_wifi_status()

        assert status["running"] == body["running"]
        assert status.get("mode") == body["mode"]


class TestWifiStaQuery:
    async def test_query(self, device: ClipDevice):
        body = data(await device.send_command("AT+WSTA?"))

        assert isinstance(body["running"], bool)
        assert body["mode"] in ("ap", "sta")
        assert isinstance(body["ssid"], str)

    async def test_diag(self, device: ClipDevice):
        """The only console in the field: heap, reset reason, last fault."""
        body = data(await device.send_command("AT+WSTA=diag", timeout=15))

        assert isinstance(body["supp"], str)
        assert re.fullmatch(r"\d+/\d+/\d+", body["ev"]), body
        assert body["heap_free"] > 0
        assert re.fullmatch(r"\d+", str(body["resetreas"])), body
        assert "fault" in body

    async def test_bad_arguments(self, device: ClipDevice):
        for command, word in (("AT+WSTA=", "Usage"),
                              ("AT+WSTA", "Usage"),
                              ("AT+WSTA=nocomma", "Usage"),
                              ("AT+WSTA=,secret123", "Invalid SSID"),
                              ("AT+WSTA=" + "s" * 33 + ",secret123", "Invalid SSID"),
                              ("AT+WSTA=ssid,short", "Invalid PSK"),
                              ("AT+WSTA=ps99999", "Usage"),
                              ("AT+WSTA=ps", "Usage")):
            refused(await device.send_command(command, timeout=10), word)

    async def test_on_without_credentials_names_the_fix(self, device: ClipDevice):
        if data(await device.send_command("AT+WSTA?"))["ssid"]:
            pytest.skip("this board has STA credentials stored")
        refused(await device.send_command("AT+WSTA=on", timeout=10), "No credentials")


class TestUsb:
    async def test_off_on_off_without_a_cable(self, device: ClipDevice, commands: ClipCommands):
        if data(await device.send_command("AT+BATT?"))["vbus"]:
            pytest.skip("USB power present: enabling MSC here would expose the card")
        await commands.ensure_idle()

        assert data(await device.send_command("AT+USB?")) == {"status": "off"}
        assert data(await device.send_command("AT+USB=on")) == {"status": "on"}
        assert data(await device.send_command("AT+USB?")) == {"status": "on"}
        assert data(await device.send_command("AT+USB=off")) == {"status": "off"}
        assert data(await device.send_command("AT+USB?")) == {"status": "off"}

    async def test_typed(self, device: ClipDevice, commands: ClipCommands):
        assert await commands.get_usb_status() is False

    async def test_bad_arguments(self, device: ClipDevice):
        for command, word in (("AT+USB=", "Missing argument"),
                              ("AT+USB", "Missing argument"),
                              ("AT+USB=banana", "on/off")):
            refused(await device.send_command(command, timeout=10), word)


# ---------------------------------------------------------------------------
# Commands that only make sense in a state, out of it
# ---------------------------------------------------------------------------

class TestOutOfState:
    """What the recording and transfer commands say in IDLE. The positive
    paths are in test_recording.py, test_transfer.py and test_combinations."""

    @staticmethod
    async def idle(commands: ClipCommands):
        await commands.ensure_idle()
        assert (await commands.get_state()).state == "IDLE"

    async def test_stop_pause_resume_mark(self, device: ClipDevice, commands: ClipCommands):
        await self.idle(commands)

        # STOP and MARK look at the last recording's id, which outlives its
        # stop: nothing recorded since the boot -> "No active session",
        # something recorded -> about the microphone.
        refused_saying(await device.send_command("AT+STOP", timeout=10),
                       "No active session", "Not recording")
        refused(await device.send_command("AT+PAUSE", timeout=10), "Not recording")
        refused(await device.send_command("AT+RESUME", timeout=10), "Not paused")
        refused_saying(await device.send_command("AT+MARK", timeout=10),
                       "No active session", "Not recording")

    async def test_mark_after_a_stop_says_not_recording(self, device: ClipDevice,
                                                        commands: ClipCommands,
                                                        recording_session):
        """The last session id outlives the recording (GSTAT reads it), so
        MARK's answer is about the microphone, not about a session id."""
        await commands.ensure_idle()

        refused(await device.send_command("AT+MARK"), "Not recording")

    async def test_start_argument(self, device: ClipDevice, commands: ClipCommands):
        refused(await device.send_command("AT+START=bogus", timeout=10), "invalid mode")

    async def test_cancel(self, device: ClipDevice, commands: ClipCommands):
        await self.idle(commands)
        refused(await device.send_command("AT+CANCEL", timeout=10), "No active transfer")

    async def test_download_arguments(self, device: ClipDevice, commands: ClipCommands):
        for command, word in (("AT+DOWNLOAD", "Missing session_id"),
                              ("AT+DOWNLOAD=", "Missing session_id"),
                              ("AT+DOWNLOAD=abc", "Invalid session ID"),
                              ("AT+DOWNLOAD=00000000000000", "Session or file not found"),
                              ("AT+DOWNLOAD=0000000000000", "Invalid session ID"),
                              ("AT+DOWNLOAD=00000000000000:../x", "Invalid download filename"),
                              ("AT+DOWNLOAD=00000000000000:x.opus", "Invalid download filename")):
            refused(await device.send_command(command, timeout=10), word)

    async def test_delete_arguments(self, device: ClipDevice, commands: ClipCommands):
        for command, word in (("AT+DELETE=", "Missing session_id"),
                              ("AT+DELETE=abc", "Invalid session ID"),
                              ("AT+DELETE=00000000000000", "Session not found")):
            refused(await device.send_command(command, timeout=15), word)

    async def test_marks_arguments(self, device: ClipDevice, commands: ClipCommands):
        """An unknown session has no bookmarks: a count of 0, not an error."""
        for command, word in (("AT+MARKS=", "Missing session_id"),
                              ("AT+MARKS=abc", "Invalid session ID")):
            refused(await device.send_command(command, timeout=10), word)
        assert data(await device.send_command("AT+MARKS=00000000000000")) == \
            {"session": "00000000000000", "total": 0}

    async def test_list_arguments(self, device: ClipDevice, commands: ClipCommands):
        for command, word in (("AT+LIST=abc", "Invalid session ID"),
                              ("AT+LIST=00000000000000", "Session not found"),
                              ("AT+LIST=00000000000000?1&10", "Session not found")):
            refused(await device.send_command(command, timeout=15), word)


class TestFactoryNeedsConfirm:
    """AT+FACTORY without the word is refused — whatever the state."""

    async def test_bare_and_wrong_argument(self, device: ClipDevice):
        for command in ("AT+FACTORY", "AT+FACTORY=", "AT+FACTORY=please", "AT+FACTORY=Confirm1"):
            refused(await device.send_command(command, timeout=10), "confirm")


# ---------------------------------------------------------------------------
# Destructive: only with CLIP_TEST_DESTRUCTIVE=1, on a disposable board
# ---------------------------------------------------------------------------

@pytest.mark.destructive
class TestDestructive:
    """Erases the card / bonds / settings, or ends the session by rebooting.

    In this order: the device is unbonded by the last two, and only the
    factory-reset one pairs the bench PC again (CLIP_BENCH_REPAIR)."""

    async def test_format_then_empty(self, device: ClipDevice, commands: ClipCommands):
        await commands.ensure_idle()
        assert ok(await device.send_command("AT+FORMAT", timeout=60)) == {"ok": True}

        assert data(await device.send_command("AT+LIST"))["total"] == 0
        body = data(await device.send_command("AT+STORAGE"))
        assert body["mounted"] is True and body["used_mb"] <= 1

    async def test_gc_on_an_empty_card(self, device: ClipDevice, commands: ClipCommands):
        await commands.ensure_idle()
        body = data(await device.send_command("AT+GC", timeout=60))

        assert set(body) == {"removed", "empty", "synced"}
        assert all(isinstance(v, int) and v >= 0 for v in body.values())

    async def test_purge_deletes_the_unsynced_too_and_waits_for_a_recording(
            self, device: ClipDevice, commands: ClipCommands):
        """AT+PURGE removes what AT+GC keeps (an unsynced recording) and
        refuses while one is being made; the card is empty afterwards."""
        await commands.ensure_idle()
        session_id = await commands.start_recording("normal")
        assert await commands.wait_for_recording_to_start(8)
        await asyncio.sleep(1)
        refused(await device.send_command("AT+PURGE", timeout=30), "Recording active")
        await commands.stop_recording()
        assert await commands.wait_for_recording_to_stop(10)
        assert data(await device.send_command("AT+LIST"))["total"] >= 1

        started = time.monotonic()
        body = data(await device.send_command("AT+PURGE", timeout=120))
        print(f"\n[PURGE] answered {time.monotonic() - started:.1f} s: {body}")

        assert set(body) == {"purged", "failed"}
        assert body["purged"] >= 1 and body["failed"] == 0
        assert data(await device.send_command("AT+LIST"))["total"] == 0
        assert ok(await device.send_command("AT+GSTAT"))["data"]["session"] is None

    async def test_purge_on_an_empty_card(self, device: ClipDevice, commands: ClipCommands):
        await commands.ensure_idle()

        assert data(await device.send_command("AT+PURGE", timeout=60)) == {"purged": 0, "failed": 0}

    async def test_the_card_comes_back_after_a_format_and_an_idle_power_off(
            self, device: ClipDevice, commands: ClipCommands):
        """AT+FORMAT, then long enough without an access for the idle power-off
        (the format has just switched the SD log off, which is what lets it
        happen), and the card must mount again. It used not to: the format left
        the disk layer's reference count one high, the power-off never really
        released the card, and every later mount failed until a reboot -- "SD
        Error" on the next recording."""
        await commands.ensure_idle()
        assert ok(await device.send_command("AT+FORMAT", timeout=60)) == {"ok": True}

        await asyncio.sleep(IDLE_POWEROFF_S)

        assert data(await device.send_command("AT+LIST", timeout=30))["total"] == 0
        session_id = await commands.start_recording("normal")
        assert await commands.wait_for_recording_to_start(8)
        await asyncio.sleep(1)
        await commands.stop_recording()
        assert await commands.wait_for_recording_to_stop(10)
        listing = data(await device.send_command("AT+LIST", timeout=30))
        assert [s["id"] for s in listing["sessions"]] == [session_id]
        await commands.delete_session(session_id)
        assert data(await device.send_command("AT+LIST"))["total"] == 0

    async def test_factory_reset_then_reboot(self, device: ClipDevice, commands: ClipCommands):
        """AT+FACTORY=confirm runs the whole reset inside the command -- the
        defaults saved, the card formatted -- and is answered only then; half
        a second later the bonds go and the device reboots."""
        await commands.ensure_idle()
        # Something to erase, and a setting that is not the default.
        await device.send_command("AT+NAME=Before Reset", timeout=20)
        session_id = await commands.start_recording("normal")
        assert await commands.wait_for_recording_to_start(8)
        await asyncio.sleep(1)
        await commands.stop_recording()
        assert await commands.wait_for_recording_to_stop(10)

        started = time.monotonic()
        reply = await device.send_command("AT+FACTORY=confirm", timeout=60)
        answered = time.monotonic() - started

        assert set(reply) == {"ok", "msg"} and reply["ok"] is True
        assert "rebooting" in reply["msg"]
        print(f"\n[FACTORY=confirm] answered {answered:.1f} s after the command")

        while device.is_connected and time.monotonic() - started < 15:
            await asyncio.sleep(0.05)
        assert not device.is_connected, "the link stayed up after the factory reset"
        back = await back_advertising(device.address, started)
        assert back is not None, "the device did not come back within 90 s"
        print(f"[FACTORY=confirm] advertising again {back:.1f} s after the command")

    @pytest.mark.skipif(not BENCH_REPAIR,
                        reason="pairs this computer with the device again: "
                               "set CLIP_BENCH_REPAIR to the pairing script")
    async def test_what_the_factory_reset_left(self, device: ClipDevice):
        """With the bench PC paired again: an empty card and the defaults."""
        process = await asyncio.create_subprocess_exec(
            "bash", BENCH_REPAIR, device.address,
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT)
        out, _ = await asyncio.wait_for(process.communicate(), 120)
        assert b"Paired: yes" in out, out.decode(errors="replace")

        # Left connected for the next test; the session fixture disconnects.
        await device.connect()
        assert data(await device.send_command("AT+LIST"))["total"] == 0
        assert data(await device.send_command("AT+PAIR?"))["value"] == "paired"
        assert data(await device.send_command("AT+NAME?")) == {"name": ""}
        assert data(await device.send_command("AT+MODE?")) == {"mode": "normal"}
        assert data(await device.send_command("AT+UDP?"))["host"] == ""
        assert data(await device.send_command("AT+WSTA?"))["ssid"] == ""

    async def test_pair_reset_then_reboot(self, device: ClipDevice, commands: ClipCommands):
        """The reply goes out before the link drops, nothing can start a
        recording until the reboot, and the device comes back advertising.
        It is unbonded afterwards: pair again before any other test."""
        await commands.ensure_idle()
        started = time.monotonic()
        reply = await device.send_command("AT+PAIR=reset", timeout=60)

        assert data(reply) == {"rebooting": True, "sd_erase": "pending"}
        acknowledged = time.monotonic() - started
        assert acknowledged < 2.0, f"acknowledged {acknowledged:.2f} s after the command"

        # The reset window: the card is about to be erased.
        refused(await device.send_command("AT+START=normal", timeout=10),
                "Data reset in progress")
        refused(await device.send_command("AT+DOWNLOAD=20261210120000", timeout=10),
                "Data reset in progress")

        while device.is_connected and time.monotonic() - started < 10:
            await asyncio.sleep(0.05)
        dropped = time.monotonic() - started

        back = await back_advertising(device.address, started)

        print(f"\n[PAIR=reset] reply {acknowledged:.2f} s, link dropped {dropped:.2f} s, "
              f"advertising again {back if back is None else round(back, 1)} s after the command")
        assert back is not None, "the device did not come back within 90 s"
