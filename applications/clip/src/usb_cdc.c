/*
 * Copyright (c) 2025 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_msc.h>
#include <zephyr/drivers/uart.h>

#include "usb_cdc.h"
#include "storage.h"
#include "audio.h"
#include "at_server.h"
#include "transport.h"
#include "ble.h"
#include "transfer.h"
#include "clip_event.h"
#include "clip_usb_dfu.h"
#include "display.h"

LOG_MODULE_REGISTER(usb, LOG_LEVEL_WRN); /* flash budget: INF kept for battery/wifi/storage/button/audio/main */

/* USB device definition (Seeed VID 0x2886) */
USBD_DEVICE_DEFINE(clip_usbd,
		   DEVICE_DT_GET(DT_NODELABEL(usbd)),
		   0x2886, 0x0069);

/* String descriptors */
USBD_DESC_LANG_DEFINE(clip_lang);
USBD_DESC_MANUFACTURER_DEFINE(clip_mfr, "Seeed Studio");
USBD_DESC_PRODUCT_DEFINE(clip_product, "reSpeaker Clip");
/* Unique per-device serial (hwinfo chip-id derived — lets the OS tell two
 * Clips apart; this is NOT the product SN, which lives behind AT+SN). */
USBD_DESC_SERIAL_NUMBER_DEFINE(clip_serial);

/* Configuration descriptor (bus-powered, 100mA) */
USBD_DESC_CONFIG_DEFINE(clip_fs_cfg, "Default");
USBD_CONFIGURATION_DEFINE(clip_fs_config, 0, 100, &clip_fs_cfg);

/* MSC LUN: SD card */
USBD_DEFINE_MSC_LUN(sd_lun, "SD", "Seeed", "Clip SD", "1.00");

/* CDC ACM UART device */
static const struct device *const cdc_dev =
	DEVICE_DT_GET(DT_NODELABEL(cdc_acm_uart));

/* RX state */
static uint8_t rx_line_buf[CONFIG_CLIP_AT_MAX_CMD_LEN];
static uint16_t rx_line_pos;

static bool usb_active;
static bool usb_vbus_present;

/* Auto-disable timeout when USB enabled but no cable connected */
#define USB_NO_VBUS_TIMEOUT_MS (10 * 60 * 1000) /* 10 minutes */
static struct k_work_delayable usb_timeout_work;

static void usb_timeout_handler(struct k_work *work)
{
	if (usb_active && !usb_vbus_present) {
		LOG_INF("USB auto-disable: no VBUS for 10min");
		usb_cdc_disable();
		ble_notify_event("usb", "off");
	}
}

struct usbd_context *usb_cdc_get_usbd(void)
{
	return &clip_usbd;
}

bool usb_cdc_is_connected(void)
{
	return usb_active;
}

/* Submit accumulated line to AT server */
static void submit_rx_line(uint16_t len)
{
	if (len == 0) {
		return;
	}

	if (len > 0 && rx_line_buf[len - 1] == '\r') {
		len--;
	}

	if (len == 0) {
		return;
	}

	at_server_submit_cmd(rx_line_buf, len, TRANSPORT_TYPE_USB);
}

/* UART interrupt handler */
static void cdc_irq_handler(const struct device *dev, void *user_data)
{
	ARG_UNUSED(user_data);

	while (uart_irq_update(dev) && uart_irq_is_pending(dev)) {
		if (uart_irq_rx_ready(dev)) {
			uint8_t byte;
			int recv = uart_fifo_read(dev, &byte, 1);

			if (recv > 0) {
				if (byte == '\n') {
					submit_rx_line(rx_line_pos);
					rx_line_pos = 0;
				} else if (byte != '\r') {
					if (rx_line_pos < sizeof(rx_line_buf) - 1) {
						rx_line_buf[rx_line_pos++] = byte;
					}
				}
			}
		}
	}
}

int usb_cdc_send_response(const uint8_t *data, uint16_t len)
{
	if (!usb_active || len == 0) {
		return 0;
	}

	for (uint16_t i = 0; i < len; i++) {
		uart_poll_out(cdc_dev, data[i]);
	}

	return len;
}

/* USB message callback */
static void usb_msg_cb(struct usbd_context *const ctx,
		       const struct usbd_msg *msg)
{
	LOG_INF("USB: %s", usbd_msg_type_string(msg->type));

	/* 1200-baud -> mcuboot DFU recovery (board-level trigger). */
	clip_usb_dfu_check(msg);

	if (msg->type == USBD_MSG_VBUS_READY) {
		usb_vbus_present = true;
		/* VBUS present: cancel auto-disable timeout */
		k_work_cancel_delayable(&usb_timeout_work);
	} else if (msg->type == USBD_MSG_VBUS_REMOVED) {
		usb_vbus_present = false;
		/* VBUS removed: auto-disable USB immediately */
		if (usb_active) {
			usb_cdc_disable();
			ble_notify_event("usb", "off");
		}
	} else if (msg->type == USBD_MSG_CDC_ACM_CONTROL_LINE_STATE) {
		uint32_t dtr = 0U;

		uart_line_ctrl_get(msg->dev, UART_LINE_CTRL_DTR, &dtr);
		if (dtr) {
			uart_irq_rx_enable(cdc_dev);
		} else {
			uart_irq_rx_disable(cdc_dev);
		}
	}
}

