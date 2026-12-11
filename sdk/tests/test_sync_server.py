"""A sync server on the LAN: read it, name it, unattended sync, clear it."""

from __future__ import annotations

from typing import Any

import pytest

from clip import ClipClient, CommandError, SyncServer

from conftest import FakeTransport


def server(host: str = "", port: int = 8089, auto: bool = False) -> dict[str, Any]:
    return {"ok": True, "data": {"host": host, "port": port, "auto": auto, "window_s": 90}}


@pytest.mark.asyncio
async def test_a_device_without_a_server_has_none() -> None:
    transport = FakeTransport([server()])
    async with ClipClient(transport) as client:
        named = await client.sync_server()
    assert named == SyncServer(host=None, port=8089, auto=False, window_seconds=90)
    assert transport.commands == ["AT+UDP?"]


@pytest.mark.asyncio
async def test_a_server_is_named_with_its_port_and_the_answer_is_what_the_device_kept() -> None:
    transport = FakeTransport([server("192.168.199.10", 9000)])
    async with ClipClient(transport) as client:
        named = await client.set_sync_server("192.168.199.10", 9000)
    assert transport.commands == ["AT+UDP=192.168.199.10,9000"]
    assert named.host == "192.168.199.10" and named.port == 9000


@pytest.mark.asyncio
async def test_the_port_is_the_device_s_own_by_default() -> None:
    transport = FakeTransport([server("192.168.199.10")])
    async with ClipClient(transport) as client:
        await client.set_sync_server("192.168.199.10")
    assert transport.commands == ["AT+UDP=192.168.199.10,8089"]


@pytest.mark.parametrize("host", ["192.168.4", "256.1.1.1", "01.2.3.4", "1.2.3.4.5", " 1.2.3.4",
                                  "clip-server", "localhost", "", None, 0x7F000001])
@pytest.mark.asyncio
async def test_an_address_that_is_not_dotted_decimal_never_leaves(host: object) -> None:
    """The firmware's parser reads four octets and nothing else; a name it
    would reject, or read as another address, is refused here first."""
    transport = FakeTransport([])
    async with ClipClient(transport) as client:
        with pytest.raises(ValueError, match="IPv4"):
            await client.set_sync_server(host)  # type: ignore[arg-type]
    assert transport.commands == []


@pytest.mark.parametrize("port", [0, -1, 65536, "8089", 8089.0, True, None])
@pytest.mark.asyncio
async def test_a_port_out_of_range_never_leaves(port: object) -> None:
    transport = FakeTransport([])
    async with ClipClient(transport) as client:
        with pytest.raises(ValueError, match="port"):
            await client.set_sync_server("192.168.199.10", port)  # type: ignore[arg-type]
    assert transport.commands == []


@pytest.mark.asyncio
async def test_unattended_sync_is_switched_with_the_saved_network() -> None:
    transport = FakeTransport([server("192.168.199.10", auto=True)])
    async with ClipClient(transport) as client:
        named = await client.set_unattended_sync(True)
    assert transport.commands == ["AT+UDP=auto,1"]
    assert named.auto is True


@pytest.mark.asyncio
async def test_unattended_sync_takes_a_bool_and_nothing_else() -> None:
    transport = FakeTransport([])
    async with ClipClient(transport) as client:
        with pytest.raises(ValueError, match="bool"):
            await client.set_unattended_sync(1)  # type: ignore[arg-type]
    assert transport.commands == []


@pytest.mark.asyncio
async def test_unattended_sync_without_a_server_is_the_device_s_refusal() -> None:
    transport = FakeTransport([{"ok": False, "msg": "No server, use AT+UDP=<ip>,<port> first"}])
    async with ClipClient(transport) as client:
        with pytest.raises(CommandError, match="No server"):
            await client.set_unattended_sync(True)
    assert transport.commands == ["AT+UDP=auto,1"]


@pytest.mark.asyncio
async def test_clearing_the_server_switches_unattended_sync_off_too() -> None:
    transport = FakeTransport([server("", port=9000)])
    async with ClipClient(transport) as client:
        named = await client.clear_sync_server()
    assert transport.commands == ["AT+UDP=off"]
    assert named.host is None and named.auto is False
