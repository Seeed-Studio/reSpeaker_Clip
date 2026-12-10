"""
Recording control tests for reSpeaker Clip.

Tests recording commands: START, STOP, MARK, PAUSE, RESUME

Note: These tests account for the asynchronous nature of the audio thread.
State changes are not immediate - the audio thread runs independently and
takes time to start/stop recording.
"""

import pytest
import asyncio
import re
import time

from clip import ClipCommands, ClipDevice
from clip.exceptions import StateError, CommandError, ClipError


@pytest.mark.asyncio
class TestRecordingControl:
    """Test recording start/stop control."""

    async def test_start_recording_normal(self, commands: ClipCommands):
        """Should start recording in normal mode."""
        # Ensure idle first
        await commands.ensure_idle()

        session_id = await commands.start_recording("normal")

        assert session_id is not None
        assert len(session_id) == 14  # Format: YYYYMMDDHHMMSS (14 digits)

        # Wait for recording to actually start (audio thread is async)
        started = await commands.wait_for_recording_to_start(timeout=5.0)
        assert started, "Recording did not start within timeout"

        # Verify state
        state = await commands.get_state()
        assert state.state == "RECORDING"

        # Cleanup
        await commands.stop_recording()
        await commands.wait_for_recording_to_stop(timeout=5.0)

    async def test_start_recording_enhanced(self, commands: ClipCommands):
        """Should start recording in enhanced mode (mono + DSP)."""
        await commands.ensure_idle()

        session_id = await commands.start_recording("enhanced")

        assert session_id is not None
        assert len(session_id) == 14

        # Wait for recording to start
        started = await commands.wait_for_recording_to_start(timeout=5.0)
        assert started

        state = await commands.get_state()
        assert state.state == "RECORDING"

        await commands.stop_recording()
        await commands.wait_for_recording_to_stop(timeout=5.0)

    async def test_stop_recording(self, commands: ClipCommands):
        """Should stop recording and return duration."""
        await commands.ensure_idle()

        # Start recording
        await commands.start_recording("normal")
        await commands.wait_for_recording_to_start(timeout=5.0)

        # Wait a bit
        await asyncio.sleep(2)

        # Stop
        result = await commands.stop_recording()

        assert "duration" in result
        assert result["duration"] >= 2  # At least 2 seconds

        # Wait for recording to actually stop (audio thread cleanup)
        stopped = await commands.wait_for_recording_to_stop(timeout=5.0)
        assert stopped, "Recording did not stop within timeout"

        # Verify state
        state = await commands.get_state()
        assert state.state == "IDLE"

    async def test_start_while_recording_fails(self, commands: ClipCommands):
        """Should fail to start if already recording."""
        await commands.ensure_idle()

        # First start
        await commands.start_recording("normal")
        await commands.wait_for_recording_to_start(timeout=5.0)

        # Second start should fail
        with pytest.raises(StateError):
            await commands.start_recording("normal")

        # Cleanup
        await commands.stop_recording()
        await commands.wait_for_recording_to_stop(timeout=5.0)


@pytest.mark.asyncio
class TestBookmarks:
    """Test bookmark functionality."""

    async def test_add_bookmark(self, commands: ClipCommands):
        """Should add bookmark during recording."""
        await commands.ensure_idle()

        # Start recording
        await commands.start_recording("normal")
        await commands.wait_for_recording_to_start(timeout=5.0)

        # Wait a bit
        await asyncio.sleep(1)

        # Add bookmark
        bookmark = await commands.add_bookmark()

        assert bookmark.offset > 0

        # Cleanup
        await commands.stop_recording()
        await commands.wait_for_recording_to_stop(timeout=5.0)

    async def test_add_multiple_bookmarks(self, commands: ClipCommands):
        """Should add multiple bookmarks."""
        await commands.ensure_idle()

        await commands.start_recording("normal")
        await commands.wait_for_recording_to_start(timeout=5.0)

        bookmarks = []
        for i in range(3):
            await asyncio.sleep(0.5)
            bm = await commands.add_bookmark()
            bookmarks.append(bm)

        assert len(bookmarks) == 3
        # Offsets should be increasing
        assert bookmarks[0].offset < bookmarks[1].offset < bookmarks[2].offset

        await commands.stop_recording()
        await commands.wait_for_recording_to_stop(timeout=5.0)

    async def test_bookmark_when_not_recording(self, commands: ClipCommands):
        """Should fail to add bookmark when not recording."""
        await commands.ensure_idle()

        with pytest.raises((StateError, CommandError)):
            await commands.add_bookmark()


