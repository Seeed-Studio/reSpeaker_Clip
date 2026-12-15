---
description: "What the reSpeaker Clip is: an open wearable AI recorder with two microphones, Bluetooth LE and Wi-Fi. Who it is for, how it works with the app, the SDKs and AI services."
---

# reSpeaker Clip

The reSpeaker Clip is an **open wearable AI recorder**: a clip-on device with
two microphones that records speech on its own, syncs the audio to a phone or
a computer over Bluetooth LE or Wi-Fi, and hands it to transcription and
summary models — cloud or local, commercial or self-hosted. Firmware, phone
app, SDKs and protocol are open, so the whole path from microphone to
structured note can be inspected, scripted and changed.

![reSpeaker Clip: 14 hours in enhanced mode, 18 hours in endurance mode — the normal mode of the firmware — per charge](../assets/product/intro.webp)

## At a glance

| Area | What it is |
|---|---|
| **Pickup** | Two PDM microphones, 360° omnidirectional, up to 3 metres |
| **Recording** | Works without a phone: 2 GB of internal storage, 14–18 hours of recording per charge |
| **Feedback** | 0.5-inch OLED display and a vibration motor |
| **Connectivity** | Bluetooth LE 5.3, Wi-Fi 6 (2.4 GHz and 5 GHz), USB |
| **Audio** | 16 kHz mono Opus; *normal* and *enhanced* (noise suppression, dereverberation) modes |
| **AI** | Speech-to-text and summaries with the provider of your choice — or with a model on your own machine |
| **Open** | Zephyr firmware, Python SDK, Flutter / Android / iOS SDKs and the companion app, under the Apache 2.0 license |

## Who it is for

- **Meetings and classes** — put it on the table or on your collar, mark the
  important moments with a click, and walk away with a transcript and meeting
  minutes.
- **Interviews and research** — capture the raw voice data first, then turn it
  into searchable text and notes.
- **Retail and service training** — record conversations on the floor and
  review them afterwards for coaching and quality control.
- **Developers and enterprises** — build your own app on the SDKs, connect the
  device to internal systems or privately deployed models, or change the
  device behaviour in the firmware.

## How it works

<figure>
  <img src="../assets/diagrams/user-workflow.svg" alt="Record on the Clip, sync to a phone or computer, transcribe, summarize, keep">
  <figcaption>Five steps from the microphone to a structured note.</figcaption>
</figure>


1. **Record.** Hold the Action Button for about a second and release. The
   device vibrates and records to its own storage — no phone has to be
   nearby. Click the button to mark a moment, double-click to pause and to
   continue; hold it again to stop.
2. **Sync.** The SenseCraft Voice app pulls recordings over Bluetooth LE, or
   over Wi-Fi when there is a lot to transfer. A computer can do the same with
   the Python SDK or the command-line tools, and over USB the storage mounts
   as a drive.
3. **Transcribe.** The audio goes to the speech-to-text service you configured
   — a cloud API or a model you run yourself.
4. **Summarize.** A language model turns the transcript into meeting minutes,
   class notes or a conversation summary, following the template you pick.
5. **Keep.** Play the recording back, trim it, and export the audio, the
   transcript or the summary.

The device itself only records. Transcription and summaries run in the cloud
or on your own infrastructure — so you decide where your audio goes.

## Three ways in, one command set

Everything the device can do is exposed as JSON **AT commands**, and the same
commands travel over three transports. A client written for one works on the
others.

| Transport | Use it for |
|-----------|------------|
| Bluetooth LE | Pairing, recording control, configuration, OTA updates, small downloads |
| Wi-Fi | Fast bulk download of recordings — the device is its own access point, or joins your router |
| USB | A serial port for the same commands, the storage as a mass-storage drive, firmware recovery |

The details are in the [AT command protocol](../protocol/index.md).

## What is in the ecosystem

<figure>
  <img src="../assets/diagrams/ecosystem.svg" alt="The Clip in the centre, linked over Bluetooth and Wi-Fi to the phone app and to computers, over USB to the charging base, and through the app or your own code to AI services">
  <figcaption>The Clip in the middle: phones and computers talk to it directly; AI services are reached through the app or your own code.</figcaption>
</figure>


| Piece | What it is |
|-------|------------|
| [The device](hardware.md) | nRF5340 + nRF7002 wearable recorder with OLED, haptics and 2 GB of storage |
| [SenseCraft Voice app](../app/index.md) | The companion phone app: pairing, sync, transcription, summaries, firmware updates |
| [Python SDK](../developers/python-sdk.md) | Control the device and download recordings from a computer or a server |
| [Mobile SDKs](../developers/mobile-sdk.md) | Flutter, Android and iOS SDKs for building your own app |
| [AT command protocol](../protocol/index.md) | The contract between device and client, over BLE, UDP and USB |
| [Firmware](../firmware/build.md) | The Zephyr RTOS firmware of the device, buildable from this repository |

## Where to go next

- [Buy at Seeed Studio](https://www.seeedstudio.com/respeaker-clip-wearable-ai-recorder.html) — the product page (SKU 100020126).
- [Seeed Wiki: Getting Started](https://wiki.seeedstudio.com/respeaker_clip_getting_started/) — the official getting-started notes, the firmware
  update guide and the Q&A.
- [Hardware](hardware.md) — parts, wearing, specifications.
- [Quick Start](quick-start.md) — from the box to a first summary in ten minutes.
- [SenseCraft Voice app](../app/index.md) — what the app can do.
- [AT command protocol](../protocol/index.md) — if you are writing a client.
