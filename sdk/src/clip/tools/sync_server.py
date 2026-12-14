"""Run a phone-less LAN UDP sync server for reSpeaker Clip devices."""

from __future__ import annotations

import argparse
import asyncio
from pathlib import Path
import time

from ..sync_server import DeviceAnnouncement, LanSyncServer, SyncOutcome
from ..transports.udp import DEFAULT_PORT


def _ts() -> str:
    return time.strftime("%H:%M:%S")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="0.0.0.0", help="local address to bind (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help=f"UDP listen port (default: {DEFAULT_PORT})")
    parser.add_argument("--output", "--out", dest="output", type=Path, default=Path("recordings"),
                        help="root directory for downloaded recordings (default: recordings)")
    parser.add_argument("--delete", action="store_true",
                        help="delete each session on the Clip after a verified download")
    parser.add_argument("--close-wifi", action="store_true",
                        help="send AT+WSTA=off right after a clean sync to save device battery")
    parser.add_argument("--devices", default="",
                        help="comma-separated allowlist of device IDs (dev) or serial numbers (sn)")
    parser.add_argument("--cooldown", type=float, default=10.0,
                        help="seconds to ignore duplicate announcements per device (default: 10)")
    parser.add_argument("--poll", type=float, default=0.0,
                        help="fallback poll interval in seconds for known devices (0 = off)")
    parser.add_argument("--timeout", type=float, default=300.0,
                        help="per-session transfer timeout in seconds (default: 300)")
    parser.add_argument("--once", action="store_true",
                        help="exit after the first device sync completes")
    return parser


def _print_announcement(ann: DeviceAnnouncement) -> None:
    extra = f" sessions={ann.sessions}" if ann.sessions is not None else ""
    bat = f" bat={ann.battery_percent}%" if ann.battery_percent is not None else ""
    print(
        f"[{_ts()}] {ann.dev} ({ann.target_ip}:{ann.port}, {ann.mode}) "
        f"wifi={ann.status}{extra}{bat}",
        flush=True,
    )


def _print_outcome(outcome: SyncOutcome) -> None:
    parts = [f"pulled={len(outcome.pulled)}"]
    if outcome.skipped:
        parts.append(f"skipped={len(outcome.skipped)}")
    if outcome.deleted:
        parts.append(f"deleted={len(outcome.deleted)}")
    if outcome.closed_wifi:
        parts.append("wifi=closed")
    if outcome.errors:
        parts.append(f"errors={len(outcome.errors)}")
    print(f"[{_ts()}] synced {outcome.dev} ({outcome.ip}): {', '.join(parts)}", flush=True)
    for err in outcome.errors:
        print(f"[{_ts()}]   error: {err}", flush=True)


async def run(args: argparse.Namespace) -> int:
    allowed = {item.strip() for item in args.devices.split(",") if item.strip()} or None
    server = LanSyncServer(
        output_dir=args.output,
        bind=args.bind,
        port=args.port,
        delete_after=args.delete,
        close_wifi=args.close_wifi,
        allowed_devices=allowed,
        cooldown_seconds=args.cooldown,
        poll_interval=args.poll,
        session_timeout=args.timeout,
        on_announcement=_print_announcement,
        on_sync=_print_outcome,
    )
    async with server:
        print(
            f"[{_ts()}] listening on {args.bind}:{server.bound_port}, "
            f"saving to {args.output.resolve()}",
            flush=True,
        )
        if args.once:
            outcome = await server.wait_next_sync()
            return 1 if outcome.errors else 0
        await asyncio.Future()
    return 0


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        return asyncio.run(run(args))
    except KeyboardInterrupt:
        return 0
    except Exception as exc:
        print(f"sync-server: {exc}")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