int usb_cdc_init(void)
{
	int err;

	if (!device_is_ready(cdc_dev)) {
		LOG_ERR("CDC ACM device not ready");
		return -ENODEV;
	}

	/* Add USB descriptors */
	usbd_add_descriptor(&clip_usbd, &clip_lang);
	usbd_add_descriptor(&clip_usbd, &clip_mfr);
	usbd_add_descriptor(&clip_usbd, &clip_product);
	usbd_add_descriptor(&clip_usbd, &clip_serial);

	/* Add FS configuration */
	err = usbd_add_configuration(&clip_usbd, USBD_SPEED_FS, &clip_fs_config);
	if (err) {
		LOG_ERR("add config: %d", err);
		return err;
	}

	/* Register CDC ACM + MSC classes */
	err = usbd_register_class(&clip_usbd, "cdc_acm_0", USBD_SPEED_FS, 1);
	if (err) {
		LOG_ERR("CDC class: %d", err);
		return err;
	}

	err = usbd_register_class(&clip_usbd, "msc_0", USBD_SPEED_FS, 1);
	if (err) {
		LOG_ERR("MSC class: %d", err);
		return err;
	}

	/* Initialize USB device */
	err = usbd_init(&clip_usbd);
	if (err) {
		LOG_ERR("usbd init: %d", err);
		return err;
	}

	/* Register message callback */
	usbd_msg_register_cb(&clip_usbd, usb_msg_cb);

	/* Setup UART interrupt callback */
	uart_irq_callback_set(cdc_dev, cdc_irq_handler);

	/* Setup auto-disable work */
	k_work_init_delayable(&usb_timeout_work, usb_timeout_handler);

	/* USB starts disabled; use AT+USB=on to enable */
	return 0;
}

int usb_cdc_enable(void)
{
	if (usb_active) {
		return 0;
	}

	if (audio_is_recording()) {
		LOG_DBG("USB blocked: recording");
		return -EBUSY;
	}

	if (transfer_is_active()) {
		LOG_DBG("USB blocked: transfer");
		return -EBUSY;
	}

	/*
	 * MSC hands the raw SD card to the host. Three things must be true
	 * before that:
	 *  - the card must be powered and initialised (the idle power-gate
	 *    may have cut LDO2 and deinitialised the disk);
	 *  - the FS log backend must release /SD:/LOG (it otherwise holds an
	 *    open file, fs_unmount fails with its error unchecked, and host +
	 *    app end up writing the same FAT volume);
	 *  - the unmount must actually succeed, so the application cannot
	 *    touch the card while the host owns it.
	 */
	(void)storage_ensure_mounted();
	clip_log_fs_disable();

	int rc = storage_cleanup();
	if (rc != 0) {
		LOG_ERR("USB blocked: SD unmount failed (%d)", rc);
		return -EBUSY;
	}

	int err = usbd_enable(&clip_usbd);
	if (err) {
		LOG_ERR("usbd enable: %d", err);
		storage_remount();
		return err;
	}

	usb_active = true;
	LOG_INF("USB enabled");

	ble_notify_event("usb", "on");
	display_notify_usb_mode(true);

	/* Start auto-disable timeout if no VBUS */
	if (!usb_vbus_present) {
		k_work_schedule(&usb_timeout_work, K_MSEC(USB_NO_VBUS_TIMEOUT_MS));
	}

	return 0;
}

int usb_cdc_disable(void)
{
	if (!usb_active) {
		return 0;
	}

	k_work_cancel_delayable(&usb_timeout_work);
	usbd_disable(&clip_usbd);
	usb_active = false;
	LOG_INF("USB disabled");
	display_notify_usb_mode(false);

	/* Let usbd_msc finish any in-flight sector I/O and drain cancelled
	 * endpoint buffers before storage_ensure_mounted() power-cycles
	 * LDO2 / suspends SPI4 — cutting the bus under an active SCSI read
	 * causes a precise data bus fault (fatal 25). */
	k_msleep(150);

	/* Remount SD card for app use (handles SD idle-powered-off case) */
	storage_ensure_mounted();
	return 0;
}

bool usb_cdc_is_enabled(void)
{
	return usb_active;
}
