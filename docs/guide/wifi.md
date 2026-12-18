---
description: "Wi-Fi on the reSpeaker Clip: its own access point for fast sync, router mode (experimental in 1.0.0), the network names and passwords, and when it switches itself off."
---

# Wi-Fi

Bluetooth is enough for control and small transfers. Wi-Fi is there for bulk:
a long recording downloads many times faster over Wi-Fi than over Bluetooth.
The Clip has two Wi-Fi modes.

## The two modes

<figure>
  <img src="../assets/diagrams/wifi-modes.svg" alt="Two panels: access-point mode, where a phone joins the Clip’s own network; router mode, where the Clip and the clients share a router">
  <figcaption>In access-point mode the Clip is the network; in router mode it is one of its clients.</figcaption>
</figure>


| | Access-point mode (default) | Router mode (experimental in 1.0.0) |
|---|---|---|
| What it is | The Clip is its own access point | The Clip joins your router, like a phone or a laptop |
| Network name | `ClipAP_XXXX` — the same four characters as the Bluetooth name `Clip XXXX` | Your network |
| Address of the Clip | `192.168.4.1` | Assigned by the router |
| Who reaches it | One client that has joined the Clip's network | Anything on the same network |
| Who uses it | The phone app's Fast Sync; computers and tools that join the Clip | Computers, servers and your own clients — nothing has to leave its network |
| Switches itself off | Five minutes after the last sync or command — not on the charger | The same rule; otherwise until `AT+WSTA=off`, or when the router is gone |
| Status bar icon | Hotspot rings (concentric arcs around a dot) | Standard Wi-Fi fan |
| Firmware | Always | 1.0.0 and later |

The UDP port is `8089` in both modes and the transfer protocol is the same —
see [UDP File Transfer](../protocol/udp.md).

<figure>
  <img src="../assets/diagrams/wifi-power-policy.svg" alt="Decision flow: a client asks for Wi-Fi; on battery under 15 percent or 3500 mV it is refused; otherwise it comes up — on the charger until it is switched off, on battery for five minutes after the last activity">
  <figcaption>When Wi-Fi is refused and when it closes itself — the same rules in both modes.</figcaption>
</figure>

## Access-point mode

- **Network name and password.** The name is `ClipAP_` followed by the four
  characters of the device, for example `ClipAP_EAE0`. The password is
  generated per device at first boot — eight characters, different for every
  Clip. The app reads it over Bluetooth and joins by itself; you can look it
  up with `AT+WIFI?`.
- **On and off.** The app switches the access point on when it needs it. From
  a computer: `AT+WIFI=on`, `AT+WIFI=off`, and `AT+WIFI?` for the state and
  the password.
- **Battery.** Wi-Fi refuses to start below 15 % battery or 3.5 V. On the
  charger this limit does not apply.
- **Recording.** Stored SD-card recordings and Wi-Fi are mutually exclusive:
  `AT+START` (normal/enhanced) is refused while Wi-Fi is up, and `AT+WIFI=on`
  (or `AT+WSTA`) is refused while a recording runs or is paused. Stop the
  recording first. Live streaming (`AT+START=rtc`) is the one exception: it
  runs in normal (non-enhanced) mode beside Wi-Fi and streams over UDP or BLE —
  see [RTC Live Streaming](../developers/rtc-streaming.md).
- **Timeout.** The Wi-Fi switches itself off five minutes after the last
  sync or command — also with a phone still connected. On the charger it stays
  on. Switch it on again from the app or with `AT+WIFI=on`.
- **Bluetooth during a Wi-Fi start.** The Clip slows its Bluetooth link down
  while Wi-Fi is up. In a few starts out of a hundred the Bluetooth link is
  lost when the Wi-Fi radio is switched on, although the Wi-Fi itself comes
  up: the command's reply never arrives. Reconnect and ask `AT+WIFI?` rather
  than sending the command again.
- **Switching off over Wi-Fi.** An `AT+WIFI=off` that arrives over the Wi-Fi
  itself is answered first and carried out right after (about 0.3 s later);
  the reply confirms the request, not the result.
- **Channel.** 5 GHz, channel 36 by default. `AT+WIFICFG=<channel>:<country>`
  changes the channel and the regulatory domain for the next start — channels
  1–13 for 2.4 GHz, 36–165 for 5 GHz, for example `AT+WIFICFG=36:DE`.
- **One client.** The access point hands out a single address, so one device can be connected at a time.

## Router mode

> **Experimental in 1.0.0** — not part of the release's acceptance test: try it, but do not depend on it in production yet ([release notes](../release_notes/v1.0.0.md#experimental)).

In router mode the Clip joins a network instead of creating one. Phones,
computers and servers on that network can then reach it at the address the
router gives it — which is what a sync server needs, see below.

**In the app:** device page → **Wi-Fi Router** → the app lists the networks
in range, you tap one and type its password ([Device Management](
../app/device.md)). The rest of this section is the same without the app.

