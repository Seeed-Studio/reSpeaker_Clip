# Testing

Three layers keep the firmware honest: host test suites that need no device,
standalone hardware test images, and an audio quality standard for the one
thing the device exists for.

## Host test suites

| Suite | Where | Needs a device | Run |
|-------|-------|----------------|-----|
| Python SDK | `sdk/tests/` | No | `cd sdk && python -m pip install -e '.[dev,ble]' && pytest -q` |
| Python library and tools | `applications/clip/tests/tests/` | Mostly; `test_unit.py` does not | `cd applications/clip/tests && pip install -r requirements.txt && pytest -m unit` |
| Mobile SDKs | `mobile/` | No for the unit tests | `flutter test` in `mobile/sdk/flutter`; `./gradlew test`; `swift test` |

The second suite marks its tests `unit`, `slow`, `stress` and
`destructive`: `pytest -m unit` runs what needs no Clip, and the rest run
against a paired device over BLE (`CLIP_DEVICE_ADDRESS=<address>`,
`pytest -m "not stress"`). Its device tests:

| Module | What it checks |
|--------|----------------|
| `test_at_protocol.py` | Every command the firmware registers, in every form it accepts. The table is read from `src/at_commands.c`, so a command added there without a test fails the suite |
| `test_combinations.py` | The same commands met by RECORDING, PAUSED, an RTC stream, a running download and the Wi-Fi sync state |
| `test_recording.py`, `test_storage.py`, `test_transfer.py`, `test_config.py`, `test_basic.py` | Through the library: recording and bookmarks, listing and paging, a download frame by frame, settings, identity and status |
| `test_storage.py` — `TestIdlePowerOff` | The card comes back after the idle power-off: 50 s without an access, with the SD log switched off so that the card may power down, then a listing and a recording. Marked `slow` |
| `test_reply_pairing.py`, `test_unit.py` | The library against a fake device: which reply belongs to which command, what the getters read |
| `test_udp.py` | The UDP transport: AT commands and a download over Wi-Fi, the replies to the Wi-Fi off commands sent over UDP, and who is obeyed when a sync server is configured. Needs the computer on the device's LAN (`CLIP_TEST_UDP=1`; skipped otherwise) |

