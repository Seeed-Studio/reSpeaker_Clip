"""
Commands in combination with the state they meet.

The single-command tests in test_at_protocol.py show what each command
answers in IDLE. This module puts the device into RECORDING, PAUSED, an RTC
stream, a file transfer and the Wi-Fi sync state, and checks what the other
commands say there, then that sequences of commands end where they should.

The expectations are the measured answers of the firmware (a state x command
probe on the bench, 2026-12-10) read against the handlers in at_commands.c:
"Already recording or invalid state", "Cannot start WiFi in current state",
"WiFi active, cannot record", "RTC stream active, stop it first" ... Nothing
here erases the card or the bonds: AT+GC, AT+FORMAT, AT+PAIR=reset and
AT+FACTORY=confirm are exercised only in test_at_protocol.py behind
CLIP_TEST_DESTRUCTIVE=1.
"""

import asyncio
import time
from contextlib import asynccontextmanager
from pathlib import Path

import pytest

from clip import ClipCommands, ClipDevice, FileTransfer

from .at_reply import data, ok, refused, refused_saying

DESTRUCTIVE_GUARDED = ["AT+FACTORY", "AT+FACTORY=please", "AT+PAIR=foo"]


# ---------------------------------------------------------------------------
# States, entered and always left again
# ---------------------------------------------------------------------------

async def wait_idle(commands: ClipCommands, timeout=15):
    assert await commands.wait_for_recording_to_stop(timeout), "device did not return to IDLE"


@asynccontextmanager
async def recording(commands: ClipCommands, mode="normal", settle=1.5):
    await commands.ensure_idle()
    session_id = await commands.start_recording(mode)
    try:
        assert await commands.wait_for_recording_to_start(8)
        await asyncio.sleep(settle)
        yield session_id
    finally:
        try:
            await commands.stop_recording()
        except Exception:  # noqa: BLE001
            pass
        await wait_idle(commands)


@asynccontextmanager
async def paused(commands: ClipCommands):
    """A paused recording. Leaving it stops the recording (recording())."""
    async with recording(commands) as session_id:
        ok(await commands.device.send_command("AT+PAUSE"))
        assert await commands.wait_for_state("PAUSED", 5)
        yield session_id


@asynccontextmanager
async def rtc_stream(commands: ClipCommands):
    """An RTC session with a subscriber: without one it aborts after 5 s."""
    await commands.ensure_idle()
    reply = ok(await commands.device.send_command("AT+START=RTC", timeout=15))
    session_id = reply["data"]["session"]
    try:
        ok(await commands.device.send_command(f"AT+DOWNLOAD={session_id}", timeout=15))
        for _ in range(25):
            if (await commands.get_state()).state == "RECORDING":
                break
            await asyncio.sleep(0.2)
        yield session_id
    finally:
        try:
            await commands.device.send_command("AT+STOP", timeout=15)
        except Exception:  # noqa: BLE001
            pass
        await wait_idle(commands)


async def wifi_status(device: ClipDevice) -> dict:
    """AT+WIFI? after a rebuild of the link: an unanswered command leaves it
    out of step, and the reply refused further commands before it was read."""
    try:
        if device._unsynced or device._outstanding:
            await device.disconnect()
            await device.connect()
        return data(await device.send_command("AT+WIFI?", timeout=15))
    except Exception as e:  # noqa: BLE001
        return {"error": str(e)}


@asynccontextmanager
async def access_point(device: ClipDevice, commands: ClipCommands):
    """The Clip's own access point, turned off again on the way out.

    ON waits longer than the firmware does: the device answers a slow
    bring-up itself after 40 s ("WiFi start timed out", or success if the AP
    is up by then), and a client that gives up at the same moment sees a
    missing reply (suite of 2026-12-10: one ON in about 30 got no reply in
    40 s while the device itself reported that bring-up as fine)."""
    await commands.ensure_idle()
    try:
        # Inside the try on purpose: when the reply to ON never came the AP
        # is up all the same (bench: last_error "ok ap@4453ms"), and the
        # finally below runs before that failure leaves this function.
        try:
            body = data(await device.send_command("AT+WIFI=on", timeout=70))
        except Exception as e:  # noqa: BLE001
            raise AssertionError(f"AT+WIFI=on: {e}; afterwards {await wifi_status(device)}") from e
        assert body["mode"] == "ap" and body["ssid"].startswith("ClipAP_")
        yield body
    finally:
        # Best effort: a cleanup that fails here must not hide the failure
        # that got us here (conftest's a_failure_fails_alone follows up).
        try:
            await device.send_command("AT+WIFI=off", timeout=30)
            for _ in range(40):
                if (await commands.get_state()).state == "IDLE":
                    break
                await asyncio.sleep(0.25)
            await wait_idle(commands)
        except Exception:  # noqa: BLE001
            pass


