---
description: "The parts of the reSpeaker Clip: nRF5340 and nRF7002, two PDM microphones, the 88×48 OLED, the microSD card, the magnetic charging base. Specifications, wearing, charging."
---

# Hardware

A round clip-on recorder, 0.5-inch OLED on the front, two microphones on top
and one button on the side. It charges on a magnetic base that also carries
USB.

<div class="shot-row">
  <img src="../assets/product/front.webp" alt="reSpeaker Clip, front view with the OLED showing an audio waveform" width="300">
  <img src="../assets/product/back.webp" alt="reSpeaker Clip, back view with the magnetic lapel clip attached" width="300">
</div>

## Parts and controls

<figure>
  <img src="../assets/product/hardware.jpg" alt="Top view, bottom view and charging base of the reSpeaker Clip">
  <figcaption>Top view, bottom view and charging base.</figcaption>
</figure>

| Part | What it does |
|------|--------------|
| **OLED display** | Status at a glance: battery and charging, Bluetooth, Wi-Fi, a transfer in progress, the recording state. It also shows errors and the progress of a firmware update. |
| **Microphones ×2** | Two PDM microphones pick up sound from every direction, up to about 3 metres. Keep the two openings on top clear. |
| **Action Button** | The only button. It starts and stops a recording, marks a moment, shows the status and switches the device off — see [Buttons and display](../guide/buttons-and-display.md). |
| **Magnetic charging contacts** | Four pins on the back: they charge the battery and carry the USB connection. |
| **Charging base** | Powered by USB-C. Sit the device on it to charge; gently twist the device so the contacts sit firmly. |
| **Vibration motor** | Confirms every button gesture, so you know a recording started without looking. |

## Wearing it

![Three ways to wear the reSpeaker Clip: magnetic attachment, clip-on, neck hanging](../assets/product/wearing.jpg)

| Way | How |
|-----|-----|
| **Magnetic** | Put the magnetic patch inside the clothing and let the Clip snap onto it from the outside. |
| **Clip-on** | Attach the Clip to the magnetic lapel clip and clip that to a collar or pocket. |
| **Neck hanging** | Thread the lanyard through the hole and wear the Clip around your neck. |

For the best pickup, the microphone openings should face the speakers and the
device should not be covered by fabric.

## Charging

1. Connect the charging base to a USB power adapter or a computer with the
   USB-C cable.
2. Place the Clip on the base with the charging contacts facing down. Twist it
   gently until it sits firmly.
3. The OLED shows that the device is charging.

The same four contacts carry USB data. A data-capable cable and a powered base
are needed for the USB features — the serial port, the storage as a drive and
firmware recovery. A cable that only charges works for charging alone.

If the device does not charge, check that the contacts are clean and aligned,
try another cable or adapter, and charge for ten minutes before turning the
device on again.

<figure>
  <img src="../assets/diagrams/battery-states.svg" alt="Battery states: on the base the Clip charges through trickle, constant current and constant voltage until it is full at 4.25 V; on battery it runs until 15 percent shows a warning, then at 3.1 V for two minutes switches itself off; a deeply discharged cell comes back after about ten minutes on the base">
  <figcaption>The battery states of the Clip, from the base to empty and back.</figcaption>
</figure>

## What's in the box

| Item | Quantity | For |
|------|----------|-----|
| reSpeaker Clip | 1 | The recorder |
| Magnetic lapel clip | 1 | Attaching the device to clothing |
| Magnetic patch | 1 | Magnetic attachment |
| Charging base | 1 | Charging and USB |
| USB-C cable, 0.5 m | 1 | Powering the base |
| Neck lanyard | 1 | Wearing the device around the neck |

## Specifications

| Specification | Details |
|---------------|---------|
| Main controller | Nordic nRF5340 (application core + network core) |
| Wireless | Nordic nRF7002 Wi-Fi 6, 2.4 GHz and 5 GHz; Bluetooth LE 5.3 |
| Microphones | 2 × PDM, 360° omnidirectional, up to 3 metres |
| Audio | 16 kHz mono, Opus at 32 kbps; *normal* and *enhanced* modes (noise suppression and dereverberation) |
| Display | 0.5-inch OLED, 88 × 48 pixels |
| Interaction | Action Button, vibration motor |
| Internal storage | 2 GB — about 120 hours of recording |
| Battery | 240 mAh rechargeable Li-Po; 14 hours of continuous recording in enhanced mode, 18 hours in normal mode (the endurance mode of the product overview) |
| Charging | 4-pin magnetic connector, charging base with USB-C |
| USB | USB serial (CDC ACM) and mass storage (the recording storage) through the base |
| Wearing | Magnetic attachment, lapel clip, neck lanyard |
| Temperature | Operating range −20 °C to 60 °C; avoid use outside it. Charging stops below 0 °C and above 45 °C |

The figures are the product specification. Battery life depends on the
recording mode, the radio use and the temperature.

## Inside the device

<figure>
  <img src="../assets/diagrams/hardware-blocks.svg" alt="Block diagram: nRF5340 application and network cores, nRF7002 Wi-Fi on QSPI, PDM microphones, OLED, microSD, SPI flash, USB, and the nPM1300 power manager with battery and vibration motor">
  <figcaption>The application core owns the peripherals; the network core runs the BLE controller; the nRF7002 adds Wi-Fi.</figcaption>
</figure>


For anyone who wants to go deeper — the firmware section describes each of
these in detail.

| Block | Part | Role |
|-------|------|------|
| Application processor | nRF5340 application core | Runs the firmware: audio, storage, the user interface, the AT command server |
| Bluetooth controller | nRF5340 network core | Runs the BLE link layer, separately from the application |
| Wi-Fi radio | nRF7002 | 2.4 GHz and 5 GHz station and access point, connected over QSPI |
| Power management | Nordic nPM1300 | Charger, fuel gauge interface and the regulators for every rail |
| Storage | microSD card inside the housing (FAT32), 8 MB SPI flash | Recordings on the card; settings and firmware update slots on the flash |
| Display | CH1115 OLED, 88 × 48 | Status display on I2C |
| USB | nRF5340 USB device | CDC ACM serial port and SD-card mass storage |

The buses, pins and regulators are listed in
[Architecture](../firmware/architecture/hardware-and-config.md#hardware-interfaces) and in
[Power Management](../firmware/power.md#regulator-map).

## Documents

- [User manual (PDF)](https://files.seeedstudio.com/wiki/reSpeaker_Clip/respeaker_clip_user_manual.pdf)
- [3D model, STEP](https://files.seeedstudio.com/wiki/reSpeaker_Clip/respeaker_clip_20260724.stp)
- [Product page](https://www.seeedstudio.com/respeaker-clip-wearable-ai-recorder.html)
- [Seeed Wiki: Getting Started](https://wiki.seeedstudio.com/respeaker_clip_getting_started/)
