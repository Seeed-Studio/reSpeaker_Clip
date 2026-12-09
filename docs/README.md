# Documentation Map

Entry point for all reSpeaker Clip documentation. English docs are canonical;
the only maintained translation is `tests/clip/README_zh.md`.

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
| Get going from scratch | [getting-started.md](getting-started.md) (use the device, upgrade firmware, build from source, Python SDK) |
| Upgrade a device in the field | [usb_dfu.md](usb_dfu.md) |
| Build a phone/desktop client | [protocol.md](protocol.md) (BLE AT) + [udp_protocol.md](udp_protocol.md) + [../mobile/README.md](../mobile/README.md) |
| Start firmware development | [../README.md](../README.md) (Getting Started) + [../applications/clip/README.md](../applications/clip/README.md) + [architecture.md](architecture.md) |
| Build my own app on the Clip board | [custom_app_guide.md](custom_app_guide.md) |
| Understand the hardware/board | [architecture.md](architecture.md) §10 Hardware Interfaces + [../tests/clip/README.md](../tests/clip/README.md) (pin/regulator tables) |
| Publish a release | [release_process.md](release_process.md) |
| Debug power draw | [power.md](power.md) |
| Fix a stuck device / common errors | [troubleshooting.md](troubleshooting.md) |
| Run hardware test firmware | [../tests/clip/README.md](../tests/clip/README.md) ([中文版](../tests/clip/README_zh.md)), [../tests/dtm/README.md](../tests/dtm/README.md), [../tests/wifi_radio/README.md](../tests/wifi_radio/README.md), [../tests/battery_cycle/README.md](../tests/battery_cycle/README.md), [../tests/re/README.md](../tests/re/README.md) |
| Run the Python test suite | [../applications/clip/tests/docs/testing.md](../applications/clip/tests/docs/testing.md) |

## Index

**Getting started**

- [getting-started.md](getting-started.md) — use the device, upgrade the firmware, build from source, Python SDK
- [../README.md](../README.md) — repo overview, toolchain install, build/flash
- [../applications/clip/README.md](../applications/clip/README.md) — main application guide

**Guides**

- [architecture.md](architecture.md) — system architecture and design
- [custom_app_guide.md](custom_app_guide.md) — custom apps, signing, OTA, DFU recovery
- [usb_dfu.md](usb_dfu.md) — firmware upgrade (USB / BLE / programmer)
- [release_process.md](release_process.md) — tagging and publishing a release
- [power.md](power.md) — power measurements and idle budget
- [troubleshooting.md](troubleshooting.md) — common errors and recovery

**Protocol specs**

- [protocol.md](protocol.md) — BLE AT command protocol (WiFi AP credentials, AT command list in Appendix A)
- [udp_protocol.md](udp_protocol.md) — WiFi UDP file transfer protocol

**Reference**

- [requirements.md](requirements.md) — product requirements
- [audio_quality_standard.md](audio_quality_standard.md) — audio quality test standard
- [development.md](development.md) — development log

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

**Mobile**

- [../mobile/README.md](../mobile/README.md) — companion app and SDK monorepo
- [../mobile/app/docs/](../mobile/app/docs/) — app design/API docs

**AI-assisted development**

- `skills/clip-dev` — firmware development skill (Zephyr/board specifics)
- `skills/clip-sdk` — SDK/client integration skill

## Single source of truth

| Fact class | Owner |
|------------|-------|
| WiFi AP credentials & BLE name | [protocol.md](protocol.md) §2 |
| Power figures (idle current, budgets) | [power.md](power.md) |
| AT command list / count | [protocol.md](protocol.md) Appendix A |
| Build commands | [../README.md](../README.md) |
| MCUboot patch details | [../patches/mcuboot/README.md](../patches/mcuboot/README.md) |

Other files summarize; when they disagree, the owner above wins.
