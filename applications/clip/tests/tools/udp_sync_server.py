#!/usr/bin/env python3
"""
UDP Sync Server for reSpeaker Clip — phone-less LAN sync.

Listens on a UDP port for "device online" announcements (frame type 0x40,
sent by the Clip whenever WiFi comes up and a sync server is configured
with `AT+UDP=<ip>,<port>`). For every device that announces itself the
server pulls its recordings with the regular UDP protocol through the
Python SDK (`clip.wifi.WiFiSync`) — same CRC32 / ACK / retransmission as
the phone app. Several devices are told apart by `dev` (chip id); each one
gets its own output directory.

Device side (since firmware 1.0.0):
  AT+UDP=<server ip>,<port>   where to announce
  AT+UDP=auto,1               join the router by itself after a recording
                               stops (and at boot), stay up for the pull
  AT+UDP?                     show the configuration
Without `auto`, a phone/user-started WiFi session announces too — the
server simply pulls whenever a device shows up.

Usage:
  python udp_sync_server.py [--port 8089] [--out recordings] [--delete]
                            [--devices id1,id2] [--poll 300] [--once]
  --delete   delete each session on the device after a successful pull
             (otherwise the card keeps filling; the device re-announces
             on every window while unsynced recordings remain)
  --poll     also poll known devices every N seconds (fallback for lost
             announcements); 0 = off
  --once     exit after the first device has been served
"""
import argparse
import json
import socket
import struct
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from clip.wifi import WiFiSync  # noqa: E402  (pure UDP; no bleak needed)

UDP_FRAME_EVENT = 0x40


def log(msg):
    print(f"[{time.strftime('%H:%M:%S')}] {msg}", flush=True)


def recv_frame(sock, bufsize=4096):
    """Return (source_ip, frame_type, payload) or None for non-frames."""
    data, addr = sock.recvfrom(bufsize)
    if len(data) < 3:
        return None
    ftype = data[0]
    length = data[1] | (data[2] << 8)
    payload = data[3:3 + length] if len(data) >= 3 + length else data[3:]
    return addr[0], ftype, payload


def parse_event(payload):
    try:
        evt = json.loads(payload.decode("utf-8", errors="replace"))
    except (json.JSONDecodeError, UnicodeDecodeError):
        return None
    return evt if isinstance(evt, dict) and evt.get("event") == "wifi" else None


class DevicePuller:
    def __init__(self, out_root: Path, delete: bool, allowed=None):
        self.out_root = out_root
        self.delete = delete
        self.allowed = set(allowed or [])
        self.known = {}            # dev -> last event
        self.lock = threading.Lock()
        self.busy = set()

    def sync(self, evt):
        dev = evt.get("dev", "unknown")
        ip = evt.get("ip") or None
        port = int(evt.get("port", 8089))
        if not ip or ip == "0.0.0.0":
            log(f"{dev}: announcement without an address, skipped")
            return False
        with self.lock:
            self.known[dev] = evt
            if dev in self.busy:
                log(f"{dev}: already being served, announcement ignored")
                return False
            self.busy.add(dev)
        try:
            return self._pull(dev, ip, port)
        finally:
            with self.lock:
                self.busy.discard(dev)

    def _pull(self, dev, ip, port):
        sync = WiFiSync(ip, port, 10.0)
        try:
            if not sync.connect():
                log(f"{dev}: cannot reach {ip}:{port}")
                return False
            sessions = sync.list_sessions()
            if not sessions:
                log(f"{dev}: no sessions listed ({ip})")
                return True
            log(f"{dev}@{ip}: {len(sessions)} session(s) on the card")
            out_dir = self.out_root / dev
            pulled = 0
            for s in sessions:
                sid = s.get("id")
                if not sid or s.get("files", 0) == 0:
                    continue
                done_ogg = out_dir / "Clip" / sid / f"{sid}.ogg"
                done_opus = out_dir / "Clip" / sid / f"{sid}.opus"
                if done_ogg.exists() or done_opus.exists():
                    if self.delete:
                        log(f"  {sid}: already here, deleting on the device")
                        sync.delete_session(sid)
                    continue
                log(f"  {sid}: pulling {s.get('size', 0)} bytes...")
                ok = sync.download_session(sid, out_dir, convert_ogg=True,
                                           delete_after=self.delete)
                pulled += 1 if ok else 0
                log(f"  {sid}: {'ok' if ok else 'FAILED'}")
            log(f"{dev}: {pulled} new session(s) pulled -> {out_dir}")
            return True
        except Exception as e:  # noqa: BLE001
            log(f"{dev}: pull failed: {type(e).__name__}: {e}")
            return False
        finally:
            try:
                sync.disconnect()
            except Exception:  # noqa: BLE001
                pass


def main():
    ap = argparse.ArgumentParser(description="UDP sync server for reSpeaker Clip")
    ap.add_argument("--port", type=int, default=8089, help="UDP port to listen on")
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--out", type=Path, default=Path("recordings"))
    ap.add_argument("--delete", action="store_true",
                    help="delete sessions on the device after a successful pull")
    ap.add_argument("--devices", default="", help="comma-separated device ids to serve (default: all)")
    ap.add_argument("--poll", type=int, default=0,
                    help="also poll known devices every N seconds (0 = off)")
    ap.add_argument("--once", action="store_true", help="exit after the first device is served")
    args = ap.parse_args()

    allowed = [d.strip() for d in args.devices.split(",") if d.strip()]
    args.out.mkdir(parents=True, exist_ok=True)
    puller = DevicePuller(args.out, args.delete, allowed)

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind((args.bind, args.port))
    sock.settimeout(1.0)
    log(f"listening on UDP {args.bind}:{args.port}, output {args.out}"
        f"{', delete after pull' if args.delete else ''}")

    served = 0
    last_poll = 0.0
    try:
        while True:
            try:
                frame = recv_frame(sock)
            except socket.timeout:
                frame = None
            if frame:
                src, ftype, payload = frame
                if ftype != UDP_FRAME_EVENT:
                    continue   # AT responses / heartbeats are not ours
                evt = parse_event(payload)
                if not evt:
                    continue
                dev = evt.get("dev", "unknown")
                log(f"event from {src}: {json.dumps(evt)[:200]}")
                if allowed and dev not in allowed:
                    log(f"{dev}: not in --devices, ignored")
                    continue
                if evt.get("status") != "on":
                    continue
                threading.Thread(target=puller.sync, args=(evt,), daemon=True).start()
                served += 1
                if args.once and served >= 1:
                    time.sleep(2)
                    break
            if args.poll and time.time() - last_poll >= args.poll:
                last_poll = time.time()
                with puller.lock:
                    pending = [e for d, e in puller.known.items() if d not in puller.busy]
                for evt in pending:
                    if evt.get("status") == "on":
                        threading.Thread(target=puller.sync, args=(evt,), daemon=True).start()
    except KeyboardInterrupt:
        log("interrupted")
    finally:
        sock.close()
    # give background pulls a moment to finish on --once
    time.sleep(1)


if __name__ == "__main__":
    sys.exit(main())