@asynccontextmanager
async def download_in_flight(device: ClipDevice, commands: ClipCommands, session_id):
    """A download that is still running when the body executes.

    The reply arrives while the download runs: the transfer thread steps
    aside for a reply that is waiting for a BLE buffer. It used to hold every
    buffer and outrank the AT server thread, so a command sent into a
    download was answered only when the download ended (AT+GSTAT, 6.5 s later
    on a 73 KB download -- measured 2026-12-10, before the fix).
    """
    await commands.ensure_idle()
    device._clear_file_state()                  # the last transfer's done flag
    device.file_frames.clear()
    reply = data(await device.send_command(f"AT+DOWNLOAD={session_id}", timeout=30))
    assert reply["state"] == "transmitting"
    try:
        yield reply
    finally:
        try:
            await device.send_command("AT+CANCEL", timeout=90)   # refused if it ran to the end
        except Exception:  # noqa: BLE001
            pass
        # The cancel is answered before the transfer thread has parked: wait
        # for its TRANSFER_DONE, or the next download would inherit the flag.
        for _ in range(60):
            if device._transfer_complete:
                break
            await asyncio.sleep(0.1)


async def download_runs_to_the_end(device: ClipDevice) -> bool:
    for _ in range(300):
        if device._transfer_complete:
            return True
        await asyncio.sleep(0.1)
    return False


# long_session (30 s of audio, recorded once per test session) is in conftest.py.


# ---------------------------------------------------------------------------
# The states
# ---------------------------------------------------------------------------

@pytest.mark.slow
class TestWhileRecording:
    async def test_what_the_commands_say(self, device: ClipDevice, commands: ClipCommands):
        async with recording(commands) as session_id:
            refused(await device.send_command("AT+START=normal"), "Already recording")
            refused(await device.send_command("AT+START=enhanced"), "Already recording")
            refused(await device.send_command("AT+START=RTC"), "RTC start refused")
            refused(await device.send_command("AT+CANCEL"), "No active transfer")
            refused(await device.send_command("AT+WIFI=on", timeout=30),
                    "Cannot start WiFi in current state")
            refused(await device.send_command("AT+WSCAN", timeout=30), "Recording active")
            refused(await device.send_command("AT+USB=on"), "recording active")
            refused(await device.send_command(f"AT+DELETE={session_id}"),
                    "cannot delete active session")
            for command in DESTRUCTIVE_GUARDED:
                refused(await device.send_command(command, timeout=15))

            state = await commands.get_state()
            assert state.state == "RECORDING" and state.recording is True
            assert state.session_id == session_id

    async def test_pause_resume_mark(self, device: ClipDevice, commands: ClipCommands):
        async with recording(commands) as session_id:
            assert data(await device.send_command("AT+PAUSE")) == {"paused": True}
            refused(await device.send_command("AT+PAUSE"), "Not recording")
            assert (await commands.get_state()).state == "PAUSED"

            offset = data(await device.send_command("AT+MARK"))["offset"]
            assert offset >= 1                              # a bookmark while paused

            assert data(await device.send_command("AT+RESUME")) == {"resumed": True}
            refused(await device.send_command("AT+RESUME"), "Not paused")
            assert (await commands.get_state()).state == "RECORDING"

            await asyncio.sleep(1.5)                   # the offset is in whole seconds
            later = data(await device.send_command("AT+MARK"))["offset"]
            assert later > offset

            stop = data(await device.send_command("AT+STOP", timeout=15))
            assert stop["session"] == session_id
            refused(await device.send_command("AT+STOP"), "Not recording")

        info = await commands.get_session_info(session_id)
        assert stop["file_count"] == info.files == 2
        assert stop["total_size"] + 2 * stop["frames"] == info.size

        summary = data(await device.send_command(f"AT+MARKS={session_id}"))
        assert summary == {"session": session_id, "total": 2}

        page = data(await device.send_command(f"AT+MARKS={session_id}?1&20"))
        assert page["total"] == 2 and page["page"] == 1 and page["per_page"] == 20
        assert [b["offset"] for b in page["bookmarks"]] == sorted([offset, later])
        assert (await commands.get_session_info(session_id)).bookmarks == 2
        await commands.delete_session(session_id)

    async def test_a_download_runs_beside_a_recording(self, device: ClipDevice,
                                                      commands: ClipCommands,
                                                      recording_session, tmp_path: Path):
        """Sync-while-recording: a finished session can be fetched while the
        microphone keeps running."""
        async with recording(commands) as active:
            transfer = FileTransfer(device, commands)
            result = await transfer.download_session(recording_session.id, tmp_path,
                                                     continuous=False)

            assert result["file_count"] >= 1
            state = await commands.get_state()
            assert state.state == "RECORDING" and state.session_id == active

    async def test_a_refused_start_leaves_the_mode_alone(self, device: ClipDevice,
                                                         commands: ClipCommands):
        """AT+START=enhanced was refused while recording, but the mode stayed
        'enhanced': the next plain START and button recordings used it until
        a reboot."""
        before = data(await device.send_command("AT+MODE?"))["mode"]
        other = "enhanced" if before == "normal" else "normal"
        async with recording(commands, mode=before):
            refused(await device.send_command(f"AT+START={other}"), "Already recording")
            assert data(await device.send_command("AT+MODE?"))["mode"] == before
        assert data(await device.send_command("AT+MODE?"))["mode"] == before


