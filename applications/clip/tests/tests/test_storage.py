"""
Storage: AT+LIST, AT+DELETE, AT+STORAGE and what they say about a card.

Every session these tests need is recorded by the test and deleted after it,
so nothing depends on what happens to be on the card. AT+FORMAT and AT+GC
erase recordings: they run only in test_at_protocol.py behind
CLIP_TEST_DESTRUCTIVE=1.

Paging note: the syntax is ``AT+LIST?<page>&<per_page>`` with bare numbers
(``AT+LIST?page=2&50`` is read as page 0, which the device clamps to 1).
"""

import asyncio
import math
import time
from pathlib import Path

import pytest

from clip import ClipCommands, ClipDevice, FileTransfer
from clip.exceptions import CommandError
from clip.utils import validate_session_id

from .at_reply import IDLE_POWEROFF_S, back_advertising, data, ok, refused


async def total(device: ClipDevice) -> int:
    return data(await device.send_command("AT+LIST", timeout=20))["total"]


@pytest.fixture(scope="module")
async def many_sessions(device_session: ClipDevice):
    """Fourteen short recordings: at the page size the device serves (12) that
    is more than one page. Left on the card until the module ends."""
    commands = ClipCommands(device_session)
    await commands.ensure_idle()
    ids = []
    try:
        for _ in range(14):
            session_id = await commands.start_recording("normal")
            assert await commands.wait_for_recording_to_start(8)
            await asyncio.sleep(0.3)
            await commands.stop_recording()
            assert await commands.wait_for_recording_to_stop(10)
            ids.append(session_id)
            await asyncio.sleep(0.6)                 # ids are whole seconds
        assert len(set(ids)) == 14, f"session ids repeat: {ids}"
        yield ids
    finally:
        try:
            await commands.ensure_idle()
            for session_id in ids:
                await commands.delete_session(session_id)
        except Exception:
            pass


