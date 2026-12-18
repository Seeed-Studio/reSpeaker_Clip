# Documentation Map

The documentation of the reSpeaker Clip: the device, the SenseCraft Voice app,
the protocol, the SDKs and the firmware. English is canonical.

This directory is also the source of the documentation website,
<https://seeed-studio.github.io/reSpeaker_Clip/>. GitHub Actions builds it
with [VitePress](https://vitepress.dev) on every push to `main`
(`.github/workflows/docs.yml`). `index.md` is the landing page of the site and
`docs/.vitepress/config.mts` holds its navigation; this file is the map for
people reading the repository on GitHub and is not part of the site.

## Where do I start?

| I want to… | Go to |
|------------|-------|
| Set the device up and make a first recording | [product/quick-start.md](product/quick-start.md) |
| Know what is in the product, its specs | [product/overview.md](product/overview.md), [product/hardware.md](product/hardware.md) |
| Use the phone app | [app/index.md](app/index.md) |
| Learn the button gestures or the display | [guide/buttons-and-display.md](guide/buttons-and-display.md) |
| Upgrade a device in the field | [guide/firmware-update.md](guide/firmware-update.md) |
| Control the Clip from my own software | [developers/index.md](developers/index.md), then [protocol/index.md](protocol/index.md) |
| Write a client in a language without an SDK | [protocol/at-commands.md](protocol/at-commands.md) |
| Build the firmware from source | [firmware/build.md](firmware/build.md) |
| Build my own application on this board | [firmware/custom-app.md](firmware/custom-app.md) |
| Understand the firmware | [firmware/index.md](firmware/index.md), [firmware/architecture/index.md](firmware/architecture/index.md) |
| Debug power draw | [firmware/power.md](firmware/power.md) |
| Fix a stuck device or a build problem | [firmware/troubleshooting.md](firmware/troubleshooting.md) |
| Publish a release | [firmware/release.md](firmware/release.md) |

## Index

**Product**

- [product/overview.md](product/overview.md) — what the Clip is, who it is for, how it works, the ecosystem
- [product/hardware.md](product/hardware.md) — parts, wearing, charging, specifications, block diagram
- [product/quick-start.md](product/quick-start.md) — from the box to a first summary

**SenseCraft Voice App**

- [app/index.md](app/index.md) — what the app does, installation, requirements
- [app/connect.md](app/connect.md) — adding a device, pairing
- [app/recordings.md](app/recordings.md) — device and phone recordings, sync over BLE and Wi-Fi, playback, export
- [app/ai.md](app/ai.md) — speech-to-text and language-model providers, templates, transcription and summaries
- [app/device.md](app/device.md) — device details, settings, firmware update, unpairing, reset
- [app/faq.md](app/faq.md) — app-side questions

**Guide**

- [guide/buttons-and-display.md](guide/buttons-and-display.md) — button gestures, OLED pages, vibration
- [guide/recording.md](guide/recording.md) — recording modes, sessions, bookmarks, capacity
- [guide/wifi.md](guide/wifi.md) — access point mode, router mode, the sync server
- [guide/usb.md](guide/usb.md) — USB serial, the SD card as a drive
- [guide/firmware-update.md](guide/firmware-update.md) — update over BLE, USB serial recovery, programmer
- [guide/faq.md](guide/faq.md) — device-side questions

**Developers**

- [developers/index.md](developers/index.md) — pick a path, the repository, ground rules
- [developers/python-sdk.md](developers/python-sdk.md) — the Python SDK and its command-line tools
- [developers/python-lib.md](developers/python-lib.md) — the older Python library and tools
- [developers/mobile-sdk.md](developers/mobile-sdk.md) — Flutter, Android and iOS SDKs
- [developers/rtc-streaming.md](developers/rtc-streaming.md) — live audio while recording
- [developers/tutorials.md](developers/tutorials.md) — tutorials and showcases

**Protocol** — the contract between device and client

- [protocol/index.md](protocol/index.md) — overview, BLE GATT service, command grammar
- [protocol/at-commands.md](protocol/at-commands.md) — every AT command, the quick-reference table, example sessions
- [protocol/ble-file-transfer.md](protocol/ble-file-transfer.md) — binary file-transfer frames, on-device data formats
- [protocol/events.md](protocol/events.md) — state machines, event notifications
- [protocol/udp.md](protocol/udp.md) — Wi-Fi UDP file transfer
- [protocol/ble-ota.md](protocol/ble-ota.md) — mcumgr/SMP over BLE for client apps
- [protocol/notes.md](protocol/notes.md) — errors, timing, security, design notes

**Firmware**

- [firmware/index.md](firmware/index.md) — what the firmware does, its layers, its limits
- [firmware/build.md](firmware/build.md) — toolchain, build, flash, console, image size budget
- [firmware/architecture/index.md](firmware/architecture/index.md) — system architecture: the overview and a map of its pages
- [firmware/architecture/modules.md](firmware/architecture/modules.md) — every module: purpose, data structures, API
- [firmware/architecture/data-and-states.md](firmware/architecture/data-and-states.md) — the flows, the state machines, error handling
- [firmware/architecture/threads-and-memory.md](firmware/architecture/threads-and-memory.md) — threads, stacks, memory, flash layout
- [firmware/architecture/hardware-and-config.md](firmware/architecture/hardware-and-config.md) — Kconfig, settings, buses, pins, regulators
- [firmware/extend-at.md](firmware/extend-at.md) — add a custom AT command
- [firmware/custom-app.md](firmware/custom-app.md) — custom apps, signing, OTA, DFU recovery
- [firmware/power.md](firmware/power.md) — power measurements and idle budget
- [firmware/testing.md](firmware/testing.md) — host suites, hardware test images, samples
- [firmware/troubleshooting.md](firmware/troubleshooting.md) — symptom, cause, fix
- [firmware/release.md](firmware/release.md) — versions, artifacts, publishing, the documentation site
- [firmware/requirements.md](firmware/requirements.md) — product requirements
- [firmware/audio-quality-standard.md](firmware/audio-quality-standard.md) — audio quality test standard
- [firmware/development-log.md](firmware/development-log.md) — development log (a record for the maintainers: kept in the repository, **not published on the site**)

**Release notes**

- [release_notes/index.md](release_notes/index.md) — one line per version, linking to each `vX.Y.Z.md`

## Writing rules (GitHub and the website render the same files)

- **Placeholders go in backticks**: `` `AT+UDP=<ip>,<port>` ``, `` `<session_id>` ``.
  A bare `<...>` outside code is parsed as an HTML element — the site build
  fails, and on GitHub the placeholder silently disappears.
- **In-page links use GitHub-style anchors** (`#atwsta---wi-fi-sta-join-a-router`);
  the site generates the same ids.
- **Links stay relative inside `docs/`** (`../protocol/at-commands.md`). For
  a file elsewhere in the repository use the full GitHub URL.
- **One page owns a fact; the others link to it** — see the table below.
- **Every page starts with a `description`** in its frontmatter: one line, in
  the words a reader would search for. It is the page's meta description and
  the text of a shared link; `.vitepress/config.mts` builds the Open Graph and
  Twitter tags from it, with `public/images/og-image.jpg` as the picture.
- **Pictures** live in `assets/` and are referenced relatively, so they show
  on GitHub and on the site; `scripts/fetch_assets.py` downloads and
  compresses them from Seeed's CDN. The three files only the site uses — the
  hero image, the favicon and the social preview — are in `public/images/`
  (the preview is generated: `python3 scripts/gen_og_image.py`, needs Pillow).
- **Every picture in the page text zooms**: a click opens it in a viewer
  (`.vitepress/theme/ImageViewer.vue`) where the wheel, the buttons, a
  double-click or two fingers scale it and the arrow keys move between the
  pictures of the page; a click on the open picture — or on the backdrop —
  closes it again. Nothing to add per page; an image that is itself a
  link, or that carries `class="no-zoom"`, is left alone. The viewer's title
  is the `figcaption`, or else the `alt` text — one more reason both describe
  what the picture shows.
- **Seeed links** use two addresses and no others: the product page
  (`https://www.seeedstudio.com/respeaker-clip-wearable-ai-recorder.html`) and
  the Clip's page on the Seeed Wiki
  (`https://wiki.seeedstudio.com/respeaker_clip_getting_started/`). They sit
  in the home page's hero, the footer, the Product pages, the two FAQs and the
  tutorials page.
- **Spelling**: `Wi-Fi` in prose and headings; `WiFi` only where it is an
  identifier — an AT command (`AT+WIFI`), a JSON key, a Kconfig symbol, a file
  or image name.
- **Framework diagrams are generated**, in `assets/diagrams/`:
  `python3 scripts/gen_diagrams.py` rewrites every SVG (standard library
  only; `--theme light|dark` renders a PNG to check the layout). Change the
  generator, never the SVG.
- **A new release** needs `release_notes/vX.Y.Z.md` and a row in
  `release_notes/index.md`; the site's sidebar picks the file up by itself.
  Keep the note short — the file is the body of the GitHub Release too: the
  features and the fixes a user notices, a line or two each, then the known
  limitations and the upgrade notes. Not every change belongs in it (the pages
  document the features; the history has the rest).
- **Internal records are not published.** `srcExclude` in `.vitepress/config.mts`
  leaves this file and the development log out of the site; do not link them
  from a published page.

Check a change without building the site:

```sh
python3 scripts/check_doc_links.py    # links, anchors, placeholders, stale page references
```

## Building the site

```sh
cd docs
npm ci                # once; Node 20 or newer
npm run dev           # local preview with hot reload
npm run build         # the current documentation -> .vitepress/dist
npm run build:all     # the same, plus an archived copy per release -> dist/v<version>/
npm run preview       # serve the last build
```

`npm run build` fails on a dead link or on a bare placeholder. `build:all` is
what the Pages workflow deploys; it needs the release tags, so use a full
checkout rather than a shallow clone.

### One copy per firmware release

The site at its root is the documentation on `main`. Every release from
**1.0.0** on additionally keeps a frozen copy under `/v<version>/`, made from
`docs/` as it was at the tag:

- `scripts/build-snapshots.sh` extracts each release tag and builds it with
  that release's own copy of `.vitepress/`, with `DOCS_SNAPSHOT` set in the
  environment (`config.mts`: banner, no edit link, no "Last updated"). Links
  into the source are pointed at the tag.
- `scripts/build.sh` runs it, then builds the current site with the list of
  archived versions for its **Version** menu.
- Nothing to do at release time beyond pushing the tag: the workflow rebuilds
  the site on a pushed release tag too.
- An archived copy is never edited. Fix a released page on `main`; the copy
  follows only if the tag moves.

## Single source of truth

| Fact class | Owner |
|------------|-------|
| Product specifications (storage, battery, recording hours) | [product/hardware.md](product/hardware.md) |
| Button gestures | [guide/buttons-and-display.md](guide/buttons-and-display.md) |
| Wi-Fi modes, network names, the per-device password | [guide/wifi.md](guide/wifi.md) |
| AT command list | [protocol/at-commands.md](protocol/at-commands.md) Appendix A |
| Binary frame formats | [protocol/ble-file-transfer.md](protocol/ble-file-transfer.md), [protocol/udp.md](protocol/udp.md) |
| Power figures (idle current, budgets) | [firmware/power.md](firmware/power.md) |
| Build commands | [firmware/build.md](firmware/build.md) |
| Update paths and recovery | [guide/firmware-update.md](guide/firmware-update.md) |
| Artifacts, release procedure | [firmware/release.md](firmware/release.md) |
| Known pitfalls (symptom → cause → fix) | [firmware/troubleshooting.md](firmware/troubleshooting.md) |
| MCUboot patch details | [../patches/mcuboot/README.md](../patches/mcuboot/README.md) |

Other pages summarize; when they disagree, the owner above wins.