@pytest.mark.slow
class TestWhilePaused:
    async def test_what_the_commands_say(self, device: ClipDevice, commands: ClipCommands):
        async with paused(commands) as session_id:
            state = await commands.get_state()
            assert state.state == "PAUSED" and state.recording is True

            refused(await device.send_command("AT+START=normal"), "Already recording")
            refused(await device.send_command("AT+PAUSE"), "Not recording")
            refused(await device.send_command("AT+CANCEL"), "No active transfer")
            refused(await device.send_command("AT+WIFI=on", timeout=30),
                    "Cannot start WiFi in current state")
            refused(await device.send_command("AT+WSTA=on", timeout=30),
                    "Cannot start WiFi in current state")
            refused(await device.send_command("AT+WSCAN", timeout=30), "Recording active")
            refused(await device.send_command("AT+USB=on"), "recording active")
            for command in DESTRUCTIVE_GUARDED:
                refused(await device.send_command(command, timeout=15))

    async def test_stop_from_paused(self, device: ClipDevice, commands: ClipCommands):
        async with recording(commands) as session_id:
            ok(await device.send_command("AT+PAUSE"))
            assert await commands.wait_for_state("PAUSED", 5)

            stop = data(await device.send_command("AT+STOP", timeout=15))

            assert stop["session"] == session_id
            assert await commands.wait_for_recording_to_stop(10)

        info = await commands.get_session_info(session_id)
        assert info.files == 1 and info.size > 0
        await commands.delete_session(session_id)

    async def test_paused_then_wifi_off_then_record(self, device: ClipDevice, commands: ClipCommands):
        """The hole fixed in f483a97: PAUSED + WIFI_ON once left the device
        in IDLE with the microphone still paused."""
        async with recording(commands) as session_id:
            ok(await device.send_command("AT+PAUSE"))
            assert await commands.wait_for_state("PAUSED", 5)
            refused(await device.send_command("AT+WIFI=on", timeout=30),
                    "Cannot start WiFi in current state")
            assert (await commands.get_state()).state == "PAUSED"

            ok(await device.send_command("AT+RESUME"))
            ok(await device.send_command("AT+STOP", timeout=15))

        assert await commands.wait_for_recording_to_stop(10)
        assert (await commands.get_state()).recording is False
        await commands.delete_session(session_id)


