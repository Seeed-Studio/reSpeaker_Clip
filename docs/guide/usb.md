---
description: "USB on the reSpeaker Clip through its charging base: charging, the serial port for AT commands, the SD card as a drive, and firmware recovery."
---

# USB

The charging base carries a real USB connection through its four magnetic
contacts. Over it the Clip can charge, expose a serial port for the same AT
commands, hand its storage to the computer as a drive, and recover the
firmware.

<figure>
  <img src="../assets/diagrams/usb-modes.svg" alt="The charging base connected to the Clip, and from there four arrows: charging, always; the serial port and the storage as a drive, both with AT+USB=on; the bootloader recovery, without it">
  <figcaption>Four things travel over the one connection, each with its own condition.</figcaption>
</figure>

## Enabling USB

The Clip keeps USB off until it is needed. Switch it on over Bluetooth or
Wi-Fi with `AT+USB=on`; `AT+USB?` shows the state. The request is refused while
a recording or a transfer is running.

USB switches itself off again when the cable is unplugged, and ten minutes
after it was switched on without a cable. So: seat the Clip on the base
first, then send `AT+USB=on` from any AT client — for example the Python
SDK's terminal over Bluetooth — and a serial port and a drive appear on the
computer.

> **Holding the Action Button while plugging in does something else.** A
> device that starts with the button held and USB connected goes straight to
> the bootloader's recovery mode — see
> [Firmware Update](firmware-update.md#enter-recovery-from-the-charging-base).

## The serial port

A CDC ACM serial port (USB vendor `0x2886`, product `0x0069`): on Linux
`/dev/ttyACM0`, on Windows a `COM` port, on macOS `/dev/cu.usbmodem*`. The
baud rate does not matter — it is a virtual port.

It accepts the same lines as every other transport, one command per line, and
answers with JSON:

```
AT+GSTAT
{"ok":true,"data":{"state":"IDLE","battery":96,...}}
```

Any serial terminal works. The repository's Python tools include an
interactive one: `serial_terminal.py` in `applications/clip/tests/tools`.

## The storage as a drive

With USB on, the computer also sees a mass-storage drive with the Clip's
recording storage. It holds the recordings, grouped by date and time, and a
`LOG` folder with the device's log files:

```
REC/
  20261209/            <- the day
    09/                <- the hour
      31/              <- the minute
        52/            <- the second: this is one recording (2026-12-09 09:31:52)
          session.json   duration, number of files, synced count
          marks.bin      the bookmarks
          0/0001.opus    the audio, in numbered groups of files
LOG/                   the device log
```

Two things to know:

- **The audio files are not playable directly.** They contain raw Opus frames
  with a length prefix. Export from the app, or convert them with the Python
  tools, to get Opus, MP3 or WAV.
- **The card belongs to the computer while USB is on.** The device itself
  cannot use it then: commands that need the recordings — listing, playback
  metadata, downloads, deleting, formatting — answer
  `USB MSC active, disable USB first` until you send `AT+USB=off`. Eject the
  drive in the computer first, then switch USB off.

Do not delete or rename files on the drive by hand — the device keeps track of
its recordings and would show entries that no longer work. Delete recordings
through the app or the SDK instead.

**What the screen shows.** Placing the Clip on its USB base flashes the **USB
trident icon** for three seconds, then moves to the status bar with the
lightning bolt on the battery at the left. When USB drive mode (`AT+USB=on`) is
enabled, the **USB trident icon** also stays at the right end of the status bar
(above idle Bluetooth / unsynced indicators) and wakes the screen for three
seconds so you can see immediately that USB drive mode is active.

## Firmware recovery

The same USB connection carries the bootloader's recovery mode, which is the
way out when the firmware no longer starts. That path does not need USB to be
enabled first — see [Firmware Update](firmware-update.md).
