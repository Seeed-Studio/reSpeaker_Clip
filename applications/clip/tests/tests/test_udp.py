"""
The UDP transport: AT commands and a download over Wi-Fi, and what is
specific to that path -- the reply to a command that turns the Wi-Fi off,
and who may talk to the device when a sync server is configured.

These tests need the host that runs pytest to be on the LAN the device is
on. STA mode is the case that asks nothing of the host: the device joins the
router stored with AT+WSTA and gets an address there. They run when
CLIP_TEST_UDP=1 is set and the device has STA credentials; otherwise they
are skipped. The router's credentials never appear here.

AP mode (the host joins ClipAP itself) needs a Wi-Fi client on the host: that
is a bench procedure, see docs/firmware/testing.md.

One UDP client per test: the device's UDP transport keeps a single reply
address, the sender of the last datagram, so a second client on the same
host would take the replies (and the file stream) over.
"""

import asyncio
import os
import socket
import time
from contextlib import asynccontextmanager
from pathlib import Path

import pytest

from clip import ClipCommands, ClipDevice, WiFiDevice, WiFiSync
from clip.exceptions import TimeoutError

from .at_reply import data, ok

UDP_TESTS = os.getenv("CLIP_TEST_UDP", "").lower() in ("1", "true", "yes")
STA_ON_TIMEOUT_S = 60       # 3 association attempts and DHCP (test_combinations.py: 70 for AP)
NO_REPLY_S = 4.0            # a dropped datagram: nothing comes, ever


async def wifi_status(device: ClipDevice) -> dict:
    """What the device says about Wi-Fi: the status and the diagnostics."""
    status = data(await device.send_command("AT+WIFI?", timeout=15))
    diag = data(await device.send_command("AT+WSTA=diag", timeout=15))
    return {"status": status, "heap_free": diag.get("heap_free"),
            "last_error": diag.get("supp")}


async def sta_up(device: ClipDevice, commands: ClipCommands) -> str:
    """The device on the router; answers its address there once the UDP
    port has answered. (Once, on the bench, the link was up and the port
    stayed silent; a test that then fails one by one says nothing.)"""
    await commands.ensure_idle()
    body = data(await device.send_command("AT+WSTA=on", timeout=STA_ON_TIMEOUT_S))
    assert body["mode"] == "sta", body
    ip = body["ip"]

    for _ in range(5):
        async with WiFiDevice(host=ip, timeout=3) as udp:
            try:
                data(await udp.send_command("AT+GSTAT"))
                return ip
            except TimeoutError:
                pass
        await asyncio.sleep(1)
    raise AssertionError(f"STA is up at {ip} but the UDP port does not answer: "
                         f"{await wifi_status(device)}")


async def leave_router(device: ClipDevice, commands: ClipCommands) -> None:
    try:
        await device.send_command("AT+WSTA=off", timeout=30)
    except Exception:  # noqa: BLE001
        pass
    for _ in range(40):
        if (await commands.get_state()).state == "IDLE":
            return
        await asyncio.sleep(0.25)


async def require_udp_tests(device_session: ClipDevice) -> None:
    if not UDP_TESTS:
        pytest.skip("set CLIP_TEST_UDP=1: brings the device onto the router")
    if not data(await device_session.send_command("AT+WSTA?", timeout=15))["ssid"]:
        pytest.skip("the device has no STA credentials (AT+WSTA=<ssid>,<psk>)")


@asynccontextmanager
async def sta(device_session: ClipDevice):
    """The device on the router for the body, off it on the way out: the
    link the module keeps up, if it is up, else a fresh one."""
    await require_udp_tests(device_session)
    commands = ClipCommands(device_session)
    status = data(await device_session.send_command("AT+WIFI?", timeout=15))
    if status.get("running") and status.get("mode") == "sta" and status.get("ip"):
        ip = status["ip"]
    else:
        await leave_router(device_session, commands)   # an access point, or a half-down link
        ip = await sta_up(device_session, commands)
    try:
        yield ip
    finally:
        await leave_router(device_session, commands)


@pytest.fixture(scope="module")
async def sta_module(device_session: ClipDevice, long_session):
    """The router link goes off when the module is over.

    long_session is asked for first: a recording and Wi-Fi exclude each
    other, and ClipCommands.ensure_idle() turns Wi-Fi off to reach IDLE, so
    a recording has to exist before the link does. The download test pulls
    it over UDP."""
    yield
    await leave_router(device_session, ClipCommands(device_session))


@pytest.fixture
async def sta_ip(device_session: ClipDevice, sta_module) -> str:
    """A working link for every test: what is still up from the test before,
    or a fresh one (the Wi-Fi off test takes it down)."""
    await require_udp_tests(device_session)
    status = data(await device_session.send_command("AT+WIFI?", timeout=15))
    if status.get("running") and status.get("mode") == "sta" and status.get("ip"):
        return status["ip"]
    return await sta_up(device_session, ClipCommands(device_session))


