---
description: "Recordings in the SenseCraft Voice app: sync them from the Clip over Bluetooth or Wi-Fi, play and trim them, export the audio, the transcript or the summary."
---

# Recordings and Sync

A recording is made on the Clip and stored there. The app copies it to the
phone, and from there you can play it, trim it, transcribe it and export it.

## Record with the phone

Tap the round record button between the two tabs. A sheet opens with the
recording controls:

| Control | Effect |
|---------|--------|
| **Record** | Starts a recording on the Clip over Bluetooth |
| **Pause / Resume** | Pauses and resumes the recording. A double-click on the Clip's button does the same |
| **Finish** | Stops the recording |
| **MARK** | Drops a bookmark at the current position |

If the connected device cannot record, or you want to use the phone itself, the
sheet offers a **Local Recording** with the phone's microphone instead. Such a
recording never touches the Clip.

Of course the Action Button works at the same time — see
[Buttons and display](../guide/buttons-and-display.md).

## The file list

The **FILES** tab lists the recordings on the phone, newest first. Above the
list you find:

- **Folders** — create folders with **Create Folder** and move recordings into
  them; **Unclassified** holds the rest.
- **Filter & Sort** and the search — by title or by content.
- **Recycle Bin** — deleted recordings; empty it to free space on the phone.
- **Batch transcribe** and **Generate AI Summary** — run
  [transcription](ai.md) on several recordings at once.
- **Fast Sync** and **Resync** — fetch the recordings of the connected Clip,
  see below.

## How recordings reach the phone

<figure>
  <img src="../assets/diagrams/sync-paths.svg" alt="Sequence between the app and the Clip: Wi-Fi credentials over Bluetooth, phone joins the Clip’s network, files over UDP, then back to Bluetooth to delete the device copy">
  <figcaption>A Wi-Fi fast sync, step by step.</figcaption>
</figure>


Recordings are stored on the Clip until the app has downloaded them. Bluetooth
is the everyday path; Wi-Fi fast sync is there when there is a lot to transfer:

| | Bluetooth | Wi-Fi fast sync |
|---|-----------|-----------------|
| Speed | Fine for short recordings | Many times faster — for long recordings and batches |
| What happens | The app pulls the files over the BLE link while it stays connected | The Clip switches its Wi-Fi on, the phone joins that network, the files go over UDP, and the phone returns to its normal Wi-Fi |
| Good to know | Runs in the background while the app is open; an interrupted download resumes | Keep the phone next to the Clip and the app in the foreground |

For a computer, a server, or the experimental router mode in which the phone
keeps its own network, see [Wi-Fi](../guide/wifi.md).

Starting a **Fast Sync** yourself takes two taps: tap **Fast Sync** in the
sync banner at the top of the recordings list. The sheet shows the progress
through its steps — enabling the hotspot, joining the device Wi-Fi, verifying
the connection, transferring, merging — and puts the phone back on its
previous network afterwards.

> **Permission.** The phone needs permission to join a Wi-Fi network for fast
> sync: **Nearby devices** on Android, or confirmation of the join prompt on
> iOS.

### If the phone cannot join the Clip's Wi-Fi

The app then shows the network name and password of the Clip with a button to
**Open Settings**. Join the network by hand in the phone's Wi-Fi settings and
return to the app. Two things help: stay close to the Clip, and switch off
auto-connect for other known networks while the sync runs.

## After the sync

Once a recording is on the phone and has been verified, the app deletes it from
the Clip. The phone holds the copy from then on; the Clip gets its space back.
Back up recordings you want to keep — export them or share them.

## Play, trim and export

Open a recording to reach its detail page.

- **Play** — a waveform player scrubs through the recording, with the
  bookmarks listed at their positions.
- **Trim** — cut the recording down to the part you need. Only WAV (PCM16)
  audio can be trimmed.
- **Export** — choose what to export and in which form:

| Export | Contents | Formats |
|--------|----------|---------|
| **Export Recording** | The audio | Original, Opus, MP3, WAV |
| **Export Transcript** | The transcript as text | Text to the clipboard, or a text file to share |
| **Export Note** | The summary | Text to the clipboard, or a text file to share |

## Tips

- A recording that exists on the Clip but not in the app: connect the device
  and tap **Resync**.
- A percentage that stays at 99 % for a while is normal — the last files are
  being verified and merged.
- A sync does not start while the Clip is recording. Stop the recording
  first.
