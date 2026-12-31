/*
 * Copyright (c) 2025 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/audio/dmic.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/ring_buffer.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <nrfx_pdm.h>
#include <cmsis_core.h>

#include <opus.h>
#include <opus_types.h>

#ifdef CONFIG_SPEEXDSP
#include <speex/speex_preprocess.h>
#endif

#include "audio.h"
#include "battery.h"
#include "haptic.h"
#include "clip.h"
#include "config.h"
#include "clip_event.h"
#include "storage.h"
#include "transfer.h"
#include "ble.h"
#include "display.h"
#include "wifi.h"

LOG_MODULE_REGISTER(audio, CONFIG_CLIP_LOG_LEVEL);

/* Memory slab for DMIC buffers */
K_MEM_SLAB_DEFINE_STATIC(audio_mem_slab, AUDIO_BLOCK_SIZE, 32, 4);

/* DMIC device */
static const struct device *const dmic_dev = DEVICE_DT_GET(DT_ALIAS(dmic0));
static const struct device *mic_regulator =
	DEVICE_DT_GET(DT_NODELABEL(npm1300_ldo1));

/* PDM_EN: P1.14 controls TXS0104E level shifter VCCB (mic signal path) */
static const struct gpio_dt_spec pdm_en_gpio = {
	.port = DEVICE_DT_GET(DT_NODELABEL(gpio1)),
	.pin = 14,
	.dt_flags = GPIO_ACTIVE_HIGH,
};

/* PCM stream configuration for DMIC */
static struct pcm_stream_cfg audio_stream = {
    .pcm_rate = AUDIO_SAMPLE_RATE,
    .pcm_width = AUDIO_SAMPLE_BITS,
    .block_size = AUDIO_BLOCK_SIZE,
    .mem_slab = &audio_mem_slab,
};

/* DMIC configuration */
static struct dmic_cfg audio_cfg = {
    .io = {
        .min_pdm_clk_freq = 1280000,
        .max_pdm_clk_freq = 1280000,
        .min_pdm_clk_dc = 40,
        .max_pdm_clk_dc = 60,
    },
    .streams = &audio_stream,
    .channel = {
        .req_num_streams = 1,
        .req_num_chan = AUDIO_CHANNELS,
    },
};

/* Buffer for processed audio */
static int16_t processed_buffer[AUDIO_OPUS_FRAME_SIZE];

/* Recording state */
static bool recording_active = false;
/* True from audio_start_common's sem-give until the audio thread finishes
 * (or skips) audio_start_recording_internal — the window where the state
 * machine says RECORDING but recording_active is still false and a STOP
 * must reach audio_stop_recording's pending-start path, not be gated out.
 * That window is long: the start waits for the haptic buzz to end and for
 * the mic, encoder and DMIC to settle. It is cleared ONLY when the init is
 * done (or skipped, or failed). Clearing it at dequeue, as it once was,
 * left the whole init with both flags false: the dispatcher's STOP gate
 * committed IDLE without stopping anything and the microphone went on
 * recording with the device showing IDLE. */
static volatile bool start_pending;
/* True while the audio thread is inside audio_start_recording_internal():
 * the mic, the codec and the CPU boost are being acquired, so a STOP must
 * wait for the unwind rather than return at once. */
static volatile bool start_in_init;
static enum audio_mode current_mode = AUDIO_MODE_MERGE;
static bool current_no_dsp = false;
static int opus_channels = 1;

/* Start requests travel with their own parameters and a generation
 * number. A plain "flag + semaphore" protocol could not cancel a start that
 * was already queued: a STOP in the start window only set stop_requested,
 * the next START cleared it again, and the leftover token then started a
 * recording nobody had asked for — the state machine said IDLE while the
 * mic kept writing to the card ("zombie recording", CLIP-015-001). Now
 * every START and every STOP bumps start_gen; the audio thread drops queued
 * requests whose generation is not the current one, and initialises from
 * the request's own parameters instead of globals a newer START may have
 * overwritten. */
struct audio_start_req {
    uint32_t gen;
    enum audio_mode mode;
    bool persists;
    bool no_dsp;
    char session_id[STORAGE_SESSION_ID_LEN];
};

K_MSGQ_DEFINE(audio_start_q, sizeof(struct audio_start_req), 4, 4);
static volatile uint32_t start_gen;

/* Mutex for protecting recording state */
static K_MUTEX_DEFINE(audio_state_mutex);

/* Stop request flag */
static volatile bool stop_requested = false;

/* Semaphore: audio thread signals when stop cleanup is done */
static struct k_sem stop_done_sem;

/* Pause state */
static volatile bool pause_requested = false;
static volatile bool is_paused = false;

/* Current session ID */
static char current_session_id[32] = {0};
static uint32_t recording_frame_count = 0;

/* Storage integration */
static struct storage_file current_storage_file = {0};
/* Count only files actually opened in this recording. */
static uint32_t files_created;
static atomic_t finalizing;
static bool poweroff_pending; /* protected by audio_state_mutex */

/* False for RTC sessions: the pipeline runs but nothing is written to the
 * SD card (no session dir, no segment files, no session.json on stop). */
static bool session_persists = true;

/* Audio energy level (0-10) for visualization */
static uint8_t audio_energy_level = 0;
/* The same frame's level for the OLED waveform: 0-100, linear in dB. */
static uint8_t audio_energy_fine = 0;
static uint8_t audio_energy_history[13];  /* History for trend display */
static int audio_energy_history_index = 0;
static bool audio_energy_history_filled = false;
static K_MUTEX_DEFINE(audio_energy_mutex);

/* Statistics */
static struct audio_stats stats = {0};
static uint64_t encode_time_total_us = 0;
static uint64_t dsp_time_total_us = 0;

/* Hand-rolled AGC / high-pass filter state (MERGE mode). Reset on each
 * new recording to avoid stale gain from a loud prior session. */
static int32_t agc_hp_x1 = 0;
static int32_t agc_envelope = 0;
static int32_t agc_gain_q8 = 256;

/* CPU cycle counter helpers (DWT->CYCCNT at 128 MHz) */
#define CPU_FREQ_HZ 128000000
static inline uint32_t cyc_to_us(uint32_t cycles)
{
	return (uint32_t)((uint64_t)cycles * 1000000ULL / CPU_FREQ_HZ);
}
static inline uint32_t cyc_start(void) { return DWT->CYCCNT; }
static inline uint32_t cyc_end(uint32_t start) { return DWT->CYCCNT - start; }

/* Data callback */
static audio_data_callback_t data_callback = NULL;
static void *data_callback_user_data = NULL;

/* Audio recording thread */
K_THREAD_STACK_DEFINE(audio_thread_stack, CONFIG_CLIP_AUDIO_STACK_SIZE);
static struct k_thread audio_thread_data;
static k_tid_t audio_thread_id;

/* Opus encoder state */
static OpusEncoder *opus_encoder = NULL;

#ifdef CONFIG_SPEEXDSP
/* SpeexDSP preprocessor state */
static SpeexPreprocessState *speex_pp = NULL;
static bool speex_enabled = false;

/* Cached SpeexDSP parameters for reinit detection */
static struct {
    uint8_t noise_suppress;
    bool dereverb_enabled;
    bool initialized;
} dsp_params = {0};
#endif

/* Cached encoder parameters for reinit detection */
static struct {
    uint32_t bitrate;
    uint8_t complexity;
    int channels;
    bool initialized;
} encoder_params = {0};

/* Forward declarations */
static int init_opus_encoder(void);
static void cleanup_opus_encoder(void);
static bool encoder_params_changed(void);
#ifdef CONFIG_SPEEXDSP
static int init_speex_preprocessor(void);
static void cleanup_speex_preprocessor(void);
static bool dsp_params_changed(void);
#endif
static int16_t *process_pcm_frame(int16_t *stereo_input, int frame_size);
static int mic_power_on(void);
static int mic_power_off(void);
static int audio_start_recording_internal(enum audio_mode mode);
static int audio_stop_recording_internal(void);
static void start_writer(bool enhanced);
static void calculate_energy_level(int16_t *pcm_data, int frame_size);
static void dmic_flush_initial(void);

/* One 20 ms Opus frame. Keep AUDIO_MAX_PACKET_SIZE for legacy file reads. */
BUILD_ASSERT(AUDIO_FRAME_MS == 20);
#ifdef CONFIG_CLIP_COMPACT_SPEEXDSP
BUILD_ASSERT(AUDIO_OPUS_FRAME_SIZE == 320);
#endif
static uint8_t opus_packet[1275];

