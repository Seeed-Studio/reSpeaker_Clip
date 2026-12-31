---
description: "The SenseCraft Voice SDK for Flutter, Android and iOS: scanning, pairing, AT commands, Wi-Fi sync and firmware update for a reSpeaker Clip."
---

# Mobile SDK

The **SenseCraft Voice SDK** gives a phone app everything it needs to talk to
a Clip: scanning and pairing over Bluetooth LE, the AT command transport,
recording sessions, file download, Wi-Fi fast sync and firmware update. It
comes in three flavours with the same shape — **Flutter**, **Android**
(Kotlin) and **iOS** (Swift) — and it is what the
[SenseCraft Voice app](../app/index.md) is built on.

<div class="shot-row">
  <img src="../assets/app/demo-scan.jpg" alt="The Flutter demo app: scan, connect, and the device list">
  <img src="../assets/app/demo-log.jpg" alt="The Flutter demo app: the command buttons and the log panel">
</div>

The screenshots show the Flutter example app, which exercises every feature.

## What the SDK covers — and what it leaves to the app

| In the SDK | Left to the app |
|------------|-----------------|
| BLE scan, connect, MTU negotiation | Accounts, user interface |
| AT command transport (JSON in, JSON out) | Local database of recordings |
| `RecordingSession`: start, stop, pause, resume, bookmarks, file lists | Transcription, summaries, AI providers |
| BLE download with frame tracking, CRC32 check and merge | Transfer policy and progress display |
| Wi-Fi fast sync: switch the access point on, join it, transfer over UDP | |
| OTA firmware update over mcumgr/SMP | Which firmware to install |
| Runtime permission handling | |

## Requirements

| Platform | Package | Needs |
|----------|---------|-------|
| Flutter | `sensecraft_voice` 0.1.0 | Dart 3.6+, Flutter 3.27+; `flutter_blue_plus`, `mcumgr_flutter`, `wifi_iot` |
| Android | `io.sensecraft:sensecraft-voice-android:0.1.0` | API 24+, JDK 17, Android SDK 36, Kotlin 2.1 |
| iOS | Swift package `SenseCraftVoiceIOS` | The package declares iOS 13+ and macOS 10.15+; the UI sample needs iOS 16+ and Xcode with the iOS 16 SDK; CoreBluetooth and Network frameworks |

A **physical phone** is needed for everything that touches the radio —
emulators have no usable Bluetooth or Wi-Fi.

## Run the Flutter example

```sh
git clone https://github.com/Seeed-Studio/reSpeaker_Clip.git
cd reSpeaker_Clip/mobile
bash setup.sh android        # or: bash setup.sh ios
cd sdk/flutter/example
flutter run
```

On iOS, open `ios/Runner.xcworkspace` in Xcode first, choose your own
development team, and make sure the App ID has the **Hotspot Configuration**
capability — the app joins the Clip's Wi-Fi for a fast sync.

Turn the Clip on and make sure it is not connected to another phone. Tap
**Scan**, pick the device, accept the pairing prompt, and wait for the log to
show `Connected. MTU=185`.

| Button | What it sends |
|--------|---------------|
| **Version** | `AT+VERSION` |
| **Status** | `AT+GSTAT` — battery, free space, state |
| **Record** / **Stop** | `AT+START` / `AT+STOP` |
| **List** | `AT+LIST` |
| **BLE DL** | `AT+DOWNLOAD` over Bluetooth |
| **Wi-Fi sync** | `AT+WIFI=on`, join the network, transfer over UDP |
| **OTA** | mcumgr image upload over BLE |
| **Disconnect** | closes the link |

## Run the native samples

Android:

```sh
cd mobile/sdk/android
./gradlew :sample:installDebug
adb shell am start -n io.sensecraft.voice.android.sample/.MainActivity
```

iOS: open `sdk/ios/Examples/iOSVerifyApp/SenseCraftVoiceVerifyApp.xcodeproj`,
set your signing team, and run it on a device. A command-line smoke test
exists as well: `swift run SenseCraftVoiceVerifyCLI smoke`.

