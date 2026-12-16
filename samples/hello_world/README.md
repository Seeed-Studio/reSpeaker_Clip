# Hello World

The minimal reSpeaker Clip starter template: boots under the board's MCUboot bootloader, waits briefly for a USB terminal, prints a greeting, and emits a 2-second uptime heartbeat over the USB CDC serial port.

Copy this directory (`cp -r samples/hello_world samples/my_app`) when starting a new custom firmware project.

## Peripherals Used

- **USB CDC ACM** (`cdc_acm_uart`, VID `0x2886`, PID `0x0069`) — console output + 1200-baud automatic DFU recovery trigger (`CONFIG_CLIP_USB_DFU=y`, board default)

## Build

Prerequisites: an NCS v3.3.0 workspace with the board's MCUboot patches applied (see [Build the firmware](../../README.md#build-the-firmware)).

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)

west build --build-dir build-hello --pristine --board clip/nrf5340/cpuapp samples/hello_world
```

## Flash & Run (Charging Base USB)

```sh
clip.dfu build-hello/hello_world/zephyr/zephyr.signed.bin
```

Open the USB serial port (check the port name with `clip.dfu --ports`):

```
Hello World! clip/nrf5340/cpuapp
USB CDC console active (touch 1200 baud or run clip.dfu to reflash).
[1] Hello from reSpeaker Clip (uptime 2 s)
[2] Hello from reSpeaker Clip (uptime 4 s)
```

To flash via J-Link instead:

```sh
west flash --build-dir build-hello && nrfutil device reset
```

## Return to Official Firmware

```sh
clip.dfu clip-v1.0.0-production-signed.bin
```