int audio_init(void)
{
    int ret;

    if (!device_is_ready(dmic_dev)) {
        LOG_ERR("dmic not ready");
        return -ENODEV;
    }

    /* Initialize audio parameters from loaded config */
    struct clip_context *c = clip_get_context();
    current_mode = AUDIO_MODE_MERGE;  /* Both modes use merge (L+R → mono) */

    /* Set channels */
    if (current_mode == AUDIO_MODE_STEREO) {
        opus_channels = 2;
    } else {
        opus_channels = 1;
    }

    /* Configure channel map */
    audio_cfg.channel.req_chan_map_lo = dmic_build_channel_map(0, 0, PDM_CHAN_LEFT);
    audio_cfg.channel.req_chan_map_lo |= dmic_build_channel_map(1, 0, PDM_CHAN_RIGHT);

    /* Configure DMIC */
    ret = dmic_configure(dmic_dev, &audio_cfg);
    if (ret < 0) {
        LOG_ERR("dmic_cfg: %d", ret);
        return ret;
    }

    /* Set microphone gain - 0x48 = +16 dB for balanced near/far-field
     * (PDM GAINL/GAINR: 0.5 dB steps around the 0x28 reset value, i.e. 0 dB) */
#ifdef NRF_PDM0_S
    nrf_pdm_gain_set(NRF_PDM0_S, 0x48, 0x48);
#else
    nrf_pdm_gain_set(NRF_PDM0_NS, 0x48, 0x48);
#endif

    /* Initialize stop-done semaphore */
    k_sem_init(&stop_done_sem, 0, 1);

    /* Start audio recording thread */
    audio_thread_id = k_thread_create(&audio_thread_data,
                      audio_thread_stack,
                      CONFIG_CLIP_AUDIO_STACK_SIZE,
                      audio_recording_thread,
                      NULL, NULL, NULL,
                      CONFIG_CLIP_AUDIO_THREAD_PRIORITY, 0, K_NO_WAIT);
    if (!audio_thread_id) {
        LOG_ERR("Failed to create audio thread");
        return -ENOMEM;
    }
    k_thread_name_set(&audio_thread_data, "audio_rec");

    return 0;
}

void audio_cleanup(void)
{
    audio_stop_recording();
}

/* The session id is the start time in whole seconds (the uptime while no
 * time was ever set), and it has to be unique. Two recordings that begin in
 * the same second -- a stop in the start window followed by a start -- used
 * to share one session tree, and the second wrote over the first. So an id
 * is never at or before the last one of this boot while the clock stands
 * still, and never one that is already on the card: after a power cycle the
 * clock restarts at its last saved second. */
static char last_session_id[15];

/* Seconds since the epoch of a date id (days_from_civil), to tell a clock
 * that was set back a little from one that was set to another time: more
 * than two minutes back is a new time, and it is followed again -- the
 * phone corrected a wrong clock, and the recordings should carry it. */
static int64_t session_id_seconds(const char *id)
{
    int64_t year = (id[0] - '0') * 1000 + (id[1] - '0') * 100 + (id[2] - '0') * 10 + id[3] - '0';
    int64_t month = (id[4] - '0') * 10 + id[5] - '0';
    int64_t day = (id[6] - '0') * 10 + id[7] - '0';
    int64_t era, yoe, doy, doe;

    year -= month <= 2;
    era = (year >= 0 ? year : year - 399) / 400;
    yoe = year - era * 400;
    doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (era * 146097 + doe - 719468) * 86400 +
           ((id[8] - '0') * 10 + id[9] - '0') * 3600 +
           ((id[10] - '0') * 10 + id[11] - '0') * 60 +
           (id[12] - '0') * 10 + id[13] - '0';
}

/* One second later. An id that is not a date (no time was ever set) just
 * counts on. */
