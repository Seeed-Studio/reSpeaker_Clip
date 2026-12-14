/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Interactive Hardware Showcase for reSpeaker Clip:
 *   - CH1115 88x48 OLED display (3 live pages)
 *   - User button (single click, double click, 1 s / 3 s long press)
 *   - Haptic vibration motor (P1.06 -> NPM1300 BUCK1)
 *   - NPM1300 PMIC battery voltage, current, temperature & charge status
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/sensor/npm13xx_charger.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <clip_board.h>
#include <clip_oled.h>

LOG_MODULE_REGISTER(oled_button_haptic, LOG_LEVEL_INF);

#define NUM_PAGES 3

static const struct device *const charger_dev = DEVICE_DT_GET(DT_NODELABEL(npm1300_charger));
static struct clip_oled g_oled;

static atomic_t g_page = ATOMIC_INIT(0);
static atomic_t g_clicks = ATOMIC_INIT(0);
static atomic_t g_doubles = ATOMIC_INIT(0);
static atomic_t g_longs = ATOMIC_INIT(0);
static atomic_t g_high_contrast = ATOMIC_INIT(1);
static atomic_t g_ui_dirty = ATOMIC_INIT(1);
static const char *volatile g_last_event = "Ready";

K_MSGQ_DEFINE(buzz_q, sizeof(uint8_t), 4, 1);

static void buzz_thread_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (1) {
		uint8_t pattern = 0;

		k_msgq_get(&buzz_q, &pattern, K_FOREVER);
		if (pattern == 1U) {
			clip_haptic_pulse(35);
		} else if (pattern == 2U) {
			clip_haptic_pulse(55);
			k_msleep(70);
			clip_haptic_pulse(55);
		} else {
			clip_haptic_pulse(180);
		}
	}
}

K_THREAD_DEFINE(buzz_thread, 1024, buzz_thread_fn, NULL, NULL, NULL, 6, 0, 0);

static void post_buzz(uint8_t pattern)
{
	(void)k_msgq_put(&buzz_q, &pattern, K_NO_WAIT);
}

static void button_cb(const struct device *dev, enum button_action action)
{
	ARG_UNUSED(dev);
	uint32_t ms = (uint32_t)k_uptime_get();

	switch (action) {
	case BUTTON_SINGLE_CLICK: {
		int next = ((int)atomic_get(&g_page) + 1) % NUM_PAGES;

		atomic_set(&g_page, next);
		atomic_inc(&g_clicks);
		g_last_event = "Click";
		post_buzz(1U);
		LOG_INF("[%u ms] Single Click -> page %d/%d", (unsigned int)ms, next + 1, NUM_PAGES);
		break;
	}
	case BUTTON_DOUBLE_CLICK:
		atomic_inc(&g_doubles);
		g_last_event = "Double";
		post_buzz(2U);
		LOG_INF("[%u ms] Double Click -> haptic double pulse", (unsigned int)ms);
		break;
	case BUTTON_LONG_PRESS: {
		int hi = atomic_get(&g_high_contrast) ? 0 : 1;

		atomic_set(&g_high_contrast, hi);
		atomic_inc(&g_longs);
		g_last_event = hi ? "Bright HI" : "Bright LO";
		if (g_oled.dev) {
			(void)display_set_contrast(g_oled.dev, hi ? 220 : 40);
		}
		post_buzz(1U);
		LOG_INF("[%u ms] Long Press 1s -> contrast %s", (unsigned int)ms, hi ? "HIGH" : "LOW");
		break;
	}
	case BUTTON_LONG_PRESS_LEVEL_1:
		atomic_inc(&g_longs);
		g_last_event = "Long 3s";
		post_buzz(3U);
		LOG_INF("[%u ms] Long Press 3s -> long buzz", (unsigned int)ms);
		break;
	case BUTTON_RELEASE:
		LOG_INF("[%u ms] Button Released", (unsigned int)ms);
		break;
	default:
		break;
	}

	atomic_set(&g_ui_dirty, 1);
}

