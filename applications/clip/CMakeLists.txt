# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(clip)

# Factory SN backup section at a fixed address in the app-slot tail,
# outside the linked image (see linker/sn_reserve.ld). SECTIONS places
# it after the whole image, so the jump to 0xFE000 only works while the
# image ends below it — the overlap guard falls out of the linker.
zephyr_linker_sources(SECTIONS linker/sn_reserve.ld)

# Include directories
target_include_directories(app PRIVATE include)

# Source files
target_sources(app PRIVATE
    src/libc_shims.c
    src/fault_record.c
    src/main.c
    src/clip_event.c
    src/config.c
    src/ble.c
    src/transport.c
    src/transport_ble.c
    src/at_server.c
    src/at_commands.c
    src/audio.c
    src/storage.c
    src/transfer.c
    src/udp_push.c
    src/rtc_stream.c
    src/haptic.c
    src/button.c
    src/display.c
    src/icons.c
    src/wifi.c
    src/wifi_udp.c
    src/transport_udp.c
    src/battery.c
    src/usb_cdc.c
)

# audio.c asserts a 20 ms frame. Keep these restrictions private to Clip.
if(CONFIG_CLIP_COMPACT_SPEEXDSP)
    target_compile_definitions(speexdsp PRIVATE
        CLIP_SPEEX_FFT_320 CLIP_SPEEX_NO_ECHO CLIP_SPEEX_ZERO_REVERB)
endif()

if(CONFIG_CLIP_COMPACT_OPUS)
    target_compile_definitions(opus_codec PRIVATE CLIP_OPUS_SINGLE_FRAME CLIP_OPUS_VBR_ONLY)
    # silk/control_codec.c selects one unwarped NSQ state at levels 0 and 1.
    if(CONFIG_CLIP_NORMAL_COMPLEXITY LESS 2 AND CONFIG_CLIP_ENHANCED_COMPLEXITY LESS 2)
        target_compile_definitions(opus_codec PRIVATE CLIP_OPUS_SIMPLE_NSQ)
    endif()
endif()