class TestList:
    async def test_first_page(self, device: ClipDevice):
        body = data(await device.send_command("AT+LIST", timeout=20))

        assert body["page"] == 1 and body["per_page"] == 10
        assert isinstance(body["total"], int) and body["total"] >= 0
        assert len(body["sessions"]) <= min(10, body["total"])
        for entry in body["sessions"]:
            assert set(entry) == {"id", "files", "size", "bookmarks"}
            assert validate_session_id(entry["id"])
            assert entry["files"] >= 1                    # empty leftovers are not listed
            assert entry["size"] > 0

    async def test_newest_first(self, device: ClipDevice, commands: ClipCommands,
                                recording_session):
        """Sorted by id, newest first, whatever else is on the card, and the
        default page is the head of that list. The test's own recording is not
        always the first entry: a clock that was once set ahead leaves
        recordings whose ids lie in the future, and they list first."""
        sessions = await commands.list_all_sessions()
        ids = [s.id for s in sessions]

        assert ids == sorted(ids, reverse=True)
        assert recording_session.id in ids

        body = data(await device.send_command("AT+LIST", timeout=20))
        assert [entry["id"] for entry in body["sessions"]] == ids[:len(body["sessions"])]

        mine = next(s for s in sessions if s.id == recording_session.id)
        assert (mine.files, mine.size, mine.bookmarks) == (1, recording_session.size, 0)

    async def test_the_served_page_size_is_never_larger_than_what_fits(self, device: ClipDevice):
        """50 asked for, fewer served: the reply has to say which."""
        body = data(await device.send_command("AT+LIST?1&50", timeout=30))

        assert 1 <= body["per_page"] < 50
        assert len(body["sessions"]) <= body["per_page"]

    async def test_pages_reach_every_recording(self, device: ClipDevice, many_sessions):
        """Page by page with the size the device serves: no recording twice,
        and the oldest ones are reachable (a loop that stopped early, or a page
        size the reply never reported, left them unsynced)."""
        first = data(await device.send_command("AT+LIST?1&50", timeout=30))
        per_page, count = first["per_page"], first["total"]
        assert first["page"] == 1 and per_page < len(many_sessions)

        seen = []
        for page in range(1, math.ceil(count / per_page) + 1):
            body = data(await device.send_command(f"AT+LIST?{page}&{per_page}", timeout=30))
            assert body["page"] == page and body["per_page"] == per_page
            assert body["total"] <= count          # a husk removed on the way only shrinks it
            seen += [s["id"] for s in body["sessions"]]

        assert len(seen) == len(set(seen)) <= count
        assert set(many_sessions) <= set(seen)

    async def test_list_all_sessions_reads_every_page(self, device: ClipDevice,
                                                      commands: ClipCommands, many_sessions):
        sessions = await commands.list_all_sessions(per_page=50)
        by_id = {s.id: s for s in sessions}

        assert len(by_id) == len(sessions)                     # no recording twice
        assert set(many_sessions) <= set(by_id)
        for session_id in many_sessions:
            assert (by_id[session_id].files, by_id[session_id].bookmarks) == (1, 0)
            assert by_id[session_id].size > 0

    async def test_page_arguments_out_of_range(self, device: ClipDevice):
        count = await total(device)

        beyond = data(await device.send_command("AT+LIST?9999&10", timeout=20))
        assert beyond == {"total": count, "page": 9999, "per_page": 10, "sessions": []}

        huge = data(await device.send_command("AT+LIST?42949674&50", timeout=20))
        assert huge["sessions"] == [] and huge["total"] == count
        # That page number once wrapped the 32-bit offset and hard-faulted.
        assert data(await device.send_command("AT+GSTAT"))["state"] == "IDLE"

        for command, page in (("AT+LIST?0&10", 1), ("AT+LIST?-1&10", 1), ("AT+LIST?x&y", 1),
                              ("AT+LIST?", 1), ("AT+LIST=?", 1), ("AT+LIST=", 1)):
            body = data(await device.send_command(command, timeout=20))
            assert body["page"] == page and body["total"] == count, command

    async def test_session_info(self, device: ClipDevice, recording_session):
        info = data(await device.send_command(f"AT+LIST={recording_session.id}", timeout=20))

        assert info == {"files": 1, "size": recording_session.size, "synced": 0,
                        "bookmarks": 0, "channels": 1, "sample_rate": 16000, "mode": "mono"}

    async def test_session_files(self, device: ClipDevice, recording_session):
        session_id = recording_session.id

        page = data(await device.send_command(f"AT+LIST={session_id}?1&10", timeout=20))
        assert page == {"total": 1, "page": 1, "per_page": 10, "files": ["0001.opus"]}

        empty = data(await device.send_command(f"AT+LIST={session_id}?2&10", timeout=20))
        assert empty == {"total": 1, "page": 2, "per_page": 10, "files": []}

        one = data(await device.send_command(f"AT+LIST={session_id}?1&1", timeout=20))
        assert one == {"total": 1, "page": 1, "per_page": 1, "files": ["0001.opus"]}

        bare = data(await device.send_command(f"AT+LIST={session_id}?", timeout=20))
        assert bare == page

    async def test_list_session_files_and_info_through_the_library(
            self, device: ClipDevice, commands: ClipCommands, recording_session):
        assert await commands.list_session_files(recording_session.id) == ["0001.opus"]
        # list_sessions() is the default page. The test's recording is on it
        # unless the card holds recordings with ids in the future (a clock
        # that was once set ahead); then it is looked up over every page.
        sessions = await commands.list_sessions()
        if recording_session.id not in {s.id for s in sessions}:
            sessions = await commands.list_all_sessions()
        mine = next(s for s in sessions if s.id == recording_session.id)
        assert (mine.id, mine.files, mine.size) == \
            (recording_session.id, 1, recording_session.size)
        info = await commands.get_session_info(recording_session.id)
        assert (info.id, info.files, info.size, info.synced_files) == \
            (recording_session.id, 1, recording_session.size, 0)
        assert (info.channels, info.sample_rate, info.mode, info.bookmarks) == \
            (1, 16000, "mono", 0)

    async def test_unknown_and_malformed_ids(self, device: ClipDevice):
        for command, word in (("AT+LIST=00000000000000", "Session not found"),
                              ("AT+LIST=abc", "Invalid session ID"),
                              ("AT+LIST=2026121002034", "Invalid session ID")):
            refused(await device.send_command(command, timeout=20), word)

        with pytest.raises(CommandError):
            await ClipCommands(device).get_session_info("00000000000000")


