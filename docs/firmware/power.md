---
description: "Power management of the reSpeaker Clip: the idle power budget of the production and debug images, where each microamp goes, the regulator map, and how to measure it."
---

# Power Management

> **This file owns the power figures.** Other docs quote these numbers;
> if a number changes, change it here first.

All measurements are on the **3V3 rail** (firmware 1.0.0 baseline).

## Summary

| Configuration | Idle current |
|---------------|--------------|
| Production snippet (console off), all gating active | **~350µA at 3.7V** (170µA steady baseline + BLE/OLED wakeups) |
| Debug build (UART console on) | ~350µA at 3.7V + ~570µA console leak |
| BLE slow advertising (100–150 ms interval; see `ble.c`) | included in the ~350µA at 3.7V (not separately measured) |
| Main/radio regulators on LDO instead of DCDC | add ~500–600µA |
| Hardware watchdog (a 15 s feed timer and a 30 s poll of the main loop) | not measured; by estimate well under 1µA, a few hundred microseconds of run time per wake |

## Budget breakdown

- **DCDC conversion** — nRF5340 main and radio regulators configured as DCDC
  (`vregmain`/`vregradio` = `NRF5X_REG_MODE_DCDC`), saving ~500–600µA vs LDO.
- **UART console leak (debug builds only)** — the UARTE peripheral stays
  enabled between log outputs, leaking **~570µA** at idle (baud-independent;
  115200 and 921600 leak the same). The `production` snippet disables the
  console + UART log backend, which is what brings production to ~350µA at 3.7V
  (170µA steady baseline plus BLE/OLED wakeups).
- **SD card idle power-gating** — after `CLIP_SD_IDLE_DELAY_MS` (default 45s,
  `applications/clip/Kconfig`) of no SD access: unmount → disk release → SPI4
  runtime-PM suspend → CS pin parked low → LDO2 off. The next access mounts the
  card again through `storage_ensure_mounted()`; the power-off then waits at
  least 3 s, and as long as an AT command is running (architecture/modules.md, *Storage*).
- **nRF70 (Wi-Fi) QSPI low power** — `CONFIG_NRF70_QSPI_LOW_POWER` is `n`: the
  low-power mode raced the per-transaction re-initialisation of the bus, so
  QSPI is not parked when Wi-Fi is off.
- **BLE advertising** — slow advertising uses a **100–150 ms** interval
  (`BT_GAP_ADV_FAST_INT_MIN_2`/`MAX_2` in `ble.c`); its current is included in
  the ~350µA at 3.7V. (The earlier “~1 s / ~0.1 mA” note was stale: a
  1–2 s interval was tried and rejected because phones connected unreliably.)
- **Fuel-gauge idle feed** — `battery.c` feeds
  `CONFIG_CLIP_BATTERY_IDLE_CURRENT_UA` (default **350µA**) to the nRF Fuel
  Gauge instead of the noisy one-shot IBAT sample. Measured at 3.7V
  (170µA steady baseline + BLE/OLED wakeups). The previous 400µA value
  over-counted by 50µA and could drain the gauge to
  0% while the cell still had charge.
- **Critical battery auto power-off** — at/below `CLIP_BATTERY_SHUTDOWN_MV`
  (default **3.1V**) continuously for `CLIP_BATTERY_SHUTDOWN_CONFIRM_MS`
  (default **2 minutes**), with valid sensor readings and no charging/VBUS.
  Any reading above 3.1V resets the confirmation. It uses the normal graceful
  shutdown chain (stop recording, close files, cancel transfer, save
  fuel-gauge/time, ship mode). The displayed/raw SoC is never used as the
  trigger.
- **SPI bias resistors** — `bias-pull-up` removed from `spi3`/`spi4`
  (push-pull needs none), with `bias-pull-down` on `spi4_sleep`.
- **Runtime PM** — `CONFIG_PM_DEVICE_RUNTIME=y`: UART, I2C, SPI drivers
  suspend automatically when idle and resume on access.

## The production snippet

Mechanism: `applications/clip/snippets/production/` (conf + `snippet.yml`).
It disables the UART console and UART log backend (`CONFIG_CONSOLE=n`,
`CONFIG_UART_CONSOLE=n`, `CONFIG_LOG_BACKEND_UART=n`); the FS log backend
default follows (off). Use it for battery/production builds where the console
leak matters (toolchain: [Build and Flash](build.md)).

```sh
# SNIPPET_ROOT is required: under sysbuild the app's own snippets/ directory
# is not searched (plain -DSNIPPET=production fails with "snippets not found")
west build --build-dir build-clip-prod --board clip/nrf5340/cpuapp applications/clip \
  -- -DSNIPPET_ROOT=$(pwd)/applications/clip -DSNIPPET=production
```

The default (no-snippet) build is the **debug** image: UART console on, FS log
to `/SD:/LOG` at INF level.

## Regulator map

<figure>
  <img src="../assets/diagrams/power-tree.svg" alt="Battery and USB-C feed the nPM1300, which provides BUCK1 for the motor, BUCK2 as main 3.3 V rail, LDO1 at 1.8 V for the microphones and LDO2 for the SD card">
  <figcaption>The regulators of the nPM1300 and what each one powers.</figcaption>
</figure>


PMIC (NPM1300, I2C1 @ 0x6b) regulators:

| Rail | Consumer | Notes |
|------|----------|-------|
| BUCK1 | Haptic motor | |
| BUCK2 | Main 3.3V | |
| LDO1 | Mic 1.8V | |
| LDO2 | SD card 3.3V | Turned off by SD idle power-gating |

GPIO-controlled regulators:

| GPIO | Rail | Consumer |
|------|------|----------|
| gpio1.14 | PDM_EN | PDM level-shifter enable (the microphones are on LDO1 1.8 V) |
| gpio1.8 | oled_vdd | CH1115 OLED |
| gpio0.29 | rfsw_vdd | RF switch |
| gpio0.27 | flash_vdd | External SPI flash (PY25Q64H) |

## How to measure

Measure on the 3V3 rail (series ammeter / power analyzer on BUCK2 output or
the 3V3 net). Ensure the device has been idle for >45s so SD power-gating has
engaged, Wi-Fi is off, and (for the ~170µA figure) the production snippet build
is flashed. Compare against the summary table above.
