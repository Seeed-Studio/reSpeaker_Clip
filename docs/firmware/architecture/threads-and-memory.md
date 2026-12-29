---
description: "The threads of the reSpeaker Clip firmware with priorities, stacks and measured high-water marks, how they communicate, the SRAM budget, the heap by state and the flash layout."
---

# Threads and Memory

What runs in which thread, with which priority and stack, and what
the threads exchange; then where the memory goes and how the flash
is laid out.

## Thread Architecture

<figure>
  <img src="../../assets/diagrams/threads.svg" alt="Thread map around the main event loop: button driver and AT server post events; audio, transfer, UDP, RTC stream, Wi-Fi worker, display and shutdown threads with their priorities">
  <figcaption>The threads and what they exchange.</figcaption>
</figure>


### Thread Overview

*Effective values — `applications/clip/prj.conf` overrides several Kconfig defaults (noted below).*

| Thread | Priority | Stack Size | High-water mark | Purpose |
|--------|----------|------------|-----------------|---------|
| Main (event loop) | 0 | 6144 (CONFIG_MAIN_STACK_SIZE) | 3200 | Event processing, state transitions |
| Wi-Fi worker | 5 | 6144 (wifi.c `K_THREAD_DEFINE`) | 4072 | Blocking AP bring-up/teardown and router join (queued from dispatcher) |
| Audio recording | 0 | 32768 (CONFIG_CLIP_AUDIO_STACK_SIZE) | 26432 | DMIC read, DSP, Opus encode, storage write |
| AT Server | 7 | 6144 (CONFIG_CLIP_AT_SERVER_STACK_SIZE, prj.conf; Kconfig default 4096) | 4736 | AT command parsing and dispatch |
| Transfer | 5 | 4096 (CONFIG_CLIP_TRANSFER_STACK_SIZE, prj.conf; Kconfig default 16384) | 2944 | File transfer (read + send chunks) |
| UDP Server | 5 | 2048 (CONFIG_CLIP_UDP_THREAD_STACK_SIZE, prj.conf; Kconfig default 4096) | 416 | Wi-Fi UDP packet handling |
| Input driver | 5 | 512 (CONFIG_INPUT_GPIO_BUTTON_THREAD_STACK_SIZE) | 144 | Button debounce and event detection |
| Display UI | 6 | 2048 (`K_THREAD_DEFINE` in display.c) | 488 | Status bar and animations |
| RTC stream | 4 | 2048 (CONFIG_CLIP_RTC_STACK_SIZE) | — | Live Opus frames to BLE |
| Shutdown | 1 | 4096 (static, clip_event.c) | — | Power-off sequence outside the event queue |
| Shutdown failsafe | 1 | 2048 (static, clip_event.c) | 104 | Cuts power if the shutdown hangs |
| Haptic | 4 | 1024 (haptic.c, only with the motor enabled) | 152 | Vibration patterns |
| Logging | `K_LOWEST_APPLICATION_THREAD_PRIO` | 3072 (`CONFIG_LOG_PROCESS_THREAD_STACK_SIZE`, prj.conf; Zephyr default 2048) | 1656 | Formats the records and runs the backends, the SD card's FAT writes included |
| System work queue | -1 | 3072 (CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE, prj.conf; Zephyr default 4096) | 1336 | Settings saves, the fuel-gauge state, the SD idle power-off |
| BLE stack | - | 4096 (CONFIG_BT_RX_STACK_SIZE) | 1568 | Zephyr BLE internal |
| WPA supplicant / hostapd | - | 10240 (CONFIG_WIFI_NM_WPA_SUPPLICANT_THREAD_STACK_SIZE) | 6888 | Wi-Fi auth |
| Network management | - | 4600 | 3448 | Zephyr net_mgmt events |