class TestDelete:
    async def test_create_list_delete(self, device: ClipDevice, commands: ClipCommands):
        before = await total(device)

        session_id = await commands.start_recording("normal")
        assert await commands.wait_for_recording_to_start(8)
        await commands.stop_recording()
        assert await commands.wait_for_recording_to_stop(10)
        assert await total(device) == before + 1

        assert data(await device.send_command(f"AT+DELETE={session_id}", timeout=30)) == \
            {"deleted": True}

        assert await total(device) == before
        refused(await device.send_command(f"AT+LIST={session_id}", timeout=20),
                "Session not found")

    async def test_delete_twice(self, device: ClipDevice, recording_session):
        session_id = recording_session.id
        ok(await device.send_command(f"AT+DELETE={session_id}", timeout=30))

        refused(await device.send_command(f"AT+DELETE={session_id}", timeout=30),
                "Session not found")

    async def test_bad_arguments(self, device: ClipDevice):
        for command, word in (("AT+DELETE=", "Missing session_id"),
                              ("AT+DELETE=abc", "Invalid session ID"),
                              ("AT+DELETE=00000000000000", "Session not found")):
            refused(await device.send_command(command, timeout=30), word)

    async def test_the_library_reports_a_refusal(self, device: ClipDevice,
                                                 commands: ClipCommands):
        with pytest.raises(CommandError) as failure:
            await commands.delete_session("00000000000000")

        assert "Session not found" in str(failure.value)

    async def test_deleting_one_leaves_the_others(self, device: ClipDevice,
                                                  commands: ClipCommands):
        first = await commands.start_recording("normal")
        assert await commands.wait_for_recording_to_start(8)
        await commands.stop_recording()
        assert await commands.wait_for_recording_to_stop(10)
        second = await commands.start_recording("normal")
        assert await commands.wait_for_recording_to_start(8)
        await commands.stop_recording()
        assert await commands.wait_for_recording_to_stop(10)
        assert first != second
        try:
            ok(await device.send_command(f"AT+DELETE={first}", timeout=30))

            info = await commands.get_session_info(second)
            assert info.files == 1 and info.size > 0
        finally:
            await commands.delete_session(second)


class TestStorageInfo:
    async def test_fields(self, device: ClipDevice):
        body = data(await device.send_command("AT+STORAGE?", timeout=20))

        assert body["mounted"] is True
        assert body["total_mb"] > 0
        assert body["free_mb"] > 0 and body["free_mb"] <= body["total_mb"]
        assert body["used_mb"] + body["free_mb"] <= body["total_mb"] + 1
        assert 0 <= body["used_pct"] <= 100
        assert body["recorded_mb"] >= 0
        assert isinstance(body["unsynced"], bool)

    async def test_the_same_from_every_query_form(self, device: ClipDevice):
        bodies = [data(await device.send_command(f, timeout=20))
                  for f in ("AT+STORAGE?", "AT+STORAGE", "AT+STORAGE=?")]

        assert bodies[0] == bodies[1] == bodies[2]

    async def test_set_is_refused(self, device: ClipDevice):
        refused(await device.send_command("AT+STORAGE=1"), "SET not supported")

    async def test_the_library_hands_the_reply_on(self, device: ClipDevice,
                                                  commands: ClipCommands):
        body = data(await device.send_command("AT+STORAGE?", timeout=20))

        assert await commands.get_storage_info() == body

    async def test_unsynced_follows_the_card(self, device: ClipDevice,
                                             commands: ClipCommands, tmp_path: Path):
        """What the "not synced" symbol on the display goes by. It is compared
        with what it was before: the card may hold other recordings."""
        async def unsynced():
            return data(await device.send_command("AT+STORAGE?", timeout=20))["unsynced"]

        before = await unsynced()
        assert isinstance(before, bool)

        session_id = await commands.start_recording("normal")
        try:
            assert await commands.wait_for_recording_to_start(8)
            await asyncio.sleep(1)
            await commands.stop_recording()
            assert await commands.wait_for_recording_to_stop(10)
            assert await unsynced() is True

            result = await FileTransfer(device, commands).download_session(session_id, tmp_path)
            assert result["file_count"] == 1
            # The transfer's own cleanup re-reads the card; it may still be
            # doing so when the download has returned here.
            for _ in range(20):
                if await unsynced() is before:
                    break
                await asyncio.sleep(0.5)
            assert await unsynced() is before
        finally:
            try:
                await commands.delete_session(session_id)
            except Exception:  # noqa: BLE001
                pass
        assert await unsynced() is before


