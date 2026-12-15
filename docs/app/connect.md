---
description: "Add a reSpeaker Clip in the SenseCraft Voice app: find it over Bluetooth, pair it, and what to do when it does not show up."
---

# Connect a Device

Pairing takes about half a minute: the app finds the Clip over Bluetooth, you
confirm the pairing on the phone, and from then on the two reconnect by
themselves.

<div class="shot-row">
  <img src="../assets/app/add-device.jpg" alt="Home screen with the Add Device button">
  <img src="../assets/app/scan.jpg" alt="Searching for devices: one Clip found, with a Connect button">
  <img src="../assets/app/pair.jpg" alt="Bluetooth pairing request for the Clip">
</div>

## Pair the Clip

1. **Switch the Clip on.** Press and hold the Action Button until the screen
   lights up.
2. **Stay close.** Keep the phone within half a metre of the device.
3. **Tap Add Device.** The button sits at the top of the app's home screen.
4. **Pick your Clip.** The app lists the devices it can see, each under a name
   of `Clip` plus four characters. Tap **Connect** next to yours.
5. **Confirm the pairing.** When the phone asks to pair with the Clip, check
   that the name matches and confirm.

The app then reads the device's status — battery, firmware version, free
space — and the Clip appears in the device selector at the top of the app.

## Things to know

- **The four characters are the device's identity.** A Clip called `Clip EAE0`
  shows the same `EAE0` in its Wi-Fi network name, `ClipAP_EAE0`. If you own
  several devices, this is how you tell them apart.
- **One phone at a time.** The Clip keeps a single Bluetooth bond, and the
  production firmware does not let a second phone take a paired device over.
  To hand a Clip over, unbind it in the current phone's app first — see
  [Device management](device.md).
- **The app belongs to an account.** A Clip that is bound to another account
  has to be unbound there before you can add it.
- **The link drops with distance.** The app reconnects on its own when the
  phone is back in range and carries on with unfinished syncs.

## If the Clip does not show up

- Make sure the device is switched on and has enough battery; charge it and
  try again if it is low.
- Move the phone closer and tap **Rescan**.
- Check that Bluetooth is on and that the app is allowed to use it. On Android
  12L and older, location must also be switched on for Bluetooth scanning.
- The Clip may be connected to another phone. Switch that phone's Bluetooth
  off, or unbind the device there.
- Remove an old entry for the Clip from the phone's Bluetooth settings and
  pair again — a stale bond makes the pairing fail.
- Restart the app, then restart the Clip (switch it off and on again).
