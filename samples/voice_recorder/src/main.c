/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Standalone Opus Voice Recorder for reSpeaker Clip:
 *   - Single click (or press 'r' on USB serial) to start / stop recording
 *   - Captures 16 kHz stereo PDM mic, merges L+R to mono, encodes 20 ms Opus
 *     frames at 32 kbps, writes length-prefixed frames ([u16 LE len][payload])
 *     to /SD:/DEMO_REC/rec_NNN.opus
 *   - OLED shows live REC timer, audio level meter, and file size
 *   - Haptic feedback on start (1 buzz) and stop (2 buzzes)
 *   - Powers down mic LDO1 and SD LDO2 cleanly when idle
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/audio/dmic.h>
#include <zephyr/fs/fs.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/disk_access.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <ff.h>
#include <opus.h>
#include <stdio.h>
#include <string.h>

#include <clip_board.h>
#include <clip_oled.h>

LOG_MODULE_REGISTER(voice_recorder, LOG_LEVEL_INF);

#define SAMPLE_RATE_HZ  16000
#define FRAME_MS        20
#define FRAME_SAMPLES   ((SAMPLE_RATE_HZ * FRAME_MS) / 1000) /* 320 */
#define DMIC_CHANNELS   2
#define DMIC_BLOCK_SIZE (FRAME_SAMPLES * DMIC_CHANNELS * sizeof(int16_t))
#define DMIC_BLOCKS     16
#define OPUS_BITRATE    32000
#define OPUS_MAX_PACKET 256
#define WRITE_BUF_SIZE  4096
#define REC_DIR         "/SD:/DEMO_REC"

K_MEM_SLAB_DEFINE_STATIC(dmic_slab, DMIC_BLOCK_SIZE, DMIC_BLOCKS, 4);

static const struct device *const dmic_dev = DEVICE_DT_GET(DT_ALIAS(dmic0));
static struct clip_oled g_oled;
static FATFS g_fat;
static struct fs_mount_t g_mp = {
	.type = FS_FATFS,
	.fs_data = &g_fat,
	.mnt_point = "/SD:",
};

static atomic_t g_toggle_req = ATOMIC_INIT(0);
static int16_t g_mono_pcm[FRAME_SAMPLES];
static uint8_t g_opus_pkt[OPUS_MAX_PACKET];
static uint8_t g_write_buf[WRITE_BUF_SIZE];

static void button_cb(const struct device *dev, enum button_action action)
{
	ARG_UNUSED(dev);
	if (action == BUTTON_SINGLE_CLICK) {
		atomic_set(&g_toggle_req, 1);
	}
}

static void show_idle(const char *line1, const char *line2)
{
	clip_oled_clear(&g_oled);
	clip_oled_header(&g_oled, "RECORDER IDLE");
	clip_oled_row(&g_oled, 0, "%s", line1);
	clip_oled_row(&g_oled, 1, "%s", line2);
	clip_oled_row(&g_oled, 2, "Click to rec");
	clip_oled_flush(&g_oled);
}

static void show_recording(uint32_t sec, uint32_t kb, int level)
{
	clip_oled_clear(&g_oled);
	clip_oled_header(&g_oled, "REC  [click]");
	clip_oled_row(&g_oled, 0, "%02u:%02u   %u KB",
		      (unsigned int)(sec / 60U), (unsigned int)(sec % 60U),
		      (unsigned int)kb);
	clip_oled_fill_rect(&g_oled, 0, 29, CLIP_OLED_W, 9, false);
	int w = (level * CLIP_OLED_W) / 100;

	if (w < 2) {
		w = 2;
	}
	clip_oled_fill_rect(&g_oled, 0, 30, w, 7, true);
	clip_oled_flush(&g_oled);
}