static void session_id_next_second(char *id)
{
    static const uint8_t days_in_month[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    uint32_t year = (id[0] - '0') * 1000 + (id[1] - '0') * 100 + (id[2] - '0') * 10 + id[3] - '0';
    uint32_t month = (id[4] - '0') * 10 + id[5] - '0';
    uint32_t day = (id[6] - '0') * 10 + id[7] - '0';
    uint32_t hour = (id[8] - '0') * 10 + id[9] - '0';
    uint32_t minute = (id[10] - '0') * 10 + id[11] - '0';
    uint32_t second = (id[12] - '0') * 10 + id[13] - '0';
    bool leap;
    uint32_t last_day;

    if (id[0] == '0') {
        for (int i = 13; i >= 0; i--) {
            if (id[i] < '9') {
                id[i]++;
                return;
            }
            id[i] = '0';
        }
        return;
    }

    second++;
    if (second > 59) {
        second = 0;
        minute++;
    }
    if (minute > 59) {
        minute = 0;
        hour++;
    }
    if (hour > 23) {
        hour = 0;
        day++;
    }
    leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    if (month < 1 || month > 12) {
        return;
    }
    last_day = days_in_month[month - 1] + (month == 2 && leap);
    if (day > last_day) {
        day = 1;
        month++;
    }
    if (month > 12) {
        month = 1;
        year++;
    }
    snprintf(id, 15, "%04u%02u%02u%02u%02u%02u", year, month, day, hour, minute, second);
}

static void generate_session_id(char *id, size_t size)
{
    uint16_t year;
    uint8_t month, day, hour, min, sec;

    /* Always 14 digits */
    if (clip_get_current_time(&year, &month, &day, &hour, &min, &sec)) {
        /* Time synchronized: YYYYMMDDHHMMSS */
        snprintf(id, size, "%04d%02d%02d%02d%02d%02d",
            year, month, day, hour, min, sec);
    } else {
        /* Time not set: use 0 + uptime */
        snprintf(id, size, "0%013u", (uint32_t)(k_uptime_get() / 1000));
        LOG_DBG("time unset, using uptime session id");
    }

    /* Newer than the last id of this boot: the same kind of id (a date or
     * the uptime), and the clock not set to another time. */
    if (last_session_id[0] != '\0' && last_session_id[0] == id[0] &&
        strcmp(id, last_session_id) <= 0 &&
        (id[0] == '0' ||
         session_id_seconds(last_session_id) - session_id_seconds(id) <= 120)) {
        strcpy(id, last_session_id);
        session_id_next_second(id);
    }

    /* Not one that is already on the card. */
    for (int tries = 0; tries < 60 && storage_session_exists(id); tries++) {
        session_id_next_second(id);
    }

    strcpy(last_session_id, id);
}

/* Common start path for recording and RTC sessions. Recording persists
 * segments to the SD card; RTC delivers encoded frames through the data
 * callback only and never touches storage. */
static int audio_start_common(enum audio_mode mode, bool persists)
{
    struct clip_context *c = clip_get_context();
    int ret;

    /* Lock to protect session_id and state variables */
    k_mutex_lock(&audio_state_mutex, K_FOREVER);

    if (poweroff_pending || recording_active || atomic_get(&finalizing)) {
        k_mutex_unlock(&audio_state_mutex);
        LOG_WRN("Recording active or still closing");
        return -EBUSY;
    }

    session_persists = persists;

    /* Store mode for audio thread */
    current_mode = mode;
    if (current_mode == AUDIO_MODE_STEREO) {
        opus_channels = 2;
    } else {
        opus_channels = 1;
    }

    if (persists) {
        current_session_id[0] = '\0';
    } else {
        generate_session_id(current_session_id, sizeof(current_session_id));
    }

    /* Reset counters */
    recording_frame_count = 0;
    stop_requested = false;
    start_pending = true;
    k_sem_reset(&stop_done_sem);

    /* The stats belong to the session being started, not to the previous
     * one: a STOP that lands in the start window reports them, and it used
     * to answer with the last recording's duration and size. */
    stats.recording_time_ms = 0;
    stats.frames_encoded = 0;
    stats.total_bytes = 0;
    stats.file_count = 0;
    stats.storage_error = 0;

    /* Hand the request (with its parameters) to the audio thread.
     * RTC beside Wi-Fi bypasses SpeexDSP (~36 KB) so the Opus encoder fits
     * in the 70.9 KB heap alongside AP (~18 KB free) or STA (~33 KB free). */
    struct audio_start_req req = {
        .gen = ++start_gen,
        .mode = mode,
        .persists = persists,
        .no_dsp = !persists && (wifi_ap_is_running() || wifi_on_pending()),
    };
    strncpy(req.session_id, current_session_id, sizeof(req.session_id) - 1);
    ret = k_msgq_put(&audio_start_q, &req, K_NO_WAIT);
    if (ret != 0) {
        start_pending = false;
        k_mutex_unlock(&audio_state_mutex);
        LOG_ERR("start queue full");
        return -ENOMSG;
    }
    k_mutex_unlock(&audio_state_mutex);
    return 0;
}

/* The dispatcher serializes START and STOP. It owns card preparation until
 * file_ready, while the audio thread owns DMIC, Opus and the prefix buffer.
 * No file handle crosses this boundary before the semaphore hand-off. */
static K_SEM_DEFINE(mic_ready, 0, 1);
static K_SEM_DEFINE(file_ready, 0, 1);
static K_SEM_DEFINE(start_complete, 0, 1);
static int mic_result, file_result, start_result;

static int prepare_first_file(enum audio_mode mode)
{
    int rc = storage_prepare_recording();

    k_sem_take(&mic_ready, K_FOREVER);
    if (rc || mic_result) {
        return rc ? rc : mic_result;
    }

    /* Resolve collisions only after the card is mounted. */
    k_mutex_lock(&audio_state_mutex, K_FOREVER);
    generate_session_id(current_session_id, sizeof(current_session_id));
    k_mutex_unlock(&audio_state_mutex);
    bool stereo = mode == AUDIO_MODE_STEREO;
    rc = storage_create_session(current_session_id, stereo ? 2 : 1,
                                AUDIO_SAMPLE_RATE, stereo ? "stereo" : "mono");
    if (rc) {
        return rc;
    }
    rc = storage_create_file(&current_storage_file, current_session_id, 1);
    if (rc) {
        storage_abort_session(current_session_id);
    }
    return rc;
}

int audio_start_recording(enum audio_mode mode)
{
    int64_t started = k_uptime_get();
    mic_result = -EINPROGRESS;
    int rc = audio_start_common(mode, true);

    if (rc) {
        return rc;
    }
    storage_card_hold();
    file_result = prepare_first_file(mode);
    k_sem_give(&file_ready);
    k_sem_take(&start_complete, K_FOREVER);
    storage_card_release();
    LOG_INF("Recording start %u ms, %u prefix frames, result %d",
            (uint32_t)(k_uptime_get() - started), recording_frame_count, start_result);
    return start_result;
}

int audio_start_rtc(void)
{
    /* RTC: encoded frames go to the stream queue, never to the SD card */
    return audio_start_common(AUDIO_MODE_MERGE, false);
}

/* Shutdown can race START or a STOP already waiting on stop_done_sem.
 * Do not steal that caller's semaphore. Once capture starts, request its
 * normal stop and wait through the file and metadata close. */
int audio_prepare_poweroff(void)
{
    int64_t deadline = k_uptime_get() + 30000; /* Allow slow SD close within the 60 s shutdown guard. */

    for (;;) {
        k_mutex_lock(&audio_state_mutex, K_FOREVER);
        poweroff_pending = true;
        bool busy = start_pending || start_in_init || recording_active ||
                    atomic_get(&finalizing);
        if (recording_active) {
            stop_requested = true;
        }
        k_mutex_unlock(&audio_state_mutex);
        if (!busy) {
            return 0;
        }
        if (k_uptime_get() >= deadline) {
            return -ETIMEDOUT;
        }
        k_msleep(20);
    }
}

void audio_cancel_poweroff(void)
{
    k_mutex_lock(&audio_state_mutex, K_FOREVER);
    poweroff_pending = false;
    k_mutex_unlock(&audio_state_mutex);
}

int audio_stop_recording(void)
{
    bool in_init;

    k_mutex_lock(&audio_state_mutex, K_FOREVER);

    /* Bumping the generation cancels any start still queued (the audio
     * thread drops requests with a stale generation) and marks the one
     * being initialised as stopped. */
    start_gen++;

    if (!recording_active) {
        /* Recording not yet active: a start is queued or the audio thread
         * is still inside its init. Either way the request is cancelled by
         * the generation bump above. */
        in_init = start_in_init;
        stop_requested = true;
        start_pending = false;
        k_mutex_unlock(&audio_state_mutex);

        if (in_init) {
            /* The init has acquired (or is acquiring) the mic, the codec
             * and the CPU boost, and it unwinds only when it notices the
             * stop. Wait for that, as a stop of a running recording waits
             * for its cleanup: when STOP returns, the heap and the mic are
             * free and the next START or WiFi bring-up cannot hit "busy". */
            if (k_sem_take(&stop_done_sem, K_MSEC(5000)) != 0) {
                LOG_WRN("audio stop timeout (start in progress)");
                return -ETIMEDOUT;
            }
        }
        return 0;
    }

    /* Set stop request flag - audio thread will handle cleanup.
     * Pause polling loop checks stop_requested, so no semaphore needed.
     */
    stop_requested = true;

    k_mutex_unlock(&audio_state_mutex);

    /* Wait for audio thread to finish cleanup (file close + sync on slow SD) */
    if (k_sem_take(&stop_done_sem, K_MSEC(5000)) != 0) {
        LOG_WRN("audio stop timeout (slow SD?)");
        return -ETIMEDOUT;
    }

    return 0;
}

int audio_pause_recording(void)
{
    k_mutex_lock(&audio_state_mutex, K_FOREVER);

    if (!recording_active || is_paused) {
        k_mutex_unlock(&audio_state_mutex);
        return 0;
    }

    /* Set pause request flag */
    pause_requested = true;
    k_mutex_unlock(&audio_state_mutex);
    return 0;
}

int audio_resume_recording(void)
{
    k_mutex_lock(&audio_state_mutex, K_FOREVER);

    if (!recording_active || !is_paused) {
        k_mutex_unlock(&audio_state_mutex);
        return 0;
    }

    /* Clear paused state - audio thread's polling loop will detect this */
    is_paused = false;
    k_mutex_unlock(&audio_state_mutex);
    return 0;
}

bool audio_is_recording(void)
{
    k_mutex_lock(&audio_state_mutex, K_FOREVER);
    bool is_active = recording_active;
    k_mutex_unlock(&audio_state_mutex);

    return is_active;
}

bool audio_session_is_rtc(void)
{
    k_mutex_lock(&audio_state_mutex, K_FOREVER);
    bool is_rtc = recording_active && !session_persists;
    k_mutex_unlock(&audio_state_mutex);

    return is_rtc;
}

int audio_add_bookmark_with_offset(uint32_t *offset)
{
    if (!audio_is_recording() || !session_persists) {
        return -EINVAL;
    }
    uint32_t seconds = audio_recording_elapsed_sec();
    int rc = storage_add_bookmark(current_session_id, seconds);
    if (!rc && offset) {
        *offset = seconds;
    }
    return rc;
}

int audio_add_bookmark(void)
{
    return audio_add_bookmark_with_offset(NULL);
}

uint32_t audio_recording_elapsed_sec(void)
{
	/* Read the frame count, a single word, not the 64-bit time the audio
	 * thread updates in two stores: this runs on the display thread. */
	return (uint32_t)((uint64_t)stats.frames_encoded * AUDIO_FRAME_MS / 1000U);
}

int audio_get_stats(struct audio_stats *stats_out)
{
    if (!stats_out) {
        return -EINVAL;
    }

    /* Calculate average if recording stopped */
    if (!recording_active && stats.frames_encoded > 0) {
        stats.encode_time_avg_us = (uint32_t)(encode_time_total_us / stats.frames_encoded);
    }

    memcpy(stats_out, &stats, sizeof(stats));
    return 0;
}

void audio_register_data_callback(audio_data_callback_t callback, void *user_data)
{
    data_callback = callback;
    data_callback_user_data = user_data;
}

uint32_t audio_thread_stack_free(void)
{
    size_t unused = 0;

    if (audio_thread_id == NULL ||
        k_thread_stack_space_get(audio_thread_id, &unused) != 0) {
        return 0;
    }
    return (uint32_t)unused;
}

const char *audio_get_session_id(void)
{
    k_mutex_lock(&audio_state_mutex, K_FOREVER);

    /* RTC publishes its ID before capture. SD resolves it after mount. */
    if (current_session_id[0] == '\0') {
        k_mutex_unlock(&audio_state_mutex);
        return NULL;
    }

    /* Copy to static buffer for thread safety */
    static char session_id_copy[STORAGE_SESSION_ID_LEN];
    strncpy(session_id_copy, current_session_id, sizeof(session_id_copy) - 1);
    session_id_copy[sizeof(session_id_copy) - 1] = '\0';

    k_mutex_unlock(&audio_state_mutex);
    return session_id_copy;
}

bool audio_is_paused(void)
{
    k_mutex_lock(&audio_state_mutex, K_FOREVER);
    bool paused = is_paused;
    k_mutex_unlock(&audio_state_mutex);

    return paused;
}

bool audio_start_pending(void)
{
    k_mutex_lock(&audio_state_mutex, K_FOREVER);
    bool pending = start_pending;
    k_mutex_unlock(&audio_state_mutex);

    return pending;
}

/* The haptic motor's mechanical noise couples into the PDM mics; a
 * confirmation buzz that overlaps capture ends up recorded at the start of
 * the session. Wait (bounded) for any queued/running pattern to finish
 * before the mics are powered on. */
static void audio_wait_haptic_quiet(void)
{
	bool waited = false;

	for (int i = 0; i < 75 && haptic_is_busy() && !stop_requested; i++) {
		waited = true;
		k_sleep(K_MSEC(20));
	}
	if (waited) {
		/* Electrical off is not mechanical quiet: the eccentric-mass
		 * motor rings down after the GPIO deasserts and the residual
		 * vibration couples into the mics. Kept SHORT on purpose —
		 * recording-start content matters more than a perfectly clean
		 * first instant. Trade residual buzz vs lost audio here. */
		k_sleep(K_MSEC(50));
	}
}

/* Internal recording initialization */
/* Release the codec state in the system heap: the Opus encoder and the
 * SpeexDSP preprocessor. Called at a recording stop and when a start fails
 * after the codec was created. The state must not stay allocated between
 * recordings: the system heap is 70 KB, and with the state kept (~50 KB in
 * enhanced mode) WiFi could no longer be brought up -- "AP on fails after a
 * recording" (ap:req=-22, heap_free 19 KB instead of 69 KB). Re-creating
 * both at the next start costs a few ms. */
static void release_codec_state(void)
{
    cleanup_opus_encoder();
    encoder_params.initialized = false;
#ifdef CONFIG_SPEEXDSP
    cleanup_speex_preprocessor();
    speex_enabled = false;
    dsp_params.initialized = false;
#endif
}

/* Keep the oldest frames, in the same length-prefixed format as the file.
 * Reserve space for seven seconds including card wake, directory creation
 * and a slow first open. Only constrain Opus while waiting for the file. */
static int capture_prefix(void)
{
    const size_t target_frames = 7000 / AUDIO_FRAME_MS;
    size_t frames = 0;
    size_t capacity = 32768;
    uint8_t *prefix = NULL;
    size_t used = 0;
    int rc = 0;

    while (capacity >= 4096 && !(prefix = k_malloc(capacity))) {
        capacity /= 2;
    }
    /* Each slot includes its length header. Leave burst room for VBR at
     * the start. With 16 KiB the reserved payload is 40 B per 20 ms frame.
     * With less than 8 KiB favor usable speech over seven seconds of space. */
    size_t slot = capacity >= 32768 ? 82 : (capacity >= 16384 ? 42 : 22);
    size_t reserve_frames = capacity / slot;
    if (reserve_frames > target_frames) {
        reserve_frames = target_frames;
    }
    mic_result = 0;
    k_sem_give(&mic_ready);
    while (k_sem_take(&file_ready, K_NO_WAIT) != 0) {
        void *block;
        uint32_t size;

        if (!prefix || capacity - used < 22) {
            LOG_WRN("Recording prefix full after %u bytes", (unsigned)used);
            k_sem_take(&file_ready, K_FOREVER);
            break;
        }
        size_t remaining = frames < reserve_frames ? reserve_frames - frames - 1 : 0;
        size_t max_packet = capacity - used - remaining * slot - 2;
        if (max_packet > 1275) {
            max_packet = 1275;
        }
        rc = dmic_read(dmic_dev, 0, &block, &size, 200);
        if (rc < 0) {
            k_sem_take(&file_ready, K_FOREVER);
            break;
        }
        int len = -EIO;
        if (size == AUDIO_BLOCK_SIZE) {
            int16_t *pcm = process_pcm_frame(block, AUDIO_OPUS_FRAME_SIZE);
            len = opus_encode(opus_encoder, pcm, AUDIO_OPUS_FRAME_SIZE,
                              prefix + used + 2, max_packet);
        }
        k_mem_slab_free(&audio_mem_slab, block);
        if (len <= 0) {
            rc = -EIO;
            k_sem_take(&file_ready, K_FOREVER);
            break;
        }
        sys_put_le16(len, prefix + used);
        used += len + 2;
        frames++;
    }
    if (file_result) {
        rc = file_result;
    }
    for (size_t pos = 0; !rc && pos < used;) {
        uint16_t len = sys_get_le16(prefix + pos);
        rc = storage_write_frame(&current_storage_file, prefix + pos + 2, len);
        if (!rc) {
            stats.frames_encoded++;
            stats.total_bytes += len;
            recording_frame_count++;
        }
        pos += len + 2;
    }
    stats.recording_time_ms = (uint64_t)stats.frames_encoded * AUDIO_FRAME_MS;
    if (prefix) {
        k_free(prefix);
    }
    if (rc && !file_result) {
        int close_rc = storage_close_file(&current_storage_file);
        if (!close_rc && !recording_frame_count) {
            storage_abort_session(current_session_id);
        } else {
            storage_close_session(current_session_id, stats.recording_time_ms / 1000, 1);
        }
    }
    return rc;
}

static int audio_start_recording_internal(enum audio_mode mode)
{
	audio_wait_haptic_quiet();

    int ret;
    struct clip_context *c = clip_get_context();

    /* Ensure DWT cycle counter is enabled for timing measurement */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

    /* Reset statistics */
    memset(&stats, 0, sizeof(stats));
    stats.encode_time_min_us = UINT32_MAX;
    encode_time_total_us = 0;
    dsp_time_total_us = 0;

    /* Reset hand-rolled AGC / high-pass filter state */
    agc_hp_x1 = 0;
    agc_envelope = 0;
    agc_gain_q8 = 256;

    /* Reset file index */
    files_created = 0;

    /* Boost CPU to 128MHz for encoding, before mic power-on.
     * The 10ms mic stabilization delay also serves as CPU frequency
     * settling time.
     */
    clip_cpu_boost_acquire();

    /* Power on microphone with delay for stabilization */
    ret = mic_power_on();
    if (ret < 0) {
        LOG_ERR("power on microphone: %d", ret);
        clip_cpu_boost_release();
        return ret;
    }

    /* Initialize Opus encoder (only if not initialized or params changed) */
    ret = init_opus_encoder();
    if (ret < 0) {
        LOG_ERR("init Opus encoder: %d", ret);
        mic_power_off();
        clip_cpu_boost_release();
        return ret;
    }

#ifdef CONFIG_SPEEXDSP
    /* Initialize/Reinitialize SpeexDSP - enhanced mode only (bypassed when
     * RTC runs beside Wi-Fi so the system heap stays within budget). */
    if (!current_no_dsp && c->config.mode == MODE_ENHANCED && c->config.noise_suppress > 0) {
        speex_enabled = true;
        ret = init_speex_preprocessor();
        if (ret < 0) {
            LOG_WRN("SpeexDSP init failed: %d", ret);
            speex_enabled = false;
        }
    } else {
        /* STEREO mode or no noise suppression - cleanup DSP if exists */
        if (speex_enabled || speex_pp) {
            cleanup_speex_preprocessor();
            speex_enabled = false;
        }
    }
#endif

    /* Start DMIC */
    ret = dmic_trigger(dmic_dev, DMIC_TRIGGER_START);
    if (ret < 0) {
        LOG_ERR("start DMIC: %d", ret);
        mic_power_off();
        clip_cpu_boost_release();
        release_codec_state();
        return ret;
    }

    /* Discard initial frames to eliminate mic power-up pop */
    dmic_flush_initial();

    if (session_persists) {
        ret = capture_prefix();
        if (ret) {
            dmic_trigger(dmic_dev, DMIC_TRIGGER_STOP);
            mic_power_off();
            clip_cpu_boost_release();
            release_codec_state();
            return ret;
        }
        files_created = 1;
        start_writer(c->config.mode == MODE_ENHANCED);
    } else {
        memset(&current_storage_file, 0, sizeof(current_storage_file));
    }

    recording_active = true;
    battery_recording_started();
    is_paused = false;
    /* Only now is the start no longer pending: until this line a STOP must
     * take audio_stop_recording's pending-start path. */
    start_pending = false;

    LOG_INF("rec %ukbps %s", CONFIG_CLIP_ENHANCED_BITRATE / 1000, current_session_id);
    return 0;
}

static void report_storage_failure(int rc)
{
    if (stats.storage_error) {
        return;
    }
    stats.storage_error = rc;
    bool full = rc == -ENOSPC;

    LOG_ERR("Recording storage error: %d", rc);
    display_post_error("Rec Stopped", full ? "Storage Full" : "SD Error");
    ble_notify_event("storage", full ? "full" : "error");
}

/* Open a successor only when it has an actual packet. A STOP or
 * PAUSE at the boundary must not publish an empty trailing segment. */
static int persist_packet(const uint8_t *packet, size_t len, bool transferring)
{
    struct storage_file *file = &current_storage_file;
    if (!file->is_open) {
        int rc = storage_create_file(file, current_session_id, files_created + 1);
        if (rc) {
            return rc;
        }
        files_created++;
    }

    int rc = storage_write_frame(file, packet, len);
    if (rc) {
        return rc;
    }
    uint32_t seconds = transferring ? CLIP_AUDIO_SEGMENT_DURATION_SYNC :
                                     CLIP_AUDIO_SEGMENT_DURATION_NO_SYNC;
    if (file->frames_written >= seconds * (1000U / AUDIO_FRAME_MS)) {
        return storage_close_file(file);
    }
    return 0;
}

/* One producer and one consumer. A token publishes a complete record,
 * including the transfer mode at capture time. Zero length is a fence.
 * The writer never touches the file after acknowledging a fence until
 * the producer submits another packet. */
static struct ring_buf sd_packets;
static uint8_t *sd_buffer;
static K_SEM_DEFINE(sd_ready, 0, K_SEM_MAX_LIMIT);
static K_SEM_DEFINE(sd_space, 0, 1);
static K_SEM_DEFINE(sd_idle, 0, 1);
static atomic_t sd_error;

static void sd_writer(void *a, void *b, void *c)
{
    uint8_t packet[sizeof(opus_packet)];

    for (;;) {
        uint16_t header;
        k_sem_take(&sd_ready, K_FOREVER);
        ring_buf_get(&sd_packets, (uint8_t *)&header, sizeof(header));
        size_t len = header & 0x7fff;
        if (!len) {
            k_sem_give(&sd_idle);
            continue;
        }
        ring_buf_get(&sd_packets, packet, len);
        k_sem_give(&sd_space);
        /* After a failure, discard queued records up to the fence.
         * Never retry a possibly partial write or strand a blocked STOP. */
        if (!atomic_get(&sd_error)) {
            int rc = persist_packet(packet, len, header & 0x8000);
            if (rc) {
                atomic_set(&sd_error, rc);
            }
        }
    }
}

K_THREAD_DEFINE(sd_writer_tid, 5120, sd_writer, NULL, NULL, NULL,
                CONFIG_CLIP_AUDIO_THREAD_PRIORITY + 1, 0, 0);

/* The startup prefix has already been freed. At 32 kbps each 20 ms
 * record averages 80 bytes plus a two-byte header. Leave extra heap for
 * the enhanced DSP path. Durations vary with Opus VBR and heap pressure. */
static void start_writer(bool enhanced)
{
    static const uint16_t sizes_kib[] = {24, 20, 16, 14, 12, 8, 4};

    for (size_t i = 0; i < ARRAY_SIZE(sizes_kib); i++) {
        if (enhanced && sizes_kib[i] > 14) {
            continue;
        }
        size_t size = sizes_kib[i] * 1024U;
        sd_buffer = k_malloc(size);
        if (sd_buffer) {
            ring_buf_init(&sd_packets, size, sd_buffer);
            return;
        }
    }
    LOG_WRN("SD queue unavailable, writing inline");
}

static int queue_packet(const uint8_t *packet, size_t len, bool transferring)
{
    uint16_t header = len | (transferring ? 0x8000 : 0);

    if (len > sizeof(opus_packet)) {
        return -EMSGSIZE;
    }
    if (!sd_buffer) {
        return persist_packet(packet, len, transferring);
    }
    while (ring_buf_space_get(&sd_packets) < sizeof(header) + len) {
        k_sem_take(&sd_space, K_FOREVER);
    }
    if (len) {
        int rc = atomic_get(&sd_error);
        if (rc) {
            return rc;
        }
    }
    ring_buf_put(&sd_packets, (uint8_t *)&header, sizeof(header));
    if (len) {
        ring_buf_put(&sd_packets, packet, len);
    }
    k_sem_give(&sd_ready);
    return 0;
}

static int drain_packets(void)
{
    if (!sd_buffer) {
        return 0;
    }
    queue_packet(NULL, 0, false);
    k_sem_take(&sd_idle, K_FOREVER);
    return atomic_set(&sd_error, 0);
}

/* Internal stop function */
static int audio_stop_recording_internal(void)
{
    int ret;
    uint32_t duration_sec;

    if (!recording_active) {
        return 0;
    }

    /* A slow flush can outlast the dispatcher timeout. Keep a new
     * START from resetting counters or reusing this file meanwhile. */
    atomic_set(&finalizing, 1);
    recording_active = false;
    is_paused = false;

    /* Stop DMIC */
    ret = dmic_trigger(dmic_dev, DMIC_TRIGGER_STOP);
    if (ret < 0) {
        LOG_ERR("stop DMIC: %d", ret);
    }

    if (session_persists) {
        ret = drain_packets();
        k_free(sd_buffer);
        sd_buffer = NULL;
        if (ret) {
            report_storage_failure(ret);
        }
    }

    /* Close storage file if open */
    if (current_storage_file.is_open) {
        ret = storage_close_file(&current_storage_file);
        if (ret != 0) {
            report_storage_failure(ret);
        }
    }

    /* Calculate average encode time */
    if (stats.frames_encoded > 0) {
        stats.encode_time_avg_us = (uint32_t)(encode_time_total_us / stats.frames_encoded);
    }

    /* Close storage session — or remove it when not one frame was written:
     * a STOP that caught the start right after the file was created must not
     * leave an empty session (a 0-byte file) on the card. */
    if (session_persists && files_created > 0 && recording_frame_count == 0) {
        ret = storage_abort_session(current_session_id);
        if (ret != 0) {
            report_storage_failure(ret);
        }
    } else if (session_persists && files_created > 0) {
        duration_sec = stats.recording_time_ms / 1000;
        stats.file_count = files_created;
        ret = storage_close_session(current_session_id, duration_sec, files_created);
        if (ret != 0) {
            report_storage_failure(ret);
        }
    }

    /* Restore default for the next session */
    session_persists = true;

    /* Sync time baseline so reboot doesn't lose accumulated uptime */
    config_sync_time();

    /* Power off microphone to save power */
    mic_power_off();

    clip_cpu_boost_release();

    release_codec_state();

    return 0;
}

/* Audio recording thread */
void audio_recording_thread(void *p1, void *p2, void *p3)
{
    int ret;
    void *buffer = NULL;
    uint32_t size;
    uint16_t year;
    uint8_t month, day, hour, min, sec;
    int dmic_timeout_count = 0;  /* For DMIC recovery */

    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    while (true) {
        struct audio_start_req req;

        /* Wait for a start request (blocks here) */
        k_msgq_get(&audio_start_q, &req, K_FOREVER);

        /* Stale: a STOP (or a newer START) came after this request was
         * queued. Drop it — never start it. (start_pending stays as it is:
         * a newer request may still be queued, and the STOP that made this
         * one stale has already cleared it.) */
        if (req.gen != start_gen || stop_requested) {
            stop_requested = false;
            if (req.persists) {
                mic_result = -ECANCELED;
                k_sem_give(&mic_ready);
                k_sem_take(&file_ready, K_FOREVER);
                start_result = -ECANCELED;
                k_sem_give(&start_complete);
            }
            continue;
        }

        /* Initialise from the request's own parameters. */
        session_persists = req.persists;
        current_no_dsp = req.no_dsp;
        current_mode = req.mode;
        opus_channels = (req.mode == AUDIO_MODE_STEREO) ? 2 : 1;
        strncpy(current_session_id, req.session_id, sizeof(current_session_id) - 1);
        current_session_id[sizeof(current_session_id) - 1] = '\0';

        /* Perform initialization in audio thread context */
        start_in_init = true;
        ret = audio_start_recording_internal(req.mode);
        start_in_init = false;
        if (req.persists) {
            if (mic_result == -EINPROGRESS) {
                /* Codec or microphone failed before the hand-off. */
                mic_result = ret;
                k_sem_give(&mic_ready);
                k_sem_take(&file_ready, K_FOREVER);
            }
            if (ret) {
                current_session_id[0] = '\0';
                start_pending = false;
                k_sem_give(&stop_done_sem);
            }
            start_result = ret;
            k_sem_give(&start_complete);
            if (ret) {
                continue;
            }
        }
        if (ret < 0) {
            start_pending = false;
            LOG_ERR("start recording: %d", ret);
            /* The dispatcher already committed RECORDING when it accepted
             * the START. Tell it the start failed so it goes back to IDLE;
             * staying in RECORDING with nothing recording refused every
             * later START ("already recording") and STOP ("not recording")
             * until reboot. */
            display_post_error("Cannot Record", "Try Again");
            clip_post_event(CLIP_EVENT_STOP);
            /* A STOP that is waiting for this start to unwind (see
             * audio_stop_recording) must not sit out its timeout. Every
             * START resets the semaphore, so the token is never seen by a
             * later stop of a running recording. */
            k_sem_give(&stop_done_sem);
            continue;
        }

        /* Recording loop - process audio until stop requested */
        bool self_aborted = false;

        while (!stop_requested) {
            /* Check for pause request */
            if (pause_requested) {
                pause_requested = false;

                if (session_persists && (ret = drain_packets()) != 0) {
                    report_storage_failure(ret);
                    self_aborted = !stop_requested;
                    break;
                }

                /* Close current file */
                if (current_storage_file.is_open) {
                    ret = storage_close_file(&current_storage_file);
                    if (ret != 0) {
                        report_storage_failure(ret);
                        self_aborted = !stop_requested;
                        break;
                    }
                }

                /* Stop DMIC and mic power to save power */
                dmic_trigger(dmic_dev, DMIC_TRIGGER_STOP);
                mic_power_off();

                is_paused = true;
                LOG_DBG("Recording paused at %u sec", (unsigned int)(stats.recording_time_ms / 1000));

                /* Wait for resume signal */
                while (is_paused && !stop_requested) {
                    k_sleep(K_MSEC(100));
                }

                /* Check if stop was requested while paused */
                if (stop_requested) {
                    break;
                }

                /* Power on mic and restart DMIC (after any haptic
                 * pattern has finished — see audio_wait_haptic_quiet) */
                audio_wait_haptic_quiet();
                mic_power_on();
                ret = dmic_trigger(dmic_dev, DMIC_TRIGGER_START);
                if (ret < 0) {
                    LOG_ERR("restart DMIC: %d", ret);
                    self_aborted = !stop_requested;
                    break;
                }

                /* Discard initial frames for DMIC settling */
                dmic_flush_initial();

                LOG_DBG("Recording resumed");
                continue;
            }

            /* Read one audio block from DMIC.
             * Use a generous timeout to tolerate transient scheduling delays
             * caused by BLE activity (BT RX thread runs at higher priority).
             * With 32 buffers (640ms queue), the DMIC can absorb short gaps.
             */
            ret = dmic_read(dmic_dev, 0, &buffer, &size, 200);
            if (ret < 0) {
                LOG_DBG("dmic_read: err=%d consec=%d frames=%u",
                        ret, dmic_timeout_count + 1, stats.frames_encoded);
                if (ret == -EAGAIN) {
                    /* Timeout - track consecutive timeouts for recovery */
                    dmic_timeout_count++;

                    if (dmic_timeout_count >= 2) {
                        /* A stall beyond the DMIC queue can stop capture. */
                        LOG_DBG("DMIC timeout, retrigger");
                        LOG_WRN("DSP=%uus enc=%uus (frm=%u)",
                                stats.frames_encoded > 0 ?
                                    (uint32_t)(dsp_time_total_us / stats.frames_encoded) : 0,
                                stats.frames_encoded > 0 ?
                                    (uint32_t)(encode_time_total_us / stats.frames_encoded) : 0,
                                stats.frames_encoded);
                        dmic_timeout_count = 0;

                        /* Try to recover DMIC */
                        dmic_trigger(dmic_dev, DMIC_TRIGGER_STOP);
                        k_sleep(K_MSEC(10));
                        ret = dmic_trigger(dmic_dev, DMIC_TRIGGER_START);
                        if (ret < 0) {
                            LOG_ERR("DMIC recovery failed: %d", ret);
                        } else {
                            dmic_flush_initial();
                            LOG_DBG("DMIC recovered");
                        }
                    }
                    continue;
                }
                LOG_ERR("DMIC read error: %d", ret);
                stats.dropped_frames++;
                self_aborted = !stop_requested;
                break;
            }

            /* Reset timeout counter on successful read */
            dmic_timeout_count = 0;

            /* Validate block size */
            if (size != AUDIO_BLOCK_SIZE) {
                LOG_WRN("Invalid block size: %u (expected %u)", size, AUDIO_BLOCK_SIZE);
                k_mem_slab_free(&audio_mem_slab, buffer);
                buffer = NULL;
                stats.dropped_frames++;
                continue;
            }

            /* Process PCM data according to mode (DSP: merge, denoise, dereverb) */
            uint32_t dsp_cyc = cyc_start();
            int16_t *pcm_data = process_pcm_frame((int16_t *)buffer, AUDIO_OPUS_FRAME_SIZE);
            uint32_t dsp_us = cyc_to_us(cyc_end(dsp_cyc));
            dsp_time_total_us += dsp_us;

            /* Check encoder state */
            if (!opus_encoder) {
                LOG_ERR("Opus encoder is NULL!");
                k_mem_slab_free(&audio_mem_slab, buffer);
                stats.dropped_frames++;
                continue;
            }

            /* Measure encode time with DWT cycle counter */
            uint32_t enc_cyc = cyc_start();

            /* Encode audio */
            opus_int32 encoded_bytes = opus_encode(
                opus_encoder,
                pcm_data,
                AUDIO_OPUS_FRAME_SIZE,
                opus_packet,
                sizeof(opus_packet)
            );

            /* Calculate encode time in microseconds */
            uint32_t encode_us = cyc_to_us(cyc_end(enc_cyc));

            /* Free buffer */
            k_mem_slab_free(&audio_mem_slab, buffer);
            buffer = NULL;

            if (encoded_bytes < 0) {
                LOG_ERR("Opus encode error: %d", encoded_bytes);
                stats.dropped_frames++;
                continue;
            }

            /* Update statistics */
            stats.frames_encoded++;
            stats.recording_time_ms = (uint64_t)stats.frames_encoded * AUDIO_FRAME_MS;
            stats.total_bytes += encoded_bytes;
            recording_frame_count++;

            /* Update encode time statistics */
            encode_time_total_us += encode_us;
            if (encode_us < stats.encode_time_min_us) {
                stats.encode_time_min_us = encode_us;
            }
            if (encode_us > stats.encode_time_max_us) {
                stats.encode_time_max_us = encode_us;
            }

            /* Print encode stats every 10 seconds (500 frames at 20ms/frame) */
            if (stats.frames_encoded % 500 == 0) {
                (void)(encode_time_total_us / stats.frames_encoded);
                (void)(dsp_time_total_us / stats.frames_encoded);
            }

            /* Deliver the encoded frame to the realtime consumer (RTC).
             * Runs in this top-priority thread: the callback must be O(1)
             * (queue push only, never block). */
            if (data_callback) {
                data_callback(opus_packet, (size_t)encoded_bytes,
                              data_callback_user_data);
            }

            /* Calculate energy level for visualization.
             * Skip when BLE vis not subscribed AND display is in REC_DOT
             * (no display animation needs the data). Always calculate when
             * BLE client is subscribed or display shows REC_WAVE.
             */
            if (ble_is_audio_vis_subscribed() ||
                display_get_state() == UI_STATE_REC_WAVE) {
                calculate_energy_level(pcm_data, AUDIO_OPUS_FRAME_SIZE);
            }

            if (session_persists) {
                ret = queue_packet(opus_packet, encoded_bytes, transfer_is_active());
                if (ret) {
                    self_aborted = !stop_requested;
                    report_storage_failure(ret);
                    break;
                }
            }

            k_yield();
        }

        /* Perform cleanup in audio thread context */
        audio_stop_recording_internal();
        stop_requested = false;
        pause_requested = false;

        /* A late completion after timeout must not signal the next START. */
        k_mutex_lock(&audio_state_mutex, K_FOREVER);
        k_sem_give(&stop_done_sem);
        atomic_clear(&finalizing);
        k_mutex_unlock(&audio_state_mutex);

        /* Resync dispatcher to IDLE when the thread aborted on its own
         * (storage full, DMIC/resume failure) without an external STOP. */
        if (self_aborted) {
            clip_post_event(CLIP_EVENT_STOP);
        }

        LOG_DBG("rec done: %u frm %us %uKB",
            stats.frames_encoded,
            (unsigned int)(stats.recording_time_ms / 1000),
            (unsigned int)(stats.total_bytes / 1024));
    }
}

/* Internal functions */
static bool encoder_params_changed(void)
{
    /* Calculate current parameters based on mode */
    uint32_t actual_bitrate = (current_mode == AUDIO_MODE_STEREO) ?
        CONFIG_CLIP_NORMAL_BITRATE * 2 : CONFIG_CLIP_ENHANCED_BITRATE;
    uint8_t effective_complexity = (current_mode == AUDIO_MODE_STEREO) ?
        CONFIG_CLIP_NORMAL_COMPLEXITY : CONFIG_CLIP_ENHANCED_COMPLEXITY;

    /* Check if parameters changed */
    if (!encoder_params.initialized) {
        return true;
    }

    if (encoder_params.bitrate != actual_bitrate ||
        encoder_params.complexity != effective_complexity ||
        encoder_params.channels != opus_channels) {
        return true;
    }

    return false;
}

static int init_opus_encoder(void)
{
    int err;
    struct clip_context *c = clip_get_context();

    /* Calculate current parameters based on mode */
    uint32_t actual_bitrate = (current_mode == AUDIO_MODE_STEREO) ?
        CONFIG_CLIP_NORMAL_BITRATE * 2 : CONFIG_CLIP_ENHANCED_BITRATE;
    uint8_t effective_complexity = (current_mode == AUDIO_MODE_STEREO) ?
        CONFIG_CLIP_NORMAL_COMPLEXITY : CONFIG_CLIP_ENHANCED_COMPLEXITY;

    /* Check if reinitialization is needed */
    if (opus_encoder && !encoder_params_changed()) {
        /* Parameters unchanged, no need to reinit */
        return 0;
    }

    /* Destroy old encoder if exists */
    if (opus_encoder) {
        cleanup_opus_encoder();
    }

    /* Create Opus encoder.
     * AUDIO mode preserves high-frequency detail (fricatives: zhi/chi/shi)
     * better than VOIP mode for STT transcription accuracy.
     */
    opus_encoder = opus_encoder_create(AUDIO_SAMPLE_RATE, opus_channels,
                       OPUS_APPLICATION_AUDIO, &err);
    if (!opus_encoder) {
        LOG_ERR("create Opus encoder: %d", err);
        return err;
    }

    /* Set bitrate */
    opus_encoder_ctl(opus_encoder, OPUS_SET_BITRATE((opus_int32)actual_bitrate));

    /* Enable VBR with unconstrained quality */
    opus_encoder_ctl(opus_encoder, OPUS_SET_VBR(1));
    opus_encoder_ctl(opus_encoder, OPUS_SET_VBR_CONSTRAINT(0));

    /* Set complexity from Kconfig (mode-specific) */
    err = opus_encoder_ctl(opus_encoder, OPUS_SET_COMPLEXITY(effective_complexity));
    if (err != OPUS_OK) {
        LOG_ERR("set complexity: %d", err);
        return err;
    }

    /* Voice-optimized signal */
    opus_encoder_ctl(opus_encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));

    /* Input sample depth */
    opus_encoder_ctl(opus_encoder, OPUS_SET_LSB_DEPTH(16));

    /* Disable DTX, FEC, packet loss */
    opus_encoder_ctl(opus_encoder, OPUS_SET_DTX(0));
    opus_encoder_ctl(opus_encoder, OPUS_SET_INBAND_FEC(0));
    opus_encoder_ctl(opus_encoder, OPUS_SET_PACKET_LOSS_PERC(0));
    

    /* Update cached parameters */
    encoder_params.bitrate = actual_bitrate;
    encoder_params.complexity = effective_complexity;
    encoder_params.channels = opus_channels;
    encoder_params.initialized = true;

    return 0;
}