class TestInterruptedRecording:
    async def test_a_recording_cut_by_a_reset_is_settled_when_it_is_listed(
            self, device: ClipDevice, commands: ClipCommands, tmp_path: Path):
        """The device was reset while it recorded: nothing closed the file,
        and session.json went on saying recording:true. Taken at face value,
        that kept the session "not synced" for good -- the symbol on the
        display, an unattended sync window at every boot -- and reported
        synced:0 after it had been synced."""
        session_id = await commands.start_recording("normal")
        assert await commands.wait_for_recording_to_start(8)
        await asyncio.sleep(2.5)
        started = time.monotonic()
        try:
            await device.send_command("AT+REBOOT", timeout=5)
        except Exception:  # noqa: BLE001
            pass                        # the link goes down while the reply is on its way
        try:
            back = await back_advertising(device.address, started)
            assert back is not None, "the device did not advertise again"
            await device.disconnect()
            await device.connect()

            info = data(await device.send_command(f"AT+LIST={session_id}", timeout=20))
            assert (info["files"], info["synced"]) == (1, 0), info
            size = info["size"]
            assert size > 0, "nothing of the recording reached the card"

            result = await FileTransfer(device, commands).download_session(session_id, tmp_path)
            assert result["file_count"] == 1
            info = data(await device.send_command(f"AT+LIST={session_id}", timeout=20))
            assert (info["files"], info["size"], info["synced"]) == (1, size, 1), info
        finally:
            try:
                if not device.is_connected:
                    await device.connect()
                await commands.delete_session(session_id)
            except Exception:  # noqa: BLE001
                pass


class TestIdlePowerOff:
    """Without an access for CONFIG_CLIP_SD_IDLE_DELAY_MS (45 s) the card is
    powered down, and the next command brings it back. The SD log keeps the
    card awake (its writes go to the card), so the test switches it off for its
    duration and puts it back."""

    @pytest.mark.slow
    async def test_the_card_comes_back_after_an_idle_power_off(
            self, device: ClipDevice, commands: ClipCommands):
        was = data(await device.send_command("AT+LOG?"))["log"]
        session_id = None
        try:
            if was != "off":
                ok(await device.send_command("AT+LOG=off"))
            await asyncio.sleep(IDLE_POWEROFF_S)

            assert "total" in data(await device.send_command("AT+LIST?1&5", timeout=30))
            session_id = await commands.start_recording("normal")
            assert await commands.wait_for_recording_to_start(8)
            await asyncio.sleep(0.5)
            await commands.stop_recording()
            assert await commands.wait_for_recording_to_stop(10)
            ids = [s["id"] for s in data(await device.send_command("AT+LIST?1&5"))["sessions"]]
            assert session_id in ids
        finally:
            if session_id is not None:
                try:
                    await commands.delete_session(session_id)
                except Exception:  # noqa: BLE001
                    pass
            if was != "off":
                await device.send_command(f"AT+LOG={was}", timeout=20)

    @pytest.mark.slow
    @pytest.mark.parametrize("mode", ["normal", "enhanced"])
    async def test_recording_prefix_after_idle(self, device: ClipDevice,
                                               commands: ClipCommands, mode: str):
        """START itself must wake the SD. Measure from the request, not its reply."""
        from .at_reply import opus_frames
        from .test_transfer import body_of, download

        await commands.ensure_idle()
        was = data(await device.send_command("AT+LOG?"))["log"]
        session_id = None
        try:
            if was != "off":
                ok(await device.send_command("AT+LOG=off"))
            await total(device)
            await asyncio.sleep(IDLE_POWEROFF_S)
            assert data(await device.send_command("AT+STORAGE?"))["mounted"] is False
            t0 = time.monotonic()
            session_id = data(await device.send_command(f"AT+START={mode}", timeout=20))["session"]
            acknowledged = time.monotonic()
            await asyncio.sleep(2)
            stopping = time.monotonic()
            stop = data(await device.send_command("AT+STOP", timeout=20))
            assert await commands.wait_for_recording_to_stop(10)
            raw = body_of(await download(device, f"AT+DOWNLOAD={session_id}"))
            frames = len(opus_frames(raw))
            elapsed = stopping - t0
            print(f"{mode} START reply {acknowledged-t0:.3f}s, elapsed {elapsed:.3f}s, "
                  f"{frames} frames, audio {frames*0.02:.3f}s")
            wake = data(await device.send_command("AT+STORAGE?"))
            print("SD wake", wake)
            assert wake["mounted"] and 1 <= wake["mount_attempts"] <= 3
            assert wake["mount_ms"] >= 100
            assert (wake["mount_error"] == 0) == (wake["mount_attempts"] == 1)
            assert frames == stop["frames"]
            # Includes BLE command latency, mic power-up and four discarded frames.
            assert abs(elapsed - frames * 0.02) < 0.50
        finally:
            if session_id:
                await commands.ensure_idle()
                await commands.delete_session(session_id)
            if was != "off":
                await device.send_command(f"AT+LOG={was}", timeout=20)
