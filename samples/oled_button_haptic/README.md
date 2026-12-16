# OLED + Button + Haptic + Battery Showcase

An interactive starter demo showcasing all of the reSpeaker Clip's user-facing hardware without needing a PC attached:

- **CH1115 88x48 OLED** (`<clip_oled.h>`) — 3 live pages:
  1. `1/3 INPUT` — last button gesture + click/double-click/long-press counters
  2. `2/3 POWER` — live NPM1300 battery voltage (V), average current (mA), NTC temperature (°C), and charge state (`CHRG` / `FULL` / `BATT`)
  3. `3/3 BOARD` — 8-hex-digit nRF5340 FICR chip ID and uptime
- **User Button** (`drivers/input`, `CONFIG_GPIO_BUTTON=y`):
  - **Single click**: next OLED page + short haptic tick
  - **Double click**: haptic double-pulse
  - **1 s hold**: toggle OLED brightness (high / low)
  - **3 s hold**: long haptic pulse
- **Haptic Motor** (`P1.06` -> NPM1300 `BUCK1`) via `<clip_board.h>`
- **USB CDC console** — logs every button event with timestamps

## Build

Prerequisites: an NCS v3.3.0 workspace with the board's MCUboot patches applied (see [Build the firmware](../../README.md#build-the-firmware)).

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)

west build --build-dir build-obh --pristine --board clip/nrf5340/cpuapp samples/oled_button_haptic
```

## Flash & Try (Charging Base USB)

```sh
clip.dfu build-obh/oled_button_haptic/zephyr/zephyr.signed.bin
```

After reboot the OLED lights up immediately with page `1/3 INPUT`. Unplug from the charging base if you like and test single-click, double-click, 1 s hold, and 3 s hold right in your hand.

Optionally open the USB serial console (`clip.dfu --ports`) to watch live event logs:

```
reSpeaker Clip: OLED + Button + Haptic
Chip ID: 9383828B
  1x click : next OLED page + short buzz
  2x click : haptic double pulse
  1s hold  : toggle OLED brightness
  3s hold  : long haptic buzz
```

## Return to Official Firmware

```sh
clip.dfu clip-v1.0.0-production-signed.bin
```