The **high-water marks** are what each thread ever used of its stack, in
bytes, measured on the bench (2026-12-11): stacks are pre-filled
(`CONFIG_INIT_STACKS=y`) and read with `k_thread_stack_space_get()` over the
kernel's thread list, on a bench-only image, in these states — idle, a
recording in both modes, a download over BLE, the access point, a router
join, a download over UDP, and a purge of 47 recordings. A dash means the
thread did not run there. `AT+WSTA=diag` reports the audio thread's mark
only (`audio_stack_free`). Before a stack is shrunk, measure the thread in
the state that loads it: the Wi-Fi worker sat on 24 bytes with its old
4096, and the log thread on 392 with the default.

**Priority Rationale:**
- **Audio (0)**: the only hard deadline in the system — one Opus frame every 20 ms
- **Main (0)**: the dispatcher shares the top priority with audio; it only runs transitions
- **Transfer (5)** / **UDP (5)** / **Input (5)** / **Wi-Fi worker (5)**: I/O work
- **AT Server (7)**: the lowest application priority (a lower number is higher in Zephyr), so a slow command never delays audio
- **Shutdown (1)**: above everything but audio and main, so a power-off cannot be starved

### Inter-Thread Communication

**Message Queues (k_msgq):**
- `clip_ev_msgq`: Device events (button -> main thread), 8 items
- `at_ctx.msgq`: AT commands (BLE/UDP -> AT server thread), 10 items

**Semaphores (k_sem):**
- `event_notify_sem`: Main loop wake-up (1 slot, binary)
- `audio_start_q`: start/stop requests to the audio thread, four slots, each stamped with a generation counter so a stale request cannot start a "zombie" recording
- `stop_done_sem`: Audio thread stop-completion signal
- `transfer_trigger_sem`: Transfer thread start signal
- `file_closed_sem`: Storage -> transfer coordination

**Mutexes (k_mutex):**
- `audio_state_mutex`: Protects recording_active, is_paused, session_id
- `audio_energy_mutex`: Protects energy level and history

**Atomic Variables (atomic_t):**
- `g_state`: Device state (lock-free read via `atomic_get`)
- `g_boost_refcnt`: CPU boost reference count

**Work Queues (k_work):**
- `reboot_work`: Delayed reboot (allows AT response to be sent first)

## Memory Architecture

<figure>
  <img src="../../assets/diagrams/flash-partitions.svg" alt="Internal flash: MCUboot 88 KB and the 936 KB primary slot ending with the serial-number page; external flash: 960 KB and 256 KB update slots and LittleFS; network core: MCUboot, two images, settings">
  <figcaption>Where the bootloader, the application, the update slots and the settings live.</figcaption>
</figure>


### Key Memory Consumers

The largest residents, from the map file of the debug image:

