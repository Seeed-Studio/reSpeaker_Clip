"""Cross-platform USB serial DFU CLI for the reSpeaker Clip (``clip.dfu``).

Flashes ``zephyr.signed.bin`` or ``dfu_application.zip`` directly over MCUboot
serial recovery without requiring ``nrfutil`` or ``mcumgr``, and wraps the
bootloader's recovery commands (list images, reset, erase settings, erase SD).
"""

from __future__ import annotations

import argparse
import sys
import time
from typing import Optional

from ..dfu import (
    DfuError,
    SerialDfuClient,
    flash_serial,
    list_clip_ports,
    resolve_recovery_port,
)


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        prog="clip.dfu",
        description=(
            "Flash a signed firmware image (.signed.bin or .zip) or run MCUboot "
            "recovery commands over the Clip's USB charging-base serial port."
        ),
    )
    ap.add_argument(
        "firmware",
        nargs="?",
        help="Path to zephyr.signed.bin (app) or dfu_application.zip (app + netcore)",
    )
    ap.add_argument(
        "--port",
        help="Explicit serial port (e.g. /dev/ttyACM0, COM5, /dev/cu.usbmodem...)",
    )
    ap.add_argument(
        "--bootloader",
        action="store_true",
        help="Device is already in MCUboot Recovery Mode (skip 1200-baud trigger)",
    )
    ap.add_argument(
        "--image",
        type=int,
        default=0,
        help="Image index when flashing a raw .bin (0=app core, 1=network core; default 0)",
    )
    ap.add_argument(
        "--no-reset",
        action="store_true",
        help="Leave the device in Recovery Mode after uploading",
    )
    ap.add_argument(
        "--allow-oversize",
        action="store_true",
        help="Allow app image > 950272 B (overrides SN backup page guard)",
    )
    ap.add_argument(
        "--timeout",
        type=float,
        default=20.0,
        help="Seconds to wait for the 2886:8069 recovery port (default 20)",
    )
    ap.add_argument(
        "--ports",
        action="store_true",
        help="List detected Clip USB ports (app 2886:0069 / recovery 2886:8069) and exit",
    )
    ap.add_argument(
        "--list",
        action="store_true",
        help="List images currently installed in MCUboot recovery mode and exit",
    )
    ap.add_argument(
        "--reset",
        action="store_true",
        help="Reboot a device out of MCUboot recovery mode and exit",
    )
    ap.add_argument(
        "--erase-settings",
        action="store_true",
        help="Erase LittleFS settings & BLE bonds (requires --confirm)",
    )
    ap.add_argument(
        "--erase-sd",
        action="store_true",
        help="Erase SD card FAT header / all recordings (requires --confirm)",
    )
    ap.add_argument(
        "--confirm",
        action="store_true",
        help="Confirm destructive --erase-settings or --erase-sd operation",
    )
    return ap


def run(args: argparse.Namespace) -> int:
    if args.ports:
        ports = list_clip_ports()
        if not ports:
            print("No reSpeaker Clip USB ports detected (VID 2886, PID 0069/8069).")
            return 0
        for p in ports:
            print(f"{p.device:<20}  {p.kind:<10}  {p.vid:04x}:{p.pid:04x}  {p.description}")
        return 0

    if (args.erase_settings or args.erase_sd) and not args.confirm:
        raise DfuError("--erase-settings and --erase-sd are destructive; pass --confirm to proceed")

    recovery_only = args.list or args.reset or args.erase_settings or args.erase_sd
    if recovery_only and not args.firmware:
        port = resolve_recovery_port(port=args.port, bootloader=args.bootloader, timeout=args.timeout)
        with SerialDfuClient(port) as client:
            if args.erase_settings:
                client.erase_settings()
                print(f"Erased settings and BLE bonds via {port}")
            if args.erase_sd:
                client.erase_sd()
                print(f"Erased SD card header via {port}")
            if args.list:
                slots = client.list_images()
                if not slots:
                    print("No bootable images reported.")
                for slot in slots:
                    print(
                        f"  image={slot.image} slot={slot.slot} "
                        f"version={slot.version} hash={slot.hash[:16]}"
                    )
            if args.reset:
                client.reset()
                print(f"Reset sent via {port}")
        return 0

    if not args.firmware:
        raise DfuError(
            "provide a firmware file (.signed.bin or .zip), or one of "
            "--ports / --list / --reset / --erase-settings / --erase-sd"
        )

    t0 = time.monotonic()

    def report(done: int, total: int) -> None:
        elapsed = max(0.01, time.monotonic() - t0)
        kbps = done / 1024.0 / elapsed
        pct = done * 100 // total if total else 100
        print(
            f"\r  uploading {done}/{total} B ({pct:3d}%, {kbps:5.1f} KB/s)",
            end="",
            flush=True,
        )

    result = flash_serial(
        args.firmware,
        port=args.port,
        bootloader=args.bootloader,
        image=args.image,
        reset_after=not args.no_reset,
        allow_oversize=args.allow_oversize,
        progress=report,
        timeout=args.timeout,
    )
    print()
    rate = result.bytes_uploaded / 1024.0 / max(0.01, result.seconds)
    print(
        f"Flashed {args.firmware} ({result.bytes_uploaded} B) via {result.port} "
        f"in {result.seconds:.1f} s ({rate:.1f} KB/s)"
    )
    for slot in result.images:
        print(
            f"  image={slot.image} slot={slot.slot} "
            f"version={slot.version} hash={slot.hash[:16]}"
        )
    if args.no_reset:
        print("Device left in Recovery Mode (--no-reset).")
    else:
        print("Reset sent; device is booting the new image.")
    return 0


def main(argv: Optional[list[str]] = None) -> int:
    try:
        return run(build_parser().parse_args(argv))
    except DfuError as exc:
        print(f"clip.dfu: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nInterrupted.", file=sys.stderr)
        return 130


if __name__ == "__main__":
    raise SystemExit(main())
