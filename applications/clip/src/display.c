/*
 * Copyright (c) 2025 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/pm/device.h>
#include <zephyr/logging/log.h>
#include <string.h>
#include <math.h>

#include "display.h"
#include "wifi.h"
#include "icons.h"
#include "audio.h"
#include "ble.h"
#include "clip.h"
#include "config.h"
#include "transfer.h"
#include "battery.h"
#include "storage.h"
#include "haptic.h"
#include "usb_cdc.h"

LOG_MODULE_REGISTER(display, LOG_LEVEL_WRN); /* flash budget: INF kept for battery/wifi/storage/button/audio/main */

/* =============================================================================
 * Display Configuration
 * ============================================================================= */

#define OLED_WIDTH   88
#define OLED_HEIGHT  48
#define OLED_BUF_SIZE (OLED_WIDTH * OLED_HEIGHT / 8)

#define UI_MIRROR_X  1
#define UI_MIRROR_Y  0

/* UI Thread Configuration */
#define DISPLAY_EVENT_QUEUE_SIZE  16
#define DISPLAY_ANIMATION_PERIOD  K_MSEC(50)
#define DISPLAY_STATUS_TIMEOUT_MS       CONFIG_CLIP_DISPLAY_STATUS_TIMEOUT_MS
#define DISPLAY_REC_WAVE_TIMEOUT_MS 10000
/* The USB icon on VBUS, then the status bar for its own DISPLAY_STATUS_TIMEOUT_MS. */
#define DISPLAY_USB_TIMEOUT_MS       3000
/* A paired phone or computer connecting wakes the screen for this long. What
 * it does next -- reading the status, listing, syncing -- leaves it off. */
#define DISPLAY_CONNECT_TIMEOUT_MS   3000
#define DISPLAY_PAIRING_GUIDE_TIMEOUT_MS CONFIG_CLIP_DISPLAY_PAIRING_TIMEOUT_MS
/* A prompt stays this long; half of it over a running recording. */
#define DISPLAY_ERROR_TIMEOUT_MS   5000
#define DISPLAY_ERROR_REC_TIMEOUT_MS 3000

/* Paused screen: the pause bars on the left, the elapsed time beside them.
 * 8x16 digits, so the longest time, 1:02:03, ends 4 px short of the right
 * edge. */
#define PAUSE_X              15
#define PAUSE_TIME_X         27
#define PAUSE_TIME_Y         16

/* =============================================================================
 * Recording Screen
 * ============================================================================= */

/* Fourteen rounded bars in fixed positions stretch and shrink with the
 * voice. Each follows the level at its own phase, so the row does not move
 * as one block; a quiet room leaves a row of dashes. The level is already
 * log-scaled (audio_get_energy_fine), so a voice next to the mic does not
 * sit on the ceiling either. */
#define WAVE_BAR_COUNT          14
#define WAVE_BAR_WIDTH          4
#define WAVE_BAR_GAP            2
#define WAVE_X0                 ((OLED_WIDTH - (WAVE_BAR_COUNT * WAVE_BAR_WIDTH + \
                                                (WAVE_BAR_COUNT - 1) * WAVE_BAR_GAP)) / 2)
#define WAVE_Y_MID              24
#define WAVE_MIN_HEIGHT         2                       /* silence: a dash */
#define WAVE_LO_STRETCH         6                       /* px at full level, quietest phase */
#define WAVE_HI_STRETCH         37                      /* px at full level, loudest phase */
#define WAVE_RELEASE_PER_TICK   5                       /* of 100, per 50 ms tick */

/* Dot Circle Animation */
#define DOT_CIRCLE_STABLE_RADIUS  4
#define DOT_CIRCLE_MAX_RADIUS     8
#define DOT_CIRCLE_ANIM_FRAMES    8

/* Mark Animation */
#define MARK_ANIM_FRAMES          10
#define MARK_WHITE_CIRCLE_MAX_RADIUS   6
#define MARK_WHITE_CIRCLE_STABLE_RADIUS 4
#define MARK_BLACK_CIRCLE_MAX_RADIUS   4
#define MARK_BLACK_CIRCLE_STABLE_RADIUS 3
#define MARK_LINE_THICKNESS           2
#define MARK_LINE_STABLE_LENGTH       12
#define MARK_LINE_MAX_LENGTH          14
#define MARK_LINE_OFFSET_FROM_WHITE   2

/* =============================================================================
 * Module State
 * ============================================================================= */

/* Display device */
static const struct device *display_dev = NULL;


/* Display buffer */
static uint8_t display_buffer[OLED_BUF_SIZE];

/* Current UI state */
static enum ui_state g_ui_state = UI_STATE_OFF;

enum ui_state display_get_state(void)
{
	return g_ui_state;
}

/* Recording screen: one height and one phase per bar */
static uint8_t g_wave_height[WAVE_BAR_COUNT];
static uint8_t g_wave_phase[WAVE_BAR_COUNT];
static uint8_t g_wave_level;

/* Display status */
static struct display_status g_status = {
	.battery_percent = 100,
	.battery_charging = false,
	.ble_connected = false,
	.wifi_running = false,
	.free_space_mb = 0,
	.transferring = false,
};

static bool g_recording = false;
static bool g_has_untransferred = false;

/* REC_DOT animation tracking */
static bool g_dot_animation_played = false;
static int64_t g_rec_wave_start_ms = 0;
static int64_t g_status_bar_start_ms = 0;

/* True while the status bar is up only because a peer connected: it goes off
 * after DISPLAY_CONNECT_TIMEOUT_MS, on the charger too, where a status bar
 * started any other way stays. */
static bool g_brief_show = false;

/* OTA progress (0-100) */
static uint8_t g_ota_percent = 0;
static bool g_ota_active = false;

/* Prompt on the OLED: an exclamation mark above two lines of at most
 * PROMPT_LEN characters each (13 centred leave 5 px on either side). */
#define PROMPT_LEN 13
static char g_prompt_l1[PROMPT_LEN + 1];
static char g_prompt_l2[PROMPT_LEN + 1];
#define TEXT_MAX 64
#define SCROLL_STEP_MS 40

BUILD_ASSERT(DISPLAY_PAGE_BYTES == OLED_WIDTH);
BUILD_ASSERT(DISPLAY_PAGE_COUNT * DISPLAY_PAGE_BYTES == OLED_BUF_SIZE);
static bool bitmap_drawn;
static uint8_t pending_pixels[OLED_BUF_SIZE], active_pixels[OLED_BUF_SIZE];

struct text_lines {
	bool priority;
	bool bitmap;
	bool scroll;
	uint8_t seconds;
	char line[2][TEXT_MAX + 1];
};

static struct text_lines pending_text, active_text;
static atomic_t text_pending;
static int64_t text_until;
static int64_t saved_status_until;
static bool saved_brief, status_requested;

static bool g_error_active = false;

/* =============================================================================
 * Forward Declarations
 * ============================================================================= */

static void display_thread_fn(void *p1, void *p2, void *p3);
static void display_anim_work_handler(struct k_work *work);
static void display_timeout_work_handler(struct k_work *work);
static void set_ui_state(enum ui_state new_state);
static void render_current_state(void);
static void draw_char_6x12(uint8_t *buf, char c, int x, int y);
static int draw_string_6x12(uint8_t *buf, const char *str, int x, int y);
static void draw_string_8x16(uint8_t *buf, const char *str, int x, int y);

/* Event queue */
K_MSGQ_DEFINE(display_event_queue, sizeof(enum ui_event),
		     DISPLAY_EVENT_QUEUE_SIZE, 4);

/* UI thread */
K_THREAD_DEFINE(display_thread, 2048,
		display_thread_fn, NULL, NULL, NULL,
		6, 0, 0);

/* Work for animation timer */
static struct k_work_delayable display_anim_work;

/* Work for timeout */
static struct k_work_delayable display_timeout_work;

/* =============================================================================
 * Pixel Operations
 * ============================================================================= */

static inline void map_xy(int *x, int *y)
{
	if (UI_MIRROR_X) {
		*x = (OLED_WIDTH - 1) - *x;
	}
	if (UI_MIRROR_Y) {
		*y = (OLED_HEIGHT - 1) - *y;
	}
}

static inline void set_pixel_direct(uint8_t *buf, int x, int y)
{
	if (x < 0 || x >= OLED_WIDTH || y < 0 || y >= OLED_HEIGHT)
		return;
	buf[(y / 8) * OLED_WIDTH + x] |= (1 << (y % 8));
}

static inline void clear_pixel_direct(uint8_t *buf, int x, int y)
{
	if (x < 0 || x >= OLED_WIDTH || y < 0 || y >= OLED_HEIGHT)
		return;
	buf[(y / 8) * OLED_WIDTH + x] &= ~(1 << (y % 8));
}

static void clear_screen(uint8_t *buf)
{
	memset(buf, 0, OLED_BUF_SIZE);
}

/* =============================================================================
 * Recording Animation - Wave with Audio Energy
 * ============================================================================= */

/* sin(2*pi*k/64) * 127 for k = 0..63, and how far each bar's phase moves
 * per tick: the bars with different speeds never move in lockstep. */
static const int8_t wave_sine[64] = {
	0, 12, 25, 37, 49, 60, 71, 81, 90, 98, 106, 112, 117,
	122, 125, 126, 127, 126, 125, 122, 117, 112, 106, 98, 90, 81,
	71, 60, 49, 37, 25, 12, 0, -12, -25, -37, -49, -60, -71,
	-81, -90, -98, -106, -112, -117, -122, -125, -126, -127, -126, -125, -122,
	-117, -112, -106, -98, -90, -81, -71, -60, -49, -37, -25, -12,
};

static const uint8_t wave_speed[WAVE_BAR_COUNT] = {
	3, 4, 3, 5, 4, 3, 4, 5, 3, 4, 5, 3, 4, 4,
};

static void wave_reset(void)
{
	for (int i = 0; i < WAVE_BAR_COUNT; i++) {
		g_wave_height[i] = WAVE_MIN_HEIGHT;
		g_wave_phase[i] = (uint8_t)(i * 23);
	}
	g_wave_level = 0;
}

static void wave_step(void)
{
	int level = audio_get_energy_fine();    /* 0..100, linear in dB */

	if (level < 0) {
		level = 0;
	} else if (level > 100) {
		level = 100;
	}

	/* Fast attack, slow release: a syllable stays visible while it decays. */
	if (level >= g_wave_level) {
		g_wave_level = (uint8_t)level;
	} else if (g_wave_level > WAVE_RELEASE_PER_TICK) {
		g_wave_level -= WAVE_RELEASE_PER_TICK;
	} else {
		g_wave_level = 0;
	}

	for (int i = 0; i < WAVE_BAR_COUNT; i++) {
		int mod = (wave_sine[g_wave_phase[i] & 63] + 127) / 2;    /* 0..127 */
		int target = WAVE_MIN_HEIGHT +
			(g_wave_level * (WAVE_LO_STRETCH + WAVE_HI_STRETCH * mod / 127)) / 100;
		int height = g_wave_height[i];

		g_wave_phase[i] += wave_speed[i];

		/* Each bar eases towards its target and always gets there: an
		 * integer step of 0 would leave it a few pixels short. */
		if (target > height) {
			int step = (target - height) * 3 / 5;
			height += step ? step : 1;
		} else if (target < height) {
			int step = (height - target) / 4;
			height -= step ? step : 1;
		}
		g_wave_height[i] = (uint8_t)height;
	}
}

static void render_recording_wave(uint8_t *buf)
{
	clear_screen(buf);

	for (int i = 0; i < WAVE_BAR_COUNT; i++) {
		int height = g_wave_height[i];
		int top = WAVE_Y_MID - height / 2;
		int x = WAVE_X0 + i * (WAVE_BAR_WIDTH + WAVE_BAR_GAP);

		for (int y = top; y < top + height; y++) {
			/* The end rows are 2 px narrower: a rounded bar. */
			int inset = (height >= 5 && (y == top || y == top + height - 1)) ? 1 : 0;

			for (int dx = inset; dx < WAVE_BAR_WIDTH - inset; dx++) {
				set_pixel_direct(buf, x + dx, y);
			}
		}
	}
}

/* =============================================================================
 * Dot Circle Animation
 * ============================================================================= */

static void draw_circle_mark(uint8_t *buf, int radius, float scale)
{
	const int x_mid = OLED_WIDTH / 2;
	const int y_mid = OLED_HEIGHT / 2;

	int scaled_radius = (int)(radius * scale);
	if (scaled_radius < 1) scaled_radius = 1;

	for (int dy = -scaled_radius; dy <= scaled_radius; dy++) {
		for (int dx = -scaled_radius; dx <= scaled_radius; dx++) {
			int x = x_mid + dx;
			int y = y_mid + dy;

			if (x < 0 || x >= OLED_WIDTH || y < 0 || y >= OLED_HEIGHT) {
				continue;
			}

			int dist_sq = dx * dx + dy * dy;
			int radius_sq = scaled_radius * scaled_radius;

			if (dist_sq <= radius_sq) {
				set_pixel_direct(buf, x, y);
			}
		}
	}
}

