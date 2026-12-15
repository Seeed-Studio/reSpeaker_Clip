---
description: "Answers about the SenseCraft Voice app: finding a device, pairing, transfers that stop, Wi-Fi that will not join, updates that fail."
---

# App FAQ

The questions that come up most often with the SenseCraft Voice app. For
problems with the device itself, the cable or the firmware, see the
[device FAQ](../guide/faq.md).

## The app cannot find my Clip

- Switch the Clip on and charge it if the battery is low.
- Keep the phone within half a metre and tap **Rescan**.
- Allow the app to use Bluetooth. On Android 12L and older, switch location on
  as well.
- A Clip that is connected to another phone does not show up. Unbind it there
  first, or switch that phone's Bluetooth off.

See [Connect a device](connect.md) for the pairing steps.

## Pairing fails

- Confirm that no other phone is connected to the Clip.
- Remove the Clip from the phone's Bluetooth settings and pair again. A bond
  left over from a previous reset makes the pairing fail.
- Restart the app and the Clip, then retry.

## A sync takes forever or stops halfway

- Stay close to the Clip and keep the app in the foreground.
- Use **Fast Sync** for long recordings — Wi-Fi is many times faster than
  Bluetooth.
- A sync does not start while the Clip is recording; stop the recording first.
- Reconnect the device and tap **Resync**; an interrupted download continues
  where it stopped.
- A sync that stops at the very end, after every file arrived, lost the last
  frame of the Wi-Fi transfer — the Clip sends it only once. The SDK finishes
  on its own when every file is in; an app built before that needs **Resync**.

## The progress stays at 99 %

That is the merge step: the last files are verified and joined. It finishes by
itself. If it really does not move for minutes, cancel and resync.

## The phone does not join the Clip's Wi-Fi

- Allow the app to use nearby devices (Android) or confirm the join prompt
  (iOS).
- If the app shows the network name and password, tap **Open Settings** and
  join the network by hand.
- Stay near the Clip, and turn off auto-connect for other known networks while
  the sync runs.
- A router network is not needed for fast sync — the Clip is its own access
  point.

## There is no transcript

Open **AI CONFIG** and configure an **STT Service** and an **LLM Service**.
Then open the recording and tap **Transcribe & Summarize**. See
[AI: transcribe and summarize](ai.md).

## A recording made with the button is not in the app

Recordings are synced when the Clip is connected. Open the app next to the
device, wait for the sync, or tap **Resync**.

## The firmware update failed

- Make sure the Clip has enough battery and is not recording.
- Keep the phone next to the Clip and the app in the foreground for the whole
  update.
- If the Clip still boots, start the update again. If it does not, recover it
  over USB — see [Firmware Upgrade](../guide/firmware-update.md).

## Audio does not play

On some phones — Huawei devices, and iOS — Opus playback is replaced by WAV
conversion, which takes a moment for long recordings. This is expected.

## Still stuck

- The [Seeed Forum](https://forum.seeedstudio.com/) is where support and other users answer.
- The [Seeed Wiki](https://wiki.seeedstudio.com/respeaker_clip_getting_started/) covers the device side: getting started, the
  firmware update, and the questions that are not about the app.
- A problem in the app or in this documentation: an
  [issue on GitHub](https://github.com/Seeed-Studio/reSpeaker_Clip/issues).

## The text looks too large or broken

The app limits the system's font scaling to a range it can lay out. If a
screen still looks wrong, set the phone's display size back to default.