static void cleanup_opus_encoder(void)
{
    if (opus_encoder) {
        opus_encoder_destroy(opus_encoder);
        opus_encoder = NULL;
    }
}

#ifdef CONFIG_SPEEXDSP
static bool dsp_params_changed(void)
{
    struct clip_context *c = clip_get_context();

    if (!dsp_params.initialized) {
        return true;
    }

    if (dsp_params.noise_suppress != c->config.noise_suppress ||
        dsp_params.dereverb_enabled != c->config.dereverb_enabled) {
        return true;
    }

    return false;
}

static int init_speex_preprocessor(void)
{
    struct clip_context *c = clip_get_context();

    /* Check if reinitialization is needed */
    if (speex_pp && !dsp_params_changed()) {
        /* Parameters unchanged, no need to reinit */
        return 0;
    }

    /* Destroy old preprocessor if exists */
    if (speex_pp) {
        cleanup_speex_preprocessor();
    }

    /* Create preprocessor state */
    speex_pp = speex_preprocess_state_init(AUDIO_OPUS_FRAME_SIZE, AUDIO_SAMPLE_RATE);
    if (!speex_pp) {
        LOG_ERR("Failed to create SpeexDSP preprocessor");
        return -ENOMEM;
    }

    /* Noise suppression (Kconfig) */
    int denoise = CONFIG_CLIP_DEFAULT_NOISE;
    speex_preprocess_ctl(speex_pp, SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &denoise);

    /* Dereverberation (Kconfig) */
    int dereverb = IS_ENABLED(CONFIG_CLIP_DEFAULT_DEREVERB) ? 1 : 0;
    speex_preprocess_ctl(speex_pp, SPEEX_PREPROCESS_SET_DEREVERB, &dereverb);

    /* Dereverberation - moderate settings for far-field pickup.
     * Level 40 / Decay 30: reduces room reflections without over-processing.
     */
    int dereverb_level = 40;
    speex_preprocess_ctl(speex_pp, SPEEX_PREPROCESS_SET_DEREVERB_LEVEL, &dereverb_level);

    int dereverb_decay = 30;
    speex_preprocess_ctl(speex_pp, SPEEX_PREPROCESS_SET_DEREVERB_DECAY, &dereverb_decay);

    /* AGC is implemented as a lightweight integer AGC in process_pcm_frame().
     * SpeexDSP AGC is not available (FIXED_POINT mode) and would be too slow
     * even with FPU enabled (~15ms/frame for float FFT).
     */

    dsp_params.initialized = true;

    return 0;
}