static void render_dot_circle(uint8_t *buf, int frame)
{
	clear_screen(buf);

	/* Calculate current radius: stable → max → stable */
	const int total_frames = DOT_CIRCLE_ANIM_FRAMES;
	float phase = (float)frame / (float)total_frames;
	float sine_val = (1.0f - (float)cosf(phase * 6.28318f)) / 2.0f;

	int current_radius = DOT_CIRCLE_STABLE_RADIUS +
		(int)((DOT_CIRCLE_MAX_RADIUS - DOT_CIRCLE_STABLE_RADIUS) * sine_val);

	draw_circle_mark(buf, current_radius, 1.0f);
}

/* Paused: the pause bars beside the elapsed time, both standing still (the
 * audio thread counts encoded frames, and encodes none while paused). The
 * screen is drawn once and then left alone, as the recording screen is: one
 * lit dot for the whole recording is what the battery can afford. */
static void render_paused(uint8_t *buf)
{
	char text[10];
	uint32_t secs = audio_recording_elapsed_sec();

	clear_screen(buf);
	for (int y = 17; y < 31; y++) {
		for (int x = PAUSE_X - 4; x <= PAUSE_X - 2; x++) {
			set_pixel_direct(buf, x, y);
		}
		for (int x = PAUSE_X + 2; x <= PAUSE_X + 4; x++) {
			set_pixel_direct(buf, x, y);
		}
	}
	if (secs >= 3600U) {
		snprintk(text, sizeof(text), "%u:%02u:%02u", (unsigned int)(secs / 3600U),
			 (unsigned int)((secs % 3600U) / 60U), (unsigned int)(secs % 60U));
	} else {
		snprintk(text, sizeof(text), "%02u:%02u",
			 (unsigned int)(secs / 60U), (unsigned int)(secs % 60U));
	}
	draw_string_8x16(buf, text, PAUSE_TIME_X, PAUSE_TIME_Y);
}

/* The two lines of the next prompt, each cut to PROMPT_LEN characters. */
static void set_prompt(const char *headline, const char *reason)
{
	if (!headline || !reason) {
		return;
	}
	strncpy(g_prompt_l1, headline, PROMPT_LEN);
	strncpy(g_prompt_l2, reason, PROMPT_LEN);
	g_prompt_l1[PROMPT_LEN] = '\0';
	g_prompt_l2[PROMPT_LEN] = '\0';
}

/* A prompt: the exclamation mark where it always was, centred above the
 * text, and under it two lines — the outcome and the reason. (A mark drawn
 * beside the lines was tried and looked wrong on the panel.) */
static void render_prompt(uint8_t *buf)
{
	clear_screen(buf);
	draw_string_6x12(buf, "!", 40, 3);
	draw_string_6x12(buf, g_prompt_l1, (OLED_WIDTH - (int)strlen(g_prompt_l1) * 6 + 1) / 2, 16);
	draw_string_6x12(buf, g_prompt_l2, (OLED_WIDTH - (int)strlen(g_prompt_l2) * 6 + 1) / 2, 30);
}

/* =============================================================================
 * Mark Animation
 * ============================================================================= */

static void draw_black_circle(uint8_t *buf, int radius, float scale)
{
	const int x_mid = OLED_WIDTH / 2;
	const int y_mid = OLED_HEIGHT / 2;

	int scaled_radius = (int)(radius * scale);
	if (scaled_radius < 0) scaled_radius = 0;

	for (int dy = -scaled_radius; dy <= scaled_radius; dy++) {
		for (int dx = -scaled_radius; dx <= scaled_radius; dx++) {
			int x = x_mid + dx;
			int y = y_mid + dy;

			if (x < 0 || x >= OLED_WIDTH || y < 0 || y >= OLED_HEIGHT) {
				continue;
			}

			int dist_sq = dx * dx + dy * dy;
			int radius_sq = scaled_radius * scaled_radius;

			if (dist_sq <= radius_sq) {
				clear_pixel_direct(buf, x, y);
			}
		}
	}
}

static void draw_vertical_lines(uint8_t *buf, int white_circle_radius,
				int line_length, int thickness, int offset_pixels)
{
	const int x_mid = OLED_WIDTH / 2;
	const int y_mid = OLED_HEIGHT / 2;

	int top_start_y = y_mid - white_circle_radius - offset_pixels;
	int bottom_start_y = y_mid + white_circle_radius + offset_pixels;

	for (int i = 0; i < line_length; i++) {
		for (int t = 0; t < thickness; t++) {
			int x = x_mid - (thickness / 2) + t;
			int y = top_start_y - i;
			if (x >= 0 && x < OLED_WIDTH && y >= 0 && y < OLED_HEIGHT) {
				set_pixel_direct(buf, x, y);
			}
		}
	}

	for (int i = 0; i < line_length; i++) {
		for (int t = 0; t < thickness; t++) {
			int x = x_mid - (thickness / 2) + t;
			int y = bottom_start_y + i;
			if (x >= 0 && x < OLED_WIDTH && y >= 0 && y < OLED_HEIGHT) {
				set_pixel_direct(buf, x, y);
			}
		}
	}
}

static float get_animation_progress(int frame, int total_frames)
{
	float phase = (float)frame / (float)total_frames;
	float sine_val = (1.0f - (float)cosf(phase * 6.28318f)) / 2.0f;
	return sine_val;
}

static void render_mark_animation(uint8_t *buf, int frame)
{
	clear_screen(buf);

	float anim_value = get_animation_progress(frame, MARK_ANIM_FRAMES);

	int white_radius = MARK_WHITE_CIRCLE_STABLE_RADIUS +
		(int)((MARK_WHITE_CIRCLE_MAX_RADIUS - MARK_WHITE_CIRCLE_STABLE_RADIUS) * anim_value);
	draw_circle_mark(buf, white_radius, 1.0f);

	int black_radius;
	if (anim_value <= 0.5f) {
		black_radius = (int)(MARK_BLACK_CIRCLE_MAX_RADIUS * (anim_value * 2.0f));
	} else {
		float contract = 1.0f - ((anim_value - 0.5f) * 2.0f);
		black_radius = MARK_BLACK_CIRCLE_STABLE_RADIUS +
			(int)((MARK_BLACK_CIRCLE_MAX_RADIUS - MARK_BLACK_CIRCLE_STABLE_RADIUS) * contract);
	}
	draw_black_circle(buf, black_radius, 1.0f);

	int line_length = MARK_LINE_STABLE_LENGTH +
		(int)((MARK_LINE_MAX_LENGTH - MARK_LINE_STABLE_LENGTH) * anim_value);
	draw_vertical_lines(buf, white_radius, line_length, MARK_LINE_THICKNESS,
			    MARK_LINE_OFFSET_FROM_WHITE);
}

/* Mark animation frame counter */
static int g_mark_frame = 0;

/* =============================================================================
 * Display Flush
 * ============================================================================= */

static void flush_display(void)
{
	if (!display_dev) {
		return;
	}

	struct display_buffer_descriptor desc = {
		.buf_size = OLED_BUF_SIZE,
		.width = OLED_WIDTH,
		.height = OLED_HEIGHT,
		.pitch = OLED_WIDTH,
	};

	display_write(display_dev, 0, 0, &desc, display_buffer);
}

/* =============================================================================
 * Status Bar Rendering
 * ============================================================================= */

