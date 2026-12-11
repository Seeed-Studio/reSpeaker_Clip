"""Housekeeping and factory tooling: AT+GC, AT+PURGE, AT+SN."""

from __future__ import annotations

from typing import Any

import pytest

from clip import (
    CleanupResult,
    ClipClient,
    CommandError,
    DeviceIdentity,
    PurgeResult,
)

from conftest import FakeTransport


class TimedTransport(FakeTransport):
    """The offline transport, remembering the timeout of every command."""

    def __init__(self, responses: list[dict[str, Any]] | None = None) -> None:
        super().__init__(responses)
        self.timeouts: list[float] = []

    async def send_command(self, command: str, *, timeout: float) -> dict[str, Any]:
        self.timeouts.append(timeout)
        return await super().send_command(command, timeout=timeout)


@pytest.mark.asyncio
async def test_cleanup_reports_what_it_removed_and_waits_for_a_full_card() -> None:
    transport = TimedTransport([{"ok": True, "data": {"removed": 5, "empty": 2, "synced": 3}}])
    async with ClipClient(transport) as client:
        result = await client.cleanup_storage(confirm=True)
    assert transport.commands == ["AT+GC"]
    assert result == CleanupResult(removed=5, empty=2, synced=3)
    # The walk deletes each session in turn; that outlives the 10 s default
    # on a card that holds a few dozen recordings.
    assert transport.timeouts[0] >= 60.0


@pytest.mark.asyncio
async def test_purge_reports_what_it_deleted_and_waits_for_a_full_card() -> None:
    transport = TimedTransport([{"ok": True, "data": {"purged": 12, "failed": 0}}])
    async with ClipClient(transport) as client:
        result = await client.purge_sessions(confirm=True)
    assert transport.commands == ["AT+PURGE"]
    assert result == PurgeResult(purged=12, failed=0)
    assert transport.timeouts[0] >= 60.0


@pytest.mark.asyncio
async def test_cleanup_and_purge_need_a_confirmation_and_send_nothing_without_it() -> None:
    transport = FakeTransport([])
    async with ClipClient(transport) as client:
        with pytest.raises(ValueError, match="confirm=True"):
            await client.cleanup_storage()
        with pytest.raises(ValueError, match="confirm=True"):
            await client.purge_sessions()
        with pytest.raises(ValueError, match="timeout"):
            await client.purge_sessions(confirm=True, timeout=0)
    assert transport.commands == []


@pytest.mark.asyncio
async def test_a_recording_in_the_way_is_the_device_s_refusal() -> None:
    refusal = {"ok": False, "msg": "Recording active, stop first"}
    transport = FakeTransport([refusal, refusal])
    async with ClipClient(transport) as client:
        with pytest.raises(CommandError, match="Recording active"):
            await client.cleanup_storage(confirm=True)
        with pytest.raises(CommandError, match="Recording active"):
            await client.purge_sessions(confirm=True)
    assert transport.commands == ["AT+GC", "AT+PURGE"]


@pytest.mark.asyncio
async def test_the_identity_of_a_device_without_a_serial_number() -> None:
    transport = FakeTransport([{"ok": True, "data": {"mac": "FC:AB:99:44:E1:C2", "sn": None}}])
    async with ClipClient(transport) as client:
        identity = await client.device_identity()
    assert transport.commands == ["AT+SN?"]
    assert identity == DeviceIdentity(mac="FC:AB:99:44:E1:C2", serial_number=None)


@pytest.mark.asyncio
async def test_the_first_serial_number_is_written_on_its_own() -> None:
    transport = FakeTransport([{"ok": True, "data": {"sn": "SC24A03100012"}}])
    async with ClipClient(transport) as client:
        written = await client.write_serial_number("SC24A03100012")
    assert transport.commands == ["AT+SN=SC24A03100012"]
    assert written == "SC24A03100012"


@pytest.mark.parametrize("mac", ["AA:BB:CC:DD:EE:FF", "aabbccddeeff", "aa-bb-cc-dd-ee-ff"])
@pytest.mark.asyncio
async def test_a_rewrite_carries_the_device_address_in_the_form_the_device_reports(mac: str) -> None:
    transport = FakeTransport([{"ok": True, "data": {"sn": "SC24A03100042"}}])
    async with ClipClient(transport) as client:
        await client.write_serial_number("SC24A03100042", mac=mac)
    assert transport.commands == ["AT+SN=SC24A03100042,AA:BB:CC:DD:EE:FF"]


@pytest.mark.asyncio
async def test_a_rewrite_without_the_address_is_the_device_s_refusal() -> None:
    transport = FakeTransport([{"ok": False, "msg": "SN locked (rewrite needs ,<mac>)"}])
    async with ClipClient(transport) as client:
        with pytest.raises(CommandError, match="SN locked"):
            await client.write_serial_number("SC24A03100042")
    assert transport.commands == ["AT+SN=SC24A03100042"]


@pytest.mark.parametrize("value", ["", "SC 001", "SC,001", "SC/001", "SN\"001", "A" * 33, None, 12])
@pytest.mark.asyncio
async def test_a_serial_number_the_firmware_rejects_never_leaves(value: object) -> None:
    transport = FakeTransport([])
    async with ClipClient(transport) as client:
        with pytest.raises(ValueError, match="serial number"):
            await client.write_serial_number(value)  # type: ignore[arg-type]
    assert transport.commands == []


@pytest.mark.parametrize("mac", ["AA:BB:CC:DD:EE", "AA:BB:CC:DD:EE:FG", "AA BB CC DD EE FF", "AA.BB.CC.DD.EE.FF", 42])
@pytest.mark.asyncio
async def test_an_address_that_is_not_six_hex_bytes_never_leaves(mac: object) -> None:
    transport = FakeTransport([])
    async with ClipClient(transport) as client:
        with pytest.raises(ValueError, match="six hex bytes"):
            await client.write_serial_number("SC24A03100042", mac=mac)  # type: ignore[arg-type]
    assert transport.commands == []