static void cleanup_speex_preprocessor(void)
{
    if (speex_pp) {
        speex_preprocess_state_destroy(speex_pp);
        speex_pp = NULL;
    }
}
#endif

/* Each signed 16-bit product fits int32_t. The sum of 78 products
 * can reach 78 * 2^30, so keep both sums and comparisons in 64 bits. */
static int estimate_mic_lag(const int16_t *stereo_input, int frame_size)
{
    /* Cross-correlation for delay estimation (lags -1, 0, +1).
     * Only need 3 taps since max ITD is ~1 sample.
     * Use a subset of the frame for speed (first 80 samples = 5ms).
     */
    int64_t corr_m1 = 0;  /* lag -1: right leads by 1 sample */
    int64_t corr_0  = 0;  /* lag  0: no delay */
    int64_t corr_p1 = 0;  /* lag +1: left leads by 1 sample */

    int corr_len = frame_size > 80 ? 80 : frame_size;
    for (int i = 1; i < corr_len - 1; i++) {
        int32_t l = stereo_input[i * 2];
        int32_t r = stereo_input[i * 2 + 1];
        int32_t r_prev = stereo_input[(i - 1) * 2 + 1];
        int32_t r_next = stereo_input[(i + 1) * 2 + 1];

        corr_m1 += l * r_next;
        corr_0  += l * r;
        corr_p1 += l * r_prev;
    }

    int best_lag = 0;
    int64_t best_corr = corr_0;
    if (corr_m1 > best_corr) { best_corr = corr_m1; best_lag = -1; }
    if (corr_p1 > best_corr) { best_corr = corr_p1; best_lag = 1; }
    return best_lag;
}

