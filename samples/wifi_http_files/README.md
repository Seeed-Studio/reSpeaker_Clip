# Wi-Fi AP + HTTP File Browser

Starts an on-board Wi-Fi Access Point (`ClipHTTP_XXXX`, 5 GHz channel 36, password `12345678`), mounts the microSD card (via `NPM1300 LDO2`), shows the AP SSID / password / IP right on the OLED, and serves a Web file browser and REST API on `http://192.168.4.1/`.

## Peripherals Used

- **nRF7002 Wi-Fi** — SoftAP + DHCPv4 server (`192.168.4.1`, pool `.10–.100`) + mDNS (`cliphttp.local`)
- **microSD Card** (`NPM1300 LDO2` + `SPI4` + FatFs) — browse and download files over HTTP
- **CH1115 OLED** — displays AP SSID, password, and `192.168.4.1` so you can unplug USB and connect from your phone
- **USB CDC Shell** — `wifi_ap start|stop|status` and `http start|stop`

## Build

Prerequisites: an NCS v3.3.0 workspace with the board's MCUboot patches applied (see [Build the firmware](../../README.md#build-the-firmware)).

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)

west build --build-dir build-http --pristine --board clip/nrf5340/cpuapp samples/wifi_http_files
```

## Flash & Use (Charging Base USB)

```sh
clip.dfu build-http/wifi_http_files/zephyr/zephyr.signed.bin
```

1. Read the hotspot SSID (`ClipHTTP_XXXX`), password (`12345678`), and IP (`192.168.4.1`) directly off the Clip OLED.
2. Connect your phone or PC to `ClipHTTP_XXXX`.
3. Open `http://192.168.4.1/` in a browser, or query the REST endpoints:

```sh
curl http://192.168.4.1/status
curl http://192.168.4.1/files
curl "http://192.168.4.1/echo?msg=hello"
curl -O http://192.168.4.1/files/DEMO_REC/rec_001.opus
```

## Return to Official Firmware

```sh
clip.dfu clip-v1.0.0-production-signed.bin
```