@pytest.mark.slow
class TestRtcStream:
    @pytest.mark.slow
    async def test_ble_stream_frame_continuity(self, device: ClipDevice, commands: ClipCommands):
        """Check the actual 20 ms Opus notifications, including sequence wrap."""
        async with rtc_stream(commands):
            start = len(device.file_frames.items)
            subscribed = time.monotonic()
            while not any(raw[:1] == b"\x14" for _, raw in device.file_frames.items[start:]):
                if time.monotonic() - subscribed > 5:
                    pytest.fail("No BLE stream data within 5 seconds")
                await asyncio.sleep(0.01)
            startup = time.monotonic() - subscribed
            await asyncio.sleep(30)
            frames = [raw for _, raw in device.file_frames.items[start:] if raw[:1] == b"\x14"]

        # Allow one second of scheduling jitter across the sample boundaries.
        count = len(frames)
        print(f"BLE startup {startup:.3f}s, {count} notifications")
        assert 1450 <= count <= 1550
        previous = None
        for raw in frames:
            assert len(raw) > 5 and int.from_bytes(raw[3:5], "little") == len(raw) - 5
            seq = int.from_bytes(raw[1:3], "little")
            if previous is not None:
                assert seq == (previous + 1) % 65536, (previous, seq)
            previous = seq

    async def test_what_the_commands_say(self, device: ClipDevice, commands: ClipCommands,
                                         recording_session):
        async with rtc_stream(commands) as session_id:
            state = await commands.get_state()
            assert state.state == "RECORDING" and state.recording is True
            assert state.session_id == session_id

            refused(await device.send_command("AT+MARK"), "not supported in RTC")
            refused(await device.send_command("AT+START=RTC"), "RTC start refused")
            refused(await device.send_command("AT+START=normal"), "Already recording")
            refused(await device.send_command(f"AT+DOWNLOAD={recording_session.id}"),
                    "RTC stream active")
            refused(await device.send_command("AT+WIFI=on", timeout=30),
                    "Cannot start WiFi in current state")
            refused(await device.send_command("AT+USB=on"), "recording active")

            assert data(await device.send_command("AT+PAUSE")) == {"paused": True, "stream": True}
            assert data(await device.send_command("AT+RESUME")) == {"resumed": True, "stream": True}
            refused(await device.send_command("AT+RESUME"), "Not paused")

    async def test_nothing_is_written_to_the_card(self, device: ClipDevice, commands: ClipCommands):
        before = data(await device.send_command("AT+LIST"))["total"]
        async with rtc_stream(commands) as session_id:
            await asyncio.sleep(2)
        after = data(await device.send_command("AT+LIST"))["total"]

        assert after == before
        refused(await device.send_command(f"AT+LIST={session_id}"), "Session not found")


@pytest.mark.slow
class TestWhileWifiIsOn:
    async def test_what_the_commands_say(self, device: ClipDevice, commands: ClipCommands):
        async with access_point(device, commands) as ap:
            assert (await commands.get_state()).state == "WIFI_SYNC"

            for command in ("AT+START=normal", "AT+START=enhanced"):
                refused(await device.send_command(command), "WiFi active, cannot record")
            # RTC live streaming IS allowed beside Wi-Fi (runs non-enhanced
            # so the codec fits in the heap) and stops back to WIFI_SYNC.
            rtc = ok(await device.send_command("AT+START=RTC", timeout=15))
            rtc_sid = rtc["data"]["session"]
            ok(await device.send_command(f"AT+DOWNLOAD={rtc_sid}", timeout=15))
            await asyncio.sleep(1.0)
            ok(await device.send_command("AT+STOP", timeout=15))
            assert await commands.wait_for_state("WIFI_SYNC", 5)
            refused(await device.send_command("AT+PAUSE"), "Not recording")
            refused(await device.send_command("AT+RESUME"), "Not paused")
            # MARK names the last recording: there is none after a fresh boot
            # whose earlier recordings were deleted again.
            refused_saying(await device.send_command("AT+MARK"), "No active session", "Not recording")
            refused(await device.send_command("AT+CANCEL"), "No active transfer")
            refused(await device.send_command("AT+WSCAN", timeout=15), "WiFi is running")
            # What was listed before stays readable.
            ok(await device.send_command("AT+WSCAN?", timeout=15))

            status = data(await device.send_command("AT+WIFI?"))
            assert status["running"] is True and status["ssid"] == ap["ssid"]
            again = ok(await device.send_command("AT+WIFI=on", timeout=40))
            assert again["data"]["ssid"] == ap["ssid"]      # already up: same answer

            assert data(await device.send_command("AT+WIFI=off", timeout=30)) == {"wifi": "off"}
            refused(await device.send_command("AT+WIFI=off", timeout=30), "Failed to stop")

    async def test_recording_again_after_wifi_off(self, device: ClipDevice, commands: ClipCommands):
        async with access_point(device, commands):
            refused(await device.send_command("AT+START=normal"), "WiFi active, cannot record")

        await commands.ensure_idle()
        session_id = await commands.start_recording("normal")
        assert await commands.wait_for_recording_to_start(8)
        await commands.stop_recording()
        assert await commands.wait_for_recording_to_stop(10)
        await commands.delete_session(session_id)