static int16_t *process_pcm_frame(int16_t *stereo_input, int frame_size)
{
    /* stereo_input layout: L0, R0, L1, R1, L2, R2, ... */

    if (current_mode == AUDIO_MODE_STEREO) {
        /* STEREO mode: return original stereo data (no DSP) */
        return stereo_input;

    } else {  /* AUDIO_MODE_MERGE */
        /* Enhanced mode: dual-mic delay-aligned merge + SpeexDSP + integer AGC.
         *
         * Pipeline:
         * 1. Delay-aligned merge: cross-correlation to find ITD, align L/R
         * 2. SpeexDSP: noise suppression + dereverb (fixed-point, fast)
         * 3. Integer AGC: lightweight gain control (pure integer, ~50us)
         * 4. Soft limiter: safety net for peaks
         *
         * Mic spacing = 2.85cm → max ITD ≈ 84μs ≈ 1.3 samples at 16kHz.
         * Delay alignment prevents comb filtering from phase offset.
         */

        int best_lag = estimate_mic_lag(stereo_input, frame_size);

        /* Merge with delay alignment */
        for (int i = 0; i < frame_size; i++) {
            int32_t left = stereo_input[i * 2];
            int32_t ri = i - best_lag;
            int32_t right;
            if (ri < 0) {
                right = stereo_input[1];
            } else if (ri >= frame_size) {
                right = stereo_input[(frame_size - 1) * 2 + 1];
            } else {
                right = stereo_input[ri * 2 + 1];
            }
            int32_t avg = (left + right + 1) >> 1;
            if (avg > 32767) avg = 32767;
            if (avg < -32768) avg = -32768;
            processed_buffer[i] = (int16_t)avg;
        }

#ifdef CONFIG_SPEEXDSP
        /* First-order high-pass filter (fc≈100Hz at 16kHz) */
        {
            for (int i = 0; i < frame_size; i++) {
                int32_t x = processed_buffer[i];
                processed_buffer[i] = (int16_t)(x - agc_hp_x1);
                agc_hp_x1 += (x - agc_hp_x1) * 39 >> 10;
            }
        }

        if (speex_enabled && speex_pp) {
            speex_preprocess_run(speex_pp, processed_buffer);
        }

        /* Integer AGC: standard compressor model + makeup gain.
         *
         * Classic audio AGC with three stages:
         * 1. Envelope detector: peak tracking with fast attack / slow release
         * 2. Gain computer: desired_gain = target / envelope
         * 3. Gain smoother: attack (loud→quiet) faster than release (quiet→loud)
         * 4. Makeup gain: overall volume boost after AGC
         *
         * Uses arm_absmax_q15() for fast peak detection (CMSIS-DSP).
         */
        {
            /* AGC state is file-scope (reset on each new recording) */

            /* Step 1: Envelope detector - find peak in frame */
            int32_t peak = 0;
            for (int i = 0; i < frame_size; i++) {
                int32_t s = processed_buffer[i];
                s = s > 0 ? s : -s;
                if (s > peak) peak = s;
            }

            /* Ballistics: slower attack to reduce pop (tau≈30ms), slow release (tau≈300ms) */
            if (peak > agc_envelope) {
                agc_envelope += (peak - agc_envelope) * 3 >> 2;
            } else {
                agc_envelope = agc_envelope - (agc_envelope >> 4);
                if (agc_envelope < peak) agc_envelope = peak;
            }

            /* Step 2: Gain computer.
             * Target 6000 ≈ -14.7dBFS: lower target reduces pop from sudden gain jumps.
             */
            int32_t target_level = 6000;
            int32_t noise_gate = 200;

            int32_t desired_q8;
            if (agc_envelope > noise_gate) {
                desired_q8 = (target_level << 8) / agc_envelope;
                if (desired_q8 > 4096) desired_q8 = 4096;  /* +24dB max for far-field */
                if (desired_q8 < 64) desired_q8 = 64;      /* -12dB min */
            } else {
                desired_q8 = 256;
            }

            /* Step 3: Gain smoother — slower transitions to reduce pop */
            int32_t diff = desired_q8 - agc_gain_q8;
            if (diff < 0) {
                agc_gain_q8 += diff >> 2;   /* Attack: ~4 frames */
            } else {
                agc_gain_q8 += diff >> 8;   /* Release: ~256 frames */
            }

            /* Step 4: Apply gain (no separate makeup gain).
             * AGC already targets 18000, so output is near that level.
             * Speech peaks can exceed target (crest factor ~6-12dB),
             * handled by the soft limiter in the next stage.
             */
            for (int i = 0; i < frame_size; i++) {
                int32_t s = ((int32_t)processed_buffer[i] * agc_gain_q8) >> 8;
                if (s > 32767) s = 32767;
                if (s < -32768) s = -32768;
                processed_buffer[i] = (int16_t)s;
            }
        }

        /* Soft limiter: safety net for AGC + makeup gain overshoot.
         * Knee at 26000 (~-2.0dBFS), hard limit at 31000 (~-0.5dBFS).
         */
        for (int i = 0; i < frame_size; i++) {
            int32_t s = processed_buffer[i];
            int32_t abs_s = s > 0 ? s : -s;

            if (abs_s > 26000) {
                int32_t over = abs_s - 26000;
                int32_t range = 32768 - 26000;
                int32_t headroom = 31000 - 26000;
                int32_t compressed = 26000 + headroom - (headroom * (range - over) * (range - over)) / (range * range);

                if (s > 0) {
                    processed_buffer[i] = (int16_t)(compressed > 31000 ? 31000 : compressed);
                } else {
                    processed_buffer[i] = (int16_t)(-(compressed > 31000 ? 31000 : compressed));
                }
            }
        }
#endif

        return processed_buffer;
    }
}

