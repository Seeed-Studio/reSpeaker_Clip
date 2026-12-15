---
description: "The Kconfig and runtime settings of the reSpeaker Clip firmware, and the hardware it drives: GPIO pins, I2C and SPI devices, the nPM1300 regulators, power management."
---

# Hardware Interfaces and Configuration

The build-time (Kconfig) and runtime (settings) configuration, and
the buses, pins and regulators the firmware drives.

## Configuration Reference

### Build-Time Configuration (Kconfig)

| Option | Default | Description |
|--------|---------|-------------|
| CLIP_NORMAL_BITRATE | 32000 | **Reserved — currently unused** (the encoder always runs MERGE and uses ENHANCED_*) |
| CLIP_NORMAL_COMPLEXITY | 1 | **Reserved — currently unused** (same reason) |
| CLIP_ENHANCED_BITRATE | 32000 | Enhanced preset Opus bitrate (bps); also used by Normal |
| CLIP_ENHANCED_COMPLEXITY | 1 | Enhanced preset Opus complexity (0-10); also used by Normal |
| CLIP_DEFAULT_NOISE | 12 | Default noise suppression (dB) |
| CLIP_DEFAULT_DEREVERB | y | Default dereverberation enabled |
| CLIP_DEFAULT_BRIGHTNESS | 32 | Default OLED brightness (0-255) |
| CLIP_BATTERY_IDLE_CURRENT_UA | 350 | Idle current fed to the fuel gauge, measured at 3.7V (µA) |
| CLIP_BATTERY_DISPLAY_MAX_STEP | 3 | Max displayed SoC change per 60s poll (%) |
| CLIP_BATTERY_SHUTDOWN_ENABLE | y | Voltage-based critical auto power-off |
| CLIP_BATTERY_SHUTDOWN_MV | 3100 | Auto power-off voltage floor (mV) |
| CLIP_BATTERY_SHUTDOWN_CONFIRM_MS | 120000 | Continuous low-voltage time before shutdown (ms) |
| CLIP_STORAGE_FULL_PERCENT | 95 | SD usage % at which recording is refused |
| CLIP_LOG_FS_DEFAULT_ON | y (if LOG_BACKEND_UART) | FS log backend on at boot (debug y / production n) |
| CLIP_HAPTIC_MOTOR_ENABLED | n | Enable haptic motor |
| CLIP_AT_SERVER_QUEUE_SIZE | 10 | AT command queue depth |
| CLIP_AT_SERVER_STACK_SIZE | 4096 | AT server thread stack (bytes) |
| CLIP_AT_SERVER_PRIORITY | 7 | AT server thread priority |
| CLIP_AT_MAX_CMD_LEN | 256 | Maximum AT command length |
| CLIP_AT_MAX_RESPONSE_LEN | 1024 | Maximum AT response length |
| CLIP_AUDIO_STACK_SIZE | 32768 | Audio thread stack (bytes) |
| CLIP_AUDIO_THREAD_PRIORITY | 0 | Audio thread priority |
| CLIP_AUDIO_SEGMENT_DURATION_SYNC | 60 | Segment duration during transfer (seconds) |
| CLIP_AUDIO_SEGMENT_DURATION_NO_SYNC | 300 | Segment duration without transfer (seconds) |
| CLIP_TRANSFER_STACK_SIZE | 16384 | Transfer thread stack (bytes) |
| CLIP_TRANSFER_THREAD_PRIORITY | 5 | Transfer thread priority |
| CLIP_TRANSFER_CHUNK_SIZE | 4096 | Transfer chunk size (bytes) |
| CLIP_UDP_THREAD_STACK_SIZE | 4096 | UDP server thread stack (bytes) |
| CLIP_UDP_THREAD_PRIORITY | 5 | UDP server thread priority |
| CLIP_UDP_RECV_BUF_SIZE | 2048 | UDP receive buffer size |
| CLIP_UDP_MAX_DATA_SIZE | 1024 | UDP maximum data per packet |
| CLIP_UDP_HEARTBEAT_INTERVAL_MS | 5000 | Declared but unused: heartbeats are sent by the client |
| CLIP_UDP_CONNECTION_TIMEOUT_MS | 30000 | UDP connection timeout |
| CLIP_STORAGE_CHUNK_SIZE | 4096 | Storage write buffer size |
| CLIP_WIFI_IDLE_TIMEOUT_S | 300 | Wi-Fi auto-off: idle seconds before the Wi-Fi is switched off (both modes, on battery), 0 to disable |
| CLIP_WIFI_MIN_BATTERY_PERCENT | 15 | Minimum displayed SoC (%) to start Wi-Fi; 0 disables |
| CLIP_WIFI_MIN_BATTERY_MV | 3500 | Minimum battery voltage (mV) to start Wi-Fi; 0 disables |

