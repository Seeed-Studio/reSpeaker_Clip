# Contributing

Thanks for contributing to the reSpeaker Clip — firmware, SDKs, app or
documentation.

## Build

Code must compile with **zero warnings**. Verify both firmware variants before
submitting (an NCS v3.3.0 workspace **with the board's MCUboot patches applied**
is required — see [Build and Flash](docs/firmware/build.md); CI applies them
too and fails when one is missing):

```sh
# Debug build (console + SD log)
west build --build-dir build-clip --pristine --board clip/nrf5340/cpuapp applications/clip

# Production build (low-power, console off)
west build --build-dir build-clip-prod --pristine --board clip/nrf5340/cpuapp applications/clip \
  -- -DSNIPPET_ROOT=$(pwd)/applications/clip -DSNIPPET=production
```

The signed app image must also stay at or below **950 272 bytes** in both
variants, or the link fails with `app image overruns the SN backup page`.

## Commits

- Do **not** add `Co-Authored-By` trailers to commit messages.
- Keep commits focused; fix all compiler warnings before committing.

## Documentation

Update the documentation together with the code it describes: these pages are
the product's documentation, and a page that disagrees with the firmware is a
bug. [docs/README.md](docs/README.md) is the map, the writing rules and the
"single source of truth" table — change the page that owns a fact, not only
the pages that summarize it. Before committing a change under `docs/`:

```sh
python3 docs/scripts/check_doc_links.py   # links, anchors, placeholders
cd docs && npm ci && npm run build        # the site, as the Pages workflow builds it
```

## Testing

- Python SDK: `cd sdk && python -m pip install -e '.[dev,ble]' && pytest`
- Python library and tools: `cd applications/clip/tests && pytest -m unit`
  (see [applications/clip/tests/docs/testing.md](applications/clip/tests/docs/testing.md))
- Mobile SDKs and app: [mobile/CONTRIBUTING.md](mobile/CONTRIBUTING.md)
- On hardware: build and flash `tests/clip` per
  [tests/clip/README.md](tests/clip/README.md). A change near the audio,
  storage or update path needs a run on a device — CI only compiles.

## Releases

Releasing is tag-driven — see [docs/firmware/release.md](docs/firmware/release.md).
`docs/release_notes/vX.Y.Z.md` must exist before tagging: it becomes the body
of the GitHub Release. The documentation site archives the release's pages
from the tag by itself.
