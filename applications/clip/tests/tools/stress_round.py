#!/usr/bin/env python3
"""A stress round for one Clip over Bluetooth: every case is checked and
counted, and a failure is printed at once with what the device answered.

usage: python tests/tools/stress_round.py [--idle 45000] [--scale 1]
                                          [--groups ABCD] [--seed 1]
                                          [--addr AA:BB:CC:DD:EE:FF]

The address comes from CLIP_DEVICE_ADDRESS, or the first Clip in range is
used. **It erases the card** (AT+FORMAT, AT+PURGE), switches the SD log off
for its duration and puts it back, and turns the Wi-Fi on and off: run it on
a board whose card may be wiped.

--idle  the card's idle power-off delay of the image under test, in ms: the
         default is the firmware's (45 s); a bench image with a shorter one
         puts every command across a power cycle.
--scale  multiplies the repetitions.

The groups:

  A  recording control: a stop inside the start window, a pause at a random
     moment of the start, a stop from PAUSED, bookmarks around a pause, 20
     pause/resume toggles, 30 bookmarks in a burst, the refused sequences
     (PAUSE, RESUME, STOP, MARK out of state), 400 random commands with real
     downloads between them, a long recording with ten pauses (the duration
     counts the recorded time only), the enhanced pipeline, and an RTC stream
  B  what is refused while the Wi-Fi is up, and the Wi-Fi while a recording
     runs or is paused; downloads with the access point up
  C  the storage across the idle power-off: after a format, a purge, a
     cleanup, deletes and downloads; and commands that land on the tick
  D  Wi-Fi, storage and recording together, with the unattended-sync window

The button cannot be pressed from a bench: the double-click is stressed
through the PAUSE and RESUME events it posts. After every group the fault
record, the reset reason and the heap are compared with the first reading.
"""
import argparse
import asyncio
import json
import os
import random
import shutil
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent.parent))
from clip import ClipCommands, ClipDevice, FileTransfer  # noqa: E402
from clip.exceptions import ClipError, CommandError  # noqa: E402

ADDR = os.environ.get("CLIP_DEVICE_ADDRESS")
OUT = Path(tempfile.gettempdir()) / "clip_stress_out"
IDLE_MS = 45000
SCALE = 1.0
GROUPS = "ABCD"
STATS = {}          # case -> [passed, failed]
LINK_ERRORS = 0
BASE = {}           # the first health reading


def now():
    return time.strftime("%H:%M:%S")


def check(case, ok, detail=""):
    ok = bool(ok)
    STATS.setdefault(case, [0, 0])[0 if ok else 1] += 1
    if not ok:
        print(f"{now()} FAIL {case}: {str(detail)[:300]}", flush=True)
    return ok


def warn(note):
    """Something known (the BLE link drops on a Wi-Fi start now and then):
    counted apart from the failures."""
    STATS.setdefault(f"W {note}", [0, 0])[0] += 1
    print(f"{now()} warn: {note}", flush=True)


def n(base):
    return max(1, int(round(base * SCALE)))


