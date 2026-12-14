/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Dual PDM Microphone Live VU Meter for reSpeaker Clip:
 *   - Powers the microphone array (NPM1300 LDO1 1.8V + P1.14 PDM_EN)
 *   - Captures 16 kHz 16-bit stereo PCM in 20 ms frames via Zephyr DMIC API
 *   - Renders a live OLED visualizer (click the button to switch modes):
 *       Mode 0: 14-bar voice spectrum wave
 *       Mode 1: L/R stereo VU meter with peak hold
 *   - Prints live L/R RMS & peak levels over USB CDC every 250 ms
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/audio/dmic.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <stdlib.h>

#include <clip_board.h>
#include <clip_oled.h>

LOG_MODULE_REGISTER(mic_vu_meter, LOG_LEVEL_INF);

#define SAMPLE_RATE_HZ 16000
#define SAMPLE_BITS    16
#define CHANNELS       2
#define FRAME_MS       20
#define SAMPLES_PER_CH ((SAMPLE_RATE_HZ * FRAME_MS) / 1000)
#define BLOCK_SIZE     (SAMPLES_PER_CH * CHANNELS * (SAMPLE_BITS / 8))
#define BLOCK_COUNT    12
#define WAVE_BARS      14

K_MEM_SLAB_DEFINE_STATIC(dmic_slab, BLOCK_SIZE, BLOCK_COUNT, 4);

static const struct device *const dmic_dev = DEVICE_DT_GET(DT_ALIAS(dmic0));
static struct clip_oled g_oled;
static atomic_t g_mode = ATOMIC_INIT(0); /* 0 = 14-bar wave, 1 = L/R stereo */

static uint8_t g_bar_hist[WAVE_BARS];
static int g_peak_l;
static int g_peak_r;

static void button_cb(const struct device *dev, enum button_action action)
{
	ARG_UNUSED(dev);
	if (action == BUTTON_SINGLE_CLICK) {
		int next = atomic_get(&g_mode) ? 0 : 1;

		atomic_set(&g_mode, next);
		LOG_INF("Visualizer mode -> %s", next ? "L/R Stereo VU" : "14-Bar Wave");
	}
}

/* Fast integer log-ish level (0..100) from mean absolute PCM amplitude. */
static int amp_to_level(uint32_t avg_abs)
{
	/* Approximate 20*log10(avg_abs / 16) mapped to 0..100 without libm. */
	if (avg_abs < 24U) {
		return 0;
	}
	int bits = 31 - __builtin_clz(avg_abs);
	uint32_t frac = (bits > 4) ? ((avg_abs >> (bits - 4)) & 0xFU) : 0U;
	int level = (bits - 4) * 9 + (int)(frac * 9U / 16U);

	if (level < 0) {
		level = 0;
	} else if (level > 100) {
		level = 100;
	}
	return level;
}

static void render_wave(int level)
{
	for (int i = 0; i < WAVE_BARS - 1; i++) {
		g_bar_hist[i] = g_bar_hist[i + 1];
	}
	g_bar_hist[WAVE_BARS - 1] = (uint8_t)level;

	clip_oled_clear(&g_oled);
	clip_oled_header(&g_oled, "MIC WAVE  1x>");
	for (int i = 0; i < WAVE_BARS; i++) {
		int x = 2 + i * 6;
		int lv = g_bar_hist[i];

		if (lv < 6) {
			lv = 6; /* quiet baseline dash */
		}
		clip_oled_vbar(&g_oled, x, 13, 4, 33, lv);
	}
	clip_oled_flush(&g_oled);
}

static void render_stereo(int lv_l, int lv_r)
{
	if (lv_l >= g_peak_l) {
		g_peak_l = lv_l;
	} else if (g_peak_l > 2) {
		g_peak_l -= 2;
	}
	if (lv_r >= g_peak_r) {
		g_peak_r = lv_r;
	} else if (g_peak_r > 2) {
		g_peak_r -= 2;
	}

	clip_oled_clear(&g_oled);
	clip_oled_header(&g_oled, "MIC L/R   1x>");

	/* Left channel bar */
	clip_oled_text(&g_oled, 0, 15, "L");
	int w_l = (lv_l * 74) / 100;
	int px_l = 10 + (g_peak_l * 74) / 100;

	clip_oled_fill_rect(&g_oled, 10, 15, w_l, 7, true);
	clip_oled_fill_rect(&g_oled, px_l, 14, 2, 9, true);

	/* Right channel bar */
	clip_oled_text(&g_oled, 0, 31, "R");
	int w_r = (lv_r * 74) / 100;
	int px_r = 10 + (g_peak_r * 74) / 100;

	clip_oled_fill_rect(&g_oled, 10, 31, w_r, 7, true);
	clip_oled_fill_rect(&g_oled, px_r, 30, 2, 9, true);

	clip_oled_flush(&g_oled);
}

