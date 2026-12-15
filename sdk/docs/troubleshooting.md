# Troubleshooting

## Command timed out, now every command fails

The Clip protocol has no request ID, so the SDK allows one command in
flight and treats a timeout as a **desynchronized transport**: a late
response must never be attributed to the next command. After a
`CommandTimeoutError`, disconnect and reconnect (the context manager
makes this a `async with` re-entry). This is by design, not a bug.

On firmware older than 1.0.0 a command issued while a recording is being
downloaded over BLE was answered only when the download ended — the file
stream held the BLE buffers. On 1.0.0 the reply arrives while the download
runs. `cancel_download()` is evaluated at once in both.

## Cannot connect over BLE

- The device advertises as `Clip XXXX`. `BleTransport(name="Clip")`
  scans; pass `address=` when several devices are around.
- Pairing is **Just Works** (no PIN). Bonding uses a **single slot**. On a
  debug image a second phone silently evicts the first (keys-overwrite-
  oldest); the production image does not allow that. If a previously
  paired phone cannot reconnect, `reset_pairing(confirm=True)` and pair
  again.
- If the app previously enabled USB-only mode (`AT+USB=on` keeps the
  USB stack up), BLE still works — USB and BLE are independent.

## UDP: no responses

- The AP must be running and the host joined to `ClipAP_XXXX`
  (the password is generated per device at first boot — read it over BLE
  with `AT+WIFI?`).
- The AP **auto-turns off** after idle time with no station; bring it
  back with `AT+WIFI=on` (BLE) before using `UdpTransport`.
- Device IP is `192.168.4.1:8089` — if the host picked a different
  subnet, pass `UdpTransport(host=...)` explicitly.

## `storage()` shows stale numbers

The firmware idle power-gates the SD card. While unmounted,
`AT+STORAGE?` returns the **last known cached** values (fresh enough
for status displays), and `unsynced` keeps its last value. Mount happens
lazily on the next storage operation; values refresh then.

## Downloads stop part-way

- Per-file inactivity exceeded `timeout` (default 300 s) →
  `TransferTimeoutError`. Resume with
  `download_session(..., start_file="NNNN.opus")`; completed files are
  kept.
- On UDP, a lost file is NACKed and retransmitted automatically; only
  exhausting the firmware retry budget ends the transfer.
- Over UDP the last frame of a download is `TRANSFER_DONE`, a single
  datagram that is not repeated. It is not needed: the SDK ends the
  transfer by itself once every file it expects has passed its CRC32
  (see [How a transfer ends](transfers.md#how-a-transfer-ends)). A timeout
  there means a file is really missing from the card.
- `TransferError: ... ended after 2 of 3 files` — the device ended the
  transfer before the last file (it was cancelled, or could not read a
  file). The files that arrived are on the disk and nothing was deleted;
  download again to resume.
- Wi-Fi interference: prefer 5 GHz channels when close, 2.4 GHz at
  range; change with `set_wifi_config()` and restart the AP.

## Device seems bricked

The firmware runs under MCUboot with USB serial recovery: hold the
button while plugging USB (or `AT+DFU`, or open the USB CDC port at
1200 baud) and upload a release `*-signed.bin` / `*-ota.zip`. The SDK's
own flasher does the whole round trip from the charging base — it finds
the port, triggers the 1200-baud reboot into the bootloader and uploads:

```sh
python -m pip install -e '.[dfu]'
clip.dfu --ports                                  # which Clip ports this computer sees
clip.dfu clip-v1.0.0-production-signed.bin        # the app only (the signed.bin)
```

Without a cable, BLE OTA via `nrfutil`/nRF Connect works without opening the
case. Both paths, and the recovery screen on the OLED, are described in the
repository's [Firmware update guide](../../docs/guide/firmware-update.md).

## Found a firmware-side question

Protocol details live in the repository docs:
[docs/protocol/at-commands.md](../../docs/protocol/at-commands.md) (AT commands),
[docs/protocol/ble-file-transfer.md](../../docs/protocol/ble-file-transfer.md) (BLE frames),
[docs/protocol/udp.md](../../docs/protocol/udp.md) (UDP frames),
[docs/firmware/troubleshooting.md](../../docs/firmware/troubleshooting.md) (device side).