@pytest.mark.slow
class TestWifiScan:
    """AT+WSCAN: the networks in range, the strongest first and one per SSID,
    in pages. It is what a phone lists to set router mode
    (AT+WSTA=<ssid>,<psk>) from a choice instead of a typed name.

    A scan powers the radio for a few seconds and parks it again; the list is
    read back with AT+WSCAN?<page>. The battery floor cannot be put on the
    bench from pytest (a scan is then refused like AT+WIFI=on)."""

    FIELDS = {"ssid", "band", "ch", "rssi", "sec"}
    SECURITY = {"open", "wpa2", "wpa3", "wpa", "wep", "enterprise", "other"}

    async def every_network(self, device: ClipDevice) -> tuple[list[dict], dict]:
        """A fresh scan, then its pages until the list is complete."""
        first = data(await device.send_command("AT+WSCAN", timeout=40))
        assert {"total", "page", "per_page", "age_s", "networks"} <= set(first)
        assert first["page"] == 1 and first["age_s"] in (0, 1)
        networks = list(first["networks"])
        pages = 1
        while len(networks) < first["total"]:
            pages += 1
            page = data(await device.send_command(f"AT+WSCAN?{pages}", timeout=15))
            assert page["page"] == pages and page["total"] == first["total"]
            assert page["per_page"] == first["per_page"]
            networks += page["networks"]
        assert len(networks) == first["total"] > 0, "no network in range"
        return networks, first

    async def test_the_strongest_networks_come_in_pages(self, device: ClipDevice):
        networks, first = await self.every_network(device)

        names = [n["ssid"] for n in networks]
        assert len(set(names)) == len(names), "an SSID listed twice"
        signals = [n["rssi"] for n in networks]
        assert signals == sorted(signals, reverse=True)
        assert 1 <= first["per_page"] <= 7
        assert first["total"] <= 14, "the device keeps the 14 strongest"
        for net in networks:
            assert set(net) == self.FIELDS
            assert 0 < len(net["ssid"]) <= 32
            assert net["band"] in ("2.4", "5", "6")
            assert 1 <= net["ch"] <= 165
            assert -128 <= net["rssi"] <= 0
            assert net["sec"] in self.SECURITY

        # A list that is not full holds every network in range, the configured
        # router included. A full one keeps the strongest 14 only.
        router = data(await device.send_command("AT+WSTA?"))["ssid"]
        if router and first["total"] < 14:
            assert router in names

    async def test_a_page_rereads_the_last_scan(self, device: ClipDevice):
        sent = time.monotonic()
        await device.send_command("AT+WSCAN", timeout=40)
        scan_took = time.monotonic() - sent

        sent = time.monotonic()
        page = data(await device.send_command("AT+WSCAN?", timeout=15))
        reread_took = time.monotonic() - sent
        # No new scan: a scan brings the radio up first (seconds).
        assert reread_took < scan_took and reread_took < 3.0
        assert page["page"] == 1
        assert page["age_s"] >= 0

        # The other two readings of page 1, and the pages beyond, agree.
        for command in ("AT+WSCAN=?", "AT+WSCAN?1"):
            again = data(await device.send_command(command, timeout=15))
            assert again["networks"] == page["networks"] and again["total"] == page["total"]
        beyond = data(await device.send_command(f"AT+WSCAN?{page['total'] + 5}", timeout=15))
        assert beyond["networks"] == [] and beyond["total"] == page["total"]
        # The largest page number there is: still an answer, not a reset.
        far = data(await device.send_command("AT+WSCAN?2147483647", timeout=15))
        assert far["networks"] == [] and far["page"] == 2147483647

    async def test_only_a_page_number_is_accepted_after_the_question_mark(self, device: ClipDevice):
        for command in ("AT+WSCAN=", "AT+WSCAN=1", "AT+WSCAN=abc"):
            refused(await device.send_command(command, timeout=15), "Usage")
        # Not a number: page 1, as AT+LIST does with its page argument.
        ok(await device.send_command("AT+WSCAN?later", timeout=15))

    async def test_the_radio_is_parked_again_after_a_scan(self, device: ClipDevice,
                                                          commands: ClipCommands):
        await self.every_network(device)
        assert (await commands.get_state()).state == "IDLE"
        assert data(await device.send_command("AT+WIFI?"))["running"] is False
        assert data(await device.send_command("AT+WSTA?"))["running"] is False

    async def test_the_next_wifi_on_works_after_a_scan(self, device: ClipDevice,
                                                        commands: ClipCommands):
        """A scan ends with the radio down, as AT+WSTA=scan does; the next
        AT+WIFI=on brings it up as usual."""
        await self.every_network(device)
        async with access_point(device, commands):
            assert (await commands.get_state()).state == "WIFI_SYNC"

    async def test_a_network_whose_name_starts_with_ps_is_still_a_network(self, device: ClipDevice):
        """AT+WSTA=ps<ms> is its power-save command; a listed network whose
        name starts with "ps" must still be joinable. The password is too
        short on purpose: the device refuses before it saves anything."""
        refused(await device.send_command("AT+WSTA=psHome,short", timeout=15), "Invalid PSK")
        power_save = ok(await device.send_command("AT+WSTA=ps600", timeout=15))
        assert power_save["data"]["ps_timeout_ms"] == 600