Each test records what it needs and deletes it afterwards, so the suite never
depends on what is on the card. The tests that erase the card, the bonds or
the settings (`AT+FORMAT`, `AT+GC`, `AT+PURGE`, `AT+PAIR=reset`,
`AT+FACTORY=confirm`) are
marked `destructive` and run only with `CLIP_TEST_DESTRUCTIVE=1`, on a board
whose card may be wiped; they end with the device unbonded. One of them
waits 50 s as well: a format, then the idle power-off, then the card
must mount again. The shared
fixtures, `CLIP_BENCH_REPAIR` (pairs the computer again in between) and the
conventions for a new test, and the opt-in UDP transport tests (the computer
on the router the device joins, `CLIP_TEST_UDP=1`), are described in
[`testing.md`](https://github.com/Seeed-Studio/reSpeaker_Clip/blob/main/applications/clip/tests/docs/testing.md)
in that directory.

> CI compiles the firmware and builds the mobile SDKs, and runs the mobile
> unit tests on pull requests. Nothing in CI runs the Python suites or a
> hardware image — run those yourself before a release.

## Hardware test images

Each is a standalone image under `tests/<name>`, built like the application
and flashed with a J-Link probe:

```sh
west build --build-dir build-test --pristine --board clip/nrf5340/cpuapp tests/clip
west flash --build-dir build-test && nrfutil device reset
```

| Image | Purpose |
|-------|---------|
| `tests/clip` | The hardware suite: every peripheral with pass/fail totals, the per-board identity used in production (`ident`), serial-number programming, and the shell for tuning the crystal load capacitance (`lfxo`, `hfxo`) |
| `tests/dtm` | Bluetooth Direct Test Mode for RF conformance and certification; the network core runs the DTM, the application core bridges it to a 2-wire UART at 19200 baud (build it for `clip/nrf5340/cpunet`) |
| `tests/wifi_radio` | nRF7002 radio test for RF certification: TX/RX, tone, IQ and FICR programming |
| `tests/wifi_shell` | Nordic's Wi-Fi shell with zperf, the device under test for the adaptivity measurements of EN 300 328 and EN 301 893; defaults to the EU regulatory domain |
| `tests/battery_cycle` | Cycle-life test of the battery: discharges through the Wi-Fi load and recharges, switching at 3.5 V and 4.12 V |
| `tests/re` | Reference-board bring-up: a peripheral soak test with pass/fail totals |

All of them except `tests/re` build **without MCUboot** (`SB_CONFIG_BOOTLOADER_NONE=y`
in their `sysbuild.conf`) and are flashed directly; there is then no signature
check and no recovery mode, so keep a probe at hand. Details, the shell
commands and the expected output are in the `README.md` of each directory.

Each README also says what its image expects of the board — for `tests/clip`
the crystal settings found with its shell go into the device tree as
`load-capacitors = "internal"` and `load-capacitance-picofarad`.

## The smoke test after a change

A clean compile says nothing about the device. After flashing, whatever the
change was:

1. The device boots to IDLE and answers `AT+GSTAT` and `AT+VERSION`.
2. A recording made with the button stops cleanly; `AT+LIST` shows it.
3. It downloads over BLE and decodes; it downloads over Wi-Fi with a matching
   CRC32.
4. For anything near the update path: an OTA, a reboot, and the version read
   back.

A change to the audio path needs more: the metrics, scenarios and corpus of
the [Audio Quality Standard](audio-quality-standard.md). For storage and
transfer, add a long recording, a power loss while recording, and a card that
fills up.

## A stress round

`tests/tools/stress_round.py` runs an hour of worst cases against one Clip
over Bluetooth and counts every check. After every group the fault record,
the reset reason and the heap are compared with the first reading.

```sh
cd applications/clip/tests
CLIP_DEVICE_ADDRESS=AA:BB:CC:DD:EE:FF python tools/stress_round.py --idle 45000 --groups ABCD
```

| Group | What it puts the device through |
|-------|---------------------------------|
| A | Recording control at the worst moments: a stop inside the start window, a pause at a random moment of the start, a stop from PAUSED, bookmarks around a pause, 20 pause/resume toggles in a row, 30 bookmarks in a burst, every command that must be refused, 400 random commands with real downloads between them, a long recording with ten pauses (the duration must count the recorded time only), the enhanced pipeline, an RTC stream |
| B | What is refused while the Wi-Fi is up; the Wi-Fi while a recording runs or is paused; downloads with the access point up |
| C | The storage across the idle power-off: after a format, a purge, a cleanup, deletes and downloads; and commands timed to land on the very tick of the power-off |
| D | Wi-Fi, storage and recording together, with the unattended-sync window |

**It erases the card** and switches the Wi-Fi on and off: a board whose card
may be wiped. It switches the SD log off for its duration (otherwise the card
never powers down) and back on. `--idle` is the image's idle power-off delay;
on a bench image with a short delay every command happens across a power
cycle. The button cannot be pressed from a bench, so the double-click is
covered through the pause and resume events it posts.

## Audio quality standard

What "good audio" means for the Clip, and how to measure it: the metrics, the
test scenarios, the corpus, the report template and a quick check without
special equipment — see [Audio Quality Standard](audio-quality-standard.md).

## Samples

Small applications that show one thing each, built the same way as the main
application (`west build --board clip/nrf5340/cpuapp samples/<name>`):

| Sample | Shows |
|--------|-------|
| `hello_world` | The smallest sysbuild image: bootloader, app, network core |
| `button_demo` | The button driver: click, double click, two long-press levels |
| `opus_encode` | PDM microphone → Opus → UART, with a host script to receive |
| `t5838` | A T5838 PDM microphone recording test |
| `lua_repl` | A Lua REPL over the UART |
| `http_server` | Wi-Fi access point with an HTTP server that browses the SD card |
| `wifi_ap_iperf` | Throughput of the access point with zperf |
| `wifi_sta_iperf` | Throughput in router mode |
| `wifi_ble_coex` | 5 GHz Wi-Fi and Bluetooth at the same time, through the coexistence interface |
| `suspend_to_ram` | Measuring the suspend-to-RAM current |