static int mic_power_on(void)
{
    /* Enable PDM level shifter (TXS0104E VCCB) */
    if (device_is_ready(pdm_en_gpio.port)) {
        gpio_pin_configure_dt(&pdm_en_gpio, GPIO_OUTPUT_HIGH);
    }
    /* Enable mic 1.8V via NPM1300 LDO1 */
    if (mic_regulator) {
        int ret = regulator_enable(mic_regulator);
        if (ret) {
            LOG_WRN("Mic regulator enable failed: %d", ret);
            return ret;
        }
    }
    return 0;
}

static int mic_power_off(void)
{
    /* Disable mic 1.8V via NPM1300 LDO1 */
    if (mic_regulator) {
        int ret = regulator_disable(mic_regulator);
        if (ret) {
            LOG_WRN("Mic regulator disable failed: %d", ret);
            return ret;
        }
    }
    /* Disable PDM level shifter */
    if (device_is_ready(pdm_en_gpio.port)) {
        gpio_pin_set_dt(&pdm_en_gpio, 0);
    }
    return 0;
}

/* Flush initial DMIC frames to discard mic power-up transients */
#define DMIC_FLUSH_FRAMES CONFIG_CLIP_AUDIO_DMIC_FLUSH_FRAMES

static void dmic_flush_initial(void)
{
    void *buf;
    uint32_t sz;

    for (int i = 0; i < DMIC_FLUSH_FRAMES; i++) {
        if (dmic_read(dmic_dev, 0, &buf, &sz, AUDIO_FRAME_MS * 2) == 0) {
            k_mem_slab_free(&audio_mem_slab, buf);
        }
    }
}