@pytest.mark.slow
class TestWifiIdleOff:
    """The Wi-Fi closes by itself after five idle minutes on battery — one
    rule for the access point and for the router link
    (`CONFIG_CLIP_WIFI_IDLE_TIMEOUT_S`, with or without a client).

    Asking the state over BLE is not "using the Wi-Fi": these tests poll
    that way and send nothing over UDP. Not covered here, neither can be put
    on the bench from pytest: the session stays up on the charger, and
    closes after 30 s once the battery is below the Wi-Fi floor."""

    IDLE_S = 300

    async def closes_by_itself(self, device: ClipDevice, commands: ClipCommands):
        before = data(await device.send_command("AT+WSTA=diag", timeout=15))["idle_offs"]
        started = time.monotonic()

        for _ in range(40):                          # up to 400 s
            if (await commands.get_state()).state == "IDLE":
                break
            await asyncio.sleep(10)
        elapsed = time.monotonic() - started

        assert (await commands.get_state()).state == "IDLE", f"still up after {elapsed:.0f} s"
        # Polled every 10 s: the switch-off came about 300 s after the last use.
        assert self.IDLE_S - 2 <= elapsed <= self.IDLE_S + 25, f"after {elapsed:.0f} s"
        assert data(await device.send_command("AT+WIFI?"))["running"] is False
        assert data(await device.send_command("AT+WSTA=diag"))["idle_offs"] == before + 1

    async def test_the_access_point_closes_after_five_idle_minutes(self, device: ClipDevice,
                                                                  commands: ClipCommands):
        if data(await device.send_command("AT+BATT?", timeout=15))["vbus"]:
            pytest.skip("on the charger the Wi-Fi stays up")
        async with access_point(device, commands):
            await self.closes_by_itself(device, commands)

    async def test_the_router_link_closes_after_five_idle_minutes(self, device: ClipDevice,
                                                                 commands: ClipCommands):
        if not data(await device.send_command("AT+WSTA?", timeout=15))["ssid"]:
            pytest.skip("the device has no STA credentials (AT+WSTA=<ssid>,<psk>)")
        if data(await device.send_command("AT+BATT?", timeout=15))["vbus"]:
            pytest.skip("on the charger the Wi-Fi stays up")
        await commands.ensure_idle()
        assert data(await device.send_command("AT+WSTA=on", timeout=60))["mode"] == "sta"
        try:
            await self.closes_by_itself(device, commands)
        finally:
            try:
                await device.send_command("AT+WSTA=off", timeout=30)
            except Exception:  # noqa: BLE001
                pass
            await wait_idle(commands)


