---
description: "Set up the reSpeaker Clip in about ten minutes: charge it, install the SenseCraft Voice app, pair it, make a first recording and get its summary."
---

# Quick Start

From the box to a first summary in about ten minutes.

You need the Clip itself ([buy it at Seeed Studio](https://www.seeedstudio.com/respeaker-clip-wearable-ai-recorder.html)), its charging
base and cable, and a phone. No programmer, no opened case.

## 1. Charge it

Connect the charging base to a USB power adapter or a computer with the
USB-C cable and place the Clip on it, contacts facing down. The OLED shows
that it is charging. Details are in [Hardware](hardware.md#charging).

## 2. Turn it on and put it on

Press and hold the **Action Button** until the display lights up. Clip it to
your collar with the lapel clip, attach it with the magnetic patch, or hang it
around your neck with the lanyard — whichever suits the situation.

## 3. Install the app

Scan the code with your phone, or open the
[SenseCraft Voice download page](https://sensecraft-voice-download.seeed.cc/).
Open the app and sign in (Apple, Google, GitHub or e-mail).

<div class="shot-row">
  <img src="../assets/product/app-qr.png" alt="QR code for the SenseCraft Voice download page" width="260">
</div>

## 4. Add the Clip in the app

Tap **Add Device** on the app's home screen. The app searches for devices
nearby; each Clip shows up under its own name, `Clip` plus four characters.
Tap **Connect** next to yours and confirm the Bluetooth pairing request.

<div class="shot-row">
  <img src="../assets/app/add-device.jpg" alt="Home screen with the Add Device button">
  <img src="../assets/app/scan.jpg" alt="Searching for devices: one Clip found, with a Connect button">
  <img src="../assets/app/pair.jpg" alt="Bluetooth pairing request for the Clip">
</div>

If the Clip does not appear, switch it on, keep the phone within half a metre
of it and scan again. More help is in [Connect a device](../app/connect.md).

## 5. Record

Hold the **Action Button** for about a second, until the device vibrates once,
and release. The display shows a recording animation. Hold it again to stop.
A single click marks the current moment, and a double-click pauses the
recording — double-click again to continue.

![Button gestures: start and stop a recording by holding for a second, mark a moment with a click](../assets/product/recording-ops.webp)

The recording is stored on the Clip itself, so the phone does not have to stay
connected while you record.

## 6. Let the app sync

When the Clip is connected, the app downloads new recordings over Bluetooth by
itself. For long recordings, a **Fast Sync** pulls them over Wi-Fi instead.
See [Recordings and sync](../app/recordings.md).

## 7. Transcribe and summarize

Transcription needs a speech-to-text service and a language model. Open
**AI CONFIG** at the bottom of the app and check that both **STT Service** and
**LLM Service** are configured. If one shows *Not configured*, tap it, choose a
provider, enter its access key and tap **Test Connection**.

<div class="shot-row">
  <img src="../assets/app/ai-config.jpg" alt="AI Configuration page with STT and LLM services">
  <img src="../assets/app/llm-form.jpg" alt="Form for a new language model provider">
</div>

Then open a recording and tap **Transcribe & Summarize**. Pick a template —
meeting summary, class summary, daily conversation — and tap **Generate Now**.

<div class="shot-row">
  <img src="../assets/app/transcribe.jpg" alt="A recording without a transcript, with the Transcribe & Summarize button">
  <img src="../assets/app/summary.jpg" alt="Transcribe and summarize: template, audio language, STT and LLM model">
</div>

The whole flow, including the providers you can choose and where your keys are
kept, is in [AI: transcribe and summarize](../app/ai.md).

## Without the app

- **On a computer**: the [Python SDK](../developers/python-sdk.md) and the
  [command-line tools](../developers/python-lib.md) control the Clip over
  Bluetooth or Wi-Fi and download recordings.
- **Over USB**: the storage mounts as a drive and a serial port accepts the
  same commands — see [USB](../guide/usb.md).
- **Buttons only**: everything about the one button and the display is in
  [Buttons and display](../guide/buttons-and-display.md).

## Next steps

- [Recording](../guide/recording.md) — the two modes, bookmarks, storage
- [Wi-Fi](../guide/wifi.md) — fast sync, router mode, sync without a phone
- [AI: transcribe and summarize](../app/ai.md)
- [Device management](../app/device.md) — battery, recording mode, firmware updates
- [Firmware upgrade](../guide/firmware-update.md) — the other ways to update
- [AT command protocol](../protocol/index.md) — for your own client
