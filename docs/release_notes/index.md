---
description: "Release notes of the reSpeaker Clip firmware, one page per version, with the artifacts of each release."
---

# Release Notes

One page per firmware version, newest first. Every version's images — debug
and production, as merged hex files, OTA packages and signed app images — are
on the
[GitHub Releases page](https://github.com/Seeed-Studio/reSpeaker_Clip/releases);
see [Firmware Upgrade](../guide/firmware-update.md) for which file to use. How a version is
cut and published is in the [Release Process](../firmware/release.md).

| Version | What it is |
|---------|------------|
| [1.0.0](./v1.0.0.md) | Feature release: live audio over Wi-Fi, pause from the button, `clip.dfu`; experimental: router mode (`AT+WSTA`) with a list of networks to choose from, phone-less LAN sync (`AT+UDP`); a hardening pass over Wi-Fi, the SD card, charging and the update path. |
| [0.1.5](./v0.1.5.md) | Stability release: reliability, battery experience and Wi-Fi robustness; RTC live listening; the factory serial number and its hardening; on-demand storage cleanup (`AT+GC`). |
| [0.1.4](./v0.1.4.md) | Follow-up for one field bug: after the rapid-click power-off fix, the confirming button release was still occasionally not recognized on the power-off screen. |
| [0.1.3](./v0.1.3.md) | Accumulated fix round since 0.1.0: interaction latency, fuel-gauge accuracy, display integrity, boot robustness, OTA input gating and the power-off flow; per-device identities in the test firmware, a Python API sync and a documentation overhaul. |
| [0.1.0](./v0.1.0.md) | First release built and published by CI. Firmware-side, fixes the close-range Wi-Fi transfer packet loss seen on some phones. |
| [0.0.9](./v0.0.9.md) | Battery display stability, UDP transfer reliability (selective-repeat bitmap NACK, paced retransmit), CI infrastructure, Apache-2.0 license. |
| [0.0.8](./v0.0.8.md) | Battery state-of-charge accuracy: direct fuel-gauge SoC, charge-complete 100 % display, cached storage status, faster boot with many sessions. |
| [0.0.7](./v0.0.7.md) | Bug fixes and reliability: BLE identity rotation for the iOS stale-bond pairing failure, HFXO/LFXO load-capacitor tuning, a settings-loader stack overflow, jumping battery percentage. Product name unified to reSpeaker. |
| [0.0.6](./v0.0.6.md) | Pairing and recovery robustness, battery display accuracy, and the BLE AT protocol specification corrected to match the real JSON responses. |
| [0.0.5](./v0.0.5.md) | Idle power optimization: steady-state idle current from about 1.5 mA to about 170 µA on the production image, and the first debug/production firmware split. |

Versions 0.1.0 to 0.1.4 were published as pre-releases by CI. There are no
separate notes for versions before 0.0.5.
