---
description: "The device page of the SenseCraft Voice app: rename the Clip, change the recording mode and the brightness, read the battery, update the firmware, unbind or reset it."
---

# Device Management

Open the device page by tapping the Clip's name at the top of the app. It
shows the connection state, the battery, the recording mode and the firmware
version, and it holds the actions that affect the device itself.

At a glance — three of them delete the recordings on the Clip:

| On the page | What it does | The recordings |
|-------------|--------------|----------------|
| Rename Device | A name of your choice, shown in the app and stored on the device | kept |
| Recording Mode | Normal or Enhanced, stored on the device | kept |
| Firmware version → update | A cloud update or a local file; **resets the device's settings** | kept |
| Wi-Fi Router | Puts the Clip on your own network, chosen from a list | kept |
| Refresh | Reads the device status again | kept |
| Purge Device Sessions | Deletes every recording, nothing else | **all deleted** |
| Unbind Device | Clears the pairing and removes the Clip from the app | **all deleted** |
| Reset Device | Factory settings, pairing cleared, restart | **all deleted** |

## Rename

**Rename Device** gives the Clip a name of your choice, shown in the app and
stored on the device. The name the Clip advertises over Bluetooth stays
`Clip XXXX`.

## Recording mode

**Recording Mode** switches the Clip between its two modes. The setting is
stored on the device and applies to every recording made afterwards, with the
button or from the app.

| Mode | What it does | Battery life |
|------|--------------|--------------|
| **Normal** | The plain recording path: the two microphones merged into one signal, with automatic gain control | About 18 hours per charge |
| **Enhanced** | The same, with noise suppression and dereverberation added — better in noisy or reverberant rooms | About 14 hours per charge |

## Firmware update

Tap the firmware version to open the update page. Two sources are offered:

- **CLOUD UPDATE** — the app checks for a newer release and downloads it.
- **LOCAL FILE** — pick a firmware file (`zip` or `bin`) that you received or
  downloaded from the
  [releases page](https://github.com/Seeed-Studio/reSpeaker_Clip/releases).

Before it starts, the app checks that the Clip is connected, has enough
battery and is not recording. Keep the phone next to the Clip and the app in
the foreground until the device has restarted with the new firmware.

> **The update resets the device's settings.** After the update the Clip is on
> its default settings again — pair it again if the app asks you to, and set
> the device name and the recording mode again. A screen-brightness change
> made with `AT+BRIGHTNESS` is lost as well; the app has no setting for it.

The other update methods — USB without a phone, a programmer — are described
in [Firmware Upgrade](../guide/firmware-update.md).

## Wi-Fi router

Tap **Wi-Fi Router** to put the Clip on your own Wi-Fi, so that it is on the
same network as the phone and as a computer or a sync server on that network.
The page lists the networks in range, strongest first; tap one, type its
password and the Clip joins it. The page then shows the address the router
gave it and offers to leave the network again. The network stays saved on the
Clip.

A few networks cannot be used and are marked as such: ones with WPA3 only,
old WEP ones and ones that need a username. Prefer a 5 GHz network: on a
2.4 GHz one the Clip's Bluetooth gets slow. The phone must be connected to
the Clip by Bluetooth to set this up, and the Clip must not be recording.

This is not needed for the app's own sync, which goes over the Clip's
access point. What router mode is for is described in
[Wi-Fi](../guide/wifi.md).

Router mode is **experimental in 1.0.0**: it is not part of the release's
acceptance test, so try it before you depend on it
([release notes](../release_notes/v1.0.0.md#experimental)).

## Unbind

**Unbind Device** disconnects the Clip, clears the pairing on the device and
removes it from the app's list. The Clip holds recordings, so for privacy
this also **erases every recording on the device** — sync what you want to
keep first. Use it before pairing the Clip with another phone. A Clip that is
not connected is only removed from the list. On iOS, also forget the Clip in
the phone's Bluetooth settings afterwards.

## Reset

**Reset Device** returns the Clip to its factory defaults: the settings are
reset, the pairing is cleared and the device restarts. It also **erases every
recording on the device** — sync what you want to keep first.

## Purge recordings

**Purge Device Sessions** deletes all recordings on the device. This cannot
be undone. The device answers when the last one is gone: about 0.14 s per
recording (47 of them in 6.4 s), so a card with many takes a little while.

## Refresh

**Refresh** reads the device status again: battery, free space, firmware
version and the number of recordings.