| Consumer | Size | Where it comes from |
|-----------|------|-----------|
| System heap | 70 912 B | `CONFIG_HEAP_MEM_POOL_SIZE` in prj.conf: the codec state, and what the Wi-Fi bring-up takes |
| Audio memory slab | 32 × 1280 B = 40 960 B | `K_MEM_SLAB_DEFINE_STATIC` (audio.c): the microphone frames |
| nRF70 driver data heap | 40 000 B | `CONFIG_NRF_WIFI_DATA_HEAP_SIZE` |
| Audio thread stack | 32 768 B | `CONFIG_CLIP_AUDIO_STACK_SIZE` |
| nRF70 driver control heap | 20 000 B | `CONFIG_NRF_WIFI_CTRL_HEAP_SIZE` |
| Network TX buffer pool | 16 384 B | `CONFIG_NET_PKT_BUF_TX_DATA_POOL_SIZE` |
| RTC stream queue | 16 × (384 + 2) B = 6 176 B | `CONFIG_CLIP_RTC_QUEUE_FRAMES` × `CONFIG_CLIP_RTC_FRAME_MAX_BYTES` |
| AT server context | 11.8 KB | the reply buffer and the command queue (at_server.c) |
| Thread stacks | about 110 KB in all | [Thread overview](#thread-overview) |
| Transfer chunk buffer, FATFS write buffer and window | 4096 B each | static |

**The system heap by state** (bench, 2026-12-13; `AT+WSTA=diag` →
`heap_free`, 70 912 B in total):

| State | Used |
|-------|------|
| Idle | about 1.3 KB |
| Recording, normal mode | 15.2 KB — the Opus encoder |
| Recording, enhanced mode | 51.7 KB — the Opus encoder and the SpeexDSP preprocessor |
| Access point on | 36.2 KB |
| Joined to a router | 21.6 KB |
| A download, over BLE or over UDP | nothing (its buffers are static) |

A recording takes its heap when it starts (the encoder, then in enhanced
mode the preprocessor) and holds it until it stops. A recording that is
stored on the card used to take one cluster more for a moment — 16.9 KB on
the bench card — because FatFs clears every new directory through a
temporary heap buffer whenever its long-name working buffer is on the heap
(`FF_USE_LFN == 3`). That buffer lives on the stack now (`CONFIG_FS_FATFS_LFN_MODE_STACK`
with `CONFIG_FS_FATFS_MAX_LFN=64`, 130 B per call — keeping `CONFIG_FS_FATFS_REENTRANT`
enabled, which Zephyr's Kconfig forbids under the static BSS mode), a new
directory is written sector by sector instead, and the
start peaks where it stays: 16.5 KB in normal mode, where it used to reach
33.4 KB, and 51.7 KB in enhanced, where it used to reach 68.5 KB with 2.4 KB
left. An RTC start creates no directory and never had that peak.

That is the budget behind "recording and Wi-Fi exclude each other". Measured
on the bench with the block lifted and the Wi-Fi up first:

| Beside | Stored, normal mode | RTC stream, normal mode | Enhanced mode |
|--------|---------------------|-------------------------|---------------|
| A router session | 36.8 KB used, about 33 KB free | the same | 73.3 KB: does not fit |
| The access point | 51.4 KB used, about 18 KB free | the same | 87.9 KB: the start runs out of memory and the device restarts |

In normal mode a recording fits beside either Wi-Fi mode. Live RTC streaming
(`AT+START=rtc`) takes advantage of that directly: when Wi-Fi is up, the
firmware forces `no_dsp` (bypassing SpeexDSP without altering `AT+MODE?`),
leaving ~32.7 KB heap free beside STA and ~18.1 KB beside AP. Stored SD
recordings stay blocked while Wi-Fi is up (unless experimental
`CONFIG_CLIP_STA_RECORDING` is enabled, off by default).

Measured at link time on the 1.0.0 tree: the RAM region is 440 KB, of which
the image uses 448 160 bytes in the debug build and 447 912 bytes in the
production build — about 2.4 KB and 2.6 KB free. The application is built for
the secure domain (`clip/nrf5340/cpuapp`), so the 192 KB non-secure SRAM
split of the nRF5340 is not in play.

### Flash Storage

MCUboot runs in **overwrite-only** mode (no A/B swap, no rollback — the incoming
image is copied over the primary slot directly). The network-core image runs from
RAM (`ram_flash`), not internal flash. Layout (see
`boards/seeed/clip/pm_static_clip_nrf5340_cpuapp.yml`):

**Internal flash (1 MB):**

| Partition | Address | Size | Purpose |
|-----------|---------|------|---------|
| MCUboot | 0x000000 | 88 KB | Bootloader (RSA-signed, OLED + USB serial recovery) |
| Application (primary, slot0) | 0x016000 | 936 KB | App-core firmware — single slot, overwrite-only |

**External SPI flash (PY25Q64H, 8 MB / 64 Mbit):**

| Partition | Address | Size | Purpose |
|-----------|---------|------|---------|
| App OTA (mcuboot_secondary) | 0x000000 | 960 KB | App-core OTA staging |
| Netcore OTA (mcuboot_secondary_1) | 0x0f0000 | 256 KB | Network-core OTA staging |
| LittleFS (lfs_storage) | 0x130000 | ~6.8 MB | Settings, BLE bonds, fuel-gauge state |
