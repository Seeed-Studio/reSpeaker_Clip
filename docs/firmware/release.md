# Release Process

This page documents how firmware releases are built, what artifacts are
produced, and the tag + CI procedure. It is the human-facing counterpart of the
"Output Firmware" notes in `CLAUDE.md`.

## Versioning

- The app version lives in **`applications/clip/VERSION`** (Zephyr
  `VERSION`-file format: `VERSION_MAJOR/MINOR/PATCHLEVEL/TWEAK`). Zephyr's
  build turns it into `APP_VERSION_STRING` (surfaced in
  `build-clip/clip/zephyr/include/generated/zephyr/app_version.h`); there is no
  `git describe` involvement and no repo-root `VERSION` file.
- The release workflow (`.github/workflows/release.yml`) derives the release
  version from the **tag name** (`GITHUB_REF_NAME`, e.g. `v0.1.0` → `0.1.0`),
  not from the VERSION file. **Bump `applications/clip/VERSION` to match the
  tag before tagging** so the firmware-embedded version and the release agree.

## Build variants

Two images per release, both sysbuilds (MCUboot + app core + ipc-radio):

| Variant | Build dir | Console | Purpose |
|---------|-----------|---------|---------|
| Debug | `build-clip` | UART console + SD log (`/SD:/LOG`, INF) | Development, field debugging |
| Production | `build-clip-prod` | Console off (about 350 µA idle at 3.7 V, 170 µA of it the steady baseline) | Battery/production builds |

```sh
# Debug
west build --build-dir build-clip --pristine --board clip/nrf5340/cpuapp applications/clip

# Production (SNIPPET_ROOT is required: under sysbuild the app's own
# snippets/ directory is not searched)
west build --build-dir build-clip-prod --pristine --board clip/nrf5340/cpuapp applications/clip \
  -- -DSNIPPET_ROOT=$(pwd)/applications/clip -DSNIPPET=production
```

(`SNIPPET_ROOT` must be an absolute path.)

## Artifacts (8 per release)

| Artifact | Source | Purpose / who uses it |
|----------|--------|----------------------|
| `clip-$V-debug-merged.hex` | `build-clip/merged.hex` | J-Link flash of everything (MCUboot + app + netcore) for a debug unit |
| `clip-$V-debug-merged_CPUNET.hex` | `build-clip/merged_CPUNET.hex` | Network-core image (rarely flashed alone) |
| `clip-$V-debug-ota.zip` | `build-clip/dfu_application.zip` | MCUboot OTA/mcumgr DFU package (BLE OTA / USB serial DFU), debug variant |
| `clip-$V-debug-signed.bin` | `build-clip/clip/zephyr/zephyr.signed.bin` | Signed app binary, debug variant (manual slot-1 staging) |
| `clip-$V-production-merged.hex` | `build-clip-prod/merged.hex` | Production full-image J-Link flash |
| `clip-$V-production-merged_CPUNET.hex` | `build-clip-prod/merged_CPUNET.hex` | Production network-core image |
| `clip-$V-production-ota.zip` | `build-clip-prod/dfu_application.zip` | Production OTA package |
| `clip-$V-production-signed.bin` | `build-clip-prod/clip/zephyr/zephyr.signed.bin` | Production signed app binary |

## Publishing a release

1. Bump `applications/clip/VERSION` to the new `X.Y.Z` and commit.
2. **Create `docs/release_notes/vX.Y.Z.md`** — CI fails the release if this
   file does not exist at tag time — and add a row for the version to
   `docs/release_notes/index.md`.
3. Commit, then tag and push:

```sh
git tag vX.Y.Z
git push origin vX.Y.Z
```

CI (`.github/workflows/release.yml`) then automatically:
- builds both variants (debug + production),
- exports the 8 artifacts above,
- creates the GitHub Release, titled with the tag, with the release notes file
  as the body — and flagged as a **pre-release** (the workflow always passes
  `--prerelease`; clear the flag by hand for a final release).

