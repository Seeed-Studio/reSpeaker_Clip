"""
Offline tests: every AT response goes to the command it answers.

The Clip protocol has no request id. The device answers every command exactly
once, in order, but a card or settings write can take longer than the caller
waits — so a timed-out command leaves a reply in flight. A client that does
not keep count hands that reply to the next command, and from then on every
answer is off by one. On the bench (2026-12-10) AT+GC deleting 52 recordings
outlived its 12 s timeout, and the probe that sent it read GC's reply as the
answer to AT+MARKS, MARKS's as the answer to AT+DELETE, and so on for the rest
of the run.

These tests drive ClipDevice through its real notification handler with a fake
BLE link, so no adapter is needed.
"""

import asyncio
import json

import pytest

from clip import ClipCommands, ClipDevice
from clip.exceptions import CommandError, ConnectionError, TimeoutError

ADDRESS = "AA:BB:CC:DD:EE:FF"


class FakeLink:
    """Stands in for the bleak client: records what is written, never answers."""

    def __init__(self):
        self.is_connected = True
        self.written = []
        self.disconnect_calls = 0

    async def write_gatt_char(self, uuid, data, **kwargs):
        self.written.append(data.decode())

    async def connect(self):
        self.is_connected = True

    async def start_notify(self, uuid, callback):
        pass

    async def stop_notify(self, uuid):
        pass

    async def disconnect(self):
        self.disconnect_calls += 1
        self.is_connected = False


def make_device(resync_timeout=0.4):
    """A ClipDevice that is 'connected' through FakeLink."""
    device = ClipDevice(address=ADDRESS)
    device.client = FakeLink()
    device._connected = True
    device._loop = asyncio.get_running_loop()
    device._response_queue = asyncio.Queue()
    device.resync_timeout = resync_timeout
    return device


def device_says(device, reply, delay=0.0):
    """Feed a response the way the bleak notification thread does."""
    data = reply if isinstance(reply, bytes) else json.dumps(reply).encode()
    asyncio.get_running_loop().call_later(
        delay, device._notification_handler, None, bytearray(data))


def ask(device, command, reply, delay=0.0, timeout=1.0):
    """Queue the device's answer, then send the command."""
    device_says(device, reply, delay)
    return asyncio.wait_for(device.send_command(command, timeout=timeout), timeout + 2)


