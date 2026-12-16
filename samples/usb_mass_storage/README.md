# USB Mass Storage (the Clip as a Card Reader)

Turns the reSpeaker Clip into a USB card reader for its on-board microSD card: the host enumerates a **`Seeed Clip SD`** mass-storage drive (Seeed VID `0x2886`, PID `0x0069`) together with a CDC ACM serial console, and the OLED shows the drive state.

## Peripherals Used

- **USB device stack (new)** — `USBD_DEFINE_MSC_LUN(sd_lun, "SD", ...)` on the raw `SD` disk, plus the `cdc_acm_uart` console in the same configuration
- **microSD card** — `NPM1300 LDO2` 3.3 V rail powered by `clip_sd_power_up()` before USB is enabled
- **CH1115 OLED** — `USB DRIVE` / `EJECTED` / `No SD card` screens with the 1200-baud DFU hint
- **User Button / Haptic** — single click ejects (USB off) or re-enables (USB on)

## Build

Prerequisites: an NCS v3.3.0 workspace with the board's MCUboot patches applied (see [Build the firmware](../../README.md#build-the-firmware)).

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)

west build --build-dir build-msc --pristine --board clip/nrf5340/cpuapp samples/usb_mass_storage
```

## Flash & Try (Charging Base USB)

```sh
clip.dfu build-msc/usb_mass_storage/zephyr/zephyr.signed.bin
```

The computer sees a new removable drive (`Seeed Clip SD`, ~2 GB on the bench card) and a serial console. Click the button (or press `e` on the console) to eject; click again (or `u`) to bring it back.

> While the host owns the card, the firmware must not touch the FAT volume — this sample only reads the disk geometry (sector count/size) before enabling USB. The same rule is what the official firmware's `AT+USB=on` follows, which also refuses to record in that mode.

## Return to Official Firmware

```sh
clip.dfu clip-v1.0.0-production-signed.bin
```
