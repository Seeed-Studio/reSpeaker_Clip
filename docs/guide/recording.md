---
description: "Recording with the reSpeaker Clip: the two recording modes, sessions and files, bookmarks, the audio format, and how many hours fit on the card."
---

# Recording

Press the Action Button and the Clip records on its own — no phone, no
network. This page is about what a recording is and where it goes.

## Start, stop, mark

Hold the button for about a second and release to start. Hold it again to
stop. A single click marks the current moment. The details, and what the
display and the vibration motor tell you, are in
[Buttons and display](buttons-and-display.md).

A recording can also be started from the phone app or with `AT+START`. To
pause it, double-click the button — or use the app, or `AT+PAUSE` and
`AT+RESUME`; a double-click resumes it too. Nothing is recorded while it is
paused, and the audio continues in a new file when it goes on. While a
recording runs, or is paused, Wi-Fi cannot be switched on: stop the recording
first.

## Two recording modes

<figure>
  <img src="../assets/diagrams/audio-pipeline.svg" alt="Audio pipeline: PDM microphones, merge, high-pass, AGC, limiter, optional noise suppression and dereverberation, Opus, then SD card or live stream">
  <figcaption>The signal path of a recording. The dashed box only runs in enhanced mode.</figcaption>
</figure>


| Mode | Signal path | Battery life | When to use |
|------|-------------|--------------|-------------|
| **Normal** (default) | The two microphones are delay-aligned and merged into one signal, a high-pass filter removes rumble, an automatic gain control keeps the level even, and a limiter prevents clipping | About 18 hours | Everyday notes, quiet rooms, when battery life matters most |
| **Enhanced** | The same, plus noise suppression and dereverberation | About 14 hours | Noisy or reverberant places — offices, cafés, cars |

Both record mono, 16 kHz, encoded with Opus at 32 kbps. Switch the mode in the
app (device page, **Recording Mode**) or with `AT+MODE=normal|enhanced`; the
setting is stored on the device. `AT+START=enhanced` switches the mode for
the recordings that follow, without changing the stored setting: it stays in
effect until the device restarts or `AT+MODE` is set again.

## What a recording is

Each recording is one **session**. Its ID is the time it started, 14 digits
such as `20261209093152` (UTC). A session holds:

- the audio, split into files of about five minutes each (`0001.opus`,
  `0002.opus`, ...) — while a sync is running the files are cut shorter so
  the app can fetch them sooner;
- the bookmarks set during the recording, with their positions;
- a small metadata file with the duration, the number of files and how many
  of them have been synced.

The files are raw Opus frames with a two-byte length prefix — not an Ogg
container and not something a player opens directly. The app converts them on
export (Opus, MP3, WAV); from a computer, the Python tools convert them to Ogg
Opus or WAV.

<figure>
  <img src="../assets/diagrams/session-lifecycle.svg" alt="A session from Recording through Paused to Finished and not synced, then downloaded and synced once every file has arrived, until a client deletes it with AT+DELETE, AT+GC or AT+PURGE; below it, what is on the card meanwhile">
  <figcaption>The life of a recording: on the card from its first frame, gone only when a client deletes it.</figcaption>
</figure>

## Bookmarks

A click during a recording sets a bookmark at the current position, and the
device vibrates to confirm. The app and the SDKs list the bookmarks with their
offsets in seconds. Bookmarks help you find a moment again in a long
recording.

## Storage

Recordings live on the Clip's internal storage. Things worth knowing:

- **Capacity.** About 120 hours fit on the Clip. The encoder targets 32 kbps,
  about 14 MB per hour for continuous sound; speech with pauses needs less — a
  17-minute test recording averaged 12 MB per hour.
- **Space.** Recordings are refused when the storage is nearly full. The free
  space is shown by `AT+STORAGE` and on the app's device page.
- **After a sync.** The phone app deletes a recording from the Clip once it is
  on the phone and verified. Recordings you have not synced stay on the
  device.
- **Deleting.** The app's **Reset Device** erases everything on the device.
  `AT+PURGE` deletes every recording and leaves the settings alone, `AT+GC`
  only what has already been synced; individual sessions can be deleted with
  the Python SDK or `AT+DELETE=<session>`.
- **Battery.** A recording refuses to start on a critically low battery, and a
  running recording is stopped cleanly before the battery is empty.
- **The time matters.** The session ID is the recording time, so set the
  clock: the app does it when it connects, and a computer can send
  `AT+TIME=<unix_seconds>`. Without it, IDs are counted from the last boot.
- **A live stream is not a recording.** A computer can listen live over
  Bluetooth or Wi-Fi with `AT+START=rtc`: nothing is written to the storage
  and the Clip's state stays as it was. It is the one thing that runs beside
  a Wi-Fi session — a stored recording and Wi-Fi always exclude each other.
  See [RTC streaming](../developers/rtc-streaming.md).

## Good recordings

- Keep the two microphone openings on top free. Fabric over the device dulls
  the sound.
- Stay within about three metres of the people speaking; the Clip picks up
  from every direction.
- Use *enhanced* where there is noise or echo, and *normal* where the sound is
  clean and you want the most natural recording.

## Where recordings go next

- [Recordings and sync](../app/recordings.md) — the phone app.
- [Wi-Fi](wifi.md) — fast downloads and the router mode.
- [USB](usb.md) — the storage as a drive.
