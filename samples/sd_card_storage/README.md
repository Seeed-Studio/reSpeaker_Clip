# SD Card Storage (FAT + LDO2 Power-Gating)

Demonstrates how to power, mount, browse, read/write, and cleanly power-gate the reSpeaker Clip's on-board microSD card (`SPI4`, CS `P0.9`, power rail `NPM1300 LDO2` 3.3 V).

Because `npm1300_ldo2` is `regulator-boot-off` in the board DTS, applications must explicitly enable `LDO2` and resume `SPI4` before mounting `/SD:`, and perform a forced `DISK_IOCTL_CTRL_DEINIT` + `SPI4` suspend + CS park + `LDO2` disable when powering the card down (handled cleanly by `clip_sd_power_up()` / `clip_sd_power_down()` in `<clip_board.h>`).

## Peripherals Used

- **microSD card** (`spi4` / `sdhc0`, FatFs with stack-allocated LFN and reentrancy enabled)
- **NPM1300 LDO2** (`npm1300_ldo2`, 3.3 V rail)
- **CH1115 OLED** — displays mount state, total capacity, and free space (MB)
- **USB CDC console** — single-key interactive menu

## Build

Prerequisites: an NCS v3.3.0 workspace with the board's MCUboot patches applied (see [Build the firmware](../../README.md#build-the-firmware)).

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)

west build --build-dir build-sd --pristine --board clip/nrf5340/cpuapp samples/sd_card_storage
```

## Flash & Run (Charging Base USB)

```sh
clip.dfu build-sd/sd_card_storage/zephyr/zephyr.signed.bin
```

Open the USB serial terminal (`clip.dfu --ports`) and press single keys:

| Key | Action |
|---|---|
| `s` | Mount (if needed) and show total / free MB on USB and OLED |
| `l` | List files and directories at `/SD:/` |
| `w` | Write `/SD:/clip_demo.txt` |
| `r` | Read and print `/SD:/clip_demo.txt` |
| `x` | Remove `/SD:/clip_demo.txt` |
| `u` | Unmount `/SD:`, release disk layer, park SPI4/CS, and turn off LDO2 |

> This sample never formats the card automatically, so existing recordings under `/SD:/REC` are left untouched.

## Return to Official Firmware

```sh
clip.dfu clip-v1.0.0-production-signed.bin
```
