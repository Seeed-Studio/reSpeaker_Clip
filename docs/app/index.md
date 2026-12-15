---
description: "SenseCraft Voice, the companion app for the reSpeaker Clip: what it does, how to install it on Android and iOS, and what it needs."
---

# SenseCraft Voice App

**SenseCraft Voice** is the companion app for the reSpeaker Clip. It pairs
with the device over Bluetooth, keeps its recordings in order, pulls the audio
over Bluetooth or Wi-Fi, and sends it to the speech-to-text and language models
you configure — then plays it back, lets you trim it, and exports the audio,
the transcript or the summary. It also updates the device firmware.

<div class="shot-row">
  <img src="../assets/app/add-device.jpg" alt="SenseCraft Voice home screen with the Add Device button">
  <img src="../assets/app/transcribe.jpg" alt="A recording in SenseCraft Voice before transcription">
  <img src="../assets/app/summary.jpg" alt="The Transcribe & Summarize sheet with template, language and model selection">
</div>

The screenshots were taken on Android; iOS looks slightly different, and
labels change between app versions.

## What it does


| Area | Details |
|------|---------|
| **Devices** | Find and pair a Clip, see battery and firmware version, rename it, switch the recording mode, update the firmware, unbind or reset it |
| **Recording** | Start, pause and stop a recording on the Clip from the phone, drop bookmarks — or record with the phone's own microphone |
| **Files** | All recordings in one list, with folders, search, filter and sort, a recycle bin and batch transcription |
| **Sync** | Automatic download over Bluetooth, or *Wi-Fi fast sync* for large recordings; interrupted transfers resume |
| **Playback and export** | Waveform player, trimming, export of the recording (Opus, MP3, WAV), the transcript or the summary |
| **AI** | Speech-to-text and summaries with the provider of your choice, prompt templates, speaker labelling |
| **Updates** | Firmware update over Bluetooth, from the cloud or from a local file |

The app is open source and lives in this repository, in
[`mobile/app`](https://github.com/Seeed-Studio/reSpeaker_Clip/tree/main/mobile/app).
The device-side part — scanning, the AT commands, file transfer, Wi-Fi sync
and OTA — is a separate library, the
[SenseCraft Voice SDK](../developers/mobile-sdk.md), which you can use to
build an app of your own.

<figure>
  <img src="../assets/diagrams/mobile-app-architecture.svg" alt="The Flutter app stands on the SenseCraft Voice SDK, which talks to the Clip; the app reaches a backend over HTTPS for the account and the AI providers">
  <figcaption>The app, the SDK it is built on, the device, and the backend.</figcaption>
</figure>


## Install

Scan the code or open the
[SenseCraft Voice download page](https://sensecraft-voice-download.seeed.cc/)
on your phone.

<img src="../assets/product/app-qr.png" alt="QR code for the SenseCraft Voice download page" width="300">

| | Requirement |
|---|---|
| Android | Android 7.0 or later |
| iOS | iOS 15.6 or later |
| Account | A SenseCraft account — sign in with Apple, Google or GitHub, or with your e-mail address |

The app asks for a few permissions the first time you use them:

- **Bluetooth**, to find and connect the Clip.
- **Nearby devices / local network**, to join the Clip's Wi-Fi for fast sync.
- **Microphone**, only if you record with the phone.
- **Notifications** (Android), to show a running recording.

## Sign in and set up

1. Open the app and sign in. You can register with your e-mail address inside
   the app.
2. The first time, the app walks you through its **AI CONFIG** page: add a
   speech-to-text service and a language model there, or skip it and do it
   later. Nothing is sent anywhere until you configure a provider and allow it.
3. Tap **Add Device** to connect your Clip — see
   [Connect a device](connect.md).

## Where do the recordings and keys live?

- **Recordings** are on the Clip until they are synced. The app copies them to
  the phone and checks that the copy is complete; then it deletes the original
  from the device, so the Clip gets its space back
  ([Recordings](recordings.md#after-the-sync)). Back up what you want to keep —
  export it or share it.
- **Transcription and summaries** are computed by the providers you
  configured. Their access keys are saved with your SenseCraft account, not
  only on the phone, so they are available on every device you sign in to.
- **Before any audio or text leaves the phone** for the first time, the app
  asks for your consent to share AI data. You can decline; transcription and
  summaries then stay off.

## In this section

- [Connect a device](connect.md) — pairing, and what to do when the Clip does
  not show up.
- [Recordings and sync](recordings.md) — recording, the file list, Bluetooth
  and Wi-Fi sync, playback and export.
- [AI: transcribe and summarize](ai.md) — providers, templates, consent.
- [Device management](device.md) — battery, recording mode, firmware updates,
  unbind and reset.
- [App FAQ](faq.md) — the questions that come up most often.