@pytest.mark.slow
class TestWhileTransferring:
    """A download is not a state (GSTAT says IDLE) and does not block a
    recording; the commands that would collide with it are refused. A
    command sent into a download is answered while it runs, see
    download_in_flight()."""

    async def test_a_command_is_answered_while_the_download_runs(
            self, device: ClipDevice, commands: ClipCommands, long_session):
        async with download_in_flight(device, commands, long_session):
            assert device._transfer_complete is False
            sent = time.monotonic()
            body = data(await device.send_command("AT+GSTAT", timeout=90))
            elapsed = time.monotonic() - sent
            print(f"\nAT+GSTAT answered {elapsed:.1f} s after it was sent, "
                  f"download finished meanwhile: {device._transfer_complete}")
            assert body["state"] == "IDLE" and body["recording"] is False
            assert body["session"] is None
            # Before the transfer thread stepped aside: 6.5 s, the rest of a
            # 73 KB download. The download itself is still running.
            assert elapsed < 5.0, f"answered {elapsed:.1f} s after it was sent"
            assert device._transfer_complete is False, "the download had already ended"

    async def test_a_download_of_another_session_is_refused(self, device: ClipDevice,
                                                            commands: ClipCommands,
                                                            long_session, recording_session):
        async with download_in_flight(device, commands, long_session):
            refused(await device.send_command(f"AT+DOWNLOAD={recording_session.id}",
                                              timeout=90),
                    "Transfer already in progress")

    async def test_the_running_download_asked_for_again_changes_nothing(
            self, device: ClipDevice, commands: ClipCommands, long_session):
        """A re-issued AT+DOWNLOAD of the session being downloaded answers
        ok and leaves the stream alone (it is not sent twice)."""
        async with download_in_flight(device, commands, long_session) as first:
            again = data(await device.send_command(f"AT+DOWNLOAD={long_session}", timeout=90))
            assert again["state"] == "transmitting" and again["session"] == long_session
            assert again["bytes"] == first["bytes"]

            assert await download_runs_to_the_end(device)
            starts = [f for f in device.file_frames.decoded() if f["type"] == "FILE_START"]
            assert len(starts) == 1
            assert device.file_frames.decoded()[-1]["type"] == "TRANSFER_DONE"

    async def test_deleting_the_downloaded_session_is_refused(self, device: ClipDevice,
                                                              commands: ClipCommands,
                                                              long_session):
        async with download_in_flight(device, commands, long_session):
            refused(await device.send_command(f"AT+DELETE={long_session}", timeout=90),
                    "Transfer active")
            assert (await commands.get_session_info(long_session)).files == 1   # still on the card

    async def test_a_recording_starts_during_a_download(self, device: ClipDevice,
                                                        commands: ClipCommands,
                                                        long_session):
        """Recording while a sync runs is a designed case (the files are cut
        shorter during a transfer): the state machine has no transfer gate."""
        async with download_in_flight(device, commands, long_session):
            session_id = data(await device.send_command("AT+START=normal", timeout=90))["session"]
            try:
                assert await commands.wait_for_recording_to_start(8)
                assert (await commands.get_state()).state == "RECORDING"
            finally:
                await commands.stop_recording()
                await wait_idle(commands)

        info = await commands.get_session_info(session_id)
        assert info.files == 1 and info.size > 0
        await commands.delete_session(session_id)


@pytest.mark.slow
class TestUsbAndStates:
    async def test_usb_blocks_recording_until_off(self, device: ClipDevice, commands: ClipCommands):
        if data(await device.send_command("AT+BATT?"))["vbus"]:
            pytest.skip("USB power present: enabling MSC here would expose the card")
        await commands.ensure_idle()
        try:
            assert data(await device.send_command("AT+USB=on")) == {"status": "on"}
            refused(await device.send_command("AT+START=normal"), "USB MSC active")
            assert data(await device.send_command("AT+USB?")) == {"status": "on"}
            assert data(await device.send_command("AT+USB=off")) == {"status": "off"}

            session_id = await commands.start_recording("normal")
            assert await commands.wait_for_recording_to_start(8)
            refused(await device.send_command("AT+USB=on"), "recording active")
            await commands.stop_recording()
            assert await commands.wait_for_recording_to_stop(10)
            await commands.delete_session(session_id)
        finally:
            await device.send_command("AT+USB=off", timeout=15)

    async def test_storage_query_forms_are_the_same_in_every_state(
            self, device: ClipDevice, commands: ClipCommands):
        """AT+STORAGE? used to be refused with "Use AT+STORAGE?"."""
        forms = ["AT+STORAGE?", "AT+STORAGE", "AT+STORAGE=?"]
        idle = [data(await device.send_command(f)) for f in forms]
        assert idle[0] == idle[1] == idle[2]

        async with recording(commands, settle=0.5):
            assert data(await device.send_command("AT+STORAGE?"))["mounted"] is True

        async with access_point(device, commands):
            assert data(await device.send_command("AT+STORAGE?"))["mounted"] is True


# ---------------------------------------------------------------------------
# Sequences
# ---------------------------------------------------------------------------