@pytest.mark.asyncio
class TestStateTransitions:
    """Test state machine transitions."""

    async def test_idle_to_recording(self, commands: ClipCommands):
        """Should transition from IDLE to RECORDING."""
        await commands.ensure_idle()

        state = await commands.get_state()
        assert state.state == "IDLE"

        await commands.start_recording("normal")
        await commands.wait_for_recording_to_start(timeout=5.0)

        state = await commands.get_state()
        assert state.state == "RECORDING"

        await commands.stop_recording()
        await commands.wait_for_recording_to_stop(timeout=5.0)

    async def test_recording_to_idle(self, commands: ClipCommands):
        """Should transition from RECORDING to IDLE."""
        await commands.ensure_idle()
        await commands.start_recording("normal")
        await commands.wait_for_recording_to_start(timeout=5.0)

        await commands.stop_recording()

        # Wait for the transition to complete
        stopped = await commands.wait_for_recording_to_stop(timeout=5.0)
        assert stopped, "Did not transition to IDLE state"

        state = await commands.get_state()
        assert state.state == "IDLE"
        assert state.recording is False, "microphone still running on an IDLE device"

    async def test_stop_in_the_start_window_stops_the_microphone(self, commands, device):
        """AT+STOP sent while the start is still initialising must stop it.

        The state machine says RECORDING as soon as it accepts AT+START, but
        the microphone pipeline needs up to ~1.5 s (haptic quiet, mic, encoder,
        DMIC) before it really runs. A STOP inside that window used to commit
        IDLE and leave the pipeline recording: GSTAT reported recording:true
        on an IDLE device, and every later START answered "Audio module
        busy" until the next STOP. Regression test for that.
        """
        created = []
        try:
            for _ in range(3):            # the window is time-dependent: repeat it
                await commands.ensure_idle()
                await device.send_command("AT+START=normal")
                stopped = await device.send_command("AT+STOP")   # no wait in between
                assert stopped.get("ok") is True
                created.append(stopped.get("data", {}).get("session"))

                # Past the whole start window: nothing may be recording.
                await asyncio.sleep(2.5)
                state = await commands.get_state()
                assert state.state == "IDLE"
                assert state.recording is False, "microphone still running after AT+STOP"

                # A stop that caught the start before any audio was written
                # leaves no empty session on the card.
                if stopped["data"].get("total_size") == 0:
                    listed = [s.id for s in await commands.list_all_sessions()]
                    assert stopped["data"].get("session") not in listed

                # And the device is usable again right away.
                created.append(await commands.start_recording("normal"))
                assert await commands.wait_for_recording_to_start(timeout=5.0)
                await commands.stop_recording()
                assert await commands.wait_for_recording_to_stop(timeout=5.0)
        finally:
            for session_id in created:
                if session_id:
                    try:
                        await commands.delete_session(session_id)
                    except ClipError:
                        pass

    async def test_wait_for_state(self, commands: ClipCommands):
        """Should wait for specific state."""
        await commands.ensure_idle()

        # Start recording and wait for RECORDING state
        await commands.start_recording("normal")
        result = await commands.wait_for_state("RECORDING", timeout=5.0)
        assert result is True

        # Stop and wait for IDLE state
        await commands.stop_recording()
        result = await commands.wait_for_state("IDLE", timeout=5.0)
        assert result is True

    async def test_wifi_refused_while_paused(self, commands: ClipCommands, device):
        """Wi-Fi must stay off while a recording is paused.

        PAUSED used to accept WIFI_ON. Once that Wi-Fi session ended the
        device was back in IDLE with the microphone pipeline still paused:
        the button could neither start (already recording) nor stop (IDLE)
        a recording, and only AT+STOP recovered.
        """
        await commands.ensure_idle()
        await commands.start_recording("normal")
        await commands.wait_for_recording_to_start(timeout=5.0)
        try:
            assert await commands.pause_recording()
            assert await commands.wait_for_state("PAUSED", timeout=5.0)

            with pytest.raises(CommandError) as refused:
                await commands.wifi_on()
            # the state is the reason, not a low battery
            assert "current state" in str(refused.value)
            assert (await commands.get_state()).state == "PAUSED"

            # The recording is untouched, and Wi-Fi stays refused while it runs
            assert await commands.resume_recording()
            assert (await commands.get_state()).state == "RECORDING"
            with pytest.raises(CommandError):
                await commands.wifi_on()
        finally:
            # AT+STOP also recovers the old firmware, where wifi_on() above
            # succeeded: the state machine is then in IDLE while the pipeline
            # is still paused, which ensure_idle() cannot clear.
            for command in ("AT+WIFI=off", "AT+STOP"):
                try:
                    await device.send_command(command)
                except ClipError:
                    pass
            await commands.wait_for_recording_to_stop(timeout=5.0)


