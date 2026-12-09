# Documentation Map

Entry point for all reSpeaker Clip documentation. English docs are canonical.

This directory is also the source of the documentation website:
<https://seeed-studio.github.io/reSpeaker_Clip/>. GitHub Actions builds it with
[VitePress](https://vitepress.dev) on every push to `main`
(`.github/workflows/docs.yml`). `index.md` is the landing page and
`.vitepress/config.mts` holds the nav and sidebar; this file is the map for
people reading the repository on GitHub and is not part of the site.

To preview the site locally (Node 20 or newer):

```sh
cd docs && npm ci && npm run dev
```

## Where do I start?

| I want to... | Go to |
|--------------|-------|
| Control the device from my own software | [protocol/index.md](protocol/index.md) (overview), [protocol/at-commands.md](protocol/at-commands.md), [protocol/udp.md](protocol/udp.md) |
| Upgrade a device in the field | [guide/firmware-update.md](guide/firmware-update.md) |
| Build the firmware from source | [firmware/build.md](firmware/build.md) |
| Understand the firmware | [firmware/architecture.md](firmware/architecture.md) |
| Build my own app on the Clip board | [firmware/custom-app.md](firmware/custom-app.md) |
| Debug power draw | [firmware/power.md](firmware/power.md) |
| Fix a stuck device / common errors | [firmware/troubleshooting.md](firmware/troubleshooting.md) |
| Publish a release | [firmware/release.md](firmware/release.md) |

## Index

**Protocol** — the device-side interface

- [protocol/index.md](protocol/index.md) — overview, BLE GATT service, command grammar
- [protocol/at-commands.md](protocol/at-commands.md) — every AT command, quick-reference table, example sessions
- [protocol/ble-file-transfer.md](protocol/ble-file-transfer.md) — binary file-transfer frames, on-device data formats
- [protocol/events.md](protocol/events.md) — state machines, event notifications, button gestures
- [protocol/udp.md](protocol/udp.md) — Wi-Fi UDP file transfer
- [protocol/ble-ota.md](protocol/ble-ota.md) — mcumgr/SMP over BLE for client apps
- [protocol/notes.md](protocol/notes.md) — errors, timing, security, design notes

**Firmware**

- [firmware/build.md](firmware/build.md) — toolchain, build, flash, console
- [firmware/architecture.md](firmware/architecture.md) — system architecture and design
- [firmware/extend-at.md](firmware/extend-at.md) — add a custom AT command
- [firmware/custom-app.md](firmware/custom-app.md) — custom apps, signing, OTA, DFU recovery
- [firmware/power.md](firmware/power.md) — power measurements and idle budget
- [firmware/troubleshooting.md](firmware/troubleshooting.md) — common errors and recovery
- [firmware/release.md](firmware/release.md) — tagging and publishing a release
- [firmware/requirements.md](firmware/requirements.md) — product requirements
- [firmware/audio-quality-standard.md](firmware/audio-quality-standard.md) — audio quality test standard
- [firmware/development-log.md](firmware/development-log.md) — development log

**Guides**

- [guide/firmware-update.md](guide/firmware-update.md) — firmware upgrade (USB / BLE / programmer)

**Release notes**

- [release_notes/index.md](release_notes/index.md) — one line per version, linking to each `vX.Y.Z.md`

## Writing rules (GitHub and the website render the same files)

- Put placeholders in backticks: `` `AT+UDP=<ip>,<port>` ``, `` `<session_id>` ``.
  A bare `<...>` outside code is parsed as an HTML element — the site build
  fails, and on GitHub the placeholder silently disappears.
- In-page links use GitHub-style anchors (`#atwsta---wifi-sta-join-a-router`);
  the site generates the same ids.
- Keep relative links inside `docs/`; for files elsewhere in the repository use
  the full GitHub URL.
- A new release needs `release_notes/vX.Y.Z.md` and a row in
  `release_notes/index.md`; the website's sidebar picks the file up by itself.

## Single source of truth

| Fact class | Owner |
|------------|-------|
| WiFi AP credentials & BLE name | [protocol/index.md](protocol/index.md) §2 |
| Power figures (idle current, budgets) | [firmware/power.md](firmware/power.md) |
| AT command list / count | [protocol/at-commands.md](protocol/at-commands.md) Appendix A |
| Build commands | [firmware/build.md](firmware/build.md) |
| MCUboot patch details | [../patches/mcuboot/README.md](../patches/mcuboot/README.md) |

Other files summarize; when they disagree, the owner above wins.