static int find_next_filename(char *path, size_t len, unsigned int *out_num)
{
	struct fs_dirent ent;

	(void)fs_mkdir(REC_DIR);
	for (unsigned int idx = 1; idx <= 999; idx++) {
		snprintf(path, len, "%s/rec_%03u.opus", REC_DIR, idx);
		if (fs_stat(path, &ent) == -ENOENT) {
			*out_num = idx;
			return 0;
		}
	}
	return -ENOSPC;
}

static int sd_mount_open(struct fs_file_t *f, char *path, size_t path_len, unsigned int *num)
{
	clip_sd_power_up();
	int rc = fs_mount(&g_mp);

	if (rc != 0) {
		bool force = true;

		LOG_ERR("SD mount failed: %d", rc);
		(void)disk_access_ioctl("SD", DISK_IOCTL_CTRL_DEINIT, &force);
		clip_sd_power_down();
		return rc;
	}
	rc = find_next_filename(path, path_len, num);
	if (rc != 0) {
		goto fail_unmount;
	}
	fs_file_t_init(f);
	rc = fs_open(f, path, FS_O_CREATE | FS_O_WRITE);
	if (rc != 0) {
		LOG_ERR("fs_open %s failed: %d", path, rc);
		goto fail_unmount;
	}
	return 0;

fail_unmount: {
	bool force = true;

	(void)fs_unmount(&g_mp);
	(void)disk_access_ioctl("SD", DISK_IOCTL_CTRL_DEINIT, &force);
	clip_sd_power_down();
	return rc;
}
}

static void sd_close_unmount(struct fs_file_t *f)
{
	bool force = true;

	(void)fs_close(f);
	(void)fs_unmount(&g_mp);
	(void)disk_access_ioctl("SD", DISK_IOCTL_CTRL_DEINIT, &force);
	clip_sd_power_down();
}

