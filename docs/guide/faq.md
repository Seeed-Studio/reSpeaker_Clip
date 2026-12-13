# Device FAQ

Problems with the Clip itself. For the phone app, see the
[App FAQ](../app/faq.md); for build and firmware problems,
[Firmware Troubleshooting](../firmware/troubleshooting.md).

## It does not switch on

- Press and hold the Action Button until the display lights up — it takes a
  moment.
- A deeply discharged battery may need ten minutes on the charger before the
  device reacts. Place it on the base and retry.
- Check that the charging contacts on the device and on the base are clean and
  touch each other, and that the cable and the adapter work.

## It does not charge

- Seat the device firmly on the base; twist it gently so the magnetic contacts
  connect.
- Clean the contacts on both sides.
- The charger stops below 0 °C and above 45 °C. Let the device reach room
  temperature.
- Try another cable and another adapter.

## The display stays dark

The display switches itself off after a few seconds to save power. Click the
button once to show the status. Its brightness can be raised with
`AT+BRIGHTNESS`, from 0 to 255.

## A recording does not start

- **Battery low.** The device vibrates an alert and shows *Cannot Record* /
  *Battery Low*. Charge it first.
- **Storage full.** The screen says *Cannot Record* / *Storage Full*: recordings
  are refused when the storage is nearly full.
  Sync the recordings to the phone — the app deletes them from the Clip once
  they are on the phone — or delete some with the SDK.
- **USB mass storage is on.** While the storage is mounted on a computer, the
  device cannot record and shows *Cannot Record* / *USB Drive On*. Switch USB
  off with `AT+USB=off`.
- **Wi-Fi is on.** The device refuses a recording while its Wi-Fi is up and
  shows *Cannot Record* / *WiFi Is On*. Switch Wi-Fi off with `AT+WIFI=off`,
  or wait five minutes for it to switch itself off.
- **SD card error.** The screen says *Cannot Record* / *SD Card Error*. Try
  again; if it stays, format the card (`AT+FORMAT` deletes every recording
  on it) or replace it.

## The recording seems to have stopped

- **It is paused.** The display shows the pause symbol with the time recorded
  so far, and nothing is recorded meanwhile. A double-click pauses the
  recording, so two clicks that were meant as one bookmark can do it.
  Double-click again to continue; a long press stops the recording.

## Wi-Fi does not switch on

- **A recording is running — or paused.** The device refuses Wi-Fi while it
  records. Stop the recording first; a paused one has to be stopped as well.
- **Battery low.** Wi-Fi is refused below 15 % or 3.5 V while the device is not
  charging.
- **Router mode.** `AT+WSTA` needs the router's name and password first. See
  [Wi-Fi](wifi.md).

## A recording sounds poor

- Keep the microphone openings on top free. Fabric over the device dulls the
  sound.
- Stay within about three metres of the speakers.
- Try the other recording mode: *enhanced* removes noise and reverberation but
  can over-process very clean speech; *normal* leaves the sound as it was.

## It does not appear in the app

See [Connect a device](../app/connect.md). In short: switch it on, keep the
phone close, and make sure it is not paired with another phone.

## It switched off by itself

At a critical battery voltage the device saves its state and switches off to
protect the battery. Charge it.

## It restarted by itself

If the firmware ever stops responding, the device restarts on its own
within about a minute and is then back to normal. A recording that was
running at that moment is interrupted; what had already been written to
the storage is kept. If it happens more than once, note what the device
was doing: `AT+WSTA=diag` tells the next start why it restarted.

## It does not react to the button

- Keep holding the button for about three seconds until the power-off screen
  appears, then release. Switch it on again after a moment.
- If that does not help, put it on the charger: a device on USB ignores the
  power-off gesture, so take it off the base to switch it off.
- As a last resort, let the battery run down, charge the device for ten minutes
  and switch it on again. Recordings already on the storage are kept.

## Wi-Fi does not come on

- Wi-Fi needs at least 15 % battery, or 3.5 V. On the charger this limit does
  not apply.
- The Wi-Fi switches itself off five minutes after the last sync or command,
  also with a phone still connected. Switch it on again from the app, with
  `AT+WIFI=on`, or — in router mode — `AT+WSTA=on`.
- In router mode, check the network name and password with `AT+WSTA?`, and
  prefer a 5 GHz network. Diagnostics: `AT+WSTA=diag`.

## The storage is full

The status shows the free space (`AT+STORAGE` in an AT terminal; the app shows
it on the device page). Sync and delete recordings you no longer need, or
**Reset Device** in the app to erase everything — see
[Device management](../app/device.md).

## A firmware update went wrong

If the device still boots, start the update again from the app. If it no
longer starts, recover it over USB — see [Firmware Upgrade](firmware-update.md).

## Care

- Avoid extreme temperatures; do not leave the device in a hot car.
- Keep the charging contacts clean and dry.
- The housing is sealed. Do not open it; updates and recovery work over USB
  and Bluetooth without opening the case.