int main(void)
{
	const struct device *btn = DEVICE_DT_GET(DT_ALIAS(sw0));
	struct pcm_stream_cfg stream = {
		.pcm_rate = SAMPLE_RATE_HZ,
		.pcm_width = SAMPLE_BITS,
		.block_size = BLOCK_SIZE,
		.mem_slab = &dmic_slab,
	};
	struct dmic_cfg cfg = {
		.io = {
			.min_pdm_clk_freq = 1280000,
			.max_pdm_clk_freq = 1280000,
			.min_pdm_clk_dc = 40,
			.max_pdm_clk_dc = 60,
		},
		.streams = &stream,
		.channel = {
			.req_num_streams = 1,
			.req_num_chan = CHANNELS,
		},
	};

	(void)clip_oled_init(&g_oled);
	if (device_is_ready(btn)) {
		(void)button_callback_register(btn, button_cb);
	}

	clip_console_wait_for_host(2500);

	LOG_INF("=== reSpeaker Clip: Dual PDM Mic VU Meter ===");
	LOG_INF("Click the button to toggle 14-Bar Wave / L-R Stereo VU.");

	if (!device_is_ready(dmic_dev)) {
		LOG_ERR("DMIC device not ready");
		return -ENODEV;
	}

	int rc = clip_mic_power(true);

	if (rc != 0) {
		LOG_ERR("Mic power on failed: %d", rc);
		return rc;
	}

	cfg.channel.req_chan_map_lo =
		dmic_build_channel_map(0, 0, PDM_CHAN_LEFT) |
		dmic_build_channel_map(1, 0, PDM_CHAN_RIGHT);

	rc = dmic_configure(dmic_dev, &cfg);
	if (rc != 0) {
		LOG_ERR("dmic_configure failed: %d", rc);
		return rc;
	}

	rc = dmic_trigger(dmic_dev, DMIC_TRIGGER_START);
	if (rc != 0) {
		LOG_ERR("dmic_trigger START failed: %d", rc);
		return rc;
	}

	/* Discard initial power-up transient frames (~200 ms). */
	for (int i = 0; i < 10; i++) {
		void *buf;
		uint32_t sz;

		if (dmic_read(dmic_dev, 0, &buf, &sz, 100) == 0) {
			k_mem_slab_free(&dmic_slab, buf);
		}
	}

	uint32_t frame = 0;

	while (1) {
		void *buf;
		uint32_t sz;

		rc = dmic_read(dmic_dev, 0, &buf, &sz, 200);
		if (rc != 0) {
			LOG_WRN("dmic_read: %d", rc);
			continue;
		}

		const int16_t *pcm = (const int16_t *)buf;
		int pairs = (int)(sz / (sizeof(int16_t) * CHANNELS));
		uint32_t sum_l = 0, sum_r = 0;

		for (int i = 0; i < pairs; i++) {
			int32_t l = pcm[i * 2];
			int32_t r = pcm[i * 2 + 1];

			sum_l += (uint32_t)(l < 0 ? -l : l);
			sum_r += (uint32_t)(r < 0 ? -r : r);
		}
		k_mem_slab_free(&dmic_slab, buf);

		int lv_l = amp_to_level(pairs > 0 ? sum_l / (uint32_t)pairs : 0U);
		int lv_r = amp_to_level(pairs > 0 ? sum_r / (uint32_t)pairs : 0U);
		int lv_avg = (lv_l + lv_r) / 2;

		/* Refresh OLED every 2 frames (~25 fps) for smooth animation. */
		if ((frame & 1U) == 0U) {
			if (atomic_get(&g_mode) == 0) {
				render_wave(lv_avg);
			} else {
				render_stereo(lv_l, lv_r);
			}
		}

		/* Print a compact ASCII meter to USB serial ~4 times per second. */
		if ((frame % 12U) == 0U) {
			char bar[21];
			int filled = (lv_avg * 20) / 100;

			for (int i = 0; i < 20; i++) {
				bar[i] = (i < filled) ? '#' : '.';
			}
			bar[20] = '\0';
			printk("L:%3d%% R:%3d%% [%s]\n", lv_l, lv_r, bar);
		}
		frame++;
	}
}