/* ========================================
 * Audio Visualization
 * ======================================== */

/**
 * @brief Calculate energy level from PCM data
 *
 * Calculates the RMS energy of the entire audio frame and maps it to 0-10 range.
 * Sends audio visualization data via BLE every ~200ms.
 *
 * @param pcm_data PCM audio data (mono or stereo interleaved)
 * @param frame_size Number of samples in pcm_data
 */
static void calculate_energy_level(int16_t *pcm_data, int frame_size)
{
    int64_t sum_squares = 0;

    /* Calculate RMS energy for the entire frame */
    for (int i = 0; i < frame_size; i++) {
        int16_t sample;

        /* Handle stereo vs mono */
        if (current_mode == AUDIO_MODE_STEREO) {
            /* Average of L+R channels */
            int16_t left = pcm_data[i * 2];
            int16_t right = pcm_data[i * 2 + 1];
            sample = (left + right) / 2;
        } else {
            /* Mono or merged - already processed */
            sample = pcm_data[i];
        }

        sum_squares += (int64_t)sample * sample;
    }

    /* Calculate RMS */
    int32_t rms = (int32_t)sqrtf((float)sum_squares / frame_size);

    /* Level for the OLED waveform: 0-100, linear in dB between the
     * microphone's noise floor and a loud voice, so that speech covers
     * 40-80 of the scale instead of the bottom third (8000 = 32 * 250). */
    int fine_level = 0;

    if (rms >= 8000) {
        fine_level = 100;
    } else if (rms > 250) {
        fine_level = (int)(100.0f * logf((float)rms / 250.0f) / 3.4657f);
    }

    /* Map RMS to 0-10 range using logarithmic scale
     * Adjusted for microphone noise floor (~300-400 RMS)
     * - rms < 256: level 0 (below noise floor)
     * - rms 256-511: level 1 (noise floor)
     * - rms 512-1023: level 2 (quiet speech)
     * - rms 1024-2047: level 3 (normal speech)
     * - rms 2048-4095: level 4 (loud speech)
     * - rms 4096-8191: level 5 (very loud)
     * - rms 8192-16383: level 6
     * - rms 16384-20479: level 7
     * - rms 20480-24575: level 8
     * - rms 24576-28671: level 9
     * - rms >= 28672: level 10  (RMS of int16 samples maxes at ~32767)
     */
    uint8_t new_level;
    if (rms < 256) {
        new_level = 0;
    } else if (rms < 512) {
        new_level = 1;
    } else if (rms < 1024) {
        new_level = 2;
    } else if (rms < 2048) {
        new_level = 3;
    } else if (rms < 4096) {
        new_level = 4;
    } else if (rms < 8192) {
        new_level = 5;
    } else if (rms < 16384) {
        new_level = 6;
    } else if (rms < 20480) {
        new_level = 7;
    } else if (rms < 24576) {
        new_level = 8;
    } else if (rms < 28672) {
        new_level = 9;
    } else {
        new_level = 10;
    }

    /* Update shared data with mutex protection */
    k_mutex_lock(&audio_energy_mutex, K_FOREVER);
    audio_energy_level = new_level;
    audio_energy_fine = (uint8_t)fine_level;

    /* Update energy history for trend display */
    audio_energy_history[audio_energy_history_index] = new_level;
    audio_energy_history_index = (audio_energy_history_index + 1) % 13;
    if (audio_energy_history_index == 0) {
        audio_energy_history_filled = true;
    }

    k_mutex_unlock(&audio_energy_mutex);

    /* Send audio visualization data via BLE (every ~200ms)
     * Pack 13 values (4 bits each) into 7 bytes (oldest to newest)
     * Byte format: [val0:val1] [val2:val3] [val4:val5] [val6:val7]
     *              [val8:val9] [val10:val11] [val12:0x0] */
    static int64_t last_vis_send = 0;
    int64_t now = k_uptime_get();
    if (now - last_vis_send >= 200) {
        uint8_t history_copy[13];
        uint8_t packed[7];

        /* Copy history in order: oldest to newest */
        k_mutex_lock(&audio_energy_mutex, K_FOREVER);
        if (audio_energy_history_filled) {
            /* History array has wrapped, copy from current index */
            int idx = 0;
            for (int i = 0; i < 13; i++) {
                history_copy[idx++] = audio_energy_history[(audio_energy_history_index + i) % 13];
            }
        } else {
            /* Not filled yet, copy from start */
            memcpy(history_copy, audio_energy_history, audio_energy_history_index);
            /* Fill remaining with current value */
            for (int i = audio_energy_history_index; i < 13; i++) {
                history_copy[i] = new_level;
            }
        }
        k_mutex_unlock(&audio_energy_mutex);

        /* Pack 13 values (4 bits each) into 7 bytes */
        for (int i = 0; i < 6; i++) {
            packed[i] = (history_copy[i * 2] & 0x0F) | ((history_copy[i * 2 + 1] & 0x0F) << 4);
        }
        packed[6] = history_copy[12] & 0x0F;  /* Last value in low nibble */

        extern int ble_send_audio_vis(const uint8_t *data, uint16_t len);
        ble_send_audio_vis(packed, 7);
        last_vis_send = now;
    }
}

int audio_get_energy_level(void)
{
    int level;
    k_mutex_lock(&audio_energy_mutex, K_FOREVER);
    level = audio_energy_level;
    k_mutex_unlock(&audio_energy_mutex);
    return level;
}

int audio_get_energy_fine(void)
{
    int level;
    k_mutex_lock(&audio_energy_mutex, K_FOREVER);
    level = audio_energy_fine;
    k_mutex_unlock(&audio_energy_mutex);
    return level;
}
