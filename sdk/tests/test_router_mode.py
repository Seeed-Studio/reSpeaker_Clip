"""Router mode through the client: the scan list, join, status, leave."""

from __future__ import annotations

from typing import Any

import pytest

from clip import ClipClient, CommandError, ProtocolError, WifiNetwork

from conftest import FakeTransport


class TimedTransport(FakeTransport):
    """The offline transport, remembering the timeout of every command."""

    def __init__(self, responses: list[dict[str, Any]] | None = None) -> None:
        super().__init__(responses)
        self.timeouts: list[float] = []

    async def send_command(self, command: str, *, timeout: float) -> dict[str, Any]:
        self.timeouts.append(timeout)
        return await super().send_command(command, timeout=timeout)


def network(ssid: str, band: str = "2.4", ch: int = 6, rssi: int = -50, sec: str = "wpa2") -> dict[str, Any]:
    return {"ssid": ssid, "band": band, "ch": ch, "rssi": rssi, "sec": sec}


def scan_page(number: int, total: int, *networks: dict[str, Any], age: int = 0) -> dict[str, Any]:
    return {"ok": True, "data": {"total": total, "page": number, "per_page": 7, "age_s": age,
                                 "networks": list(networks)}}


JOINED = {"ok": True, "data": {"mode": "sta", "ssid": "Office", "ip": "192.168.1.23", "port": 8089}}


@pytest.mark.asyncio
async def test_a_scan_reads_every_page_until_the_list_is_complete() -> None:
    first = [network(f"net{i}") for i in range(7)]
    second = [network(f"net{7 + i}") for i in range(5)]
    transport = TimedTransport([scan_page(1, 12, *first), scan_page(2, 12, *second, age=1)])
    async with ClipClient(transport) as client:
        networks = await client.scan_networks()
    assert [item.ssid for item in networks] == [f"net{i}" for i in range(12)]
    assert transport.commands == ["AT+WSCAN", "AT+WSCAN?2"]
    # The scan powers the radio for seconds: the first command waits it out.
    assert transport.timeouts[0] >= 20.0


@pytest.mark.asyncio
async def test_the_last_list_is_read_again_without_a_scan() -> None:
    transport = TimedTransport([scan_page(1, 1, network("ASUS_5G", band="5", ch=149, rssi=-37), age=42)])
    async with ClipClient(transport) as client:
        networks = await client.scan_networks(rescan=False)
    assert transport.commands == ["AT+WSCAN?"]
    assert networks[0].band == "5" and networks[0].channel == 149 and networks[0].rssi_dbm == -37


@pytest.mark.asyncio
async def test_a_scan_ends_when_a_page_comes_back_short() -> None:
    """The list can change under a scan's pages only by growing stale; an
    empty page must not be asked for again and again."""
    transport = TimedTransport([scan_page(1, 9, *(network(f"net{i}") for i in range(7))),
                                scan_page(2, 9)])
    async with ClipClient(transport) as client:
        networks = await client.scan_networks()
    assert len(networks) == 7
    assert transport.commands == ["AT+WSCAN", "AT+WSCAN?2"]


@pytest.mark.asyncio
async def test_a_scan_list_that_is_not_a_list_is_a_protocol_error() -> None:
    transport = TimedTransport([{"ok": True, "data": {"total": 0, "page": 1, "per_page": 7, "networks": "none"}}])
    async with ClipClient(transport) as client:
        with pytest.raises(ProtocolError, match="networks"):
            await client.scan_networks()
    assert transport.commands == ["AT+WSCAN"]


@pytest.mark.asyncio
async def test_the_devices_refusal_is_the_error() -> None:
    transport = TimedTransport([{"ok": False, "msg": "WiFi is running, turn it off first"}])
    async with ClipClient(transport) as client:
        with pytest.raises(CommandError, match="WiFi is running"):
            await client.scan_networks()


def test_what_the_security_names_mean_for_joining() -> None:
    def with_security(sec: str) -> WifiNetwork:
        return WifiNetwork.from_data(network("x", sec=sec))

    assert with_security("open").joinable and not with_security("open").needs_password
    assert with_security("wpa2").joinable and with_security("wpa2").needs_password
    for not_joinable in ("wpa3", "wpa", "wep", "enterprise", "other"):
        assert not with_security(not_joinable).joinable, not_joinable


