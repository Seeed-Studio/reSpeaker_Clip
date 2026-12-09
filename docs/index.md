---
layout: home

hero:
  name: reSpeaker Clip
  text: Open Wearable AI Recorder
  tagline: A clip-on recorder that captures speech anywhere and turns it into transcripts, summaries and structured notes. Open firmware, open SDKs, one documented protocol.
  actions:
    - theme: brand
      text: AT Command Protocol
      link: /protocol/
    - theme: alt
      text: Firmware Upgrade
      link: /guide/firmware-update
    - theme: alt
      text: GitHub
      link: https://github.com/Seeed-Studio/reSpeaker_Clip

features:
  - title: AT Command Protocol
    details: The JSON command set shared by BLE, USB CDC and UDP — recording, sessions, downloads, configuration and diagnostics.
    link: /protocol/
  - title: Firmware Upgrade
    details: USB serial DFU without opening the case, BLE OTA, or a programmer when you have one.
    link: /guide/firmware-update
  - title: Build and Flash
    details: Install the toolchain, build the debug or production image, flash it, read the console.
    link: /firmware/build
  - title: Architecture
    details: Event system, threads, audio pipeline, storage, transports and the hardware interfaces of the board.
    link: /firmware/architecture
  - title: Custom Apps
    details: Build your own Zephyr app on the board — sysbuild defaults, signing, OTA and recovery.
    link: /firmware/custom-app
  - title: Troubleshooting
    details: Symptom, cause and fix for build, console, runtime, storage and recovery problems.
    link: /firmware/troubleshooting
---

## Where do I start?

| I want to... | Go to |
|--------------|-------|
| Control the device from my own software | [AT Command Protocol](./protocol/index.md) and [UDP File Transfer](./protocol/udp.md) |
| Upgrade a device | [Firmware Upgrade](./guide/firmware-update.md) |
| Build the firmware from source | [Build and Flash](./firmware/build.md) |
| Understand how the firmware works | [Architecture](./firmware/architecture.md) |
| Build my own app on the Clip board | [Custom App Guide](./firmware/custom-app.md) |
| Fix a stuck device or a build error | [Troubleshooting](./firmware/troubleshooting.md) |
| See what changed in a version | [Release Notes](./release_notes/index.md) |