> `applications/clip/prj.conf` overrides several defaults: AT server stack
> 6144 (not 4096), transfer stack 4096 (not 16384), UDP thread stack 2048
> (not 4096), log thread stack 3072 (not 2048), system work queue 3072 (not
> 4096), haptic motor enabled (Kconfig default `n`). Those effective values
> are the ones in [Thread Overview](threads-and-memory.md#thread-overview).

### Runtime Configuration (Zephyr Settings on LittleFS)

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| config/mode | uint8_t | 0 | Recording preset (0=normal, 1=enhanced) |
| config/noise_suppress | uint8_t | 12 | Noise suppression level (dB) |
| config/dereverb_enabled | bool | true | Dereverberation enabled |
| config/oled_brightness | uint8_t | 32 | OLED brightness (0-255) |
| config/wifi_password | char[9] | generated | Wi-Fi AP password |
| config/device_name | char[257] | "" | User-defined device name |
| config/wifi_channel | uint8_t | 36 | Wi-Fi AP channel |
| config/wifi_reg_domain | char[3] | "US" | Wi-Fi regulatory domain |
| time/unix_timestamp | int64_t | - | Synced time (for session IDs) |
| sn/value | string | "" | Factory serial number (survives AT+FACTORY) |

## Hardware Interfaces

<figure>
  <img src="../../assets/diagrams/hardware-blocks.svg" alt="Block diagram: nRF5340 application and network cores, nRF7002 Wi-Fi on QSPI, PDM microphones, OLED, microSD, SPI flash, USB, and the nPM1300 power manager with battery and vibration motor">
  <figcaption>The board at a glance; the tables below list every bus and pin.</figcaption>
</figure>


### Key GPIO Pins

| Pin | Function | Direction |
|-----|----------|-----------|
| GPIO1.15 | User button | Input, pull-up, active-low |
| GPIO1.14 | PDM level-shifter enable (PDM_EN) | Output |
| GPIO1.8 | OLED display power enable | Output |
| GPIO1.9 | OLED display reset | Output |
| GPIO0.29 | Wi-Fi RF switch power | Output |
| GPIO1.6 | Haptic motor (PMIC GPIO1) | Output |

### I2C Devices

| Bus | Address | Device |
|-----|---------|--------|
| I2C1 | 0x6b | NPM1300 PMIC (battery, regulators, 5 GPIOs) |
| I2C2 | 0x3c | CH1115 OLED display (88x48) |

### SPI Devices

| Bus | Device | Chip Select |
|-----|--------|------------|
| SPI3 | PY25Q64H external flash (8MB) | GPIO0.20 |
| SPI4 | SD card (SDHC-SPI) | GPIO0.9 |

### PMIC Regulators (NPM1300)

| Regulator | Output | Purpose | Control |
|-----------|--------|---------|---------|
| BUCK1 | MOTOR_3V3 | Vibration motor power | PMIC GPIO1 |
| BUCK2 | VDD_3V3 | Main system power | Always-on |
| LDO1 | VDDMIC_1V8 | Microphone power | Runtime-gated (on while recording) |
| LDO2 | VDD_SD | SD card power | Runtime-gated (idle power-off) |

GPIO-controlled power rails: `oled_vdd` (GPIO1.8), `rfsw_vdd` (GPIO0.29),
`flash_vdd` (GPIO0.27). The microphones are powered by the PMIC's LDO1; GPIO1.14
only enables their level shifter.

### Power Management

The nRF5340 main and radio regulators are configured for **DCDC** mode
(`vregmain`/`vregradio`), which saves ~500–600µA over LDO. Combined with SD card
idle power-gating (LDO2 + SPI4 off after 45s inactivity, [Storage](modules.md#storage-storagec)), removal of the SPI
`bias-pull-up`, and the production snippet disabling the UART console (which
otherwise leaks ~570µA), the production image reaches **~350µA** at 3.7 V while
BLE-connectable — 170µA of it is the steady baseline, the rest BLE and display
wake-ups. The debug image idles higher because the console stays on.
`CONFIG_PM_DEVICE_RUNTIME=y` lets UART/I²C/SPI suspend between accesses.
`CONFIG_NRF70_QSPI_LOW_POWER` is deliberately `n`: the low-power mode raced the
per-transaction re-initialisation of the bus.
