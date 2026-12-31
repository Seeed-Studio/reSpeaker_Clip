---
description: "The button gestures of the reSpeaker Clip — bookmark, record, pause, power off — what the OLED shows, and what each vibration means."
---

# Buttons and Display

The Clip has one button, a small OLED and a vibration motor. Every gesture is
confirmed by a vibration, so you can operate it without looking at it.

![Button gestures: start and stop a recording by holding for a second, mark a moment with a click, switch off with a long hold](../assets/product/recording-ops.webp)

The picture does not show the newest gesture: a double-click pauses a
recording and starts it again.

## Action Button

| Gesture | While idle | While recording |
|---------|-----------|-----------------|
| **Click** | Shows the status screen | Marks the current moment (a bookmark) |
| **Double-click** | — | Pauses the recording; double-click again to continue |
| **Hold for about one second, then release** | Starts a recording | — |
| **Hold for about one second** | — | Stops the recording |
| **Keep holding for about three seconds** | Shows the power-off screen | Stops the recording, then shows the power-off screen |
| **Release on the power-off screen** | Switches the device off | Switches the device off |

<figure>
  <img src="../assets/diagrams/button-gestures.svg" alt="Four button timelines against a three-second scale: a click is a short pulse; a double-click two; a hold vibrates at the one-second mark and the release starts or stops a recording; a hold past three seconds vibrates again and the power-off screen appears">
  <figcaption>The gestures on a timeline: what the button does at one second and at three.</figcaption>
</figure>

How it feels in practice:

- **Start.** Hold the button. The device vibrates once after about a second.
  Release it and the recording starts.
- **Stop.** Hold the button again. The device vibrates twice and the recording
  stops.
- **Mark.** Click once to drop a bookmark at the current position. The app and
  the SDKs list the bookmarks of a recording with their offsets.
- **Pause and resume.** Double-click to pause: one short vibration, and the
  screen shows the pause symbol with the time recorded so far. Double-click
  again to go on. A paused recording records nothing — stop it with a long
  press as usual.
- **Switch off.** Keep holding past the first vibration. After about three
  seconds the power-off screen appears; release to switch off. On the charger
  the device ignores the power-off gesture.
- **Status.** Click while idle to see the battery and connection state.

Starting a recording needs enough battery. At a critical battery level the
device answers with an alert vibration and shows *Cannot Record* / *Battery
Low* instead.

## Turning it on

Press and hold the Action Button until the display lights up. A device that
does not react may be deeply discharged — charge it for ten minutes on the
base and try again.

## What the display shows

| Screen | Meaning |
|--------|---------|
| **Status bar** | Battery percentage and battery icon (with a lightning bolt while charging), plus a symbol on the right for what is going on: **USB drive mode** (USB trident, when `AT+USB=on` is active), **Wi-Fi router mode** (standard Wi-Fi fan), **Wi-Fi access-point mode** (hotspot rings), a transfer in progress, recordings that have not been synced yet, or Bluetooth connected. Active USB drive and Wi-Fi icons take priority over idle Bluetooth and unsynced indicators so you can see immediately which mode is blocking recording. It disappears after about ten seconds — after three when a paired phone/computer connects, Wi-Fi comes up, or USB drive mode turns on while the screen was off. |
| **Recording** | A row of rounded bars that stretch and shrink with your voice for the first ten seconds, then a single still dot for as long as the recording runs. |
| **Paused** | The pause symbol with the elapsed time (`12:34`), standing still. |
| **USB connected** | A cable icon for three seconds when the charger or a computer is plugged in, then the status bar with the charging symbol. |
| **Pairing guide** | Shown when the device is on but not paired with a phone, so you can find it in the app. |
| **Power-off screen** | The power symbol and *Power Off* — shown from about three seconds of holding; releasing here switches the device off. |
| **Update progress** | A progress bar while a firmware update is being installed. |

When something does not work, the screen shows an exclamation mark and says
what and why on two lines under it:

| The screen says | When |
|-----------------|------|
| *Cannot Record* / *Battery Low* | The battery is too low to record. Charge the device. |
| *Cannot Record* / *WiFi Is On* | Wi-Fi was switched on manually (a sync is running or waiting). Switch it off in the app, or wait five minutes for the Wi-Fi to switch itself off. *(During an unattended auto-sync window after a recording, holding the button closes Wi-Fi and starts the new recording automatically.)* |
| *Cannot Record* / *USB Drive On* | The computer has the card as a drive. Eject it first. |
| *Cannot Record* / *SD Card Error* | The card could not be read. Try again; if it stays, check or replace the card. |
| *Cannot Record* / *Storage Full* | No room left. Delete recordings. |
| *Cannot Record* / *Try Again* | The recording could not be started for another reason. |
| *Rec Stopped* / *Storage Full* | The card ran full during a recording. What was recorded before is kept. |
| *WiFi Error* / *Battery Low*, *WiFi Error* / *Try Again* | Wi-Fi could not be started from the app. |
| *Powering Off* / *Battery Empty* | The battery is exhausted; the device switches itself off. |

The display is off most of the time to save power. It lights up for what
happens to the device — a button press, a recording starting or stopping, the
charger being plugged in — and briefly when the paired phone or computer
connects or when Wi-Fi comes up. What the app does after that (reading the
status, listing or syncing recordings) does not wake it. Its brightness can be
set from 0 to 255 with `AT+BRIGHTNESS` (the default is 32).

## Vibrations

| Vibration | Meaning |
|-----------|---------|
| One short pulse while holding | The one-second mark — release to start a recording |
| Two short pulses | A recording stopped, or the device is switching off |
| One short pulse | A recording was paused or resumed, or a bookmark was set — the gesture was accepted |
| Alert pattern | A recording could not be started, or one was stopped — the screen says why. Also while the button is held at a critical battery level. |

## Custom messages

A connected app can show temporary [text or graphics](../developers/oled.md).
Normal messages appear while idle. A high-priority message can replace
the entire recording page, including the recording dot. Recording continues.
When the message expires or is cleared, the recording dot returns if
recording is still active.
