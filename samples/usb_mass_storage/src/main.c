/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * USB Mass Storage Demo for reSpeaker Clip: the Clip becomes a USB card
 * reader for its microSD card, with a CDC ACM serial console beside it.
 *
 *   - At boot: powers the card (NPM1300 LDO2), initialises the disk, enables
 *     USB. The host enumerates "Seeed Clip SD" (VID 0x2886 PID 0x0069) and a
 *     CDC serial console.
 *   - Single click the button (or press 'e' on the serial console): disable
 *     USB, unmount nothing (the host owns the card), release the disk, power
 *     the card down. Click again (or 'u') to re-enable.
 *   - OLED: card present / USB drive mode / ejected, and the 1200-baud DFU hint.
 *
 * While the host owns the card the firmware must NOT touch the FAT volume;
 * this sample only reads the disk's identity before USB is enabled.
 */

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/disk_access.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_msc.h>
#include <stdio.h>
#include <string.h>

#include <clip_board.h>
#include <clip_oled.h>
#include <clip_usb_dfu.h>

#include <zephyr/sys/atomic.h>

LOG_MODULE_REGISTER(usb_mass_storage, LOG_LEVEL_INF);

USBD_DEVICE_DEFINE(msc_usbd, DEVICE_DT_GET(DT_NODELABEL(usbd)), 0x2886, 0x0069);
USBD_DESC_LANG_DEFINE(msc_lang);
USBD_DESC_MANUFACTURER_DEFINE(msc_mfr, "Seeed Studio");
USBD_DESC_PRODUCT_DEFINE(msc_product, "reSpeaker Clip");
USBD_DESC_SERIAL_NUMBER_DEFINE(msc_serial);
USBD_DESC_CONFIG_DEFINE(msc_fs_cfg, "Mass Storage");
USBD_CONFIGURATION_DEFINE(msc_fs_config, 0, 100, &msc_fs_cfg);

/* The LUN name becomes the drive / volume label the host shows. */
USBD_DEFINE_MSC_LUN(sd_lun, "SD", "Seeed", "Clip SD", "1.00");

static struct clip_oled g_oled;
static atomic_t g_toggle_req = ATOMIC_INIT(0);
static atomic_t g_usb_on = ATOMIC_INIT(0);

static void oled_show(const char *hdr, const char *l0, const char *l1, const char *l2)
{
	if (!g_oled.dev) {
		return;
	}
	clip_oled_clear(&g_oled);
	clip_oled_header(&g_oled, hdr);
	clip_oled_row(&g_oled, 0, "%s", l0);
	clip_oled_row(&g_oled, 1, "%s", l1);
	clip_oled_row(&g_oled, 2, "%s", l2);
	clip_oled_flush(&g_oled);
}

static void button_cb(const struct device *dev, enum button_action action)
{
	ARG_UNUSED(dev);
	if (action == BUTTON_SINGLE_CLICK) {
		atomic_set(&g_toggle_req, 1);
	}
}

static void usb_msg_cb(struct usbd_context *const ctx, const struct usbd_msg *msg)
{
	ARG_UNUSED(ctx);
	LOG_INF("USB: %s", usbd_msg_type_string(msg->type));
	(void)clip_usb_dfu_check(msg);
}

static int usb_enable(void)
{
	int err = usbd_enable(&msc_usbd);

	if (err) {
		LOG_ERR("usbd_enable: %d", err);
		return err;
	}
	atomic_set(&g_usb_on, 1);
	clip_haptic_pulse(40);
	oled_show("USB DRIVE", "Eject: click", "or press 'e'", "1200bps=DFU");
	return 0;
}

static int usb_disable(void)
{
	int err = usbd_disable(&msc_usbd);

	atomic_set(&g_usb_on, 0);
	if (err) {
		LOG_ERR("usbd_disable: %d", err);
	}
	/* The card may stay powered: the host released it, nothing else uses it. */
	clip_haptic_pulse(30);
	oled_show("EJECTED", "Click or 'u'", "to re-enable", "");
	return err;
}

