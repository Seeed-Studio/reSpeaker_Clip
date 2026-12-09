/*
 * Copyright (c) 2026 Seeed Studio
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Factory SN dual backup — a fixed 4KB region at the app-slot tail
 * (0xFE000), NOT part of the linked image:
 *  - nothing is placed there: the ASSERT below makes the link fail if
 *    the image ever grows past 0xFE000 (no silent overwrite), and the
 *    binary/hex carry no content at this address, so J-Link flashing
 *    and the MCUboot OTA copy never write over what the factory put
 *    there
 *  - the MCUboot slot trailer lives in the last sectors of the slot
 *    (0xFF000+), clear of this region
 *  - both 48-byte records share the one reserved sector; a (re)write
 *    erases the sector and programs both records together
 * Contents are managed at runtime via the internal flash driver (see
 * config.c sn_*); the linker only fixes the address and the bound.
 */

PROVIDE(__sn_backup_start = 0xFE000);
PROVIDE(__sn_backup_end = 0xFE000 + 0x1000);

/* The bound. __rom_region_end only closes text + rodata: the .data load
 * images and the kernel-object load images that follow them are laid out
 * AFTER that symbol, so comparing against it ignored the last ~10 KB of
 * the image — which is how the 1.0.0 debug image grew into this page,
 * the boot-time SN heal erased the running image's MCUboot TLV, and
 * slot 0 then failed validation on the next boot (bricked unit).
 * This snippet is included after the data-region sections, so the data
 * region's load-address range is known here. Added on top: whatever
 * later snippets place in ROM (the USB MSC LUN table), .last_section,
 * and the TLV that imgtool sign appends — TLV info (4) + image hash (36)
 * + key hash (36) + RSA-2048 signature (260) = 0x150. The 0x200 MCUboot
 * image header sits before __rom_region_start (the app is linked at
 * slot + 0x200), so it needs no allowance here.
 * Changes to the signature type (e.g. RSA-3072) must update the TLV size.
 */
#define SN_ROM_TAIL_MAX         0x40
#define SN_MCUBOOT_TLV_RSA2048  0x150

ASSERT(__sn_backup_start >= (__data_region_load_start + (__data_region_end - __data_region_start))
                          + SN_ROM_TAIL_MAX + SN_MCUBOOT_TLV_RSA2048,
       "app image overruns the SN backup page at 0xFE000: shrink the image (logging is the usual lever)")