@pytest.mark.asyncio
async def test_joining_waits_out_the_association() -> None:
    transport = TimedTransport([JOINED])
    async with ClipClient(transport) as client:
        router = await client.join_router("Office", "secret,with,commas")
    assert transport.commands == ["AT+WSTA=Office,secret,with,commas"]
    assert transport.timeouts[0] >= 40.0
    assert router.running is True and router.ssid == "Office"
    assert router.host == "192.168.1.23" and router.port == 8089


@pytest.mark.asyncio
async def test_an_open_network_is_joined_with_an_empty_password() -> None:
    for password in (None, ""):
        transport = TimedTransport([{**JOINED, "data": {**JOINED["data"], "ssid": "Cafe"}}])
        async with ClipClient(transport) as client:
            router = await client.join_router("Cafe", password)
        assert transport.commands == ["AT+WSTA=Cafe,"]
        assert router.ssid == "Cafe"


@pytest.mark.asyncio
async def test_what_the_firmware_cannot_take_is_refused_here() -> None:
    transport = TimedTransport()
    async with ClipClient(transport) as client:
        for bad_ssid in ("", "x" * 33, "a,b", 'a"b', "a\\b", "a\tb", 42):
            with pytest.raises(ValueError):
                await client.join_router(bad_ssid, "secret123")
        for bad_password in ("short", "x" * 65, "secret123\n"):
            with pytest.raises(ValueError):
                await client.join_router("Office", bad_password)
    assert transport.commands == []


@pytest.mark.asyncio
async def test_a_name_is_measured_in_bytes() -> None:
    transport = TimedTransport([{**JOINED, "data": {**JOINED["data"], "ssid": "办公室"}}])
    async with ClipClient(transport) as client:
        router = await client.join_router("办公室", "secret123")
    assert transport.commands == ["AT+WSTA=办公室,secret123"]
    assert router.ssid == "办公室"
    with pytest.raises(ValueError):
        await client.join_router("办" * 11, "secret123")   # 33 bytes


@pytest.mark.asyncio
async def test_a_failed_join_is_the_devices_stage() -> None:
    transport = TimedTransport([{"ok": False, "msg": "Failed to connect (sta:assoc=2@3,4012 rc=-116 c=1/0/3 m=0)"}])
    async with ClipClient(transport) as client:
        with pytest.raises(CommandError, match="sta:assoc=2"):
            await client.join_router("Office", "wrong-password")


@pytest.mark.asyncio
async def test_status_rejoin_and_leave() -> None:
    transport = TimedTransport([
        {"ok": True, "data": {"running": False, "mode": "ap", "ssid": "Office", "supp": "none", "last_error": ""}},
        JOINED,
        {"ok": True, "data": {"mode": "ap"}},
        {"ok": True, "data": {"running": True, "mode": "sta", "ssid": "Office", "ip": "10.0.0.9", "port": 8089,
                              "supp": "completed", "last_error": ""}},
    ])
    async with ClipClient(transport) as client:
        saved = await client.router()
        again = await client.rejoin_router()
        await client.leave_router()
        running = await client.router()
    assert saved.running is False and saved.ssid == "Office" and saved.host is None
    assert again.running is True and again.host == "192.168.1.23"
    assert running.running is True and running.host == "10.0.0.9"
    assert transport.commands == ["AT+WSTA?", "AT+WSTA=on", "AT+WSTA=off", "AT+WSTA?"]


def test_a_scan_list_can_be_chosen_from() -> None:
    """The onboarding flow's shape: filter what can be joined, sort is the device's."""
    networks = [WifiNetwork.from_data(network("A", sec="wpa3")), WifiNetwork.from_data(network("B", sec="open")),
                WifiNetwork.from_data(network("C", sec="wpa2"))]
    choices = [item for item in networks if item.joinable]
    assert [item.ssid for item in choices] == ["B", "C"]
    assert [item.needs_password for item in choices] == [False, True]
