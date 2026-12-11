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