int main(void)
{
	const struct device *btn = DEVICE_DT_GET(DT_ALIAS(sw0));
	char chip_hex[10];
	uint32_t sectors = 0;
	uint32_t sector_size = 0;
	int rc;

	clip_haptic_init();
	clip_chip_id_hex(chip_hex, sizeof(chip_hex));
	(void)clip_oled_init(&g_oled);
	oled_show("USB MSC DEMO", "Powering SD", "LDO2 3.3V", "");

	if (device_is_ready(btn)) {
		(void)button_callback_register(btn, button_cb);
	}

	/* Power the card and read its identity before the host owns it. */
	clip_sd_power_up();
	rc = disk_access_init("SD");
	if (rc != 0) {
		LOG_ERR("SD init failed: %d (card inserted?)", rc);
		oled_show("USB MSC DEMO", "No SD card", "Insert + reboot", "");
	} else {
		(void)disk_access_ioctl("SD", DISK_IOCTL_GET_SECTOR_COUNT, &sectors);
		(void)disk_access_ioctl("SD", DISK_IOCTL_GET_SECTOR_SIZE, &sector_size);
		LOG_INF("SD ready: %u sectors x %u B (%u MB)", (unsigned int)sectors,
			 (unsigned int)sector_size,
			 (unsigned int)((uint64_t)sectors * sector_size / (1024U * 1024U)));
		printk("SD card: %u MB, FAT volume is exported to the host.\n",
		       (unsigned int)((uint64_t)sectors * sector_size / (1024U * 1024U)));
	}

	/* Build the USB device exactly like the clip app: descriptors, one FS
	 * configuration, the CDC ACM and MSC classes, init, then the message
	 * callback (which also carries the 1200-baud DFU trigger). */
	usbd_add_descriptor(&msc_usbd, &msc_lang);
	usbd_add_descriptor(&msc_usbd, &msc_mfr);
	usbd_add_descriptor(&msc_usbd, &msc_product);
	usbd_add_descriptor(&msc_usbd, &msc_serial);

	rc = usbd_add_configuration(&msc_usbd, USBD_SPEED_FS, &msc_fs_config);
	if (rc) {
		LOG_ERR("add config: %d", rc);
		return rc;
	}
	rc = usbd_register_class(&msc_usbd, "cdc_acm_0", USBD_SPEED_FS, 1);
	if (rc) {
		LOG_ERR("CDC class: %d", rc);
		return rc;
	}
	rc = usbd_register_class(&msc_usbd, "msc_0", USBD_SPEED_FS, 1);
	if (rc) {
		LOG_ERR("MSC class: %d", rc);
		return rc;
	}
	rc = usbd_init(&msc_usbd);
	if (rc) {
		LOG_ERR("usbd init: %d", rc);
		return rc;
	}
	(void)usbd_msg_register_cb(&msc_usbd, usb_msg_cb);

	clip_console_wait_for_host(2500);
	LOG_INF("=== reSpeaker Clip: USB Mass Storage Demo (chip %s) ===", chip_hex);
	LOG_INF("The computer sees a 'Seeed Clip SD' drive and this CDC console.");

	rc = usb_enable();
	if (rc) {
		return rc;
	}

	while (1) {
		int key = clip_console_read_key();

		if (atomic_cas(&g_toggle_req, 1, 0)) {
			if (atomic_get(&g_usb_on)) {
				(void)usb_disable();
			} else {
				(void)usb_enable();
			}
		} else if (key == 'e' && atomic_get(&g_usb_on)) {
			(void)usb_disable();
		} else if (key == 'u' && !atomic_get(&g_usb_on)) {
			(void)usb_enable();
		} else if (key >= 0) {
			continue;
		}
		k_msleep(20);
	}
}