1. Store the network and join it:

   ```
   AT+WSTA=<ssid>,<psk>
   ```

   The answer contains the address the router gave the Clip. Connecting takes
   up to about 40 seconds, the address assignment included. To pick the
   network from a list instead of typing its name, `AT+WSCAN` shows what is in
   range — the strongest first, with their security — and the chosen name goes
   into the command above.
2. Ask for the state at any time with `AT+WSTA?` — running or not, the
   network, the address and the port.
3. Leave with `AT+WSTA=off`.

Notes:

- **Prefer a 5 GHz network.** A Clip on a 2.4 GHz network competes with its
  own Bluetooth: commands get slow and some are lost. On 5 GHz both work
  together.
- **Open and WPA2 networks can be joined; a WPA3-only network cannot.**
  A WPA2/WPA3 mixed network counts as WPA2. `AT+WSCAN` marks the networks
  that cannot be used (`wpa3`, `wpa`, `wep`, `enterprise`).
- **The Clip appears in the router under its name.** The device name
  (`AT+NAME`; `Clip XXXX` until it is changed) is sent as the DHCP hostname:
  letters and digits are kept, every other character becomes a dash, so
  `Clip 828B` shows as `Clip-828B`.
- **The credentials are saved.** `AT+WSTA=on` reconnects with the stored
  network. `AT+FACTORY` clears them.
- **Stored recording is refused** while the Clip is connected to a router
  (live streaming with `AT+START=rtc` is allowed in non-enhanced mode over UDP
  or BLE). During an unattended auto-sync window (`AT+UDP=auto,1`), holding
  the button to start a new recording automatically closes Wi-Fi first and
  starts recording.
- **Timeout.** The same rule as the access point: five minutes without a
  command or a transfer switch it off on battery. `AT+WSTA=on` brings it back.
- `AT+WIFI` keeps meaning the access point: it ends a router session first.
- `AT+WSTA=off` and `AT+WIFI=off` sent over the Wi-Fi are answered first and
  carried out right after; the reply confirms the request, not the result.
- **Diagnostics.** `AT+WSTA=scan` scans both bands and says whether the
  configured network is visible and how strong it is; it does not list the
  other networks.
  `AT+WSTA=diag` reports the connection state, counters, free memory and the
  reason of the last reset.
- The SenseCraft Voice app sets router mode on its **Wi-Fi Router** page;
  its fast sync still goes over the access-point mode.

## Sync without a phone

> **Experimental in 1.0.0** — not part of the release's acceptance test: try it, but do not depend on it in production yet ([release notes](../release_notes/v1.0.0.md#experimental)).

A computer or a server on the same network can pull recordings by itself. The
device never pushes files: it announces itself, and the server does the
pulling with the regular protocol. The [Python SDK](../developers/python-sdk.md)
ships `clip.sync-server` (`LanSyncServer`), and a legacy script
(`udp_sync_server.py`) also lives in the
[Python library and tools](../developers/python-lib.md); both listen for the
announcements and download every recording of every device that shows up.

1. Start the server on a computer on the same LAN:

   ```sh
   clip.sync-server --output recordings --delete --close-wifi
   ```

   (`--delete` removes each session from the Clip once every file of it
   passed CRC32 verification — a session that did not arrive whole is kept;
   `--close-wifi` sends `AT+WSTA=off` right after pulling so the Clip does not
   wait out the 90-second window.)
2. Tell the Clip where the server listens: `AT+UDP=<ip>,<port>` — in the
   [Python SDK](../developers/python-sdk.md), `set_sync_server(host, port)`.
3. Whenever its Wi-Fi comes up, the Clip sends its announcement to that
   address — three copies within about 0.7 s, each with its ID, its firmware,
   its address and the number of recordings.
4. The server then downloads the recordings.

With `AT+UDP=auto,1` the Clip does this unattended: after a recording stops,
at boot and after the router dropped it, it joins the saved router by itself —
only while the card holds recordings that were not downloaded — and leaves
again 90 seconds after the last transfer. If you hold the button to start a
new recording while that unattended window is open, the Clip cancels the
window, closes Wi-Fi and starts recording automatically (anything not yet
synced stays on the card for the next window). `AT+UDP=off` clears the server,
`AT+UDP?` shows the setting.

> **No authentication.** The Wi-Fi command port has no password of its own. On
> the Clip's own access point, anyone who knows the access-point password can
> send commands. In router mode the port is reachable from the whole network:
> there the Clip takes commands from the configured server only — so use a
> network you trust.

## Troubleshooting

`AT+WIFI?` and `AT+WSTA?` show what the Wi-Fi is doing. The field
`last_error` names the stage that failed when Wi-Fi did not come up. The
common cases are in the [Device FAQ](faq.md#wi-fi-does-not-come-on).
