/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef CLIP_BOARD_HELPER_H
#define CLIP_BOARD_HELPER_H

/* Small board helpers for the samples: the things every demo needs and
 * that are easy to get wrong on this board (power rails with a settle
 * time, the USB CDC console that must be armed before it receives, the
 * chip id). Header-only, each function is a few lines. */

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <stdio.h>
#include <string.h>

/* ---- User button (custom gpio-button driver, see drivers/input) ---- */
#include <zephyr/drivers/input/button.h>

/* ---- Vibration motor: P1.06 -> NPM1300 GPIO1 -> BUCK1 (MOTOR_3V3) ---- */
#define CLIP_HAPTIC_PIN 6

static inline void clip_haptic_init(void)
{
	const struct device *gpio1 = DEVICE_DT_GET(DT_NODELABEL(gpio1));

	if (device_is_ready(gpio1)) {
		(void)gpio_pin_configure(gpio1, CLIP_HAPTIC_PIN, GPIO_OUTPUT_LOW);
	}
}

/* Blocking buzz of at most 400 ms (the motor is rated for short pulses). */
static inline void clip_haptic_pulse(uint32_t ms)
{
	const struct device *gpio1 = DEVICE_DT_GET(DT_NODELABEL(gpio1));

	if (!device_is_ready(gpio1)) {
		return;
	}
	if (ms > 400U) {
		ms = 400U;
	}
	(void)gpio_pin_set(gpio1, CLIP_HAPTIC_PIN, 1);
	k_msleep(ms);
	(void)gpio_pin_set(gpio1, CLIP_HAPTIC_PIN, 0);
}

/* ---- Microphone power: NPM1300 LDO1 (1.8 V) + P1.14 PDM level shifter ---- */
#if IS_ENABLED(CONFIG_REGULATOR)
static inline int clip_mic_power(bool on)
{
	const struct device *ldo1 = DEVICE_DT_GET(DT_NODELABEL(npm1300_ldo1));
	const struct device *gpio1 = DEVICE_DT_GET(DT_NODELABEL(gpio1));
	int rc = 0;

	if (device_is_ready(gpio1)) {
		(void)gpio_pin_configure(gpio1, 14, on ? GPIO_OUTPUT_HIGH : GPIO_OUTPUT_LOW);
	}
	if (device_is_ready(ldo1)) {
		rc = on ? regulator_enable(ldo1) : regulator_disable(ldo1);
		if (rc) {
			return rc;
		}
	}
	if (on) {
		k_msleep(20); /* LDO1 startup-delay-us (1 ms) + mic power-up */
	}
	return 0;
}

/* ---- microSD card: NPM1300 LDO2 (3.3 V) on SPI4, CS = P0.9 ---- */
#define CLIP_SD_CS_PIN 9

static inline void clip_sd_power_up(void)
{
	const struct device *ldo2 = DEVICE_DT_GET(DT_NODELABEL(npm1300_ldo2));
	const struct device *spi4 = DEVICE_DT_GET(DT_NODELABEL(spi4));
	const struct device *gpio0 = DEVICE_DT_GET(DT_NODELABEL(gpio0));

	if (device_is_ready(ldo2)) {
		(void)regulator_enable(ldo2);
		k_msleep(100); /* LDO2 startup-delay-us (1 ms) + card init */
	}
	if (device_is_ready(spi4)) {
		(void)pm_device_action_run(spi4, PM_DEVICE_ACTION_RESUME);
	}
	if (device_is_ready(gpio0)) {
		/* CS deselected (physical HIGH); GPIO_ACTIVE_LOW must be preserved. */
		(void)gpio_pin_configure(gpio0, CLIP_SD_CS_PIN, GPIO_OUTPUT_HIGH | GPIO_ACTIVE_LOW);
	}
}

static inline void clip_sd_power_down(void)
{
	const struct device *ldo2 = DEVICE_DT_GET(DT_NODELABEL(npm1300_ldo2));
	const struct device *spi4 = DEVICE_DT_GET(DT_NODELABEL(spi4));
	const struct device *gpio0 = DEVICE_DT_GET(DT_NODELABEL(gpio0));

	if (device_is_ready(spi4)) {
		(void)pm_device_action_run(spi4, PM_DEVICE_ACTION_SUSPEND);
	}
	if (device_is_ready(gpio0)) {
		(void)gpio_pin_configure(gpio0, CLIP_SD_CS_PIN, GPIO_INPUT | GPIO_PULL_DOWN);
	}
	if (device_is_ready(ldo2)) {
		(void)regulator_disable(ldo2);
	}
}
#endif /* CONFIG_REGULATOR */

/* ---- Console over USB CDC ACM ---- */

/* Zephyr 4.3's usbd_cdc_acm only arms the USB OUT endpoint once RX
 * interrupts are enabled; uart_poll_in() never sees host input before it. */
static inline void clip_console_arm_rx(void)
{
	const struct device *console = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));

	if (device_is_ready(console)) {
#if defined(CONFIG_UART_INTERRUPT_DRIVEN) && CONFIG_UART_INTERRUPT_DRIVEN
		uart_irq_rx_enable(console);
#endif
	}
}

/* Wait up to `timeout_ms` for a terminal to open the port (DTR). */
static inline void clip_console_wait_for_host(uint32_t timeout_ms)
{
	const struct device *console = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
	uint32_t dtr = 0;

	for (uint32_t t = 0; t < timeout_ms && !dtr; t += 50) {
		if (device_is_ready(console)) {
			(void)uart_line_ctrl_get(console, UART_LINE_CTRL_DTR, &dtr);
		}
		k_msleep(50);
	}
}

/* One key from the console, or -1 when none is pending. */
static inline int clip_console_read_key(void)
{
	const struct device *console = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
	uint8_t c;

	if (!device_is_ready(console) || uart_poll_in(console, &c) != 0) {
		return -1;
	}
	return c;
}

/* ---- Chip id (FICR): the same 8 hex digits the BLE name / AP SSID use ---- */
#if IS_ENABLED(CONFIG_HWINFO)
static inline void clip_chip_id_hex(char *buf, size_t len)
{
	uint8_t id[8] = {0};
	ssize_t n = hwinfo_get_device_id(id, sizeof(id));

	if (n < (ssize_t)sizeof(id)) {
		snprintf(buf, len, "00000000");
		return;
	}
	snprintf(buf, len, "%02X%02X%02X%02X", id[4], id[5], id[6], id[7]);
}
#endif /* CONFIG_HWINFO */

#endif /* CLIP_BOARD_HELPER_H */