The documentation site keeps an archived copy of the release's pages from the
tag as well — see [One archived copy per release](#one-archived-copy-per-release).

### Fixing a botched release

If a release comes out wrong (bad artifact, missing fix), do **not** stack a
fix-up release. Immediately: delete the tag and the GitHub Release, correct the
commit, then re-tag from the corrected commit and force-push the tag. The
release workflow rebuilds everything from the tag, so this produces a clean
replacement release:

```sh
git push origin :refs/tags/vX.Y.Z        # delete remote tag
gh release delete vX.Y.Z --yes           # delete the release
# ... fix the commit(s), including applications/clip/VERSION if needed
git tag -f vX.Y.Z <corrected-commit>
git push origin vX.Y.Z
```

## Manual local export (local-dev equivalent of CI)

```sh
VERSION=$(grep APP_VERSION_STRING build-clip/clip/zephyr/include/generated/zephyr/app_version.h | cut -d'"' -f2)
mkdir -p output/$VERSION

# Debug
cp build-clip/merged.hex            output/$VERSION/clip-$VERSION-debug-merged.hex
cp build-clip/merged_CPUNET.hex     output/$VERSION/clip-$VERSION-debug-merged_CPUNET.hex
cp build-clip/dfu_application.zip   output/$VERSION/clip-$VERSION-debug-ota.zip
cp build-clip/clip/zephyr/zephyr.signed.bin output/$VERSION/clip-$VERSION-debug-signed.bin
# Production
cp build-clip-prod/merged.hex            output/$VERSION/clip-$VERSION-production-merged.hex
cp build-clip-prod/merged_CPUNET.hex     output/$VERSION/clip-$VERSION-production-merged_CPUNET.hex
cp build-clip-prod/dfu_application.zip   output/$VERSION/clip-$VERSION-production-ota.zip
cp build-clip-prod/clip/zephyr/zephyr.signed.bin output/$VERSION/clip-$VERSION-production-signed.bin
```

## Documentation website

`docs/` is published as a [VitePress](https://vitepress.dev) site at
<https://seeed-studio.github.io/reSpeaker_Clip/>. `.github/workflows/docs.yml`
builds it on every push to `main` that touches `docs/`; on pull requests it
only builds (VitePress fails on a dead link, so a broken link never reaches the
site), and it can be run by hand from any branch. A release's notes therefore
appear on the site when they reach `main`.

Local preview: `cd docs && npm ci && npm run dev` (Node 20 or newer). The
writing rules that keep a page working on both GitHub and the site are in
`docs/README.md`.

### One archived copy per release

The site at its root describes the firmware as it is on `main` today. Every
release from **1.0.0** on additionally keeps a frozen copy of its documentation
under `/v<version>/`, so a device that runs 1.0.0 can be read up on with the
pages of 1.0.0 rather than with those of a later release. The **Version** menu
in the navigation switches between them, and an archived copy says so in a
banner across the top.

- Nothing extra to do at release time: push the tag, and the next deployment
  of the site makes the copy from it. `docs/scripts/build-snapshots.sh`
  extracts `docs/` as it was at the tag and builds it with the tag's own copy
  of the site configuration. A pushed release tag rebuilds the site by itself,
  from `main` — the release has to be reachable from `main` for its copy to be
  made.
- An archived copy is never edited. To correct a released page, fix it on
  `main`; the copy changes only if the tag moves
  ([Fixing a botched release](#fixing-a-botched-release)).
- A release whose pages do not build is skipped with a warning; the deployment
  still goes out.
- A release counts only when its tree carries this version-aware site
  configuration: releases before 1.0.0 do not, and their tags are skipped
  with a warning. Tag a release from a commit that has it.

To build everything the way the deployment does — `docs/.vitepress/dist/`
with one `v<version>/` directory per archived release — run
`cd docs && npm run build:all`. It needs the release tags, so work on a full
checkout rather than a shallow clone.

## Appendix: CI internals

`.github/workflows/firmware.yml` builds the clip app on every push/PR to
`main`. It installs the **Zephyr SDK 0.17.0** toolchain + **NCS v3.3.0 (Zephyr
v4.3)** source via `west` (the `nrfutil toolchain-manager` subcommand was
deprecated and removed, and the standalone pc-nrfutil binary has no toolchain
install — the old CI failed on `nrfutil self-upgrade`/`install` for exactly
this reason). It installs both `zephyr/scripts/requirements-base.txt` and
`nrf/scripts/requirements.txt` (the nrf one is required for image-signing deps
like `cryptography`; the *base* zephyr file is used instead of the full
`requirements.txt` because the full one pulls `requirements-extras.txt` →
`spsdk`, whose git `#egg=` deps make pip backtrack through every
`setuptools_scm` version and hang), applies the MCUboot patches
(idempotent `git apply --check` loop), `west build`s the sysbuild, exports the
same 8 artifacts as the release and uploads them. A compilation check — no
flashing, no host tests; verified locally in a clean `ubuntu:22.04` container.
