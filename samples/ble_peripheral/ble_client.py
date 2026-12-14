#!/usr/bin/env python3
"""Interactive Bleak client for samples/ble_peripheral.

Usage:
    pip install bleak
    python3 samples/ble_peripheral/ble_client.py
"""

from __future__ import annotations

import asyncio
import sys

from bleak import BleakClient, BleakScanner

UUID_STATUS = "53454544-434c-4950-0001-000000000001"
UUID_CMD = "53454544-434c-4950-0001-000000000002"
UUID_BTN = "53454544-434c-4950-0001-000000000003"


async def main() -> None:
    print("Scanning for ClipDemo_XXXX ...")
    dev = await BleakScanner.find_device_by_filter(
        lambda d, _: bool(d.name and d.name.startswith("ClipDemo")),
        timeout=10.0,
    )
    if not dev:
        print("No ClipDemo device found.", file=sys.stderr)
        sys.exit(1)

    print(f"Connecting to {dev.name} ({dev.address}) ...")
    async with BleakClient(dev) as client:
        status = (await client.read_gatt_char(UUID_STATUS)).decode()
        print("Status:", status)

        await client.start_notify(
            UUID_BTN,
            lambda _h, data: print(f"\n[notify] button -> {data.decode()}", flush=True),
        )
        print("Subscribed to button notifications.")
        print("Type commands (buzz | text:<msg> | status | quit):")

        loop = asyncio.get_running_loop()
        while True:
            line = await loop.run_in_executor(None, input, "> ")
            cmd = line.strip()
            if not cmd:
                continue
            if cmd in ("q", "quit", "exit"):
                break
            if cmd == "status":
                print((await client.read_gatt_char(UUID_STATUS)).decode())
            else:
                await client.write_gatt_char(UUID_CMD, cmd.encode())
                print("sent.")


if __name__ == "__main__":
    asyncio.run(main())
