---
description: "The reSpeaker Clip firmware architecture overview: the system in its context, the design drivers and principles, the layers and the technology stack, with links to its detail pages."
---

# System Architecture

How the firmware is put together. This page is the overview — the system in
its context, what drives its design, and its layers. The details are on four
pages:

| Page | What it holds |
|------|---------------|
| [Modules](modules.md) | Every module of `applications/clip/src`: purpose, data structures, API — main loop and watchdog, event dispatcher, AT server, transports, audio, storage, transfer, Wi-Fi, USB, configuration, BLE, battery, button, display, haptic |
| [Data Flow and State Machines](data-and-states.md) | The recording, command, file transfer and button flows; the device and transfer state machines; the error handling strategy |
| [Threads and Memory](threads-and-memory.md) | Threads with their priorities, stacks and measured high-water marks, and what they exchange; the memory budget and the flash layout |
| [Hardware Interfaces and Configuration](hardware-and-config.md) | The Kconfig and runtime settings; the GPIO, I2C and SPI devices, the PMIC regulators, power management |

# 



## Architecture Overview

### System Context

The reSpeaker Clip is an embedded audio recording device built on Zephyr RTOS, running on the Nordic nRF5340 dual-core microcontroller. It provides high-quality audio capture with BLE and Wi-Fi synchronization to mobile devices.

**External Actors:**
- **End User**: Interacts via button and CH1115 OLED display
- **Mobile App**: Interacts via BLE GATT or Wi-Fi UDP
- **SD Card**: Stores audio recordings (FAT32)
- **Charging Source**: Powers device via USB-C

**System Boundaries:**
- Hardware: nRF5340, NPM1300 PMIC, PDM microphones, SD card, nRF7002 Wi-Fi
- Firmware: Zephyr RTOS v4.3 (NCS v3.3.0) + custom application
- Protocols: BLE AT command protocol, CLIP UDP transfer protocol

### Architectural Drivers

**Primary Drivers:**
1. **Memory Constraints**: 440 KB of SRAM and 936 KB of flash for the application image, both nearly full
2. **Real-Time Audio**: Must process audio with < 20ms per-frame budget
3. **Power Efficiency**: CPU boost system (128MHz recording / 64MHz idle)
4. **Dual Transport**: BLE for always-available control, Wi-Fi UDP for fast file transfer
5. **UI Simplicity**: Single button, 88x48 OLED display, haptic motor

**Quality Attributes:**
- Performance: Event-driven architecture, reference-counted CPU frequency scaling
- Reliability: File-level retransmit with per-file CRC32, DMIC timeout recovery
- Maintainability: Table-driven state machine, transport abstraction layer
- Power Efficiency: Wi-Fi manual start/stop, microphone power gating, PMIC ship mode

### Design Principles

1. **Event-Driven Main Loop**: All state transitions and side effects processed in the main thread via `k_msgq` event queue and `k_sem` notification (Wi-Fi on/off side effects are queued to a dedicated worker thread — see [Threads and Memory](threads-and-memory.md))
2. **Table-Driven State Machine**: State transitions defined in a static lookup table (`transition_table[][]`) with transition actions in a single `switch` statement
3. **Transport Abstraction**: BLE and UDP backends implement a common `transport_ops` interface
4. **CPU Boost (Reference Counted)**: 128MHz during recording, 64MHz idle; `clip_cpu_boost_acquire()` / `clip_cpu_boost_release()` via `atomic_t` counter
5. **Kconfig Per-Mode Parameters**: Bitrate and complexity are compile-time per-mode constants, not runtime configurable
6. **Graceful Degradation**: Optional subsystems (storage, Wi-Fi, display, button) fail softly; init continues

## High-Level Architecture

<figure>
  <img src="../../assets/diagrams/firmware-layers.svg" alt="Five layers: application, service, processing, drivers, Zephyr and NCS, each with its modules">
  <figcaption>The five layers and what lives in each.</figcaption>
</figure>


### Layered Architecture

```
+---------------------------------------------------------+
|                   Application Layer                      |
|  +-------------+  +-------------+  +-----------------+  |
|  | Event       |  | AT Server   |  | Button          |  |
|  | Dispatcher  |  | (36 cmds)   |  | Handler         |  |
|  +-------------+  +-------------+  +-----------------+  |
+---------------------------------------------------------+
|                    Service Layer                         |
|  +-------------+  +-------------+  +-----------------+  |
|  | Transport   |  | Transfer    |  | Config          |  |
|  | (BLE/UDP/   |  | Manager     |  | (Settings/NVS)  |  |
|  |  USB)       |  |             |  |                 |  |
|  +-------------+  +-------------+  +-----------------+  |
+---------------------------------------------------------+
|                  Processing Layer                        |
|  +-------------+  +-------------+  +-----------------+  |
|  | Audio       |  | SpeexDSP    |  | Opus            |  |
|  | Capture     |  | (NS + DR)   |  | Encoder         |  |
|  +-------------+  +-------------+  +-----------------+  |
+---------------------------------------------------------+
|             Hardware Abstraction Layer                   |
|  +-------+  +-------+  +-------+  +------+  +--------+ |
|  | PDM   |  | SD    |  | BLE   |  | WiFi |  | PMIC   | |
|  | DMIC  |  | FAT32 |  | Stack |  | nRF  |  | NPM1300| |
|  +-------+  +-------+  +-------+  +------+  +--------+ |
+---------------------------------------------------------+
|                 Zephyr RTOS Kernel                       |
|  k_msgq | k_sem | k_mutex | k_thread | k_mem_slab      |
+---------------------------------------------------------+
```