@pytest.mark.slow
class TestSequences:
    async def test_start_twice_pause_twice_resume_twice_stop_twice(self, device: ClipDevice,
                                                                    commands: ClipCommands):
        """Each command once does its job, twice is refused: the second one
        would act on a state that no longer exists."""
        async with recording(commands) as session_id:
            refused(await device.send_command("AT+START=normal"), "Already recording")
            assert data(await device.send_command("AT+PAUSE")) == {"paused": True}
            refused(await device.send_command("AT+PAUSE"), "Not recording")
            assert data(await device.send_command("AT+RESUME")) == {"resumed": True}
            refused(await device.send_command("AT+RESUME"), "Not paused")
            assert data(await device.send_command("AT+STOP", timeout=15))["session"] == session_id
            refused(await device.send_command("AT+STOP"), "Not recording")

        await wait_idle(commands)
        refused(await device.send_command("AT+PAUSE"), "Not recording")
        await commands.delete_session(session_id)

    async def test_record_stop_record_stop(self, device: ClipDevice, commands: ClipCommands):
        ids = []
        for _ in range(2):
            session_id = await commands.start_recording("enhanced")
            assert await commands.wait_for_recording_to_start(8)
            await asyncio.sleep(1.5)
            await commands.stop_recording()
            assert await commands.wait_for_recording_to_stop(10)
            state = await commands.get_state()
            assert state.state == "IDLE" and state.session_id is None
            ids.append(session_id)

        assert ids[0] != ids[1]
        for session_id in ids:
            info = await commands.get_session_info(session_id)
            # `mode` in session.json is the channel layout; both presets
            # record merged mono.
            assert info.files == 1 and info.channels == 1
            assert info.mode == "mono" and info.sample_rate == 16000
            assert info.size > 0 and info.synced_files == 0
            await commands.delete_session(session_id)

    async def test_wifi_then_record_then_wifi(self, device: ClipDevice, commands: ClipCommands):
        async with access_point(device, commands):
            refused(await device.send_command("AT+START=normal"), "WiFi active")
        await commands.ensure_idle()

        async with recording(commands, settle=0.5):
            refused(await device.send_command("AT+WIFI=on", timeout=30),
                    "Cannot start WiFi in current state")
            assert data(await device.send_command("AT+WIFI?"))["running"] is False
        await commands.ensure_idle()

        async with access_point(device, commands):
            pass
        await wait_idle(commands)

    async def test_rtc_then_card_recording(self, device: ClipDevice, commands: ClipCommands):
        async with rtc_stream(commands):
            pass
        await wait_idle(commands)

        session_id = await commands.start_recording("normal")
        assert await commands.wait_for_recording_to_start(8)
        await commands.stop_recording()
        await wait_idle(commands)
        info = await commands.get_session_info(session_id)
        assert info.files == 1
        await commands.delete_session(session_id)

    async def test_the_queries_answer_in_every_state(self, device: ClipDevice, commands: ClipCommands):
        queries = ["AT+GSTAT", "AT+VERSION", "AT+TIME?", "AT+BATT?", "AT+STORAGE?", "AT+DEVICE?",
                   "AT+SN?", "AT+LIST", "AT+MODE?", "AT+BRIGHTNESS?", "AT+NAME?", "AT+WIFI?",
                   "AT+WSTA?", "AT+UDP?", "AT+WIFICFG?", "AT+USB?", "AT+LOG?", "AT+PAIR?",
                   "AT+AUTODEL?"]

        async def sweep():
            started = time.monotonic()
            for command in queries:
                reply = await device.send_command(command, timeout=20)
                assert isinstance(reply, dict) and reply.get("ok") is True, (command, reply)
            return time.monotonic() - started

        await commands.ensure_idle()
        print(f"\n19 queries: IDLE {await sweep():.1f} s")
        async with recording(commands, settle=0.3):
            print(f"19 queries: RECORDING {await sweep():.1f} s")
        async with rtc_stream(commands):
            print(f"19 queries: RTC {await sweep():.1f} s")
        async with access_point(device, commands):
            print(f"19 queries: WIFI_SYNC {await sweep():.1f} s")

    async def test_setters_are_accepted_and_stick_in_every_state(
            self, device: ClipDevice, commands: ClipCommands):
        saved = {
            "mode": data(await device.send_command("AT+MODE?"))["mode"],
            "brightness": data(await device.send_command("AT+BRIGHTNESS?"))["brightness"],
        }
        try:
            for level in (0, 255):
                async with recording(commands, mode=saved["mode"], settle=0.3):
                    assert data(await device.send_command(f"AT+BRIGHTNESS={level}")) == \
                        {"brightness": level}
                    assert data(await device.send_command("AT+BRIGHTNESS?")) == \
                        {"brightness": level}
        finally:
            ok(await device.send_command(f"AT+BRIGHTNESS={saved['brightness']}"))
        assert data(await device.send_command("AT+BRIGHTNESS?"))["brightness"] == saved["brightness"]


