# Wi-Fi Dual-Band Scanner & STA Client

Demonstrates the on-board **nRF7002** Wi-Fi companion IC in Station (STA) mode: dual-band (2.4 GHz + 5 GHz) network scanning, WPA2-PSK or open router association, DHCPv4 IP lease, and live OLED status — all controlled from an interactive USB CDC shell.

## Peripherals Used

- **nRF7002 Wi-Fi** (QSPI) — dual-band scan + WPA2-PSK / Open STA + DHCPv4
- **CH1115 OLED** — shows scan count, target SSID, and leased IPv4 address
- **Haptic Motor** — short buzz when DHCP obtains an IP address
- **USB CDC Shell** — `clip_wifi` commands over the charging base USB cable

## Build

Prerequisites: an NCS v3.3.0 workspace with the board's MCUboot patches applied (see [Build the firmware](../../README.md#build-the-firmware)).

```sh
source ~/ncs/v3.3.0/zephyr/zephyr-env.sh
export ZEPHYR_EXTRA_MODULES=$(pwd)

west build --build-dir build-wsta --pristine --board clip/nrf5340/cpuapp samples/wifi_sta_scanner
```

## Flash & Run (Charging Base USB)

```sh
clip.dfu build-wsta/wifi_sta_scanner/zephyr/zephyr.signed.bin
```

Open the USB serial shell (`clip.dfu --ports`) and run:

```sh
uart:~$ clip_wifi scan
uart:~$ clip_wifi connect MyRouter MyPassword
uart:~$ clip_wifi status
uart:~$ clip_wifi disconnect
```

Once connected, the Clip buzzes and shows your SSID and router-leased IPv4 address on the OLED.

> Note: this sample disables WPA3 SAE (`CONFIG_WIFI_NM_WPA_SUPPLICANT_WPA3_IMPLEMENTATION_NONE=y`) to keep flash compact, so join open or WPA2 / WPA2-WPA3 mixed networks.

## Return to Official Firmware

```sh
clip.dfu clip-v1.0.0-production-signed.bin
```