@pytest.mark.asyncio
class TestRecordingDuration:
    """Test recording duration tracking."""

    async def test_short_recording_duration(self, commands: ClipCommands):
        """Should track short recording duration accurately."""
        await commands.ensure_idle()

        await commands.start_recording("normal")
        await commands.wait_for_recording_to_start(timeout=5.0)
        await asyncio.sleep(3)

        result = await commands.stop_recording()
        await commands.wait_for_recording_to_stop(timeout=5.0)

        # Duration should be approximately 3 seconds (allow 1s tolerance for async processing)
        assert result.get("duration", 0) >= 2.0  # At least 2 seconds

    async def test_session_id_format(self, commands: ClipCommands):
        """Should generate properly formatted session IDs."""
        await commands.ensure_idle()

        session_id = await commands.start_recording("normal")

        # Format: YYYYMMDDHHMMSS (14 digits, no underscore)
        assert re.match(r'^\d{14}$', session_id)

        await commands.stop_recording()
        await commands.wait_for_recording_to_stop(timeout=5.0)

    async def test_concurrent_session_prevention(self, commands: ClipCommands):
        """Should prevent starting multiple sessions."""
        await commands.ensure_idle()

        session1 = await commands.start_recording("normal")
        await commands.wait_for_recording_to_start(timeout=5.0)

        # Trying to start another should fail
        with pytest.raises(StateError):
            await commands.start_recording("normal")

        # Session ID should remain the same
        state = await commands.get_state()
        assert state.session_id == session1

        await commands.stop_recording()
        await commands.wait_for_recording_to_stop(timeout=5.0)


class TestSessionIds:
    async def test_two_starts_in_one_second_get_two_sessions(self, device: ClipDevice,
                                                             commands: ClipCommands):
        """The session id is the start second. Two recordings that begin in
        the same second -- a stop in the start window, then a start -- shared
        one session tree, and the second wrote over the first. An id is never
        at or before the previous one of the same boot while the clock stands
        still; a clock that was set to another time (more than two minutes
        back, or ahead) is followed again."""
        made = []
        base = 1900000000                        # 2030-03-17T17:46:40Z

        def stamp(offset):
            """The id the clock minted `offset` seconds after `base`."""
            return int(time.strftime("%Y%m%d%H%M%S", time.gmtime(base + offset)))

        try:
            await commands.set_time(base)
            first = await commands.start_recording("normal")
            made.append(first)
            assert await commands.wait_for_recording_to_start(8)
            await commands.stop_recording()
            assert await commands.wait_for_recording_to_stop(10)
            # The clock ran on while the time was being set and the start
            # was prepared: under a second (a plain append) to a few seconds
            # if that save compacted the settings file.
            assert stamp(0) <= int(first) <= stamp(12), first

            # Half a minute back (the phone set the time again): still newer
            # than the previous recording.
            await commands.set_time(base - 30)
            second = await commands.start_recording("normal")
            made.append(second)
            assert await commands.wait_for_recording_to_start(8)
            await commands.stop_recording()
            assert await commands.wait_for_recording_to_stop(10)
            assert int(second) == int(first) + 1, (first, second)

            # Two separate recordings, each with its own audio.
            for session_id in (first, second):
                info = await commands.get_session_info(session_id)
                assert info.files == 1 and info.size > 0, (session_id, info)

            # A quarter of an hour back is another time (a wrong clock was
            # corrected): it is followed again.
            await commands.set_time(base - 900)
            third = await commands.start_recording("normal")
            made.append(third)
            assert await commands.wait_for_recording_to_start(8)
            await commands.stop_recording()
            assert await commands.wait_for_recording_to_stop(10)
            assert stamp(-900) <= int(third) <= stamp(-888), third

            # An hour ahead: the clock is followed again.
            await commands.set_time(base + 3600)
            fourth = await commands.start_recording("normal")
            made.append(fourth)
            assert await commands.wait_for_recording_to_start(8)
            await commands.stop_recording()
            assert await commands.wait_for_recording_to_stop(10)
            assert int(fourth) >= stamp(3600) and fourth > third, fourth
        finally:
            await commands.ensure_idle()
            await commands.set_time(int(time.time()))
            for session_id in made:
                try:
                    await commands.delete_session(session_id)
                except Exception:
                    pass
