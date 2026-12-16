# Custom BLE GATT Peripheral

A minimal, ready-to-clone BLE GATT peripheral for reSpeaker Clip (`ClipDemo_XXXX`). Requires no pairing/bonding so you can test immediately with **nRF Connect** on your phone or the included Python `ble_client.py` script.

## Custom GATT Service

- **Service UUID**: `53454544-434c-4950-0001-000000000000`
- **`...0001` (Read)** — JSON status snapshot: `{"up":42,"mv":4180,"btn":3}`
- **`...0002` (Write / Write Without Response)** — UTF-8 command:
  - `buzz` — pulses the haptic motor
  - `text:<message>` — displays `<message>` on the OLED
  - `clear` — clears the message line
- **`...0003` (Notify)** — pushes `"click"`, `"double"`, or `"long"` whenever you press the Clip button

## Build

Prerequisites: an NCS v3.3.0 workspace with the board's MCUboot patches applied (see [Build the firmware](../../README.md#build-the-firmware)).

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)

west build --build-dir build-ble --pristine --board clip/nrf5340/cpuapp samples/ble_peripheral
```

## Flash & Try (Charging Base USB)

```sh
clip.dfu build-ble/ble_peripheral/zephyr/zephyr.signed.bin
```

The OLED displays `BLE READY` and your device's unique name `ClipDemo_XXXX`.
The image's log lines (advertising, a connection, a command written) go to
the USB serial port — open it as in [hello_world](../hello_world/README.md)
to watch them.

### Connect from PC (`ble_client.py`)

```sh
pip install bleak
python3 samples/ble_peripheral/ble_client.py
```

```
Status: {"up":12,"mv":4210,"btn":0}
Subscribed to button notifications.
Type commands (buzz | text:<msg> | status | quit):
> text:Hello Clip!
sent.
> buzz
sent.
```

Press the physical button on the Clip to see `[notify] button -> click` appear immediately in your terminal.

## Return to Official Firmware

```sh
clip.dfu clip-v1.0.0-production-signed.bin
```
