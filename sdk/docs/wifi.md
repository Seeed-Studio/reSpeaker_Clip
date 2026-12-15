# Wi-Fi

## The AP

| Property | Value |
|----------|-------|
| SSID | `ClipAP_XXXX` (4 hex of the chip id) |
| Password | **Per device** — a random 8-character string generated at first boot; read it from `AT+WIFI?` (there is no universal default) |
| Device IP | `192.168.4.1` (DHCP server for clients) |
| UDP service | port `8089` — AT commands and the binary transfer frames multiplexed on one socket |

The UDP transport is dependency-free and much faster than BLE for bulk
downloads. On battery the Wi-Fi switches itself off 5 minutes after the
last command or transfer, with a station associated too; on the charger it
stays up. `start_wifi()` brings it back at any time.

## Channel & regulatory domain

```python
channel, country = await clip.wifi_config()       # e.g. (36, "US")
await clip.set_wifi_config(6, "CN")               # 2.4 GHz ch 6
await clip.set_wifi_config(149, "CN")             # 5 GHz
```

Channels 1-13 are 2.4 GHz, 36-165 are 5 GHz. The setting is persisted
immediately but **applied on the next WiFi start** — cycle the AP to
take effect:

```python
await clip.stop_wifi()
await clip.start_wifi()
```

## BLE → Wi-Fi handoff

`clip.wifi.handoff_to_wifi()` is the one-call control-plane/data-plane
switch when you start on BLE:

1. sends `AT+WIFI=on` over BLE and reads the AP credentials;
2. joins the **host** to the AP with `nmcli` (Linux), `networksetup`
   (macOS), or `netsh` (Windows);
3. verifies the UDP route with `AT+GSTAT` on a fresh `UdpTransport`.

```python
from clip import BleTransport, ClipClient, UdpTransport
from clip.wifi import handoff_to_wifi

async with ClipClient(BleTransport(name="Clip")) as ble:
    ap = await handoff_to_wifi(ble)

async with ClipClient(UdpTransport()) as clip:   # host is now on the AP
    result = await clip.download_session(sid, "recordings")
```

Failures raising `HostWifiError` mean the host could not join (wrong
network manager, captive environment) — the device side is fine; join
manually and use `UdpTransport` directly. `clip.web` exposes the same
sequence behind its **Switch transfer to Wi-Fi** button.

## Router mode

`AT+WIFI` makes the Clip an access point that the host joins. Router mode is
the alternative: **the Clip joins a router** as a station, and the host talks
to it on that LAN — the same UDP port and frames, only the device address
differs (leased by the router).

```python
networks = await clip.scan_networks()         # AT+WSCAN, strongest first
choices = [n for n in networks if n.joinable] # open and WPA2-personal only
pick = choices[0]
router = await clip.join_router(pick.ssid, "the password" if pick.needs_password else None)

async with ClipClient(UdpTransport(host=router.host, port=router.port)) as lan:
    print(await lan.status())

await clip.leave_router()                     # the network stays saved
router = await clip.rejoin_router()           # AT+WSTA=on
```

- A scan powers the radio for seconds and is refused while the device's Wi-Fi
  is up, a recording runs or the battery is below the Wi-Fi floor: the
  `CommandError` says which.
- An open network takes `password=None` or `""`. The name may hold 1..32 UTF-8
  bytes and no comma, quote or backslash; a password 8..64 bytes (it may hold
  commas).
- WPA3-only, WPA, WEP and enterprise networks are listed with their `security`
  but cannot be joined by this firmware: `.joinable` is `False`.
- Prefer a 5 GHz network (`band == "5"`): while the Clip is on a 2.4 GHz
  network its Bluetooth is slow.

## Phone-less sync: a server on the LAN

A computer on the same LAN can collect the recordings without a phone: the
device is told where that server listens, and announces itself there
whenever its Wi-Fi comes up.

```python
async with ClipClient(BleTransport(name="Clip")) as clip:
    await clip.set_sync_server("192.168.199.10")     # AT+UDP=<ip>,<port>; 8089 by default
    await clip.join_router("Office", "the password")  # the device and the server share this LAN
    await clip.set_unattended_sync(True)              # AT+UDP=auto,1
```

Name the server **before** the Wi-Fi comes up: the announcement is sent
when the link comes up, not when the server is named.

The announcement is a UDP datagram to the server's port — frame type `0x40`,
then the length (2 bytes, little-endian), then JSON:
`{"event":"wifi","status":"on","dev":"<chip id>","sn":"...","fw":"1.0.0",
"mode":"sta","ip":"192.168.199.204","port":8089,"sessions":3,"bat":96}`.
Three copies leave 0.3 s apart, and one `status:"off"` before the link goes
down. The server then pulls with an ordinary `UdpTransport`, from any socket
of its own:

```python
import asyncio
import json

ANNOUNCEMENT = 0x40


class Announcements(asyncio.DatagramProtocol):
    """The devices' announcements, on the port they were pointed at."""

    def __init__(self) -> None:
        self.queue: asyncio.Queue[dict] = asyncio.Queue()

    def datagram_received(self, data: bytes, address: tuple) -> None:
        if len(data) < 3 or data[0] != ANNOUNCEMENT:
            return
        length = data[1] | (data[2] << 8)
        self.queue.put_nowait(json.loads(data[3:3 + length]))


async def collect() -> None:
    loop = asyncio.get_running_loop()
    _, announcements = await loop.create_datagram_endpoint(
        Announcements, local_addr=("0.0.0.0", 8089))
    while True:
        event = await announcements.queue.get()
        if event.get("status") != "on":
            continue
        async with ClipClient(UdpTransport(host=event["ip"], port=event["port"])) as device:
            for session in await device.list_all_sessions():
                await device.download_session(session.id, f"recordings/{event['dev']}")
```

- The device never uploads by itself: the server asks for every file, with
  the same CRC32 and retransmission as the phone.
- `set_unattended_sync(True)` needs a saved network and a server. The device
  then joins the router by itself after a recording stops, at boot and after
  the router dropped it — only while the card holds recordings that were not
  downloaded — and leaves again `window_seconds` (90) after the last transfer.
  Holding the physical button to start a recording during that window cancels
  the pull, closes Wi-Fi and starts recording automatically.
- In router mode the device takes commands from the configured server only.
  On its own access point every station is served, server or not.
- `clear_sync_server()` forgets the server. Both settings survive a reboot;
  `factory_reset()` clears them.

The SDK includes a ready-made async sync server — **`LanSyncServer`** (exported
from `clip`) and the **`clip.sync-server`** CLI:

```sh
clip.sync-server --output recordings --delete --close-wifi
```

It listens for `0x40` announcements, deduplicates the three staggered copies,
pulls every session via `UdpTransport` with CRC32 verification, and optionally
deletes sessions after every file of them was verified (`--delete`; one that
did not arrive whole is kept — see [How a transfer ends](transfers.md#how-a-transfer-ends))
and closes Wi-Fi right away
(`--close-wifi`). The legacy `applications/clip/tests/tools/udp_sync_server.py`
still works as well.