static void render_page_input(void)
{
	clip_oled_header(&g_oled, "1/3 INPUT");
	clip_oled_row(&g_oled, 0, "Evt: %s", g_last_event);
	clip_oled_row(&g_oled, 1, "1x:%-3d 2x:%-3d",
		      (int)atomic_get(&g_clicks), (int)atomic_get(&g_doubles));
	clip_oled_row(&g_oled, 2, "LP:%-3d Click>", (int)atomic_get(&g_longs));
}

static void render_page_power(void)
{
	struct sensor_value v = {0}, cur = {0}, temp = {0}, chg = {0};
	int mv = 0, ma = 0, tc = 0;
	const char *state = "IDLE";

	clip_oled_header(&g_oled, "2/3 POWER");

	if (device_is_ready(charger_dev) && sensor_sample_fetch(charger_dev) == 0) {
		(void)sensor_channel_get(charger_dev, SENSOR_CHAN_GAUGE_VOLTAGE, &v);
		(void)sensor_channel_get(charger_dev, SENSOR_CHAN_GAUGE_AVG_CURRENT, &cur);
		(void)sensor_channel_get(charger_dev, SENSOR_CHAN_GAUGE_TEMP, &temp);
		(void)sensor_channel_get(charger_dev, SENSOR_CHAN_NPM13XX_CHARGER_STATUS, &chg);

		mv = v.val1 * 1000 + v.val2 / 1000;
		ma = cur.val1 * 1000 + cur.val2 / 1000;
		tc = temp.val1;
		if (chg.val1 & BIT(1)) {
			state = "FULL";
		} else if (chg.val1 & (BIT(2) | BIT(3) | BIT(4))) {
			state = "CHRG";
		} else {
			state = "BATT";
		}
	}

	clip_oled_row(&g_oled, 0, "V:%d.%02dV %s", mv / 1000, (mv % 1000) / 10, state);
	clip_oled_row(&g_oled, 1, "I:%+4d mA", ma);
	clip_oled_row(&g_oled, 2, "T:%2dC  Click>", tc);
}

static void render_page_board(const char *chip_hex)
{
	uint32_t sec = (uint32_t)(k_uptime_get() / 1000);

	clip_oled_header(&g_oled, "3/3 BOARD");
	clip_oled_row(&g_oled, 0, "reSpeaker Clip");
	clip_oled_row(&g_oled, 1, "ID: %s", chip_hex);
	clip_oled_row(&g_oled, 2, "Up: %um%02us",
		      (unsigned int)(sec / 60U), (unsigned int)(sec % 60U));
}

int main(void)
{
	const struct device *btn = DEVICE_DT_GET(DT_ALIAS(sw0));
	char chip_hex[10];

	clip_haptic_init();
	clip_chip_id_hex(chip_hex, sizeof(chip_hex));

	if (clip_oled_init(&g_oled) == 0) {
		clip_oled_clear(&g_oled);
		render_page_input();
		clip_oled_flush(&g_oled);
	} else {
		LOG_WRN("OLED init failed");
	}

	if (device_is_ready(btn)) {
		(void)button_callback_register(btn, button_cb);
	} else {
		LOG_ERR("Button device not ready");
	}

	clip_console_wait_for_host(3000);

	LOG_INF("========================================");
	LOG_INF("reSpeaker Clip: OLED + Button + Haptic");
	LOG_INF("Chip ID: %s", chip_hex);
	LOG_INF("  1x click : next OLED page + short buzz");
	LOG_INF("  2x click : haptic double pulse");
	LOG_INF("  1s hold  : toggle OLED brightness");
	LOG_INF("  3s hold  : long haptic buzz");
	LOG_INF("========================================");

	post_buzz(1U);

	int tick = 0;

	while (1) {
		if (atomic_cas(&g_ui_dirty, 1, 0) || (tick % 10 == 0)) {
			int page = (int)atomic_get(&g_page);

			clip_oled_clear(&g_oled);
			if (page == 0) {
				render_page_input();
			} else if (page == 1) {
				render_page_power();
			} else {
				render_page_board(chip_hex);
			}
			clip_oled_flush(&g_oled);
		}
		tick++;
		k_msleep(100);
	}
}