/* 8x16 font for battery percentage (0-9) */
static const uint8_t digit_8x16[10][16] = {
	{0x00,0x00,0x7C,0xC6,0xCE,0xDE,0xD6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 0 */
	{0x00,0x00,0x18,0x38,0x78,0x18,0x18,0x18,0x18,0x18,0x18,0x7E,0x00,0x00,0x00,0x00}, /* 1 */
	{0x00,0x00,0x7C,0xC6,0x06,0x0C,0x18,0x30,0x60,0xC0,0xC6,0xFE,0x00,0x00,0x00,0x00}, /* 2 */
	{0x00,0x00,0x7C,0xC6,0x06,0x06,0x3C,0x06,0x06,0x06,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 3 */
	{0x00,0x00,0x0C,0x1C,0x3C,0x6C,0xCC,0xFE,0x0C,0x0C,0x0C,0x0C,0x00,0x00,0x00,0x00}, /* 4 */
	{0x00,0x00,0xFE,0xC0,0xC0,0xC0,0xFC,0x06,0x06,0x06,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 5 */
	{0x00,0x00,0x38,0x60,0xC0,0xC0,0xFC,0xC6,0xC6,0xC6,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 6 */
	{0x00,0x00,0xFE,0xC6,0xC6,0x0C,0x18,0x30,0x30,0x30,0x30,0x30,0x00,0x00,0x00,0x00}, /* 7 */
	{0x00,0x00,0x7C,0xC6,0xC6,0xC6,0x7C,0xC6,0xC6,0xC6,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 8 */
	{0x00,0x00,0x7C,0xC6,0xC6,0xC6,0x7E,0x06,0x06,0x06,0x0C,0x78,0x00,0x00,0x00,0x00}, /* 9 */
};

/* 8x16 percent sign */
static const uint8_t percent_8x16[16] = {
	0x00,0x00,0x00,0x00,0x63,0x66,0x66,0x0C,0x18,0x30,0x66,0xC3,0x00,0x00,0x00,0x00
};

static void draw_digit(uint8_t *buf, char c, int x, int y)
{
	if (c >= '0' && c <= '9') {
		int digit = c - '0';
		const uint8_t *bitmap = digit_8x16[digit];
		for (int row = 0; row < 16; row++) {
			uint8_t row_data = bitmap[row];
			for (int col = 0; col < 8; col++) {
				if (row_data & (0x80 >> col)) {
					set_pixel_direct(buf, x + col, y + row);
				}
			}
		}
	}
}

static void draw_percent(uint8_t *buf, int x, int y)
{
	for (int row = 0; row < 16; row++) {
		uint8_t row_data = percent_8x16[row];
		for (int col = 0; col < 8; col++) {
			if (row_data & (1 << (7 - col))) {
				set_pixel_direct(buf, x + col, y + row);
			}
		}
	}
}

/**
 * @brief Draw battery icon based on charging status and level
 */
static void draw_battery_by_level(uint8_t *buf, int x, int y, uint8_t percent, bool charging)
{
	if (charging) {
		const uint8_t *bmp = icon_get_bitmap(ICON_BATTERY_CHARGING, NULL, NULL);
		if (bmp) {
			icon_draw_bitmap(buf, x, y, bmp, ICON_WIDTH, ICON_HEIGHT);
		}
		return;
	}

	/* Draw empty battery outline */
	const uint8_t *outline = icon_get_bitmap(ICON_BATTERY_LOW, NULL, NULL);
	if (outline) {
		icon_draw_bitmap(buf, x, y, outline, ICON_WIDTH, ICON_HEIGHT);
	}

	/* Fill bar: 1px gap from walls → cols 9–14 (6 px) × rows 7–18 (12 rows) */
	int fill_rows = ((int)percent * 12 + 50) / 100;
	if (fill_rows > 12) fill_rows = 12;
	if (percent > 0 && fill_rows == 0) fill_rows = 1;

	for (int row = 18; row >= (19 - fill_rows); row--) {
		for (int col = 9; col <= 14; col++) {
			set_pixel_direct(buf, x + col, y + row);
		}
	}
}

/* Full-screen 88x48 low battery icon (Vertical MSB First, 88 cols x 6 bytes/col) */
#define LOWBAT_WIDTH  88
#define LOWBAT_HEIGHT 48
#define LOWBAT_BYTES_PER_COL 6
#define LOWBAT_SIZE   528

static const uint8_t icon_low_battery_full[LOWBAT_SIZE] = {
	0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00,
	0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00,
	0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00,
	0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00,
	0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00,
	0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00,
	0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00,
	0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x07, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x07, 0xE0, 0x00, 0x00,
	0x00, 0x00, 0x07, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x07, 0xE0, 0x00, 0x00,
	0x00, 0x00, 0x07, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x07, 0xE0, 0x00, 0x00,
	0x00, 0x00, 0x07, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x07, 0xE0, 0x00, 0x00,
	0x00, 0x00, 0x07, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x07, 0xE0, 0x00, 0x00,
	0x00, 0x00, 0x07, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x03, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x03, 0xC0, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0, 0x00, 0x00,
	0x00, 0x00, 0x03, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xC0, 0x00, 0x00,
	0x00, 0x00, 0x3F, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x80, 0x00,
	0x00, 0x03, 0xFF, 0xFE, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0xF8, 0x00, 0x00,
	0x00, 0x00, 0x03, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x03, 0xC0, 0x00, 0x00,
	0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static void draw_low_battery_fullscreen(uint8_t *buf)
{
	/* Vertical MSB First format: 88 cols × 6 bytes/col
	 * Data is organized by columns (vertical)
	 * Each column has 6 bytes for 48 rows (6 × 8 = 48)
	 * Within each byte: bit 7 (MSB) = first row of that byte group
	 *                   bit 6 = second row, ..., bit 0 (LSB) = eighth row
	 */
	for (int col = 0; col < LOWBAT_WIDTH; col++) {
		for (int byte_in_col = 0; byte_in_col < LOWBAT_BYTES_PER_COL; byte_in_col++) {
			uint8_t src_byte_idx = col * LOWBAT_BYTES_PER_COL + byte_in_col;
			if (src_byte_idx >= LOWBAT_SIZE) break;

			uint8_t src_byte = icon_low_battery_full[src_byte_idx];

			/* Process each bit in this byte (8 rows), MSB first */
			for (int bit = 0; bit < 8; bit++) {
				int row = byte_in_col * 8 + bit;
				if (row >= LOWBAT_HEIGHT) break;

				/* MSB first: bit 7 is first row in this byte group */
				if (src_byte & (1 << (7 - bit))) {
					set_pixel_direct(buf, col, row);
				}
			}
		}
	}
}

/* The status bar keeps one margin on both ends of the 88 px panel. The
 * battery's outline starts STATUS_MARGIN px from the left edge (its 24 px
 * cell has five blank columns first) and the status icon ends the same
 * distance from the right edge. The percentage sits 4 px behind the battery;
 * the widest case, "100%" next to the 24 px Wi-Fi icon, still leaves 2 px
 * between the two. */
#define STATUS_MARGIN 5

/* Where a status icon is drawn so that its lit pixels end STATUS_MARGIN px
 * before the right edge. The bitmaps are 24 px cells whose art does not sit
 * the same way in each: the last column with a lit pixel is 23 for the STA
 * Wi-Fi fan, 22 for the AP hotspot and the "not synced" icon, 21 for the
 * Wi-Fi/UDP and the arrow icon, 18 for the cable. */
static int status_icon_x(icon_id_t id)
{
	switch (id) {
	case ICON_WIFI_CONNECTED:
		return OLED_WIDTH - STATUS_MARGIN - 1 - 23;
	case ICON_WIFI_AP:
	case ICON_DISCONNECT_NOT_TRANSFORM:
		return OLED_WIDTH - STATUS_MARGIN - 1 - 22;
	case ICON_WIFI_UDP:
	case ICON_ARROW:
		return OLED_WIDTH - STATUS_MARGIN - 1 - 21;
	default:            /* ICON_WIRED_TRANSFER */
		return OLED_WIDTH - STATUS_MARGIN - 1 - 18;
	}
}

static void render_status_bar(uint8_t *buf)
{
	clear_screen(buf);

	/* Battery icon vertically centered */
	draw_battery_by_level(buf, STATUS_MARGIN - 5, 12, g_status.battery_percent,
			      g_status.battery_charging);

	/* Battery percentage text (8x16 font, vertically centered with icon) */
	char pct_str[8];
	snprintk(pct_str, sizeof(pct_str), "%u", g_status.battery_percent);
	int digit_x = STATUS_MARGIN + 18;
	int digit_y = 18;
	for (const char *p = pct_str; *p && digit_x < OLED_WIDTH - 8; p++) {
		draw_digit(buf, *p, digit_x, digit_y);
		digit_x += 8;
	}

	/* Percent symbol */
	draw_percent(buf, digit_x + 2, digit_y);

	/* Status icon at the right end.
	 * Query live USB-drive and Wi-Fi state so the mode icon updates
	 * immediately (not once per 60 s battery poll) and outranks idle BLE /
	 * unsynced indicators: the USB drive and Wi-Fi are the active modes that
	 * block SD recording, each with its own icon (cable / STA fan / AP
	 * rings). Plain charging is the lightning bolt on the battery at the
	 * left end and takes no icon here. */
	bool usb_mode = usb_cdc_is_enabled();
	bool wifi_up = wifi_ap_is_running();
	bool wifi_sta = wifi_is_sta_mode();
	icon_id_t icon_id;

	LOG_DBG("icon: usb=%d wf=%d sta=%d xf=%d ble=%d chg=%d utx=%d",
		usb_mode, wifi_up, wifi_sta, g_status.transferring,
		g_status.ble_connected, g_status.battery_charging,
		g_has_untransferred);
	if (usb_mode) {
		icon_id = ICON_WIRED_TRANSFER;
	} else if (wifi_up) {
		icon_id = wifi_sta ? ICON_WIFI_CONNECTED : ICON_WIFI_AP;
	} else if (g_status.transferring) {
		icon_id = ICON_ARROW;
	} else if (g_has_untransferred) {
		icon_id = ICON_DISCONNECT_NOT_TRANSFORM;
	} else if (g_status.ble_connected) {
		icon_id = ICON_ARROW;
	} else {
		return;
	}

	const uint8_t *bitmap = icon_get_bitmap(icon_id, NULL, NULL);
	if (bitmap) {
		icon_draw_bitmap(buf, status_icon_x(icon_id), 12,
				 bitmap, ICON_WIDTH, ICON_HEIGHT);
	}
}

/* =============================================================================
 * Power Off Screen
 * ============================================================================= */

static void render_power_off(uint8_t *buf)
{
	clear_screen(buf);

	/* Power icon on the left */
	const uint8_t *power_icon = icon_get_bitmap(ICON_POWER, NULL, NULL);
	if (power_icon) {
		icon_draw_bitmap(buf, 4, 12, power_icon, ICON_WIDTH, ICON_HEIGHT);
	}

	/* "Power Off" text on the right */
	int text_x = 30;
	int text_y = (OLED_HEIGHT - 12) / 2;
	draw_string_6x12(buf, "Power Off", text_x, text_y);
}

/* =============================================================================
 * 6x12 ASCII Font Library (full printable ASCII 32-126)
 * ============================================================================= */

/**
 * @brief 6x12 ASCII Font - Row-Major Format
 * Characters: ASCII 32-126 (95 printable characters)
 */
static const uint8_t font_6x12[95][12] = {
	/* 0x20 (32) Space */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
	/* 0x21 (33) ! */
	{0x00, 0x00, 0x00, 0x38, 0x38, 0x38, 0x38, 0x00, 0x00, 0x38, 0x00, 0x00},
	/* 0x22 (34) " */
	{0x00, 0x00, 0x50, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
	/* 0x23 (35) # */
	{0x00, 0x00, 0x00, 0x28, 0x7C, 0x38, 0x7C, 0x28, 0x00, 0x00, 0x00, 0x00},
	/* 0x24 (36) $ */
	{0x00, 0x00, 0x10, 0x38, 0x54, 0x50, 0x38, 0x14, 0x54, 0x38, 0x10, 0x00},
	/* 0x25 (37) % */
	{0x00, 0x00, 0x44, 0x44, 0x08, 0x10, 0x20, 0x10, 0x08, 0x44, 0x44, 0x00},
	/* 0x26 (38) & */
	{0x00, 0x00, 0x30, 0x48, 0x30, 0x50, 0x6C, 0x54, 0x48, 0x48, 0x34, 0x00},
	/* 0x27 (39) ' */
	{0x00, 0x00, 0x30, 0x30, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
	/* 0x28 (40) ( */
	{0x00, 0x00, 0x08, 0x10, 0x20, 0x20, 0x20, 0x20, 0x20, 0x10, 0x08, 0x00},
	/* 0x29 (41) ) */
	{0x00, 0x00, 0x20, 0x10, 0x08, 0x08, 0x08, 0x08, 0x08, 0x10, 0x20, 0x00},
	/* 0x2A (42) * */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x68, 0x38, 0x7C, 0x38, 0x68, 0x00, 0x00},
	/* 0x2B (43) + */
	{0x00, 0x00, 0x00, 0x00, 0x10, 0x10, 0x7C, 0x10, 0x10, 0x00, 0x00, 0x00},
	/* 0x2C (44) , */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x30, 0x00},
	/* 0x2D (45) - */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7C, 0x00, 0x00, 0x00, 0x00, 0x00},
	/* 0x2E (46) . */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00},
	/* 0x2F (47) / */
	{0x00, 0x00, 0x04, 0x04, 0x08, 0x08, 0x10, 0x10, 0x20, 0x20, 0x00, 0x00},
	/* 0x30 (48) 0 */
	{0x00, 0x00, 0x38, 0x44, 0x4C, 0x54, 0x64, 0x44, 0x44, 0x38, 0x00, 0x00},
	/* 0x31 (49) 1 */
	{0x00, 0x00, 0x08, 0x18, 0x08, 0x08, 0x08, 0x08, 0x08, 0x1C, 0x00, 0x00},
	/* 0x32 (50) 2 */
	{0x00, 0x00, 0x38, 0x44, 0x04, 0x08, 0x10, 0x20, 0x40, 0x7C, 0x00, 0x00},
	/* 0x33 (51) 3 */
	{0x00, 0x00, 0x38, 0x44, 0x04, 0x18, 0x04, 0x04, 0x44, 0x38, 0x00, 0x00},
	/* 0x34 (52) 4 */
	{0x00, 0x00, 0x08, 0x18, 0x28, 0x48, 0x7C, 0x08, 0x08, 0x08, 0x00, 0x00},
	/* 0x35 (53) 5 */
	{0x00, 0x00, 0x7C, 0x40, 0x40, 0x78, 0x04, 0x04, 0x44, 0x38, 0x00, 0x00},
	/* 0x36 (54) 6 */
	{0x00, 0x00, 0x18, 0x20, 0x40, 0x78, 0x44, 0x44, 0x44, 0x38, 0x00, 0x00},
	/* 0x37 (55) 7 */
	{0x00, 0x00, 0x7C, 0x44, 0x04, 0x08, 0x10, 0x10, 0x10, 0x10, 0x00, 0x00},
	/* 0x38 (56) 8 */
	{0x00, 0x00, 0x38, 0x44, 0x44, 0x38, 0x44, 0x44, 0x44, 0x38, 0x00, 0x00},
	/* 0x39 (57) 9 */
	{0x00, 0x00, 0x38, 0x44, 0x44, 0x3C, 0x04, 0x04, 0x08, 0x70, 0x00, 0x00},
	/* 0x3A (58) : */
	{0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00},
	/* 0x3B (59) ; */
	{0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x18, 0x18, 0x30, 0x00},
	/* 0x3C (60) < */
	{0x00, 0x00, 0x04, 0x08, 0x10, 0x20, 0x10, 0x08, 0x04, 0x00, 0x00, 0x00},
	/* 0x3D (61) = */
	{0x00, 0x00, 0x00, 0x00, 0x7C, 0x00, 0x00, 0x7C, 0x00, 0x00, 0x00, 0x00},
	/* 0x3E (62) > */
	{0x00, 0x00, 0x20, 0x10, 0x08, 0x04, 0x08, 0x10, 0x20, 0x00, 0x00, 0x00},
	/* 0x3F (63) ? */
	{0x00, 0x00, 0x38, 0x44, 0x04, 0x08, 0x10, 0x10, 0x00, 0x10, 0x10, 0x00},
	/* 0x40 (64) @ */
	{0x00, 0x00, 0x38, 0x44, 0x5C, 0x54, 0x5C, 0x40, 0x40, 0x38, 0x00, 0x00},
	/* 0x41 (65) A */
	{0x00, 0x00, 0x08, 0x1C, 0x24, 0x44, 0x7C, 0x44, 0x44, 0x44, 0x00, 0x00},
	/* 0x42 (66) B */
	{0x00, 0x00, 0x78, 0x44, 0x44, 0x78, 0x44, 0x44, 0x44, 0x78, 0x00, 0x00},
	/* 0x43 (67) C */
	{0x00, 0x00, 0x38, 0x44, 0x40, 0x40, 0x40, 0x40, 0x44, 0x38, 0x00, 0x00},
	/* 0x44 (68) D */
	{0x00, 0x00, 0x70, 0x48, 0x44, 0x44, 0x44, 0x44, 0x48, 0x70, 0x00, 0x00},
	/* 0x45 (69) E */
	{0x00, 0x00, 0x7C, 0x40, 0x40, 0x78, 0x40, 0x40, 0x40, 0x7C, 0x00, 0x00},
	/* 0x46 (70) F */
	{0x00, 0x00, 0x7C, 0x40, 0x40, 0x78, 0x40, 0x40, 0x40, 0x40, 0x00, 0x00},
	/* 0x47 (71) G */
	{0x00, 0x00, 0x38, 0x44, 0x40, 0x4C, 0x44, 0x44, 0x44, 0x3C, 0x00, 0x00},
	/* 0x48 (72) H */
	{0x00, 0x00, 0x44, 0x44, 0x44, 0x7C, 0x44, 0x44, 0x44, 0x44, 0x00, 0x00},
	/* 0x49 (73) I */
	{0x00, 0x00, 0x38, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x38, 0x00, 0x00},
	/* 0x4A (74) J */
	{0x00, 0x00, 0x1C, 0x08, 0x08, 0x08, 0x08, 0x48, 0x48, 0x30, 0x00, 0x00},
	/* 0x4B (75) K */
	{0x00, 0x00, 0x44, 0x48, 0x50, 0x60, 0x60, 0x50, 0x48, 0x44, 0x00, 0x00},
	/* 0x4C (76) L */
	{0x00, 0x00, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x7C, 0x00, 0x00},
	/* 0x4D (77) M */
	{0x00, 0x00, 0x44, 0x6C, 0x6C, 0x54, 0x54, 0x44, 0x44, 0x44, 0x00, 0x00},
	/* 0x4E (78) N */
	{0x00, 0x00, 0x44, 0x64, 0x64, 0x54, 0x4C, 0x4C, 0x44, 0x44, 0x00, 0x00},
	/* 0x4F (79) O */
	{0x00, 0x00, 0x38, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x38, 0x00, 0x00},
	/* 0x50 (80) P */
	{0x00, 0x00, 0x78, 0x44, 0x44, 0x78, 0x40, 0x40, 0x40, 0x40, 0x00, 0x00},
	/* 0x51 (81) Q */
	{0x00, 0x00, 0x38, 0x44, 0x44, 0x44, 0x44, 0x4C, 0x48, 0x3C, 0x04, 0x00},
	/* 0x52 (82) R */
	{0x00, 0x00, 0x78, 0x44, 0x44, 0x78, 0x50, 0x48, 0x44, 0x44, 0x00, 0x00},
	/* 0x53 (83) S */
	{0x00, 0x00, 0x3C, 0x40, 0x40, 0x38, 0x04, 0x04, 0x44, 0x38, 0x00, 0x00},
	/* 0x54 (84) T */
	{0x00, 0x00, 0x7C, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x00, 0x00},
	/* 0x55 (85) U */
	{0x00, 0x00, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x38, 0x00, 0x00},
	/* 0x56 (86) V */
	{0x00, 0x00, 0x44, 0x44, 0x44, 0x44, 0x44, 0x28, 0x28, 0x10, 0x00, 0x00},
	/* 0x57 (87) W */
	{0x00, 0x00, 0x44, 0x44, 0x44, 0x54, 0x54, 0x6C, 0x6C, 0x44, 0x00, 0x00},
	/* 0x58 (88) X */
	{0x00, 0x00, 0x44, 0x44, 0x28, 0x10, 0x10, 0x28, 0x44, 0x44, 0x00, 0x00},
	/* 0x59 (89) Y */
	{0x00, 0x00, 0x44, 0x44, 0x28, 0x10, 0x10, 0x10, 0x10, 0x10, 0x00, 0x00},
	/* 0x5A (90) Z */
	{0x00, 0x00, 0x7C, 0x04, 0x08, 0x10, 0x20, 0x40, 0x40, 0x7C, 0x00, 0x00},
	/* 0x5B (91) [ */
	{0x00, 0x00, 0x30, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x30, 0x00, 0x00},
	/* 0x5C (92) \ */
	{0x00, 0x00, 0x20, 0x20, 0x10, 0x10, 0x08, 0x08, 0x04, 0x04, 0x00, 0x00},
	/* 0x5D (93) ] */
	{0x00, 0x00, 0x30, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x30, 0x00, 0x00},
	/* 0x5E (94) ^ */
	{0x00, 0x00, 0x10, 0x28, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
	/* 0x5F (95) _ */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFC, 0x00},
	/* 0x60 (96) ` */
	{0x00, 0x00, 0x10, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
	/* 0x61 (97) a */
	{0x00, 0x00, 0x00, 0x00, 0x38, 0x04, 0x3C, 0x44, 0x44, 0x3C, 0x00, 0x00},
	/* 0x62 (98) b */
	{0x00, 0x00, 0x40, 0x40, 0x78, 0x44, 0x44, 0x44, 0x44, 0x78, 0x00, 0x00},
	/* 0x63 (99) c */
	{0x00, 0x00, 0x00, 0x00, 0x38, 0x44, 0x40, 0x40, 0x44, 0x38, 0x00, 0x00},
	/* 0x64 (100) d */
	{0x00, 0x00, 0x04, 0x04, 0x3C, 0x44, 0x44, 0x44, 0x44, 0x3C, 0x00, 0x00},
	/* 0x65 (101) e */
	{0x00, 0x00, 0x00, 0x00, 0x38, 0x44, 0x7C, 0x40, 0x44, 0x38, 0x00, 0x00},
	/* 0x66 (102) f */
	{0x00, 0x00, 0x0C, 0x10, 0x10, 0x38, 0x10, 0x10, 0x10, 0x10, 0x00, 0x00},
	/* 0x67 (103) g */
	{0x00, 0x00, 0x00, 0x00, 0x3C, 0x44, 0x44, 0x3C, 0x04, 0x44, 0x38, 0x00},
	/* 0x68 (104) h */
	{0x00, 0x00, 0x40, 0x40, 0x78, 0x44, 0x44, 0x44, 0x44, 0x44, 0x00, 0x00},
	/* 0x69 (105) i */
	{0x00, 0x00, 0x00, 0x10, 0x00, 0x30, 0x10, 0x10, 0x10, 0x38, 0x00, 0x00},
	/* 0x6A (106) j */
	{0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x18, 0x08, 0x08, 0x08, 0x08, 0x30},
	/* 0x6B (107) k */
	{0x00, 0x00, 0x40, 0x40, 0x48, 0x50, 0x60, 0x50, 0x48, 0x44, 0x00, 0x00},
	/* 0x6C (108) l */
	{0x00, 0x00, 0x30, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x38, 0x00, 0x00},
	/* 0x6D (109) m */
	{0x00, 0x00, 0x00, 0x00, 0x78, 0x54, 0x54, 0x54, 0x54, 0x44, 0x00, 0x00},
	/* 0x6E (110) n */
	{0x00, 0x00, 0x00, 0x00, 0x78, 0x44, 0x44, 0x44, 0x44, 0x44, 0x00, 0x00},
	/* 0x6F (111) o */
	{0x00, 0x00, 0x00, 0x00, 0x38, 0x44, 0x44, 0x44, 0x44, 0x38, 0x00, 0x00},
	/* 0x70 (112) p */
	{0x00, 0x00, 0x00, 0x00, 0x78, 0x44, 0x44, 0x78, 0x40, 0x40, 0x40, 0x00},
	/* 0x71 (113) q */
	{0x00, 0x00, 0x00, 0x00, 0x3C, 0x44, 0x44, 0x3C, 0x04, 0x04, 0x04, 0x00},
	/* 0x72 (114) r */
	{0x00, 0x00, 0x00, 0x00, 0x58, 0x64, 0x40, 0x40, 0x40, 0x40, 0x00, 0x00},
	/* 0x73 (115) s */
	{0x00, 0x00, 0x00, 0x00, 0x3C, 0x40, 0x38, 0x04, 0x44, 0x38, 0x00, 0x00},
	/* 0x74 (116) t */
	{0x00, 0x00, 0x20, 0x20, 0x78, 0x20, 0x20, 0x20, 0x20, 0x1C, 0x00, 0x00},
	/* 0x75 (117) u */
	{0x00, 0x00, 0x00, 0x00, 0x44, 0x44, 0x44, 0x44, 0x44, 0x3C, 0x00, 0x00},
	/* 0x76 (118) v */
	{0x00, 0x00, 0x00, 0x00, 0x44, 0x44, 0x44, 0x28, 0x28, 0x10, 0x00, 0x00},
	/* 0x77 (119) w */
	{0x00, 0x00, 0x00, 0x00, 0x44, 0x44, 0x54, 0x54, 0x6C, 0x44, 0x00, 0x00},
	/* 0x78 (120) x */
	{0x00, 0x00, 0x00, 0x00, 0x44, 0x28, 0x10, 0x28, 0x44, 0x44, 0x00, 0x00},
	/* 0x79 (121) y */
	{0x00, 0x00, 0x00, 0x00, 0x44, 0x44, 0x44, 0x3C, 0x04, 0x08, 0x70, 0x00},
	/* 0x7A (122) z */
	{0x00, 0x00, 0x00, 0x00, 0x7C, 0x08, 0x10, 0x20, 0x40, 0x7C, 0x00, 0x00},
	/* 0x7B (123) { */
	{0x00, 0x00, 0x06, 0x08, 0x08, 0x38, 0x08, 0x08, 0x08, 0x06, 0x00, 0x00},
	/* 0x7C (124) | */
	{0x00, 0x00, 0x10, 0x10, 0x10, 0x00, 0x00, 0x10, 0x10, 0x10, 0x00, 0x00},
	/* 0x7D (125) } */
	{0x00, 0x00, 0x30, 0x08, 0x08, 0x0C, 0x08, 0x08, 0x08, 0x30, 0x00, 0x00},
	/* 0x7E (126) ~ */
	{0x00, 0x00, 0x28, 0x54, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
};

/**
 * @brief Draw a 6x12 character
 */
static void draw_char_6x12(uint8_t *buf, char c, int x, int y)
{
	if (c < 32 || c > 126) {
		return;
	}
	int idx = c - 32;
	const uint8_t *font_data = font_6x12[idx];
	for (int row = 0; row < 12; row++) {
		uint8_t row_data = font_data[row];
		for (int col = 0; col < 6; col++) {
			if (row_data & (0x80 >> col)) {
				set_pixel_direct(buf, x + col, y + row);
			}
		}
	}
}

/**
 * @brief Draw a string using 6x12 font
 */
static int draw_string_6x12(uint8_t *buf, const char *str, int x, int y)
{
	int cur_x = x;
	while (*str && cur_x < OLED_WIDTH - 6) {
		draw_char_6x12(buf, *str, cur_x, y);
		cur_x += 6;
		str++;
	}
	return cur_x;
}

/* =============================================================================
 * Pairing Guide Page
 * ============================================================================= */

static void render_pairing_guide(uint8_t *buf)
{
	clear_screen(buf);

	/* Get BLE device name */
	const char *device_name = ble_get_device_name();
	if (!device_name) {
		device_name = "Clip C5EC";
	}

	/* Draw PHONE icon on the right, vertically centered with text */
	int phone_x = OLED_WIDTH - ICON_WIDTH - 2;
	int phone_y = (OLED_HEIGHT - ICON_HEIGHT) / 2;
	const uint8_t *phone_bitmap = icon_get_bitmap(ICON_PHONE, NULL, NULL);
	if (phone_bitmap) {
		icon_draw_bitmap(buf, phone_x, phone_y, phone_bitmap, ICON_WIDTH, ICON_HEIGHT);
	}

	/* Two lines left-aligned, vertically centered */
	/* Total height: 12 + 4 (gap) + 12 = 28, start y = (48 - 28) / 2 = 10 */
	int text_x = 2;
	int y1 = 10;
	int y2 = y1 + 12 + 4;

	draw_string_6x12(buf, device_name, text_x, y1);
	draw_string_6x12(buf, "Open App", text_x, y2);
}

/* =============================================================================
 * State Machine
 * ============================================================================= */

static void set_ui_state(enum ui_state new_state)
{
	/* Every entry to the status bar is a full one; the one a peer's
	 * connection wakes sets g_brief_show again right after this. */
	if (new_state == UI_STATE_STATUS_BAR) {
		g_brief_show = false;
	}

	if (g_ui_state != new_state) {
		LOG_DBG("UI state: %d -> %d", g_ui_state, new_state);

		/* Handle display blanking on state transitions */
		if (new_state == UI_STATE_OFF) {
			/* Entering OFF state - suspend display (disable charge pump) */
			if (display_dev) {
				pm_device_action_run(display_dev, PM_DEVICE_ACTION_SUSPEND);
			}
		} else if (g_ui_state == UI_STATE_OFF) {
			/* Leaving OFF state - resume display (re-enable + re-init) */
			if (display_dev) {
				pm_device_action_run(display_dev, PM_DEVICE_ACTION_RESUME);
				/* Restore brightness after re-init */
				struct clip_context *ctx = clip_get_context();
				clip_display_set_brightness(ctx->config.oled_brightness);
			}
		}

		/* Cancel any pending animation work to prevent duplicate execution */
		k_work_cancel_delayable(&display_anim_work);

		bitmap_drawn = false;
		status_requested = false;
		g_ui_state = new_state;

		/* Reset animation counters */
		g_mark_frame = 0;

		/* Initialize dot animation on first entry to REC_DOT */
		if (new_state == UI_STATE_REC_WAVE) {
			g_dot_animation_played = false;
			g_rec_wave_start_ms = k_uptime_get();
		}

		/* Initialize status bar timeout on entry */
		if (new_state == UI_STATE_STATUS_BAR) {
			g_status_bar_start_ms = k_uptime_get();
		}
	}
}

static bool can_show_text(bool priority)
{
	if (g_ui_state == UI_STATE_TEXT && active_text.priority && !priority) {
		return false;
	}
	if (g_recording) {
		return priority && !g_ota_active &&
		       (g_ui_state == UI_STATE_REC_WAVE || g_ui_state == UI_STATE_REC_DOT ||
			g_ui_state == UI_STATE_TEXT);
	}
	return !g_ota_active && !status_requested &&
	       (g_ui_state == UI_STATE_OFF || g_ui_state == UI_STATE_STATUS_BAR ||
		g_ui_state == UI_STATE_TEXT);
}

/* RLE blocks: low seven bits + 1 bytes, high bit selects repeat vs literal. */
static bool unpack_pixels(const uint8_t *src, size_t size)
{
	size_t out = 0;

	while (size) {
		uint8_t token = *src++;
		size_t count = (token & 0x7f) + 1;
		size_t take = (token & 0x80) ? 1 : count;

		size--;
		if (take > size || count > OLED_BUF_SIZE - out) {
			return false;
		}
		if (token & 0x80) {
			memset(pending_pixels + out, *src, count);
		} else {
			memcpy(pending_pixels + out, src, count);
		}
		out += count;
		src += take;
		size -= take;
	}
	return out == OLED_BUF_SIZE;
}

/* text_pending excludes another frame swap while the AT worker copies the base. */
static int prepare_pixels(const uint8_t *pixels, size_t size, enum display_encoding encoding)
{
	if (encoding == DISPLAY_RLE) {
		return unpack_pixels(pixels, size) ? 0 : -EINVAL;
	}
	if (encoding == DISPLAY_RAW) {
		if (size != OLED_BUF_SIZE) {
			return -EINVAL;
		}
		memcpy(pending_pixels, pixels, size);
		return 0;
	}
	if (encoding != DISPLAY_DELTA || size < 4) {
		return -EINVAL;
	}
	if (g_ui_state != UI_STATE_TEXT || !active_text.bitmap ||
	    k_uptime_get() >= text_until ||
	    sys_get_le32(pixels) != crc32_ieee(active_pixels, OLED_BUF_SIZE)) {
		return -ESTALE;
	}
	memcpy(pending_pixels, active_pixels, OLED_BUF_SIZE);
	size_t end = 0;
	for (size_t pos = 4; pos < size;) {
		if (size - pos < 3) {
			return -EINVAL;
		}
		size_t start = sys_get_le16(pixels + pos);
		size_t count = pixels[pos + 2];

		pos += 3;
		if (!count || start < end || start + count > OLED_BUF_SIZE || count > size - pos) {
			return -EINVAL;
		}
		memcpy(pending_pixels + start, pixels + pos, count);
		end = start + count;
		pos += count;
	}
	return 0;
}

static int queue_content(const struct text_lines *msg, const uint8_t *pixels, size_t size,
			 enum display_encoding encoding)
{
	if (!can_show_text(msg->priority) || !atomic_cas(&text_pending, 0, 1)) {
		return -EBUSY;
	}
	pending_text = *msg;
	if (pixels) {
		int err = prepare_pixels(pixels, size, encoding);
		if (err) {
			atomic_clear(&text_pending);
			return err;
		}
	}
	int err = display_post_event(UI_EVENT_TEXT);
	if (err) {
		atomic_clear(&text_pending);
	}
	return err;
}

int display_post_frame(const uint8_t *pixels, size_t size, enum display_encoding encoding,
		       uint8_t seconds, bool priority)
{
	const struct text_lines msg = {.bitmap = true, .seconds = seconds, .priority = priority};

	return queue_content(&msg, pixels, size, encoding);
}

int display_post_text(const char *text, uint8_t seconds, bool priority)
{
	struct text_lines msg = {.seconds = seconds, .priority = priority};
	size_t row = 0, col = 0;
	bool visible = false;

	for (; text && *text; text++) {
		if (*text == '|') {
			if (row || !visible) {
				return -EINVAL;
			}
			row++;
			col = 0;
			visible = false;
		} else {
			if (*text < ' ' || *text > '~' || col == TEXT_MAX) {
				return -EINVAL;
			}
			msg.line[row][col++] = *text;
			msg.scroll |= col * 6 > OLED_WIDTH;
			visible |= *text != ' ';
		}
	}
	if (!visible) {
		return -EINVAL;
	}
	return queue_content(&msg, NULL, 0, DISPLAY_RAW);
}

static void dismiss_content(void)
{
	if (g_ui_state != UI_STATE_TEXT) {
		return;
	}
	if (g_recording) {
		/* Resume the recording indicator, never leave a running session blank. */
		set_ui_state(UI_STATE_REC_DOT);
		return;
	}
	int64_t remaining = saved_status_until - k_uptime_get();

	if (remaining > 0) {
		set_ui_state(UI_STATE_STATUS_BAR);
		g_brief_show = saved_brief;
		g_status_bar_start_ms = saved_status_until -
			(saved_brief ? DISPLAY_CONNECT_TIMEOUT_MS : DISPLAY_STATUS_TIMEOUT_MS);
		k_work_reschedule(&display_timeout_work, K_MSEC(remaining));
	} else {
		set_ui_state(UI_STATE_OFF);
	}
}

static void handle_event(enum ui_event event)
{
	switch (event) {
	case UI_EVENT_REC_START:
		g_recording = true;
		wave_reset();
		set_ui_state(UI_STATE_REC_WAVE);
		/* Schedule transition to dot animation */
		k_work_schedule(&display_timeout_work, K_MSEC(DISPLAY_REC_WAVE_TIMEOUT_MS));
		break;

	case UI_EVENT_REC_STOP:
		g_recording = false;
		k_work_cancel_delayable(&display_timeout_work);
		set_ui_state(UI_STATE_STATUS_BAR);
		k_work_schedule(&display_timeout_work, K_MSEC(DISPLAY_STATUS_TIMEOUT_MS));
		break;

	case UI_EVENT_REC_PAUSE:
		set_ui_state(UI_STATE_PAUSED);
		break;

	case UI_EVENT_REC_RESUME:
		if (g_recording) {
			set_ui_state(UI_STATE_REC_DOT);
		}
		break;

	case UI_EVENT_MARK:
		g_mark_frame = 0;
		set_ui_state(UI_STATE_MARKING);
		break;

	case UI_EVENT_STATUS_SHOW:
		if (!g_recording && g_ui_state == UI_STATE_TEXT) {
			/* A continuing host animation must not immediately cover the status page. */
			set_ui_state(UI_STATE_STATUS_BAR);
			status_requested = true;
			k_work_reschedule(&display_timeout_work, K_MSEC(DISPLAY_STATUS_TIMEOUT_MS));
			battery_poll();
			break;
		}
		battery_poll();
		if (!g_recording) {
			if (g_ui_state == UI_STATE_OFF && !ble_is_bonded()) {
				set_ui_state(UI_STATE_PAIRING_GUIDE);
				k_work_schedule(&display_timeout_work,
						K_MSEC(DISPLAY_PAIRING_GUIDE_TIMEOUT_MS));
			} else if (g_ui_state == UI_STATE_PAIRING_GUIDE) {
				set_ui_state(UI_STATE_STATUS_BAR);
				k_work_schedule(&display_timeout_work,
						K_MSEC(DISPLAY_STATUS_TIMEOUT_MS));
			} else if (g_ui_state == UI_STATE_STATUS_BAR && !ble_is_bonded()) {
				set_ui_state(UI_STATE_PAIRING_GUIDE);
				k_work_schedule(&display_timeout_work,
						K_MSEC(DISPLAY_PAIRING_GUIDE_TIMEOUT_MS));
			} else {
				set_ui_state(UI_STATE_STATUS_BAR);
				k_work_schedule(&display_timeout_work,
						K_MSEC(DISPLAY_STATUS_TIMEOUT_MS));
			}
		}
		break;

	case UI_EVENT_BONDED:
		g_status.ble_connected = ble_is_connected();
		if (g_ui_state == UI_STATE_PAIRING_GUIDE) {
			/* Just paired: the status bar for its full time. */
			set_ui_state(UI_STATE_STATUS_BAR);
			k_work_schedule(&display_timeout_work, K_MSEC(DISPLAY_STATUS_TIMEOUT_MS));
		} else if (g_ui_state == UI_STATE_OFF) {
			/* A paired phone or computer connected: briefly. */
			set_ui_state(UI_STATE_STATUS_BAR);
			g_brief_show = true;
			k_work_schedule(&display_timeout_work, K_MSEC(DISPLAY_CONNECT_TIMEOUT_MS));
		} else if (g_ui_state == UI_STATE_STATUS_BAR) {
			render_status_bar(display_buffer);
			flush_display();
		}
		break;

	case UI_EVENT_STATUS_REFRESH:
		/* Nothing to do here: the event loop's render_current_state()
		 * re-renders after every event. This event exists so NON-display
		 * threads can request a redraw without touching display_buffer
		 * or the I2C bus themselves (they used to render+flush directly
		 * and raced the display thread -> garbled frames). */
		break;

	case UI_EVENT_PAIRING_SHOW:
		k_work_cancel_delayable(&display_timeout_work);
		set_ui_state(UI_STATE_PAIRING_GUIDE);
		k_work_schedule(&display_timeout_work,
				K_MSEC(DISPLAY_PAIRING_GUIDE_TIMEOUT_MS));
		break;

	case UI_EVENT_POWER_OFF_SHOW:
		set_ui_state(UI_STATE_POWER_OFF);
		break;

	case UI_EVENT_USB_CONNECTED:
		g_status.battery_charging = true;
		if (!g_recording) {
			set_ui_state(UI_STATE_USB_CONNECTED);
			k_work_schedule(&display_timeout_work, K_MSEC(DISPLAY_USB_TIMEOUT_MS));
		}
		break;

	case UI_EVENT_USB_MODE_ON:
		if (g_ui_state == UI_STATE_STATUS_BAR) {
			display_post_event(UI_EVENT_STATUS_REFRESH);
		} else if (g_ui_state == UI_STATE_OFF && !g_recording && !g_ota_active) {
			/* USB drive on: briefly show the status bar so the cable
			 * icon is seen at once. */
			set_ui_state(UI_STATE_STATUS_BAR);
			g_brief_show = true;
			k_work_schedule(&display_timeout_work,
					K_MSEC(DISPLAY_CONNECT_TIMEOUT_MS));
		}
		break;

	case UI_EVENT_USB_MODE_OFF:
		if (g_ui_state == UI_STATE_STATUS_BAR) {
			display_post_event(UI_EVENT_STATUS_REFRESH);
		}
		break;

	case UI_EVENT_OTA_START:
		g_ota_active = true;
		g_ota_percent = 0;
		set_ui_state(UI_STATE_OTA_PROGRESS);
		break;

	case UI_EVENT_OTA_DONE:
		g_ota_active = false;
		set_ui_state(UI_STATE_STATUS_BAR);
		k_work_schedule(&display_timeout_work, K_MSEC(DISPLAY_STATUS_TIMEOUT_MS));
		break;

	case UI_EVENT_TIMEOUT:
		if (g_ui_state == UI_STATE_STATUS_BAR ||
		    g_ui_state == UI_STATE_USB_CONNECTED ||
		    g_ui_state == UI_STATE_LOW_BATTERY ||
		    g_ui_state == UI_STATE_WIFI_BLOCKED ||
		    g_ui_state == UI_STATE_USB_BLOCKED) {
			if (g_ota_active) {
				set_ui_state(UI_STATE_OTA_PROGRESS);
			} else if (g_brief_show) {
				g_brief_show = false;
				g_error_active = false;
				set_ui_state(UI_STATE_OFF);
			} else if (g_error_active) {
				g_error_active = false;
				set_ui_state(UI_STATE_OFF);
			} else if (g_ui_state == UI_STATE_USB_CONNECTED) {
				/* USB screen timeout → show status bar with charging icon */
				set_ui_state(UI_STATE_STATUS_BAR);
				k_work_schedule(&display_timeout_work, K_MSEC(DISPLAY_STATUS_TIMEOUT_MS));
			} else if (g_status.battery_charging && ble_is_bonded()) {
				/* Stay on status bar while charging (only if paired) */
				render_status_bar(display_buffer);
				flush_display();
				k_work_schedule(&display_timeout_work, K_MSEC(DISPLAY_STATUS_TIMEOUT_MS));
			} else if (ble_is_bonded()) {
				set_ui_state(UI_STATE_OFF);
			} else {
				set_ui_state(UI_STATE_PAIRING_GUIDE);
				k_work_schedule(&display_timeout_work,
						K_MSEC(DISPLAY_PAIRING_GUIDE_TIMEOUT_MS));
			}
		} else if (g_ui_state == UI_STATE_REC_WAVE) {
				/* Only transition if 5s actually elapsed.
				 * A stale TIMEOUT event from a previous state's
				 * timeout work may be in the queue.
				 */
				if (k_uptime_get() - g_rec_wave_start_ms
						>= DISPLAY_REC_WAVE_TIMEOUT_MS) {
					set_ui_state(UI_STATE_REC_DOT);
				}
		} else if (g_ui_state == UI_STATE_PAIRING_GUIDE) {
			set_ui_state(UI_STATE_OFF);
		} else if (g_ui_state == UI_STATE_ERROR) {
			g_error_active = false;
			if (g_recording) {
				set_ui_state(UI_STATE_REC_DOT);
			} else {
				set_ui_state(UI_STATE_OFF);
			}
		}
		break;

	case UI_EVENT_TEXT_CLEAR:
		dismiss_content();
		break;

	case UI_EVENT_TEXT:
		/* A higher priority page may have opened while this was queued. */
		if (can_show_text(pending_text.priority)) {
			if (g_ui_state != UI_STATE_TEXT) {
				saved_brief = g_brief_show;
				saved_status_until = g_ui_state == UI_STATE_STATUS_BAR ?
					g_status_bar_start_ms + (saved_brief ? DISPLAY_CONNECT_TIMEOUT_MS :
								 DISPLAY_STATUS_TIMEOUT_MS) : 0;
				g_brief_show = false;
			}
			active_text = pending_text;
			if (active_text.bitmap) {
				memcpy(active_pixels, pending_pixels, OLED_BUF_SIZE);
			}
			text_until = k_uptime_get() + active_text.seconds * 1000;
			k_work_cancel_delayable(&display_timeout_work);
			set_ui_state(UI_STATE_TEXT);
		}
		atomic_clear(&text_pending);
		break;

	case UI_EVENT_ERROR_SHOW:
		k_work_cancel_delayable(&display_timeout_work);
		g_error_active = true;
		set_ui_state(UI_STATE_ERROR);
		k_work_schedule(&display_timeout_work,
				K_MSEC(g_recording ? DISPLAY_ERROR_REC_TIMEOUT_MS : DISPLAY_ERROR_TIMEOUT_MS));
		break;

	case UI_EVENT_LOW_BATTERY:
		battery_poll();
		if (!g_recording) {
			set_ui_state(UI_STATE_LOW_BATTERY);
			k_work_schedule(&display_timeout_work, K_MSEC(3000));
		}
		break;

	case UI_EVENT_BLE_DISCONNECTED:
		g_status.ble_connected = false;
		if (g_ota_active) {
			g_ota_active = false;
			set_ui_state(UI_STATE_STATUS_BAR);
			k_work_schedule(&display_timeout_work,
					K_MSEC(DISPLAY_STATUS_TIMEOUT_MS));
		} else if (g_ui_state == UI_STATE_STATUS_BAR) {
			render_status_bar(display_buffer);
			flush_display();
		}
		break;

	case UI_EVENT_WIFI_BLOCKED:
		set_prompt("Cannot Record", "WiFi Is On");
		k_work_cancel_delayable(&display_timeout_work);
		set_ui_state(UI_STATE_WIFI_BLOCKED);
		k_work_schedule(&display_timeout_work, K_MSEC(2000));
		break;

	case UI_EVENT_USB_BLOCKED:
		set_prompt("Cannot Record", "USB Drive On");
		k_work_cancel_delayable(&display_timeout_work);
		set_ui_state(UI_STATE_USB_BLOCKED);
		k_work_schedule(&display_timeout_work, K_MSEC(2000));
		break;

	case UI_EVENT_WIFI_ON:
		g_status.wifi_running = true;
		if (g_ui_state == UI_STATE_OFF && !g_recording && !g_ota_active) {
			/* Wi-Fi came up (AP or STA): briefly show the status bar
			 * so the AP/STA icon is immediately visible. */
			set_ui_state(UI_STATE_STATUS_BAR);
			g_brief_show = true;
			k_work_schedule(&display_timeout_work,
					K_MSEC(DISPLAY_CONNECT_TIMEOUT_MS));
		}
		break;

	case UI_EVENT_WIFI_OFF:
		g_status.wifi_running = false;
		break;

	case UI_EVENT_ANIM_TICK:
		/* Animation frame rendered below in render_current_state().
		 * Reschedule is handled after render in the thread loop.
		 */
		break;

	default:
		break;
	}
}

/* CH1115 addresses eight rows per page. Keep the last successful image
 * for comparison and force a full redraw after a page change or I/O error. */
static void render_bitmap(void)
{
	for (int y = 0; y < OLED_HEIGHT; y += 8) {
		int base = y / 8 * OLED_WIDTH;
		int left = 0, right = OLED_WIDTH;

		if (bitmap_drawn) {
			while (left < right && active_pixels[base + left] == display_buffer[base + left]) {
				left++;
			}
			while (right > left && active_pixels[base + right - 1] == display_buffer[base + right - 1]) {
				right--;
			}
		}
		if (left == right) {
			continue;
		}
		int width = right - left;
		struct display_buffer_descriptor desc = {
			.width = width, .height = 8, .pitch = width, .buf_size = width,
		};
		if (!display_dev || display_write(display_dev, left, y, &desc,
						 active_pixels + base + left)) {
			bitmap_drawn = false;
			return;
		}
		memcpy(display_buffer + base + left, active_pixels + base + left, width);
	}
	bitmap_drawn = true;
}

static void render_text_line(const char *line, int y)
{
	int width = (int)strlen(line) * 6;
	int x = (OLED_WIDTH - width) / 2;

	if (width > OLED_WIDTH) {
		/* Derive position from elapsed time so extra UI events cannot speed it up. */
		int elapsed = active_text.seconds * 1000 - (int)(text_until - k_uptime_get());
		int overflow = width - OLED_WIDTH;
		int phase = elapsed % (overflow * SCROLL_STEP_MS + 1500);

		x = -CLAMP((phase - 600) / SCROLL_STEP_MS, 0, overflow);
	}
	for (; *line && x < OLED_WIDTH; line++, x += 6) {
		if (x > -6) {
			draw_char_6x12(display_buffer, *line, x, y);
		}
	}
}

static void render_current_state(void)
{
	switch (g_ui_state) {
	case UI_STATE_OFF: /* Screen off */
		clear_screen(display_buffer);
		flush_display();
		break;

	case UI_STATE_STATUS_BAR: /* Status bar */
		render_status_bar(display_buffer);
		flush_display();
		/* Check 3s timeout - transition to OFF or PAIRING_GUIDE */
		if (k_uptime_get() - g_status_bar_start_ms >= DISPLAY_STATUS_TIMEOUT_MS) {
			if (ble_is_bonded()) {
				set_ui_state(UI_STATE_OFF);
			} else {
				set_ui_state(UI_STATE_PAIRING_GUIDE);
				k_work_schedule(&display_timeout_work,
						K_MSEC(DISPLAY_PAIRING_GUIDE_TIMEOUT_MS));
			}
		}
		break;

	case UI_STATE_REC_WAVE: /* Recording waveform */
		wave_step();
		render_recording_wave(display_buffer);
		flush_display();
		if (k_uptime_get() - g_rec_wave_start_ms >= DISPLAY_REC_WAVE_TIMEOUT_MS) {
			set_ui_state(UI_STATE_REC_DOT);
			/* Render dot animation inline — the queue may be full
			 * of stale ANIM_TICKs, so we can't rely on the next
			 * loop iteration to render the dot.
			 */
			for (int f = 0; f < DOT_CIRCLE_ANIM_FRAMES; f++) {
				render_dot_circle(display_buffer, f);
				flush_display();
				k_sleep(K_MSEC(35));
			}
			g_dot_animation_played = true;
			/* Last frame is already the stable frame, no need to re-render */
		}
		break;

	case UI_STATE_REC_DOT: /* Recording dot animation */
		if (!g_dot_animation_played) {
			/* Play dot animation (8 frames) */
			for (int f = 0; f < DOT_CIRCLE_ANIM_FRAMES; f++) {
				render_dot_circle(display_buffer, f);
				flush_display();
				k_sleep(K_MSEC(35));
			}
			g_dot_animation_played = true;
			/* Last frame is already the stable frame, no need to re-render */
		} else {
			/* Show stable frame */
			render_dot_circle(display_buffer, DOT_CIRCLE_ANIM_FRAMES - 1);
			flush_display();
		}
		break;

	case UI_STATE_MARKING: /* Bookmark animation */
		if (g_mark_frame == 0) {
			/* Play mark animation synchronously (10 frames @ 6ms = 60ms) */
			for (int f = 0; f < MARK_ANIM_FRAMES; f++) {
				render_mark_animation(display_buffer, f);
				flush_display();
				k_sleep(K_MSEC(6));
			}
			g_mark_frame = MARK_ANIM_FRAMES;
			/* Transition back to recording */
			if (g_recording) {
				set_ui_state(UI_STATE_REC_DOT);
				g_dot_animation_played = true;
				k_work_cancel_delayable(&display_timeout_work);
				/* Render stable dot frame since we won't re-enter render_current_state */
				render_dot_circle(display_buffer, DOT_CIRCLE_ANIM_FRAMES - 1);
				flush_display();
			} else {
				set_ui_state(UI_STATE_STATUS_BAR);
				k_work_schedule(&display_timeout_work, K_MSEC(DISPLAY_STATUS_TIMEOUT_MS));
			}
		}
		/* Don't render again - animation is complete and state has changed */
		break;

	case UI_STATE_PAUSED: /* Paused */
		render_paused(display_buffer);
		flush_display();
		break;

	case UI_STATE_POWER_OFF: /* Power off */
		render_power_off(display_buffer);
		flush_display();
		break;

	case UI_STATE_PAIRING_GUIDE: /* Pairing guide */
		render_pairing_guide(display_buffer);
		flush_display();
		break;

	case UI_STATE_USB_CONNECTED: /* USB power applied (charging base) */
	{
		clear_screen(display_buffer);
		const uint8_t *usb_icon = icon_get_bitmap(ICON_WIRED_TRANSFER, NULL, NULL);
		if (usb_icon) {
			int x = (OLED_WIDTH - ICON_WIDTH) / 2;
			int y = (OLED_HEIGHT - ICON_HEIGHT) / 2;
			icon_draw_bitmap(display_buffer, x, y, usb_icon, ICON_WIDTH, ICON_HEIGHT);
		}
		flush_display();
		break;
	}

	case UI_STATE_OTA: /* OTA update */
	{
		clear_screen(display_buffer);

		/* OTA icon in top-left corner */
		const uint8_t *ota_icon = icon_get_bitmap(ICON_OTA, NULL, NULL);
		if (ota_icon) {
			icon_draw_bitmap(display_buffer, 0, 0, ota_icon, ICON_WIDTH, ICON_HEIGHT);
		}

		/* Centered text (right of the icon's art, which ends at x = 23) */
		int y = (OLED_HEIGHT - 12) / 2;
		draw_string_6x12(display_buffer, "Updating", 26, y);
		flush_display();
		break;
	}

	case UI_STATE_OTA_PROGRESS: /* OTA progress */
	{
		clear_screen(display_buffer);

		/* OTA icon in top-left corner */
		const uint8_t *ota_icon = icon_get_bitmap(ICON_OTA, NULL, NULL);
		if (ota_icon) {
			icon_draw_bitmap(display_buffer, 0, 0, ota_icon, ICON_WIDTH, ICON_HEIGHT);
		}

		/* "OTA" label centered */
		int label_y = 6;
		draw_string_6x12(display_buffer, "Updating", 26, label_y);

		/* Progress bar: 4 px tall, so the fill shows inside the frame */
		int bar_x = 10;
		int bar_y = 27;
		int bar_w = OLED_WIDTH - 20;
		int bar_h = 4;

		/* Outline */
		for (int x = bar_x; x < bar_x + bar_w; x++) {
			set_pixel_direct(display_buffer, x, bar_y);
			set_pixel_direct(display_buffer, x, bar_y + bar_h);
		}
		for (int y = bar_y; y <= bar_y + bar_h; y++) {
			set_pixel_direct(display_buffer, bar_x, y);
			set_pixel_direct(display_buffer, bar_x + bar_w - 1, y);
		}

		/* Fill */
		int fill_w = ((int)g_ota_percent * (bar_w - 2)) / 100;
		for (int x = bar_x + 1; x < bar_x + 1 + fill_w && x < bar_x + bar_w - 1; x++) {
			for (int y = bar_y + 1; y < bar_y + bar_h; y++) {
				set_pixel_direct(display_buffer, x, y);
			}
		}

		/* Percentage text below bar - draw number and "%" separately for spacing */
		char pct_str[8];
		snprintk(pct_str, sizeof(pct_str), "%u", g_ota_percent);
		int num_len = (int)strlen(pct_str);
		int total_w = num_len * 6 + 1 + 6;  /* number chars + 1px gap + "%" */
		int pct_x = (OLED_WIDTH - total_w) / 2;
		int end_x = draw_string_6x12(display_buffer, pct_str, pct_x, 35);
		draw_string_6x12(display_buffer, "%", end_x + 3, 35);

		flush_display();
		break;
	}

	case UI_STATE_TEXT: {
		if (active_text.bitmap) {
			render_bitmap();
			break;
		}
		bitmap_drawn = false;
		int lines = active_text.line[1][0] ? 2 : 1;

		clear_screen(display_buffer);
		for (int i = 0; i < lines; i++) {
			render_text_line(active_text.line[i], lines == 1 ? 18 : 10 + i * 16);
		}
		flush_display();
		break;
	}

	case UI_STATE_ERROR: /* Prompt */
		render_prompt(display_buffer);
		flush_display();
		break;

	case UI_STATE_LOW_BATTERY: /* Low battery warning */
	{
		clear_screen(display_buffer);
		draw_low_battery_fullscreen(display_buffer);
		flush_display();
		break;
	}

	case UI_STATE_WIFI_BLOCKED: /* WiFi active, cannot record */
	case UI_STATE_USB_BLOCKED: /* USB MSC active, cannot record */
		render_prompt(display_buffer);
		flush_display();
		break;

	default:
		break;
	}
}

/* =============================================================================
 * Work Handlers
 * ============================================================================= */

static void display_anim_work_handler(struct k_work *work)
{
	display_post_event(UI_EVENT_ANIM_TICK);
}

static void display_timeout_work_handler(struct k_work *work)
{
	display_post_event(UI_EVENT_TIMEOUT);
}

/* =============================================================================
 * UI Thread
 * ============================================================================= */

static void display_thread_fn(void *p1, void *p2, void *p3)
{
	enum ui_event event;

	k_thread_name_set(k_current_get(), "display");
	LOG_INF("Display thread started");

	while (true) {
		k_timeout_t wait;
		if (g_ui_state == UI_STATE_TEXT) {
			int64_t next = active_text.scroll ? k_uptime_get() + SCROLL_STEP_MS : text_until;

			wait = K_TIMEOUT_ABS_MS(MIN(next, text_until));
		} else if (g_ui_state == UI_STATE_REC_WAVE) {
			wait = K_MSEC(100);
		} else if (g_ui_state == UI_STATE_STATUS_BAR ||
			   g_ui_state == UI_STATE_PAIRING_GUIDE) {
			wait = K_SECONDS(1);
		} else {
			wait = K_FOREVER;
		}

		if (k_msgq_get(&display_event_queue, &event, wait) == 0) {
			LOG_DBG("Display event: %d", event);
			handle_event(event);

			/* Drain stale ANIM_TICKs to prevent queue overflow */
			if (event == UI_EVENT_ANIM_TICK) {
				enum ui_event discard;
				while (k_msgq_get(&display_event_queue,
						  &discard, K_NO_WAIT) == 0) {
					if (discard != UI_EVENT_ANIM_TICK) {
						handle_event(discard);
					}
				}
			}

		}
		if (g_ui_state == UI_STATE_TEXT && k_uptime_get() >= text_until) {
			dismiss_content();
		}
		render_current_state();

		/* Start/stop animation work */
		if (g_ui_state == UI_STATE_REC_WAVE) {
			k_work_schedule(&display_anim_work, DISPLAY_ANIMATION_PERIOD);
		} else {
			k_work_cancel_delayable(&display_anim_work);
		}
	}
}

/* =============================================================================
 * Public API
 * ============================================================================= */

int display_init(void)
{
	display_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
	if (!display_dev || !device_is_ready(display_dev)) {
		LOG_WRN("Display device not ready");
		display_dev = NULL;
		return -ENODEV;
	}


	/* Ensure display is unblanked and active on init */
	display_blanking_off(display_dev);
	pm_device_action_run(display_dev, PM_DEVICE_ACTION_RESUME);

	/* Apply saved brightness from config */
	struct clip_context *ctx = clip_get_context();
	LOG_INF("Brightness: %d", ctx->config.oled_brightness);
	clip_display_set_brightness(ctx->config.oled_brightness);

	/* Initialize work items */
	k_work_init_delayable(&display_anim_work, display_anim_work_handler);
	k_work_init_delayable(&display_timeout_work, display_timeout_work_handler);

	/* Clear display - boot animation or display_start_ui() will start the UI */
	clear_screen(display_buffer);
	flush_display();

	return 0;
}

bool display_is_ready(void)
{
	return display_dev != NULL;
}

int display_post_event(enum ui_event event)
{
	return k_msgq_put(&display_event_queue, &event, K_NO_WAIT);
}

int display_update_status(const struct display_status *status)
{
	if (!status) {
		return -EINVAL;
	}

	bool was_charging = g_status.battery_charging;

	memcpy(&g_status, status, sizeof(g_status));

	/* Update WiFi and storage info */
	g_status.wifi_running = wifi_ap_is_running();
	g_status.wifi_sta_connected = wifi_is_sta_connected();
	struct clip_context *ctx = clip_get_context();
	g_status.free_space_mb = ctx->status.free_space / 1024;
	g_status.free_space_mb = g_status.free_space_mb > 0 ? g_status.free_space_mb : 0;

	/* Clear untransferred flag when transfer starts */
	if (g_status.transferring) {
		g_has_untransferred = false;
	}

	/* Runs on the caller's thread (battery poll on the system workqueue):
	 * only mutate state here and ask the display thread to redraw. */
	if (!was_charging && g_status.battery_charging) {
		/* Charging just started, show status bar briefly */
		display_post_event(UI_EVENT_STATUS_SHOW);
	} else if (g_ui_state == UI_STATE_STATUS_BAR) {
		display_post_event(UI_EVENT_STATUS_REFRESH);
	}

	return 0;
}

void display_clear_untransferred(void)
{
	g_has_untransferred = false;
}

void display_mark_untransferred(void)
{
	g_has_untransferred = true;
}

void display_check_untransferred(void)
{
	bool had = g_has_untransferred;

	/* Idle power-gate: an unmounted card answers nothing — keep the
	 * previous value instead of flipping the indicator off. */
	if (!storage_is_mounted()) {
		return;
	}
	g_has_untransferred = storage_has_unsynced_sessions();
	if (had != g_has_untransferred && g_ui_state == UI_STATE_STATUS_BAR) {
		display_post_event(UI_EVENT_STATUS_REFRESH);
	}
}

void display_set_transferring(bool transferring)
{
	g_status.transferring = transferring;

	if (!transferring) {
		/* Transfer finished: re-read the truth from the card (it was
		 * just mounted for the transfer — safe here). Other sessions
		 * may still be unsynced; a blind clear lied about that. */
		g_has_untransferred = storage_has_unsynced_sessions();
	}

	/* A transfer does not wake the screen -- the phone that asked for it
	 * shows the progress. A status bar that is already up picks up the icon. */
	if (g_ui_state == UI_STATE_STATUS_BAR) {
		display_post_event(UI_EVENT_STATUS_REFRESH);
	}
}

void display_notify_wifi(bool on)
{
	g_status.wifi_running = on;

	if (on) {
		if (g_ui_state == UI_STATE_OFF || g_ui_state == UI_STATE_STATUS_BAR) {
			display_post_event(UI_EVENT_WIFI_ON);
		}
	} else if (g_ui_state == UI_STATE_STATUS_BAR) {
		display_post_event(UI_EVENT_WIFI_OFF);
	}
}

void display_notify_usb_mode(bool on)
{
	if (on) {
		if (g_ui_state == UI_STATE_OFF || g_ui_state == UI_STATE_STATUS_BAR) {
			display_post_event(UI_EVENT_USB_MODE_ON);
		}
	} else if (g_ui_state == UI_STATE_STATUS_BAR) {
		display_post_event(UI_EVENT_USB_MODE_OFF);
	}
}

int display_set_recording(bool recording, bool enhanced_mode)
{
	ARG_UNUSED(enhanced_mode);
	g_recording = recording;

	return 0;
}

int display_turn_off(void)
{
	clear_screen(display_buffer);
	flush_display();
	set_ui_state(UI_STATE_OFF);
	return 0;
}

int clip_display_set_brightness(uint8_t brightness)
{
	if (!display_dev) {
		return -ENODEV;
	}
	return display_set_brightness(display_dev, brightness);
}

void display_set_ota_progress(uint8_t percent)
{
	if (percent > 100) {
		percent = 100;
	}

	if (percent != g_ota_percent) {
		g_ota_percent = percent;
		/* Re-render if currently showing OTA progress */
		if (g_ui_state == UI_STATE_OTA_PROGRESS) {
			render_current_state();
		}
	}
}

static void post_prompt(const char *headline, const char *reason)
{
	if (!headline || !reason) {
		return;
	}
	set_prompt(headline, reason);
	display_post_event(UI_EVENT_ERROR_SHOW);
}

void display_post_error(const char *headline, const char *reason)
{
	haptic_play_pattern(HAPTIC_ALERT);
	post_prompt(headline, reason);
}

void display_post_notice(const char *headline, const char *reason)
{
	post_prompt(headline, reason);
}

/* =============================================================================
 * Boot Animation
 * ============================================================================= */

static const uint8_t boot_font_8x16[95][16] = {
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ' ' */
	{0x00, 0x00, 0x18, 0x3C, 0x3C, 0x3C, 0x18, 0x18, 0x18, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00}, /* '!' */
	{0x00, 0x66, 0x66, 0x66, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* '"' */
	{0x00, 0x00, 0x00, 0x6C, 0x6C, 0xFE, 0x6C, 0x6C, 0x6C, 0xFE, 0x6C, 0x6C, 0x00, 0x00, 0x00, 0x00}, /* '#' */
	{0x18, 0x18, 0x7C, 0xC6, 0xC2, 0xC0, 0x7C, 0x06, 0x06, 0x86, 0xC6, 0x7C, 0x18, 0x18, 0x00, 0x00}, /* '$' */
	{0x00, 0x00, 0x00, 0x00, 0xC2, 0xC6, 0x0C, 0x18, 0x30, 0x60, 0xC6, 0x86, 0x00, 0x00, 0x00, 0x00}, /* '%' */
	{0x00, 0x00, 0x38, 0x6C, 0x6C, 0x38, 0x76, 0xDC, 0xCC, 0xCC, 0xCC, 0x76, 0x00, 0x00, 0x00, 0x00}, /* '&' */
	{0x00, 0x30, 0x30, 0x30, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ''' */
	{0x00, 0x00, 0x0C, 0x18, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x18, 0x0C, 0x00, 0x00, 0x00, 0x00}, /* '(' */
	{0x00, 0x00, 0x30, 0x18, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x18, 0x30, 0x00, 0x00, 0x00, 0x00}, /* ')' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x3C, 0xFF, 0x3C, 0x66, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* '*' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x7E, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* '+' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x18, 0x30, 0x00, 0x00, 0x00}, /* ',' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* '-' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00}, /* '.' */
	{0x00, 0x00, 0x00, 0x00, 0x02, 0x06, 0x0C, 0x18, 0x30, 0x60, 0xC0, 0x80, 0x00, 0x00, 0x00, 0x00}, /* '/' */
	{0x00, 0x00, 0x38, 0x6C, 0xC6, 0xC6, 0xD6, 0xD6, 0xC6, 0xC6, 0x6C, 0x38, 0x00, 0x00, 0x00, 0x00}, /* '0' */
	{0x00, 0x00, 0x18, 0x38, 0x78, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x7E, 0x00, 0x00, 0x00, 0x00}, /* '1' */
	{0x00, 0x00, 0x7C, 0xC6, 0x06, 0x0C, 0x18, 0x30, 0x60, 0xC0, 0xC6, 0xFE, 0x00, 0x00, 0x00, 0x00}, /* '2' */
	{0x00, 0x00, 0x7C, 0xC6, 0x06, 0x06, 0x3C, 0x06, 0x06, 0x06, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* '3' */
	{0x00, 0x00, 0x0C, 0x1C, 0x3C, 0x6C, 0xCC, 0xFE, 0x0C, 0x0C, 0x0C, 0x1E, 0x00, 0x00, 0x00, 0x00}, /* '4' */
	{0x00, 0x00, 0xFE, 0xC0, 0xC0, 0xC0, 0xFC, 0x06, 0x06, 0x06, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* '5' */
	{0x00, 0x00, 0x38, 0x60, 0xC0, 0xC0, 0xFC, 0xC6, 0xC6, 0xC6, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* '6' */
	{0x00, 0x00, 0xFE, 0xC6, 0x06, 0x06, 0x0C, 0x18, 0x30, 0x30, 0x30, 0x30, 0x00, 0x00, 0x00, 0x00}, /* '7' */
	{0x00, 0x00, 0x7C, 0xC6, 0xC6, 0xC6, 0x7C, 0xC6, 0xC6, 0xC6, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* '8' */
	{0x00, 0x00, 0x7C, 0xC6, 0xC6, 0xC6, 0x7E, 0x06, 0x06, 0x06, 0x0C, 0x78, 0x00, 0x00, 0x00, 0x00}, /* '9' */
	{0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ':' */
	{0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x18, 0x18, 0x30, 0x00, 0x00, 0x00, 0x00}, /* ';' */
	{0x00, 0x00, 0x00, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x30, 0x18, 0x0C, 0x06, 0x00, 0x00, 0x00, 0x00}, /* '<' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* '=' */
	{0x00, 0x00, 0x00, 0x60, 0x30, 0x18, 0x0C, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x00, 0x00, 0x00, 0x00}, /* '>' */
	{0x00, 0x00, 0x7C, 0xC6, 0xC6, 0x0C, 0x18, 0x18, 0x18, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00}, /* '?' */
	{0x00, 0x00, 0x00, 0x7C, 0xC6, 0xC6, 0xDE, 0xDE, 0xDE, 0xDC, 0xC0, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* '@' */
	{0x00, 0x00, 0x10, 0x38, 0x6C, 0xC6, 0xC6, 0xFE, 0xC6, 0xC6, 0xC6, 0xC6, 0x00, 0x00, 0x00, 0x00}, /* 'A' */
	{0x00, 0x00, 0xFC, 0x66, 0x66, 0x66, 0x7C, 0x66, 0x66, 0x66, 0x66, 0xFC, 0x00, 0x00, 0x00, 0x00}, /* 'B' */
	{0x00, 0x00, 0x3C, 0x66, 0xC2, 0xC0, 0xC0, 0xC0, 0xC0, 0xC2, 0x66, 0x3C, 0x00, 0x00, 0x00, 0x00}, /* 'C' */
	{0x00, 0x00, 0xF8, 0x6C, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x6C, 0xF8, 0x00, 0x00, 0x00, 0x00}, /* 'D' */
	{0x00, 0x00, 0xFE, 0x66, 0x62, 0x68, 0x78, 0x68, 0x60, 0x62, 0x66, 0xFE, 0x00, 0x00, 0x00, 0x00}, /* 'E' */
	{0x00, 0x00, 0xFE, 0x66, 0x62, 0x68, 0x78, 0x68, 0x60, 0x60, 0x60, 0xF0, 0x00, 0x00, 0x00, 0x00}, /* 'F' */
	{0x00, 0x00, 0x3C, 0x66, 0xC2, 0xC0, 0xC0, 0xDE, 0xC6, 0xC6, 0x66, 0x3A, 0x00, 0x00, 0x00, 0x00}, /* 'G' */
	{0x00, 0x00, 0xC6, 0xC6, 0xC6, 0xC6, 0xFE, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0x00, 0x00, 0x00, 0x00}, /* 'H' */
	{0x00, 0x00, 0x3C, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00, 0x00, 0x00, 0x00}, /* 'I' */
	{0x00, 0x00, 0x1E, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0xCC, 0xCC, 0xCC, 0x78, 0x00, 0x00, 0x00, 0x00}, /* 'J' */
	{0x00, 0x00, 0xE6, 0x66, 0x66, 0x6C, 0x78, 0x78, 0x6C, 0x66, 0x66, 0xE6, 0x00, 0x00, 0x00, 0x00}, /* 'K' */
	{0x00, 0x00, 0xF0, 0x60, 0x60, 0x60, 0x60, 0x60, 0x60, 0x62, 0x66, 0xFE, 0x00, 0x00, 0x00, 0x00}, /* 'L' */
	{0x00, 0x00, 0xC6, 0xEE, 0xFE, 0xFE, 0xD6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0x00, 0x00, 0x00, 0x00}, /* 'M' */
	{0x00, 0x00, 0xC6, 0xE6, 0xF6, 0xFE, 0xDE, 0xCE, 0xC6, 0xC6, 0xC6, 0xC6, 0x00, 0x00, 0x00, 0x00}, /* 'N' */
	{0x00, 0x00, 0x7C, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* 'O' */
	{0x00, 0x00, 0xFC, 0x66, 0x66, 0x66, 0x7C, 0x60, 0x60, 0x60, 0x60, 0xF0, 0x00, 0x00, 0x00, 0x00}, /* 'P' */
	{0x00, 0x00, 0x7C, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xD6, 0xDE, 0x7C, 0x0C, 0x0E, 0x00, 0x00}, /* 'Q' */
	{0x00, 0x00, 0xFC, 0x66, 0x66, 0x66, 0x7C, 0x6C, 0x66, 0x66, 0x66, 0xE6, 0x00, 0x00, 0x00, 0x00}, /* 'R' */
	{0x00, 0x00, 0x7C, 0xC6, 0xC6, 0x60, 0x38, 0x0C, 0x06, 0xC6, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* 'S' */
	{0x00, 0x00, 0x7E, 0x7E, 0x5A, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00, 0x00, 0x00, 0x00}, /* 'T' */
	{0x00, 0x00, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* 'U' */
	{0x00, 0x00, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0x6C, 0x38, 0x10, 0x00, 0x00, 0x00, 0x00}, /* 'V' */
	{0x00, 0x00, 0xC6, 0xC6, 0xC6, 0xC6, 0xD6, 0xD6, 0xD6, 0xFE, 0xEE, 0x6C, 0x00, 0x00, 0x00, 0x00}, /* 'W' */
	{0x00, 0x00, 0xC6, 0xC6, 0x6C, 0x7C, 0x38, 0x38, 0x7C, 0x6C, 0xC6, 0xC6, 0x00, 0x00, 0x00, 0x00}, /* 'X' */
	{0x00, 0x00, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00, 0x00, 0x00, 0x00}, /* 'Y' */
	{0x00, 0x00, 0xFE, 0xC6, 0x86, 0x0C, 0x18, 0x30, 0x60, 0xC2, 0xC6, 0xFE, 0x00, 0x00, 0x00, 0x00}, /* 'Z' */
	{0x00, 0x00, 0x3C, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x3C, 0x00, 0x00, 0x00, 0x00}, /* '[' */
	{0x00, 0x00, 0x00, 0x80, 0xC0, 0xE0, 0x70, 0x38, 0x1C, 0x0E, 0x06, 0x02, 0x00, 0x00, 0x00, 0x00}, /* '\\' */
	{0x00, 0x00, 0x3C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x3C, 0x00, 0x00, 0x00, 0x00}, /* ']' */
	{0x10, 0x38, 0x6C, 0xC6, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* '^' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00}, /* '_' */
	{0x30, 0x30, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* '`' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x0C, 0x7C, 0xCC, 0xCC, 0xCC, 0x76, 0x00, 0x00, 0x00, 0x00}, /* 'a' */
	{0x00, 0x00, 0xE0, 0x60, 0x60, 0x78, 0x6C, 0x66, 0x66, 0x66, 0x66, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* 'b' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x7C, 0xC6, 0xC0, 0xC0, 0xC0, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* 'c' */
	{0x00, 0x00, 0x1C, 0x0C, 0x0C, 0x3C, 0x6C, 0xCC, 0xCC, 0xCC, 0xCC, 0x76, 0x00, 0x00, 0x00, 0x00}, /* 'd' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x7C, 0xC6, 0xFE, 0xC0, 0xC0, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* 'e' */
	{0x00, 0x00, 0x38, 0x6C, 0x64, 0x60, 0xF0, 0x60, 0x60, 0x60, 0x60, 0xF0, 0x00, 0x00, 0x00, 0x00}, /* 'f' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x76, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x7C, 0x0C, 0xCC, 0x78, 0x00}, /* 'g' */
	{0x00, 0x00, 0xE0, 0x60, 0x60, 0x6C, 0x76, 0x66, 0x66, 0x66, 0x66, 0xE6, 0x00, 0x00, 0x00, 0x00}, /* 'h' */
	{0x00, 0x00, 0x18, 0x18, 0x00, 0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00, 0x00, 0x00, 0x00}, /* 'i' */
	{0x00, 0x00, 0x06, 0x06, 0x00, 0x0E, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x66, 0x66, 0x3C, 0x00}, /* 'j' */
	{0x00, 0x00, 0xE0, 0x60, 0x60, 0x66, 0x6C, 0x78, 0x78, 0x6C, 0x66, 0xE6, 0x00, 0x00, 0x00, 0x00}, /* 'k' */
	{0x00, 0x00, 0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00, 0x00, 0x00, 0x00}, /* 'l' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0xEC, 0xFE, 0xD6, 0xD6, 0xD6, 0xD6, 0xC6, 0x00, 0x00, 0x00, 0x00}, /* 'm' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0xDC, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x00, 0x00, 0x00, 0x00}, /* 'n' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x7C, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* 'o' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0xDC, 0x66, 0x66, 0x66, 0x66, 0x66, 0x7C, 0x60, 0x60, 0xF0, 0x00}, /* 'p' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x76, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x7C, 0x0C, 0x0C, 0x1E, 0x00}, /* 'q' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0xDC, 0x76, 0x66, 0x60, 0x60, 0x60, 0xF0, 0x00, 0x00, 0x00, 0x00}, /* 'r' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x7C, 0xC6, 0x60, 0x38, 0x0C, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00}, /* 's' */
	{0x00, 0x00, 0x10, 0x30, 0x30, 0xFC, 0x30, 0x30, 0x30, 0x30, 0x36, 0x1C, 0x00, 0x00, 0x00, 0x00}, /* 't' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x76, 0x00, 0x00, 0x00, 0x00}, /* 'u' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x00, 0x00, 0x00, 0x00}, /* 'v' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0xC6, 0xC6, 0xD6, 0xD6, 0xD6, 0xFE, 0x6C, 0x00, 0x00, 0x00, 0x00}, /* 'w' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0xC6, 0x6C, 0x38, 0x38, 0x38, 0x6C, 0xC6, 0x00, 0x00, 0x00, 0x00}, /* 'x' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0x7E, 0x06, 0x0C, 0xF8, 0x00}, /* 'y' */
	{0x00, 0x00, 0x00, 0x00, 0x00, 0xFE, 0xCC, 0x18, 0x30, 0x60, 0xC6, 0xFE, 0x00, 0x00, 0x00, 0x00}, /* 'z' */
	{0x00, 0x00, 0x0E, 0x18, 0x18, 0x18, 0x70, 0x18, 0x18, 0x18, 0x18, 0x0E, 0x00, 0x00, 0x00, 0x00}, /* '{' */
	{0x00, 0x00, 0x18, 0x18, 0x18, 0x18, 0x00, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00}, /* '|' */
	{0x00, 0x00, 0x70, 0x18, 0x18, 0x18, 0x0E, 0x18, 0x18, 0x18, 0x18, 0x70, 0x00, 0x00, 0x00, 0x00}, /* '}' */
	{0x00, 0x00, 0x76, 0xDC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* '~' */
};

static void draw_char_8x16(uint8_t *buf, char c, int x, int y)
{
	if (c < 32 || c > 126) {
		return;
	}
	const uint8_t *glyph = boot_font_8x16[c - 32];
	for (int row = 0; row < 16; row++) {
		uint8_t row_data = glyph[row];
		for (int col = 0; col < 8; col++) {
			if (row_data & (0x80 >> col)) {
				set_pixel_direct(buf, x + col, y + row);
			}
		}
	}
}

static void draw_string_8x16(uint8_t *buf, const char *str, int x, int y)
{
	int cur_x = x;

	while (*str && cur_x <= OLED_WIDTH - 8) {
		draw_char_8x16(buf, *str, cur_x, y);
		cur_x += 8;
		str++;
	}
}

static void display_start_ui(void)
{
	if (ble_is_bonded()) {
		set_ui_state(UI_STATE_STATUS_BAR);
		g_status_bar_start_ms = k_uptime_get();
		render_status_bar(display_buffer);
		flush_display();
		k_work_schedule(&display_timeout_work, K_MSEC(DISPLAY_STATUS_TIMEOUT_MS));
	} else {
		set_ui_state(UI_STATE_PAIRING_GUIDE);
		render_pairing_guide(display_buffer);
		flush_display();
		k_work_schedule(&display_timeout_work,
				K_MSEC(DISPLAY_PAIRING_GUIDE_TIMEOUT_MS));
	}
}

static K_THREAD_STACK_DEFINE(boot_anim_stack, 1024);
static struct k_thread boot_anim_thread_data;

static void boot_anim_thread_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	k_thread_name_set(k_current_get(), "boot_anim");

	if (!display_dev) {
		display_start_ui();
		return;
	}

	const char *text = "seeed studio";
	int num_chars = strlen(text);
	int char_adv = 7;
	int char_h = 16;
	int text_w = num_chars * char_adv;
	int text_x = (OLED_WIDTH - text_w) / 2;
	int text_y = (OLED_HEIGHT - char_h) / 2;
	int center_x = OLED_WIDTH / 2;
	int center_idx = num_chars / 2;
	int steps = center_idx;

	for (int step = 0; step <= steps; step++) {
		clear_screen(display_buffer);

		/* Shrinking vertical line */
		int line_h = 8 * (steps - step) / steps;
		if (line_h > 0) {
			int line_top = (OLED_HEIGHT - line_h) / 2;
			for (int y = line_top; y < line_top + line_h; y++) {
				set_pixel_direct(display_buffer, center_x - 1, y);
				set_pixel_direct(display_buffer, center_x, y);
			}
		}

		/* Reveal characters from center outward */
		for (int i = 0; i < step; i++) {
			int li = center_idx - 1 - i;
			int ri = center_idx + i;
			if (li >= 0) {
				draw_char_8x16(display_buffer, text[li],
					       text_x + li * char_adv,
					       text_y);
			}
			if (ri < num_chars) {
				draw_char_8x16(display_buffer, text[ri],
					       text_x + ri * char_adv,
					       text_y);
			}
		}

		flush_display();

		/* Haptic feedback synced with animation */
		if (step == 3) {
			haptic_set_motor(true);
		} else if (step == 4) {
			haptic_set_motor(false);
		} else if (step == 5) {
			haptic_set_motor(true);
		}

		k_msleep(step == 0 ? 300 : 60);
	}

	haptic_set_motor(false);

	/* Brief pause after full text */
	k_msleep(200);

	/* Start normal UI */
	display_start_ui();
}

void display_boot_animation_start(void)
{
	if (!display_dev) {
		display_start_ui();
		return;
	}

	k_thread_create(&boot_anim_thread_data, boot_anim_stack,
			K_THREAD_STACK_SIZEOF(boot_anim_stack),
			boot_anim_thread_fn, NULL, NULL, NULL,
			8, 0, K_NO_WAIT);
}