@pytest.mark.unit
class TestRepliesGoToTheirCommand:
    async def test_the_answer_is_the_one_to_the_question(self):
        device = make_device()

        reply = await ask(device, "AT+MODE?", {"ok": True, "data": {"mode": "enhanced"}})

        assert reply == {"ok": True, "data": {"mode": "enhanced"}}
        assert device.client.written == ["AT+MODE?"]
        assert device._outstanding == 0

    async def test_a_late_reply_is_not_given_to_the_next_command(self):
        """AT+GC outlives its timeout; AT+MARKS must still get its own answer."""
        device = make_device()
        device_says(device, {"ok": True, "data": {"removed": 52, "empty": 0, "synced": 52}},
                    delay=0.3)

        with pytest.raises(TimeoutError):
            await device.send_command("AT+GC", timeout=0.1)
        assert device._outstanding == 1

        # Delays are from this moment, and GC's answer is still 0.2 s away:
        # the device answers in order, MARKS cannot overtake it.
        reply = await ask(device, "AT+MARKS=20261210020000",
                          {"ok": True, "data": {"marks": [], "count": 0}}, delay=0.25)

        assert reply["data"]["count"] == 0          # not GC's {"removed": 52, ...}
        assert device.client.written == ["AT+GC", "AT+MARKS=20261210020000"]
        assert device._outstanding == 0

    async def test_the_late_reply_is_consumed_even_if_it_arrives_before_the_next_command(self):
        device = make_device()
        device_says(device, {"ok": True, "data": {"removed": 3}}, delay=0.05)

        with pytest.raises(TimeoutError):
            await device.send_command("AT+GC", timeout=0.02)
        await asyncio.sleep(0.2)                    # the reply is already queued

        reply = await ask(device, "AT+VERSION", {"ok": True, "firmware": "1.0.0"})

        assert reply == {"ok": True, "firmware": "1.0.0"}

    async def test_two_timed_out_commands_each_keep_their_place_in_line(self):
        """GC, GC, GSTAT: the device answers in that order, so the client reads
        answer 1 while waiting to send the second GC, answer 2 before GSTAT."""
        device = make_device()
        with pytest.raises(TimeoutError):
            await device.send_command("AT+GC", timeout=0.01)
        device_says(device, {"ok": True, "data": {"removed": 1}}, delay=0.1)
        with pytest.raises(TimeoutError):
            await device.send_command("AT+GC", timeout=0.01)      # sent after answer 1
        device_says(device, {"ok": True, "data": {"removed": 2}}, delay=0.15)

        reply = await ask(device, "AT+GSTAT", {"ok": True, "data": {"state": "IDLE"}}, delay=0.2)

        assert reply["data"]["state"] == "IDLE"
        assert device.client.written == ["AT+GC", "AT+GC", "AT+GSTAT"]
        assert device._outstanding == 0

    async def test_a_reply_split_over_notifications_stays_whole(self):
        """MTU 23 cuts a response into pieces; none of them is an answer."""
        device = make_device()
        loop = asyncio.get_running_loop()
        whole = json.dumps({"ok": True, "data": {"state": "RECORDING", "recording": True,
                                                 "session": "20261210020000"}}).encode()
        for n in range(0, len(whole), 20):
            loop.call_later(0.05 + 0.01 * (n // 20), device._notification_handler, None,
                            bytearray(whole[n:n + 20]))

        reply = await asyncio.wait_for(device.send_command("AT+GSTAT", timeout=2.0), 5)

        assert reply["data"]["session"] == "20261210020000"
        assert device._outstanding == 0

    async def test_events_between_request_and_answer_are_dispatched_not_returned(self):
        device = make_device()
        events = []
        device.event_callback = events.append
        device_says(device, {"event": "state", "state": "RECORDING"}, delay=0.02)
        device_says(device, {"ok": True, "data": {"session": "20261210020000", "mode": "normal"}},
                    delay=0.1)

        reply = await asyncio.wait_for(device.send_command("AT+START=normal", timeout=2.0), 5)

        assert reply["data"]["session"] == "20261210020000"
        assert [e["event"] for e in events] == ["state"]

    async def test_an_event_does_not_settle_an_outstanding_reply(self):
        device = make_device()
        device.event_callback = lambda event: None
        with pytest.raises(TimeoutError):
            await device.send_command("AT+GC", timeout=0.02)
        device_says(device, {"event": "battery", "battery": 90}, delay=0.05)
        device_says(device, {"ok": True, "data": {"removed": 9}}, delay=0.1)
        device_says(device, {"ok": True, "data": {"time": 1796868882}}, delay=0.2)

        reply = await asyncio.wait_for(device.send_command("AT+TIME=1796868882", timeout=2.0), 5)

        assert reply == {"ok": True, "data": {"time": 1796868882}}

    async def test_a_fast_repeated_command_reads_its_own_two_answers(self):
        """Two replies owed and still owed: the second command gets the second."""
        device = make_device()
        device_says(device, {"ok": True, "data": {"time": 1796868882}}, delay=0.15)
        with pytest.raises(TimeoutError):
            await device.send_command("AT+TIME=1796868882", timeout=0.02)

        reply = await ask(device, "AT+GSTAT", {"ok": True, "data": {"state": "IDLE"}}, delay=0.15)

        assert reply["data"]["state"] == "IDLE"


@pytest.mark.unit
class TestResyncBarrier:
    async def test_expect_drops_everything_older_than_the_matching_reply(self):
        """After a reconnect a command from the previous link can still answer."""
        device = make_device()
        device_says(device, {"ok": True}, delay=0.02)                      # late AT+FORMAT
        device_says(device, {"ok": True, "data": {"removed": 7}}, delay=0.05)   # late AT+GC
        device_says(device, {"ok": True, "data": {"time": 1796868882}}, delay=0.1)

        reply = await asyncio.wait_for(
            device.send_command("AT+TIME=1796868882", timeout=2.0,
                                expect=("time", 1796868882)), 5)

        assert reply == {"ok": True, "data": {"time": 1796868882}}
        assert device._outstanding == 0

    async def test_expect_accepts_an_older_echo_of_the_same_key_only_on_its_value(self):
        device = make_device()
        device_says(device, {"ok": True, "data": {"time": 1796868000}}, delay=0.02)
        device_says(device, {"ok": True, "data": {"time": 1796868882}}, delay=0.1)

        reply = await asyncio.wait_for(
            device.send_command("AT+TIME=1796868882", timeout=2.0,
                                expect=("time", 1796868882)), 5)

        assert reply["data"]["time"] == 1796868882

    async def test_settle_waits_for_what_is_owed(self):
        device = make_device()
        with pytest.raises(TimeoutError):
            await device.send_command("AT+GC", timeout=0.02)
        device_says(device, {"ok": True, "data": {"removed": 1}}, delay=0.2)

        await device.settle()

        assert device._outstanding == 0
        assert device.client.written == ["AT+GC"]


@pytest.mark.unit
class TestDeviceNeverAnswers:
    async def test_the_next_command_does_not_wait_forever_and_says_why(self):
        device = make_device(resync_timeout=0.2)
        with pytest.raises(TimeoutError):
            await device.send_command("AT+GC", timeout=0.02)

        with pytest.raises(TimeoutError) as slow:
            await device.send_command("AT+GSTAT", timeout=1.0)
        with pytest.raises(ConnectionError):
            await device.send_command("AT+GSTAT", timeout=1.0)

        assert "earlier command" in str(slow.value)
        assert device.client.written == ["AT+GC"]       # nothing else was sent

    async def test_a_new_link_starts_clean(self):
        device = make_device(resync_timeout=0.2)
        with pytest.raises(TimeoutError):
            await device.send_command("AT+GC", timeout=0.02)
        with pytest.raises(TimeoutError):
            await device.send_command("AT+GSTAT", timeout=1.0)
        with pytest.raises(ConnectionError):
            await device.send_command("AT+GSTAT", timeout=1.0)

        device._reset_link_state()
        reply = await ask(device, "AT+VERSION", {"ok": True, "firmware": "1.0.0"})

        assert reply["firmware"] == "1.0.0"

    async def test_a_truncated_answer_is_not_taken_for_one(self):
        """Half a response stays in the assembly buffer; nothing is returned."""
        device = make_device()
        device_says(device, b'{"ok":true,"data":{"time":"20', delay=0.02)

        with pytest.raises(TimeoutError):
            await device.send_command("AT+TIME=1796868882", timeout=0.1)


    async def test_a_command_nothing_would_answer_is_refused_here(self):
        """The AT queue drops an empty write and one of 256 bytes or more
        before the parser sees it (measured on the bench: no reply at all)."""
        device = make_device()

        for command in ("", "AT+NAME=" + "y" * 248, "é" * 128):
            with pytest.raises(ValueError):
                await device.send_command(command)

        assert device.client.written == [] and device._outstanding == 0

    async def test_a_command_of_255_bytes_is_sent(self):
        device = make_device()

        await ask(device, "AT+NAME=" + "y" * 247, {"ok": True, "data": {"name": "y" * 247}})

        assert len(device.client.written[0].encode()) == 255


@pytest.mark.unit
class TestCommandsTimeOutHonestly:
    """What a wrapper does when the device is slow or when it says no."""

    async def test_a_command_that_times_out_is_not_sent_again(self):
        """A second AT+START or AT+FORMAT is not harmless: no blind retry."""
        from unittest.mock import AsyncMock
        from clip.exceptions import TimeoutError as ClipTimeout

        mock_device = AsyncMock()
        mock_device.is_connected = True
        mock_device.send_command = AsyncMock(side_effect=ClipTimeout("No response to: AT+FORMAT"))
        commands = ClipCommands(mock_device)

        with pytest.raises(ClipTimeout):
            await commands.format_sd_card()

        assert mock_device.send_command.await_count == 1
        assert mock_device.send_command.await_args.args == ("AT+FORMAT", 60.0)

    async def test_recording_start_allows_slow_card_wake(self):
        from unittest.mock import AsyncMock

        device = AsyncMock()
        device.send_command.return_value = {"ok": True, "data": {"session": "20261229010000"}}
        commands = ClipCommands(device)
        commands.get_state = AsyncMock(return_value=AsyncMock(state="IDLE"))
        await commands.start_recording("normal")
        device.send_command.assert_awaited_once_with("AT+START=normal", 10.0)

    async def test_slow_commands_get_a_timeout_that_covers_them(self):
        from unittest.mock import AsyncMock

        mock_device = AsyncMock()
        mock_device.is_connected = True
        mock_device.send_command = AsyncMock(return_value={"ok": True, "data": {}})
        commands = ClipCommands(mock_device)

        await commands.wifi_on()
        await commands.delete_session("20261210020000")
        await commands.factory_reset()
        await commands.pair_reset()

        sent = [(c.args[0], c.args[1]) for c in mock_device.send_command.await_args_list]
        assert sent == [("AT+WIFI=on", 30.0), ("AT+DELETE=20261210020000", 30.0),
                        ("AT+FACTORY=confirm", 60.0), ("AT+PAIR=reset", 30.0)]

    async def test_stop_may_still_be_repeated(self):
        from unittest.mock import AsyncMock

        commands = ClipCommands(AsyncMock())
        commands._send_and_check = AsyncMock(return_value={"ok": True, "data": {"duration": 2}})

        await commands.stop_recording()

        # A second STOP is answered "No active session": harmless to repeat
        assert commands._send_and_check.await_args.kwargs["retries"] == 2

    @pytest.mark.parametrize("message", [
        "Recording save failed", "Stop timeout, save unconfirmed", "Stop busy",
    ])
    async def test_stop_does_not_hide_errors(self, message):
        from unittest.mock import AsyncMock

        device = AsyncMock()
        device.send_command.return_value = {"ok": False, "msg": message}
        with pytest.raises(CommandError) as exc:
            await ClipCommands(device).stop_recording()
        assert exc.value.message == message
        assert device.send_command.await_count == 1

    async def test_a_refused_stop_reports_stopped(self):
        from unittest.mock import AsyncMock

        commands = ClipCommands(AsyncMock())
        commands._send_and_check = AsyncMock(
            side_effect=CommandError("No active session", command="AT+STOP"))

        assert await commands.stop_recording() == {"stopped": True}


@pytest.mark.unit
class TestGettersReadWhatTheFirmwareSends:
    """Each getter against the exact reply the handler in at_commands.c builds.

    get_mode() read a top-level 'value' that the firmware never sent and
    answered 'normal' whatever the mode was; get_brightness() and
    get_pairing_status() had the same defect.
    """

    @staticmethod
    def commands_with(replies):
        from unittest.mock import AsyncMock

        mock_device = AsyncMock()
        mock_device.is_connected = True
        mock_device.send_command = AsyncMock(side_effect=lambda cmd, *_a, **_k: replies[cmd])
        return ClipCommands(mock_device)

    async def test_mode(self):
        for mode in ("enhanced", "normal"):
            commands = self.commands_with(
                {"AT+MODE?": {"ok": True, "data": {"mode": mode}}})
            assert await commands.get_mode() == mode

    async def test_brightness(self):
        commands = self.commands_with({"AT+BRIGHTNESS?": {"ok": True, "data": {"brightness": 40}}})
        assert await commands.get_brightness() == 40

    async def test_time(self):
        commands = self.commands_with({"AT+TIME?": {"ok": True, "data": {
            "time": "2026-12-10T02:45:34Z", "restored": False, "uptime": 1732}}})

        info = await commands.get_time()

        assert info == {"time": "2026-12-10T02:45:34Z", "restored": False, "uptime": 1732}

    async def test_pairing(self):
        commands = self.commands_with({"AT+PAIR?": {"ok": True, "data": {
            "value": "paired", "addr": "A2:4E:73:EF:A5:40"}}})
        assert await commands.get_pairing_status() == {
            "status": "paired", "paired": True, "address": "A2:4E:73:EF:A5:40"}

        commands = self.commands_with({"AT+PAIR?": {"ok": True, "data": {"value": "unpaired"}}})
        status = await commands.get_pairing_status()
        assert status["paired"] is False and status["address"] is None

    async def test_session_info(self):
        """AT+LIST=<id> carries the bookmark count; get_session_info() left
        SessionInfo.bookmarks at its default 0 whatever the device said."""
        commands = self.commands_with({"AT+LIST=20261210053936": {"ok": True, "data": {
            "files": 2, "size": 15069, "synced": 0, "bookmarks": 2,
            "channels": 1, "sample_rate": 16000, "mode": "mono"}}})

        info = await commands.get_session_info("20261210053936")

        assert (info.id, info.files, info.size, info.synced_files) == \
            ("20261210053936", 2, 15069, 0)
        assert (info.bookmarks, info.channels, info.sample_rate, info.mode) == \
            (2, 1, 16000, "mono")

    async def test_wifi_status(self):
        commands = self.commands_with({"AT+WIFI?": {"ok": True, "data": {
            "running": True, "ssid": "ClipAP_E1C2", "password": "12345678",
            "ip": "192.168.4.1", "port": 8089, "connected": False, "mode": "ap",
            "last_error": ""}}})

        status = await commands.get_wifi_status()

        assert status["running"] is True
        assert status["ssid"] == "ClipAP_E1C2"
        assert status["ip"] == "192.168.4.1"
        assert status["clients"] == 0

    async def test_config_dict_follows_the_device(self):
        commands = self.commands_with({
            "AT+MODE?": {"ok": True, "data": {"mode": "enhanced"}},
            "AT+BRIGHTNESS?": {"ok": True, "data": {"brightness": 128}}})

        assert await commands.get_config_dict() == {"mode": "enhanced", "brightness": 128}

    async def test_a_refusal_names_the_command(self):
        commands = self.commands_with(
            {"AT+WIFI=on": {"ok": False, "msg": "Cannot start WiFi in current state"}})

        with pytest.raises(CommandError) as refused:
            await commands.wifi_on()

        assert refused.value.command == "AT+WIFI=on"
        assert "current state" in str(refused.value)


@pytest.mark.unit
class TestTheBleakClientIsReleased:
    """A bleak client that is only forgotten keeps its D-Bus connection and the
    BlueZ notify session on it. After the next connection BlueZ reports every
    notification twice (measured on the bench: the copy comes 0.5 ms after the
    original), and the copy of one reply is taken for the answer to the next
    command. disconnect() always has to let the client go, also when the link
    went down by itself (device reboot, out of range)."""

    async def test_disconnect_releases_a_client_whose_link_already_dropped(self):
        device = make_device()
        device.client.is_connected = False          # the device rebooted

        await device.disconnect()

        assert device.client.disconnect_calls == 1
        assert device.is_connected is False

    async def test_reconnect_releases_the_previous_client_first(self, monkeypatch):
        import clip.client as client_module

        made = []

        def fake_bleak_client(address, timeout=None):
            made.append(FakeLink())
            return made[-1]

        monkeypatch.setattr(client_module, "BleakClient", fake_bleak_client)
        device = ClipDevice(address=ADDRESS)

        await device.connect(sync_time=False, lazy_device_name=True)
        old = made[-1]
        old.is_connected = False                    # the device rebooted: link gone
        # The caller notices the dead link and connects again. The flag still
        # says connected: connect() must look at the link, not at the flag.
        assert device._connected is True

        await device.connect(sync_time=False, lazy_device_name=True)

        assert len(made) == 2
        assert old.disconnect_calls == 1            # the stale session was released
        assert device.is_connected is True

    async def test_disconnect_twice_is_harmless(self):
        device = make_device()

        await device.disconnect()
        await device.disconnect()

        assert device.client.disconnect_calls == 2  # bleak's second call is a no-op
        assert device.is_connected is False