### Component Diagram

```
+----------------------------------------------------------+
|                      Mobile App                          |
+------------------------+---------------------------------+
                         | BLE (GATT) / WiFi (UDP)
+------------------------v---------------------------------+
|               reSpeaker Clip Device                      |
|                                                         |
|  +---------------------------------------------------+ |
|  |               User Interface                      | |
|  |  +----------+  +----------+  +------------------+  | |
|  |  | Button   |  | Display  |  | Haptic Motor     |  | |
|  |  | (input   |  | (CH1115  |  | (PMIC GPIO,      |  | |
|  |  |  driver) |  |  OLED)   |  |  optional)       |  | |
|  |  +----+-----+  +----+-----+  +------------------+  | |
|  +-------|-------------|-------------------------------+ |
|          |             |                                 |
|  +-------v-------------v-------------------------------+ |
|  |              Event Dispatcher                      | |
|  |  Table-driven state machine in main thread         | |
|  |  States: UNINITIALIZED, IDLE, RECORDING,           | |
|  |          TRANSMITTING, WIFI_SYNC, PAUSED, ERROR, OTA | |
|  +-------|-------------------------------------------+ |
|          |                                               |
|  +-------v-------+  +----------------+  +-------------+  |
|  | AT Server     |  | Transport      |  | Transfer    |  |
|  | (dedicated    |  | Abstraction    |  | Manager     |  |
|  |  thread)      |  | Layer          |  | (dedicated  |  |
|  | 36 commands   |  | BLE/UDP/USB    |  |  thread)    |  |
|  +---------------+  +----------------+  +-------------+  |
|                                                         |
|  +---------------------------------------------------+ |
|  |              Audio Pipeline                         | |
|  |  PDM DMIC -> SpeexDSP (merge+NS+DR) -> Opus       | |
|  |  (dedicated thread, 32KB stack)                   | |
|  +---------------------------------------------------+ |
|                                                         |
|  +---------------------------------------------------+ |
|  |  Config (Zephyr Settings on LittleFS)              | |
|  |  Storage (FAT32 on SD card)                        | |
|  |  WiFi AP (nRF7002, 5GHz ch36)                      | |
|  |  UDP Server (port 8089, dedicated thread)          | |
|  +---------------------------------------------------+ |
|                                                         |
|  +---------------------------------------------------+ |
|  |               Hardware HAL                          | |
|  +---------------------------------------------------+ |
+----------------------------------------------------------+
```

### Boot Sequence

<figure>
  <img src="../../assets/diagrams/boot-sequence.svg" alt="Sequence from power-on: MCUboot checks the application image and copies a pending update over slot 0 with its progress on the OLED, releases the network core, starts the application; clip_init brings the modules up in a fixed order while the display shows its boot animation; then the application advertises and a paired phone may connect">
  <figcaption>From reset to advertising: MCUboot, then the network core, then `clip_init()` in its fixed order.</figcaption>
</figure>

`main()` starts with the fault record and the watchdog, then `clip_init()`
brings the modules up in the order listed in
[Main Application](modules.md#main-application-mainc) — the display lights up
early with its boot animation while the slower parts follow. An optional
module that fails to start (battery, display, card, USB, Wi-Fi, transfers) is
logged and skipped, so the device comes up without it; Bluetooth, the
transports, audio, the AT server and the dispatcher must come up, and the
application stops when one of them does not. The main loop then waits for
events with a timeout rather than forever, so the watchdog feeder keeps seeing
it make progress; a fatal error records its reason in a retention register
first and reboots, and the next boot reports it in `AT+WSTA=diag`.

### Technology Stack

| Layer | Technology | Version |
|-------|-----------|---------|
| RTOS | Zephyr | 4.3 (NCS v3.3.0) |
| MCU | Nordic nRF5340 | Dual-core (App + Net) |
| Audio Codec | Opus | Embedded build |
| Audio DSP | SpeexDSP | Custom (noise suppress + dereverb) |
| Wi-Fi | nRF7002 | AP mode (5GHz) |
| Display | CH1115 | I2C, 88x48 |
| PMIC | NPM1300 | I2C, battery + regulators |
| Build System | CMake / West | LTO + -Oz |
| Language | C | C11 |