class Stress:
    def __init__(self):
        self.device = ClipDevice(address=ADDR)
        self.commands = None
        self.transfer = None
        self.made = []          # every session id this run created
        self.saved_log = None

    # ---- link -------------------------------------------------------------
    async def reconnect(self):
        global LINK_ERRORS
        LINK_ERRORS += 1
        for attempt in range(8):
            try:
                await self.device.disconnect()
            except Exception:  # noqa: BLE001
                pass
            await asyncio.sleep(3 if attempt < 4 else 8)
            try:
                await self.device.connect(timeout=40, sync_time=False)
                return True
            except Exception:  # noqa: BLE001
                continue
        return False

    async def raw(self, cmd, timeout=20.0):
        """The reply as a dict; a refusal is {"ok": False, "msg": ...}. A lost
        link costs one reconnect (the device may be between Wi-Fi states)."""
        for attempt in range(2):
            try:
                reply = await self.device.send_command(cmd, timeout=timeout)
                return reply if isinstance(reply, dict) else {"ok": True, "raw": str(reply)}
            except CommandError as exc:
                return {"ok": False, "msg": exc.message}
            except Exception as exc:  # noqa: BLE001  (timeouts, bleak, link)
                if attempt == 1:
                    return {"ok": False, "msg": f"LINK {type(exc).__name__}: {exc}"[:200]}
                if not await self.reconnect():
                    return {"ok": False, "msg": f"LINK no reconnect ({type(exc).__name__})"}

    async def data(self, cmd, timeout=20.0):
        reply = await self.raw(cmd, timeout)
        return reply.get("data") if isinstance(reply.get("data"), dict) else {}

    async def state(self):
        d = await self.data("AT+GSTAT")
        return d.get("state"), d.get("recording"), d.get("session")

    async def wait_state(self, want, recording, timeout=12.0):
        t0 = time.monotonic()
        while time.monotonic() - t0 < timeout:
            try:
                d = await self.data("AT+GSTAT")
                if d.get("state") == want and bool(d.get("recording")) == recording:
                    return True
            except Exception:  # noqa: BLE001
                pass
            await asyncio.sleep(0.2)
        return False

    async def health(self, label):
        d = await self.data("AT+WSTA=diag")
        fault = d.get("fault", "?")
        resetreas = d.get("resetreas")
        heap = d.get("heap_free")
        if not BASE:
            BASE.update(fault=fault, resetreas=resetreas, heap=heap)
        check(f"H {label}: no fatal fault", fault == "", f"fault={fault!r} resetreas={resetreas}")
        check(f"H {label}: no reboot", resetreas == BASE.get("resetreas"),
              f"resetreas {BASE.get('resetreas')} -> {resetreas}")
        if isinstance(heap, int) and isinstance(BASE.get("heap"), int):
            # a Wi-Fi session leaves buffers behind: 8 KB below the first reading is a leak
            check(f"H {label}: heap back", heap >= BASE["heap"] - 8000,
                  f"heap_free {BASE['heap']} -> {heap}")
            print(f"{now()}    heap_free {heap} (first reading {BASE['heap']})", flush=True)
        return d

    # ---- building blocks --------------------------------------------------
    async def start(self):
        reply = await self.raw("AT+START=normal", 40)
        self.last_reply = reply
        if not reply.get("ok"):
            return None
        sid = reply.get("session") or (reply.get("data") or {}).get("session")
        if sid:
            self.made.append(sid)
        return sid

    async def stop(self):
        """Stop until the machine and the pipeline agree on IDLE."""
        for _ in range(3):
            await self.raw("AT+STOP", 20)
            if await self.wait_state("IDLE", False, 12):
                return True
            state, rec, _ = await self.state()
            if state == "PAUSED":
                continue
            if state == "IDLE" and not rec:
                return True
        return False

    async def record(self, secs=1.0):
        sid = await self.start()
        if sid is None:
            return None
        if not await self.wait_state("RECORDING", True, 10):
            await self.stop()
            return None
        await asyncio.sleep(secs)
        await self.stop()
        return sid

    async def listing(self):
        reply = await self.raw("AT+LIST?1&50", 40)
        if not reply.get("ok"):
            return None
        return (reply.get("data") or {}).get("sessions", [])

    async def all_sessions(self):
        """Every session on the card, page by page."""
        out, total = [], None
        for page in range(1, 40):
            reply = await self.raw(f"AT+LIST?{page}&50", 40)
            if not reply.get("ok"):
                return None
            sessions = (reply.get("data") or {}).get("sessions", [])
            total = (reply.get("data") or {}).get("total", total)
            out += sessions
            if len(sessions) < 50 or len(out) >= (total or 0):
                break
        return out

    async def download(self, sid):
        try:
            return await self.transfer.download_session(sid, OUT / sid, timeout=120)
        except Exception as exc:  # noqa: BLE001
            return {"error": f"{type(exc).__name__}: {exc}"[:200]}

    async def force_idle(self):
        for _ in range(6):
            state, rec, _ = await self.state()
            if state == "IDLE" and not rec:
                await self.raw("AT+WIFI=off", 40)
                return True
            await self.raw("AT+WIFI=off", 40)
            await self.raw("AT+STOP", 20)
            await asyncio.sleep(1.0)
        return False

    async def wifi_on(self):
        r = await self.raw("AT+WIFI=on", 60)
        if str(r.get("msg", "")).startswith("LINK"):
            warn("link lost at a Wi-Fi start (known)")
        for _ in range(20):
            if (await self.data("AT+WIFI?")).get("running"):
                return True
            await asyncio.sleep(1.0)
        return False

    async def wifi_off(self):
        r = await self.raw("AT+WIFI=off", 60)
        for _ in range(20):
            if not (await self.data("AT+WIFI?")).get("running"):
                return r.get("ok") is not False
            await asyncio.sleep(1.0)
        return False

    async def sta_off(self):
        r = await self.raw("AT+WSTA=off", 60)
        for _ in range(20):
            if not (await self.data("AT+WSTA?")).get("running"):
                return r.get("ok") is not False
            await asyncio.sleep(1.0)
        return False

    async def idle_gap(self, margin=5.0):
        """Longer than the idle power-off delay: the card is down afterwards."""
        await asyncio.sleep(IDLE_MS / 1000.0 + margin)

    # ---- A: recording control ---------------------------------------------
    async def a_start_stop_in_window(self):
        for _ in range(n(15)):
            check("A1 start answered", (await self.start()) is not None, getattr(self, "last_reply", None))
            await asyncio.sleep(random.uniform(0.0, 0.8))
            check("A1 stop inside the start window", await self.stop())
        await self.health("A1")

    async def a_pause_early(self):
        for _ in range(n(15)):
            if (await self.start()) is None:
                check("A2 start answered", False)
                continue
            await asyncio.sleep(random.uniform(0.0, 1.5))
            r = await self.raw("AT+PAUSE", 20)
            state, rec, _ = await self.state()
            if r.get("ok"):
                check("A2 paused after an early pause", state == "PAUSED" and rec, f"{state} rec={rec}")
                r2 = await self.raw("AT+RESUME", 20)
                check("A2 resumed", r2.get("ok") and (await self.state())[0] == "RECORDING", r2)
            else:
                check("A2 refused pause leaves the machine consistent",
                      state in ("IDLE", "RECORDING"), f"{state}: {r.get('msg')}")
            check("A2 stop", await self.stop())
        await self.health("A2")

    async def a_stop_while_paused(self):
        for _ in range(n(10)):
            await self.start()
            check("A3 pipeline started", await self.wait_state("RECORDING", True, 10))
            check("A3 pause", (await self.raw("AT+PAUSE", 20)).get("ok"))
            state, rec, _ = await self.state()
            check("A3 state PAUSED, pipeline still held", state == "PAUSED" and rec, f"{state} rec={rec}")
            check("A3 stop from PAUSED", await self.stop())
        await self.health("A3")

    async def a_mark_around_pause(self):
        for _ in range(n(8)):
            sid = await self.start()
            check("A4 start", sid is not None)
            check("A4 pipeline started", await self.wait_state("RECORDING", True, 10))
            marks = 0
            for _ in range(3):
                marks += 1 if (await self.raw("AT+MARK", 20)).get("ok") else 0
            check("A4 pause", (await self.raw("AT+PAUSE", 20)).get("ok"))
            for _ in range(2):
                marks += 1 if (await self.raw("AT+MARK", 20)).get("ok") else 0
            check("A4 resume", (await self.raw("AT+RESUME", 20)).get("ok"))
            marks += 1 if (await self.raw("AT+MARK", 20)).get("ok") else 0
            check("A4 stop", await self.stop())
            total = (await self.data(f"AT+MARKS={sid}")).get("total")
            check("A4 every bookmark stored", total == marks, f"{total} stored, {marks} accepted")
        await self.health("A4")

    async def a_toggle_burst(self):
        for _ in range(n(8)):
            await self.start()
            check("A5 pipeline started", await self.wait_state("RECORDING", True, 10))
            bad = []
            for i in range(20):
                r1 = await self.raw("AT+PAUSE", 20)
                await asyncio.sleep(random.uniform(0.05, 0.3))
                r2 = await self.raw("AT+RESUME", 20)
                await asyncio.sleep(random.uniform(0.05, 0.3))
                if not (r1.get("ok") and r2.get("ok")):
                    bad.append((i, r1.get("msg"), r2.get("msg")))
            check("A5 20 pause/resume toggles", not bad, bad[:3])
            reply = await self.raw("AT+STOP", 30)
            duration = (reply.get("data") or {}).get("duration")
            check("A5 kept recording through the toggles", isinstance(duration, int) and duration >= 2,
                  f"duration={duration}")
            check("A5 stop", await self.stop())
        await self.health("A5")

    async def a_mark_burst(self):
        for _ in range(n(5)):
            sid = await self.start()
            check("A6 pipeline started", await self.wait_state("RECORDING", True, 10))
            await asyncio.sleep(1.5)              # GSTAT says recording while the start is pending
            accepted = 0
            refused = []
            for _ in range(30):
                r = await self.raw("AT+MARK", 20)
                if r.get("ok"):
                    accepted += 1
                else:
                    refused.append(str(r.get("msg"))[:60])
                await asyncio.sleep(random.uniform(0.03, 0.2))
            await self.stop()
            total = (await self.data(f"AT+MARKS={sid}")).get("total")
            check("A6 30 bookmarks in a burst", accepted == 30 and total == 30,
                  f"{accepted} accepted, {total} stored, refused: {refused[:6]}")
        await self.health("A6")

    async def a_invalid_sequences(self):
        for _ in range(n(10)):
            await self.force_idle()
            for cmd in ("AT+PAUSE", "AT+RESUME", "AT+STOP", "AT+MARK"):
                r = await self.raw(cmd, 20)
                check(f"A7 {cmd} refused in IDLE", r.get("ok") is False, r)
            check("A7 still IDLE", (await self.state())[0] == "IDLE")
            await self.start()
            check("A7 pipeline started", await self.wait_state("RECORDING", True, 10))
            r = await self.raw("AT+RESUME", 20)
            check("A7 AT+RESUME refused while recording", r.get("ok") is False, r)
            check("A7 pause", (await self.raw("AT+PAUSE", 20)).get("ok"))
            r = await self.raw("AT+PAUSE", 20)
            check("A7 second AT+PAUSE refused", r.get("ok") is False, r)
            check("A7 state PAUSED", (await self.state())[0] == "PAUSED")
            check("A7 resume", (await self.raw("AT+RESUME", 20)).get("ok"))
            r = await self.raw("AT+RESUME", 20)
            check("A7 second AT+RESUME refused", r.get("ok") is False, r)
            check("A7 state RECORDING", (await self.state())[0] == "RECORDING")
            check("A7 stop", await self.stop())
        await self.health("A7")

    async def a_fuzz(self):
        ops = ["START"] * 3 + ["STOP"] * 3 + ["PAUSE"] * 4 + ["RESUME"] * 4 + ["MARK"] * 3 + \
              ["GSTAT", "LIST", "BATT", "STORAGE", "MARKS", "DOWNLOAD", "CANCEL"]
        bad = []
        steps = n(400)
        for i in range(steps):
            op = random.choice(ops)
            if op == "START":
                r = await self.raw("AT+START=normal", 40)
            elif op == "DOWNLOAD":
                # a real transfer of an earlier recording when the machine is idle,
                # the refusal of one that does not exist otherwise
                state, _, _ = await self.state()
                if state == "IDLE" and self.made:
                    pick = random.choice(self.made)
                    res = await self.download(pick)
                    if "error" in res and "not found" in str(res["error"]):
                        # a stop in the start window removed that session: a rightful refusal
                        self.made.remove(pick)
                        res = {"file_count": 0}
                    r = {"ok": isinstance(res.get("file_count"), int) and res["file_count"] >= 1,
                         "msg": res.get("error", "no files")}
                    if not r["ok"]:
                        bad.append((i, "DOWNLOAD", r["msg"]))
                else:
                    r = await self.raw("AT+DOWNLOAD=20261213000000", 40)
            elif op == "MARKS":
                r = await self.raw("AT+MARKS=20261213000000", 40)
            elif op == "LIST":
                r = await self.raw("AT+LIST?1&5", 40)
            elif op == "STORAGE":
                r = await self.raw("AT+STORAGE?", 40)
            else:
                r = await self.raw("AT+" + op, 40)
            if isinstance(r.get("ok"), bool) and r.get("ok") is False and str(r.get("msg", "")).startswith("LINK"):
                bad.append((i, op, r.get("msg")))
            state, rec, _ = await self.state()
            if state not in ("IDLE", "RECORDING", "PAUSED"):
                bad.append((i, op, f"state {state}"))
            if op == "DOWNLOAD" and state != "IDLE":
                pass                              # only started from IDLE, see below
            await asyncio.sleep(random.uniform(0.0, 1.2))
        check("A8 fuzz: link and state always consistent", not bad, f"{len(bad)} problems, first {bad[:4]}")
        check("A8 fuzz: back to IDLE", await self.force_idle())
        await self.health("A8")

    async def a_long_paused(self):
        sid = await self.start()
        check("A9 start", sid is not None)
        check("A9 pipeline started", await self.wait_state("RECORDING", True, 10))
        for i in range(10):
            await asyncio.sleep(2.0)
            check("A9 pause", (await self.raw("AT+PAUSE", 20)).get("ok"))
            await asyncio.sleep(2.0)
            check("A9 resume", (await self.raw("AT+RESUME", 20)).get("ok"))
        await asyncio.sleep(2.0)
        reply = await self.raw("AT+STOP", 30)
        duration = (reply.get("data") or {}).get("duration")
        check("A9 duration counts recorded time only (~22 s)",
              isinstance(duration, int) and 16 <= duration <= 30, f"duration={duration}")
        res = await self.download(sid)
        check("A9 downloads after 10 pauses", isinstance(res.get("file_count"), int) and res["file_count"] >= 11
              and res.get("total_size", 0) > 20000, {k: res.get(k) for k in ("file_count", "total_size", "error")})
        await self.health("A9")

    async def a_enhanced(self):
        for _ in range(n(5)):
            r = await self.raw("AT+START=enhanced", 40)
            sid = r.get("session") or (r.get("data") or {}).get("session")
            check("A10 enhanced start", r.get("ok") and sid, r)
            if sid:
                self.made.append(sid)
            check("A10 enhanced pipeline started", await self.wait_state("RECORDING", True, 12))
            await asyncio.sleep(1.0)
            check("A10 enhanced pause", (await self.raw("AT+PAUSE", 20)).get("ok"))
            await asyncio.sleep(0.5)
            check("A10 enhanced resume", (await self.raw("AT+RESUME", 20)).get("ok"))
            await asyncio.sleep(1.0)
            check("A10 enhanced stop", await self.stop())
            if sid:
                res = await self.download(sid)
                check("A10 enhanced downloads", isinstance(res.get("file_count"), int) and res["file_count"] >= 2,
                      {k: res.get(k) for k in ("file_count", "total_size", "error")})
        await self.health("A10")

    async def a_rtc(self):
        for _ in range(n(5)):
            r = await self.raw("AT+START=rtc", 40)
            check("A11 rtc start", r.get("ok"), r)
            check("A11 rtc running", await self.wait_state("RECORDING", True, 10))
            await asyncio.sleep(1.0)
            check("A11 rtc pause", (await self.raw("AT+PAUSE", 20)).get("ok"))
            await asyncio.sleep(0.5)
            check("A11 rtc resume", (await self.raw("AT+RESUME", 20)).get("ok"))
            await asyncio.sleep(1.0)
            check("A11 rtc stop", await self.stop())
        await self.health("A11")

    # ---- B: prompts and the Wi-Fi exclusion --------------------------------
    async def b_start_under_wifi(self):
        for _ in range(n(8)):
            check("B1 Wi-Fi up", await self.wifi_on())
            r = await self.raw("AT+START=normal", 40)
            check("B1 start refused while Wi-Fi is on", r.get("ok") is False and "WiFi" in str(r.get("msg")), r)
            for cmd in ("AT+STOP", "AT+MARK"):
                r = await self.raw(cmd, 20)
                check(f"B1 {cmd} refused in IDLE under Wi-Fi", r.get("ok") is False, r)
            check("B1 listing works under Wi-Fi", (await self.listing()) is not None)
            check("B1 Wi-Fi down", await self.wifi_off())
            check("B1 start works after Wi-Fi off", (await self.record(0.5)) is not None)
        await self.health("B1")

    async def b_wifi_under_recording(self):
        for _ in range(n(6)):
            await self.start()
            check("B2 pipeline started", await self.wait_state("RECORDING", True, 10))
            r = await self.raw("AT+WIFI=on", 60)
            check("B2 Wi-Fi refused while recording", r.get("ok") is False, r)
            check("B2 still recording", (await self.state())[0] == "RECORDING")
            check("B2 pause", (await self.raw("AT+PAUSE", 20)).get("ok"))
            r = await self.raw("AT+WIFI=on", 60)
            check("B2 Wi-Fi refused while paused", r.get("ok") is False, r)
            check("B2 still PAUSED", (await self.state())[0] == "PAUSED")
            check("B2 resume", (await self.raw("AT+RESUME", 20)).get("ok"))
            check("B2 stop", await self.stop())
        await self.health("B2")

    async def b_download_under_wifi(self):
        sids = []
        for _ in range(3):
            sid = await self.record(1.0)
            check("B3 recorded", sid is not None)
            if sid:
                sids.append(sid)
        check("B3 Wi-Fi up", await self.wifi_on())
        for sid in sids:
            res = await self.download(sid)
            check("B3 download over BLE with the access point up",
                  isinstance(res.get("file_count"), int) and res["file_count"] >= 1 and res.get("total_size", 0) > 0,
                  {k: res.get(k) for k in ("file_count", "total_size", "error")})
        check("B3 Wi-Fi down", await self.wifi_off())
        await self.health("B3")

    # ---- C: storage across the idle power-off -----------------------------
    async def c_after_format(self):
        r = await self.raw("AT+FORMAT", 120)
        check("C1 format", r.get("ok"), r)
        await self.idle_gap()
        sessions = await self.listing()
        check("C1 list after the idle power-off", sessions is not None and len(sessions) == 0, sessions)
        sid = await self.record(2.0)
        check("C1 record after the idle power-off", sid is not None)
        if sid:
            res = await self.download(sid)
            check("C1 download", isinstance(res.get("file_count"), int) and res["file_count"] >= 1, res.get("error"))
            check("C1 delete", (await self.raw(f"AT+DELETE={sid}", 40)).get("ok"))
        await self.health("C1")

    async def c_after_purge(self):
        for _ in range(12):
            await self.record(0.4)
        r = await self.raw("AT+PURGE", 120)
        check("C2 purge", r.get("ok") and (r.get("data") or {}).get("purged", 0) >= 12, r)
        await self.idle_gap()
        sessions = await self.listing()
        check("C2 empty after the idle power-off", sessions is not None and len(sessions) == 0, sessions)
        check("C2 record again", (await self.record(1.0)) is not None)
        check("C2 one session", len((await self.listing()) or []) == 1)
        await self.health("C2")

    async def c_after_gc(self):
        # Start from an empty card: everything the cleanup leaves must be
        # accounted for by this case alone.
        await self.raw("AT+PURGE", 120)
        sids = []
        for _ in range(12):
            sid = await self.record(0.4)
            if sid:
                sids.append(sid)
        for sid in sids:
            check("C3 download", isinstance((await self.download(sid)).get("file_count"), int))
        fresh = [await self.record(0.4) for _ in range(2)]
        r = await self.raw("AT+GC", 120)
        body = r.get("data") or {}
        check("C3 gc removed the synced ones", r.get("ok") and body.get("synced", 0) >= 12, r)
        await self.idle_gap()
        sessions = await self.listing()
        check("C3 the two unsynced survive gc and the idle power-off",
              sessions is not None and {s["id"] for s in sessions} == {s for s in fresh if s}, sessions)
        check("C3 purge", (await self.raw("AT+PURGE", 120)).get("ok"))
        await self.health("C3")

    async def c_after_delete(self):
        sids = [await self.record(0.4) for _ in range(8)]
        sids = [s for s in sids if s]
        random.shuffle(sids)
        for sid in sids:
            check("C4 delete", (await self.raw(f"AT+DELETE={sid}", 40)).get("ok"))
        await self.idle_gap()
        sessions = await self.listing()
        check("C4 empty after deletes and the idle power-off", sessions is not None and len(sessions) == 0, sessions)
        check("C4 record again", (await self.record(1.0)) is not None)
        await self.health("C4")

    async def c_downloads(self):
        sids = [await self.record(1.0) for _ in range(5)]
        sids = [s for s in sids if s]
        sizes = []
        for round_no in range(3):
            total = 0
            for sid in sids:
                res = await self.download(sid)
                check(f"C5 download (round {round_no + 1})",
                      isinstance(res.get("file_count"), int) and res["file_count"] >= 1, res.get("error"))
                total += res.get("total_size", 0) or 0
                sessions = await self.listing()
                check(f"C5 listing right after a download (round {round_no + 1})", sessions is not None)
            sizes.append(total)
        check("C5 the same bytes three times", len(sizes) == 3 and len(set(sizes)) == 1 and sizes[0] > 0, sizes)
        await self.health("C5")

    async def c_on_the_tick(self):
        idle = IDLE_MS / 1000.0
        for i in range(8):
            check("C6 listing (activity)", (await self.listing()) is not None)
            # land on the power-off tick: from just before to just after it
            await asyncio.sleep(idle + random.uniform(-0.2, 0.5))
            sessions = await self.listing()
            check("C6 listing on the tick", sessions is not None, i)
            sid = await self.record(0.5)
            check("C6 recording on the tick", sid is not None, i)
        await self.health("C6")

    # ---- D: Wi-Fi x storage x recording -----------------------------------
    async def d_sync_flow(self):
        for _ in range(n(6)):
            sid = await self.record(2.0)
            check("D1 recorded", sid is not None)
            check("D1 Wi-Fi on", await self.wifi_on())
            for _ in range(3):
                sessions = await self.listing()
                check("D1 listing under Wi-Fi", sessions is not None)
            if sid:
                res = await self.download(sid)
                check("D1 download under Wi-Fi", isinstance(res.get("file_count"), int) and res["file_count"] >= 1,
                      res.get("error"))
            check("D1 Wi-Fi off", await self.wifi_off())
            check("D1 record again", (await self.record(1.0)) is not None)
        await self.health("D1")

    async def d_upload_window(self):
        server = await self.data("AT+UDP?")
        host, port = server.get("host"), server.get("port")
        try:
            for i in range(2):
                check("D2 auto sync on", (await self.raw("AT+UDP=auto,1", 20)).get("ok"))
                r = await self.raw("AT+WSTA=on", 90)
                sta = (await self.data("AT+WSTA?")).get("running")
                check("D2 joined the router", r.get("ok") and sta, {"reply": r, "running": sta})
                r = await self.raw("AT+START=normal", 40)
                check("D2 start refused while on the router", r.get("ok") is False and "WiFi" in str(r.get("msg")), r)
                check("D2 router off", await self.sta_off())
                sid = await self.record(1.5)
                check("D2 recorded", sid is not None)
                # the upload window: the device joins by itself after the stop
                up = False
                for _ in range(30):
                    if (await self.data("AT+WSTA?")).get("running"):
                        up = True
                        break
                    await asyncio.sleep(1.0)
                check("D2 upload window opened by itself", up, i)
                r = await self.raw("AT+START=normal", 40)
                check("D2 start refused inside the upload window",
                      r.get("ok") is False and "WiFi" in str(r.get("msg")), r)
                check("D2 router off", await self.sta_off())
                check("D2 Wi-Fi is down", not (await self.data("AT+WIFI?")).get("running"))
            await self.health("D2")
        finally:
            await self.sta_off()
            await self.wifi_off()
            if host and port:
                await self.raw(f"AT+UDP={host},{port}", 20)
            await self.raw("AT+UDP=auto,0", 20)

    # ---- the round --------------------------------------------------------
    async def run(self):
        await self.device.connect(timeout=40, sync_time=False)
        self.commands = ClipCommands(self.device)
        self.transfer = FileTransfer(self.device, self.commands)
        print(f"{now()} connected; idle power-off {IDLE_MS} ms, groups {GROUPS}, scale {SCALE}", flush=True)
        self.saved_log = (await self.data("AT+LOG?")).get("log")
        await self.raw("AT+LOG=off", 20)        # the card must be free to power down
        await self.health("start")
        order = {"A": [self.a_start_stop_in_window, self.a_pause_early, self.a_stop_while_paused,
                       self.a_mark_around_pause, self.a_toggle_burst, self.a_mark_burst,
                       self.a_invalid_sequences, self.a_fuzz, self.a_long_paused,
                       self.a_enhanced, self.a_rtc],
                 "B": [self.b_start_under_wifi, self.b_wifi_under_recording, self.b_download_under_wifi],
                 "C": [self.c_after_format, self.c_after_purge, self.c_after_gc, self.c_after_delete,
                       self.c_downloads, self.c_on_the_tick],
                 "D": [self.d_sync_flow, self.d_upload_window]}
        try:
            for group in GROUPS.upper():
                for case in order[group]:
                    t0 = time.monotonic()
                    print(f"{now()} == {case.__name__}", flush=True)
                    try:
                        await case()
                    except Exception as exc:  # noqa: BLE001
                        check(case.__name__, False, f"aborted: {type(exc).__name__}: {exc}")
                    print(f"{now()}    done in {time.monotonic() - t0:.0f} s", flush=True)
        finally:
            await self.force_idle()
            await self.raw("AT+WSTA=off", 60)
            await self.raw("AT+WIFI=off", 60)
            # what the round left on the card must still download, whole
            sessions = await self.all_sessions()
            if sessions is None:
                check("Z final listing", False, "no listing")
            else:
                bad = []
                for s in sessions:
                    res = await self.download(s["id"])
                    if not (isinstance(res.get("file_count"), int) and res["file_count"] >= 1):
                        bad.append((s["id"], res.get("error")))
                check(f"Z every one of the {len(sessions)} sessions downloads", not bad, bad[:5])
            await self.health("end")
            if self.saved_log and self.saved_log != "off":
                await self.raw(f"AT+LOG={self.saved_log}", 20)
            await self.device.disconnect()

        failed = sum(f for _, f in STATS.values())
        print(f"\n{now()} SUMMARY: {sum(p for p, _ in STATS.values())} checks passed, {failed} failed, "
              f"{LINK_ERRORS} link reconnects", flush=True)
        for case in sorted(k for k in STATS if k.startswith(("A", "B", "C", "D", "Z", "H"))):
            p, f = STATS[case]
            print(f"  {'FAIL' if f else 'ok  '} {case}: {p} passed, {f} failed", flush=True)
        (OUT / "summary.json").write_text(json.dumps(STATS, indent=1))


def parse():
    global IDLE_MS, SCALE, GROUPS, ADDR, OUT
    parser = argparse.ArgumentParser(description="a stress round for one Clip")
    parser.add_argument("--idle", type=int, default=IDLE_MS,
                        help="the card's idle power-off delay of the image, in ms")
    parser.add_argument("--scale", type=float, default=SCALE, help="multiplies the repetitions")
    parser.add_argument("--groups", default=GROUPS, help="a subset of ABCD")
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--addr", default=ADDR, help="the device's Bluetooth address")
    parser.add_argument("--out", default=str(OUT), help="where the downloads go")
    args = parser.parse_args()
    IDLE_MS, SCALE, GROUPS, ADDR, OUT = args.idle, args.scale, args.groups, args.addr, Path(args.out)
    random.seed(args.seed)


if __name__ == "__main__":
    parse()
    if OUT.exists():
        shutil.rmtree(OUT, ignore_errors=True)
    OUT.mkdir(parents=True, exist_ok=True)
    asyncio.run(Stress().run())