def host_address_on(ip: str) -> str:
    """This host's address on the device's LAN (the bench may have several)."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.connect((ip, 8089))
        return sock.getsockname()[0]
    finally:
        sock.close()


@asynccontextmanager
async def udp_server_set(device: ClipDevice, host: str, port: int = 8089):
    """AT+UDP pointed at ``host`` (empty: no server) for the body, and back
    where it was on the way out."""
    saved = data(await device.send_command("AT+UDP?", timeout=15))
    command = f"AT+UDP={host},{port}" if host else "AT+UDP=off"
    try:
        assert data(await device.send_command(command, timeout=15))["host"] == host
        yield saved
    finally:
        restore = [f"AT+UDP={saved['host']},{saved['port']}"] if saved["host"] else ["AT+UDP=off"]
        if saved["auto"]:
            restore.append("AT+UDP=auto,1")
        for command in restore:
            try:
                await device.send_command(command, timeout=15)
            except Exception:  # noqa: BLE001
                pass


@pytest.mark.slow
class TestAtOverUdp:
    async def test_commands_are_answered_over_udp(self, device: ClipDevice, sta_ip):
        async with WiFiDevice(host=sta_ip, timeout=10) as udp:
            body = data(await udp.send_command("AT+GSTAT"))
            assert body["state"] == "WIFI_SYNC" and body["recording"] is False
            body = data(await udp.send_command("AT+WIFI?"))
            assert (body["running"], body["mode"], body["ip"]) == (True, "sta", sta_ip)
            # In a row: the reply address follows each datagram.
            for _ in range(5):
                assert data(await udp.send_command("AT+GSTAT"))["state"] == "WIFI_SYNC"

    async def test_the_same_reply_over_udp_and_ble(self, device: ClipDevice, sta_ip):
        """A command has one answer, whatever transport it arrives on."""
        async with WiFiDevice(host=sta_ip, timeout=10) as udp:
            over_udp = ok(await udp.send_command("AT+VERSION"))
        assert over_udp == ok(await device.send_command("AT+VERSION"))

    async def test_a_recording_is_downloaded_over_udp(self, sta_ip, long_session,
                                                      commands: ClipCommands,
                                                      output_dir: Path):
        """30 s of audio, listed and pulled with the UDP file protocol
        (WiFiSync: FILE_START / DATA / FILE_END, CRC32 and ACK)."""
        sync = WiFiSync(host=sta_ip)
        assert sync.connect()
        try:
            listed = await asyncio.to_thread(sync.list_sessions)
            mine = next(s for s in listed if s["id"] == long_session)
            assert mine["files"] == 1 and mine["size"] > 60 * 1024

            assert await asyncio.to_thread(sync.download_session, long_session, output_dir, False)
        finally:
            sync.disconnect()

        folder = output_dir / "Clip" / long_session
        assert [p.name for p in folder.iterdir()] == ["0001.opus"]
        assert (folder / "0001.opus").stat().st_size == mine["size"]
        assert (await commands.get_session_info(long_session)).files == 1

    async def assert_answered_before_the_teardown(self, device_session: ClipDevice,
                                                  command: str, reply: dict) -> dict:
        """``command`` over UDP is answered while the Wi-Fi is still up, and
        the teardown follows: the device is off the router afterwards."""
        async with sta(device_session) as ip:
            commands = ClipCommands(device_session)
            async with WiFiDevice(host=ip, timeout=NO_REPLY_S) as udp:
                sent = time.monotonic()
                body = data(await udp.send_command(command, timeout=NO_REPLY_S))
                elapsed = time.monotonic() - sent
            assert body == reply
            assert elapsed < 3.0, f"answered {elapsed:.1f} s after it was sent"

            # Inside the link: leaving it (below) falls back to AP by itself.
            for _ in range(40):
                if (await commands.get_state()).state == "IDLE":
                    break
                await asyncio.sleep(0.25)
            assert (await commands.get_state()).state == "IDLE"
            status = data(await device_session.send_command("AT+WIFI?"))
            assert status["running"] is False
        return status

    async def test_wifi_sta_off_over_udp_is_answered(self, device_session: ClipDevice):
        """AT+WSTA=off got no reply over UDP: the Wi-Fi was torn down before
        the response could be sent. The reply goes out first now, and the
        teardown follows it. As over BLE, the mode falls back to AP."""
        status = await self.assert_answered_before_the_teardown(
            device_session, "AT+WSTA=off", {"mode": "ap"})
        assert status["mode"] == "ap"

    async def test_wifi_ap_off_over_udp_is_answered(self, device_session: ClipDevice):
        """AT+WIFI=off ends a session on the router the same way (it tears a
        STA session down first) and leaves the STA mode selected."""
        status = await self.assert_answered_before_the_teardown(
            device_session, "AT+WIFI=off", {"wifi": "off"})
        assert status["mode"] == "sta"


@pytest.mark.slow
class TestWhoMayTalk:
    """AT+UDP names a sync server. Over the router that is the only host the
    device obeys: the AT port has no authentication, and any other sender
    would re-point the file stream at itself. On the device's own access
    point every station has the per-device password, so there the server is
    no restriction (bench procedure for AP mode)."""

    async def test_without_a_server_any_host_is_obeyed(self, device: ClipDevice, sta_ip):
        async with udp_server_set(device, ""):
            async with WiFiDevice(host=sta_ip, timeout=NO_REPLY_S) as udp:
                assert data(await udp.send_command("AT+GSTAT"))["state"] == "WIFI_SYNC"

    async def test_the_configured_server_is_obeyed(self, device: ClipDevice, sta_ip):
        me = host_address_on(sta_ip)
        async with udp_server_set(device, me):
            async with WiFiDevice(host=sta_ip, timeout=NO_REPLY_S) as udp:
                assert data(await udp.send_command("AT+GSTAT"))["state"] == "WIFI_SYNC"

    async def test_another_host_is_not_answered_over_the_router(
            self, device: ClipDevice, sta_ip):
        """A host that is not the configured server gets no reply at all."""
        me = host_address_on(sta_ip)
        assert me != "10.1.2.3"
        async with udp_server_set(device, "10.1.2.3", 9000):
            async with WiFiDevice(host=sta_ip, timeout=NO_REPLY_S) as udp:
                with pytest.raises(TimeoutError):
                    await udp.send_command("AT+GSTAT", timeout=NO_REPLY_S)   # dropped: no reply
            # Not a dead link: the same command over BLE is answered.
            assert data(await device.send_command("AT+GSTAT", timeout=15))["state"] == "WIFI_SYNC"