## Use the SDK in your own app

Flutter — a path dependency on the package:

```yaml
dependencies:
  sensecraft_voice:
    path: ../sdk/flutter
```

Android — `implementation(project(":"))` from the SDK directory; iOS — add the
local package under `sdk/ios` with *File → Add Package Dependencies*.

The main entry points, the same in all three SDKs (`purgeSessions` and
`factoryReset` exist in the Android and iOS clients only; the Flutter client
has neither):

| Class | Role |
|-------|------|
| `SenseCraftVoiceClient` | Scan, connect, verify that the AT link is ready |
| `AtTransport` | Send AT commands, receive JSON and file-data notifications |
| `RecordingSession` | Recording control, status, file lists, bookmarks, BLE download |
| `WifiHotspotConnector`, `WifiTransferClient`, `WifiFastSyncSession` | Wi-Fi fast sync |
| `RouterConnector` | Router mode: scan the networks in range, join one, leave |
| `OtaSession` | Firmware update from a `.zip` or `.bin` |
| `MtuManager`, `DeviceEvent`, `DeviceStatus`, `SdkLog` | Link details, events, logging |

The BLE service, the characteristics and the frame formats are specified in
the SDK's own document,
[`DEVICE_BLE_PROTOCOL.md`](https://github.com/Seeed-Studio/reSpeaker_Clip/blob/main/mobile/sdk/flutter/docs/DEVICE_BLE_PROTOCOL.md),
and in this documentation under [Protocol](../protocol/index.md).

## Verify a change

```sh
# Flutter
cd mobile/sdk/flutter && flutter pub get && flutter analyze && flutter test
# Android
cd mobile/sdk/android && ./gradlew test && ./gradlew :sample:assembleDebug
# iOS
cd mobile/sdk/ios && swift test && swift run SenseCraftVoiceVerifyCLI smoke
```

## Troubleshooting

| Symptom | Fix |
|---------|-----|
| `java.lang.IllegalArgumentException: 25.0.2` on Android | JDK 25 is too new: install JDK 17 and point Flutter at it with `flutter config --jdk-dir=<path>` |
| `'other' has different root` on Windows | The project is on a drive other than `C:`: copy the example to `C:` and use an absolute path to the SDK |
| `Building with plugins requires symlink support` | Enable Windows Developer Mode |
| No Clip appears in the scan | The Clip is off, out of range, or connected to another phone; power-cycle it and rescan |
| Scan does nothing | Bluetooth permissions denied — reinstall and grant them; on Android 12L and older, switch location on |
| Pairing fails after a factory reset | Remove the stale bond in the phone's Bluetooth settings and retry |
| The phone does not join the Clip's Wi-Fi | Android: grant *Nearby devices* (13+) or *Fine location* (12L−); iOS: accept the hotspot prompt; stay near the Clip |
| Sync fails immediately | A recording is running — stop it first |
| A Wi-Fi sync fails with `UDP download stalled` although every file arrived | An SDK from before this fix waited for the final `TRANSFER_DONE`, which the device sends once. Update the SDK: it ends the transfer once every file passed its CRC32 |

## Limits

- **Router mode is experimental in 1.0.0 and has no sync flow yet.** It is
  not part of the release's acceptance test ([release notes](../release_notes/v1.0.0.md#experimental)).
  `RouterConnector` lists the networks in range (`scanNetworks()`), joins one with its password (`join()`),
  reports the session (`status()`, `rejoin()`) and leaves it (`leave()`).
  `WifiNetwork.joinable` says whether the firmware can join a network (open
  and WPA2-personal), `needsPassword` whether to ask for one. The one-call
  fast sync still joins the Clip's own access point; a sync over the
  router's LAN is the UDP client pointed at the leased address.
- **The SDK is device logic only.** It has no backend, no account and no
  knowledge of transcription services.

The SDKs are licensed under the Apache License 2.0, like the firmware.

## OLED control

See [Custom OLED content](oled.md) for messages, priorities, bitmap layout and differential updates.