static void run_recording(void)
{
	struct fs_file_t file;
	char path[48];
	unsigned int rec_num = 0;

	clip_haptic_pulse(45);
	show_idle("Starting...", "Mount SD + Mic");

	int rc = sd_mount_open(&file, path, sizeof(path), &rec_num);

	if (rc != 0) {
		show_idle("SD card error", "Check microSD");
		k_msleep(1500);
		return;
	}

	int err = 0;
	OpusEncoder *enc = opus_encoder_create(SAMPLE_RATE_HZ, 1, OPUS_APPLICATION_VOIP, &err);

	if (!enc || err != OPUS_OK) {
		LOG_ERR("opus_encoder_create failed: %d", err);
		sd_close_unmount(&file);
		show_idle("Opus init err", "");
		return;
	}
	opus_encoder_ctl(enc, OPUS_SET_BITRATE(OPUS_BITRATE));
	opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(2));

	struct pcm_stream_cfg stream = {
		.pcm_rate = SAMPLE_RATE_HZ,
		.pcm_width = 16,
		.block_size = DMIC_BLOCK_SIZE,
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
			.req_num_chan = DMIC_CHANNELS,
		},
	};
	cfg.channel.req_chan_map_lo =
		dmic_build_channel_map(0, 0, PDM_CHAN_LEFT) |
		dmic_build_channel_map(1, 0, PDM_CHAN_RIGHT);

	(void)clip_mic_power(true);
	rc = dmic_configure(dmic_dev, &cfg);
	if (rc == 0) {
		rc = dmic_trigger(dmic_dev, DMIC_TRIGGER_START);
	}
	if (rc != 0) {
		LOG_ERR("DMIC start failed: %d", rc);
		(void)clip_mic_power(false);
		opus_encoder_destroy(enc);
		sd_close_unmount(&file);
		show_idle("Mic start err", "");
		return;
	}

	/* Discard initial mic power-up transient frames. */
	for (int i = 0; i < 10; i++) {
		void *buf;
		uint32_t sz;

		if (dmic_read(dmic_dev, 0, &buf, &sz, 100) == 0) {
			k_mem_slab_free(&dmic_slab, buf);
		}
	}

	LOG_INF("Recording -> %s", path);
	size_t wpos = 0;
	uint32_t frames = 0;
	uint32_t total_bytes = 0;
	int64_t t0 = k_uptime_get();

	while (1) {
		if (atomic_cas(&g_toggle_req, 1, 0)) {
			break;
		}
		int key = clip_console_read_key();

		if (key == 's' || key == 'r' || key == ' ') {
			break;
		}

		void *buf;
		uint32_t sz;

		if (dmic_read(dmic_dev, 0, &buf, &sz, 200) != 0) {
			continue;
		}
		const int16_t *stereo = (const int16_t *)buf;
		uint32_t abs_sum = 0;

		for (int i = 0; i < FRAME_SAMPLES; i++) {
			int32_t m = ((int32_t)stereo[i * 2] + (int32_t)stereo[i * 2 + 1]) / 2;

			g_mono_pcm[i] = (int16_t)m;
			abs_sum += (uint32_t)(m < 0 ? -m : m);
		}
		k_mem_slab_free(&dmic_slab, buf);

		int pkt_len = opus_encode(enc, g_mono_pcm, FRAME_SAMPLES,
					  g_opus_pkt, sizeof(g_opus_pkt));
		if (pkt_len > 0) {
			size_t need = 2U + (size_t)pkt_len;

			if (wpos + need > sizeof(g_write_buf)) {
				(void)fs_write(&file, g_write_buf, wpos);
				wpos = 0;
			}
			sys_put_le16((uint16_t)pkt_len, &g_write_buf[wpos]);
			memcpy(&g_write_buf[wpos + 2], g_opus_pkt, (size_t)pkt_len);
			wpos += need;
			total_bytes += (uint32_t)need;
			frames++;
		}

		/* Refresh OLED every 100 ms (5 frames). */
		if ((frames % 5U) == 0U) {
			uint32_t avg = abs_sum / FRAME_SAMPLES;
			int level = (int)MIN(100U, avg / 40U);
			uint32_t sec = (uint32_t)((k_uptime_get() - t0) / 1000);

			show_recording(sec, total_bytes / 1024U, level);
		}
	}

	if (wpos > 0) {
		(void)fs_write(&file, g_write_buf, wpos);
	}
	(void)dmic_trigger(dmic_dev, DMIC_TRIGGER_STOP);
	(void)clip_mic_power(false);
	opus_encoder_destroy(enc);
	sd_close_unmount(&file);

	uint32_t sec = (uint32_t)((k_uptime_get() - t0) / 1000);

	LOG_INF("Saved %s (%u s, %u frames, %u bytes)",
		path, (unsigned int)sec, (unsigned int)frames, (unsigned int)total_bytes);

	clip_haptic_pulse(45);
	k_msleep(70);
	clip_haptic_pulse(45);

	char l1[20], l2[20];

	snprintf(l1, sizeof(l1), "Saved rec_%03u", rec_num);
	snprintf(l2, sizeof(l2), "%us  %u KB", (unsigned int)sec, (unsigned int)(total_bytes / 1024U));
	show_idle(l1, l2);
}

int main(void)
{
	const struct device *btn = DEVICE_DT_GET(DT_ALIAS(sw0));

	clip_haptic_init();
	(void)clip_oled_init(&g_oled);
	show_idle("Opus 32kbps", "16kHz mono");

	if (device_is_ready(btn)) {
		(void)button_callback_register(btn, button_cb);
	}

	clip_console_arm_rx();
	clip_console_wait_for_host(2500);

	LOG_INF("=== reSpeaker Clip: Standalone Opus Voice Recorder ===");
	LOG_INF("Single-click the button (or press 'r' on USB) to start/stop.");
	LOG_INF("Recordings are saved to %s/rec_NNN.opus.", REC_DIR);

	while (1) {
		if (atomic_cas(&g_toggle_req, 1, 0) || clip_console_read_key() == 'r') {
			run_recording();
		}
		k_msleep(20);
	}
}
