/*
 * Copyright (c) 2025 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_backend.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/settings/settings.h>
#include <zephyr/retention/bootmode.h>
#include <time.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <limits.h>
#include "at_commands.h"
#include "at_server.h"
#include "clip.h"
#include "clip_event.h"
#include "transport.h"
#include "transport_udp.h"
#include <zephyr/net/net_ip.h>
#include <zephyr/sys/atomic.h>
#include "config.h"
#include "udp_push.h"
#include "battery.h"
#include "app_version.h"
#include "audio.h"
#include "storage.h"
#include "transfer.h"
#include "ble.h"
#include "wifi.h"
#include "display.h"
#include "haptic.h"
#include "usb_cdc.h"
#include "rtc_stream.h"

LOG_MODULE_REGISTER(at_commands, LOG_LEVEL_WRN); /* flash budget: INF kept for battery/wifi/storage/button/audio/main */

/* Delayed reboot work — allows response to be sent before rebooting */
static struct k_work_delayable reboot_work;
/* PAIR=reset first acknowledges the request, then erases the SD card outside
 * the AT command context. Formatting a card containing many recordings can
 * take long enough for the BLE client request to time out. */
static struct k_work_delayable pair_reset_work;
static bool reboot_clear_bonds;

/* Set from the moment a data reset is accepted until the reboot. The event
 * dispatcher and the START/DOWNLOAD handlers refuse anything that would
 * hold the card or the settings while the reset wipes them. */
static atomic_t data_reset_pending;

bool clip_data_reset_pending(void)
{
    return atomic_get(&data_reset_pending) != 0;
}
static bool log_fs_active; /* set true only once main/AT+LOG activates the backend */
static bool log_fs_debug;  /* backend filter level is DBG (AT+LOG=debug) */

static void reboot_work_handler(struct k_work *work)
{
    transfer_prepare_poweroff();
    if (audio_prepare_poweroff()) {
        LOG_ERR("Recording finalization timed out before reboot");
    }
    if (transfer_wait_poweroff()) {
        LOG_ERR("Transfer cleanup timed out");
    }

    if (reboot_clear_bonds) {
        ble_clear_bonds();
    }
    /* A setter answers before its write; do not lose it to this reboot.
     * Then persist fuel gauge state so the SoC is continuous across it. */
    config_flush();
    battery_save_fg_state();
    sys_reboot(SYS_REBOOT_COLD);
}

static void schedule_reboot(int delay_ms, bool clear_bonds)
{
    reboot_clear_bonds = clear_bonds;
    k_work_schedule(&reboot_work, K_MSEC(delay_ms));
}

static void pair_reset_work_handler(struct k_work *work)
{
    int err;

    ARG_UNUSED(work);

    int64_t start = k_uptime_get();

    /* Nothing can start a recording once the reset is pending. One that was
     * already in its start window when the command arrived is stopped here,
     * before the card goes away from under the microphone. */
    if (audio_is_recording() || audio_start_pending()) {
        audio_stop_recording();
        for (int i = 0; i < 50 && (audio_is_recording() || audio_start_pending()); i++) {
            k_sleep(K_MSEC(100));
        }
    }

    /* The bonds go first, here and not in the command handler: bt_unpair()
     * disconnects the peer, and the reply to AT+PAIR=reset has to go out
     * before that. Cleared in the handler, the reply was sent into a link
     * that was already gone, and no BLE client ever saw it. */
    err = ble_clear_bonds();
    if (err != 0) {
        LOG_DBG("pair reset: clear bonds %d", err);
    } else if (settings_save() != 0) {
        LOG_DBG("pair reset: persist cleared bonds");
    }
    int64_t bonds_ms = k_uptime_get() - start;

    /* Rebuild the settings file system while the user already accepts a
     * full reset: unpair clears bonds and wipes the SD card here, so the
     * rebuild (which loses bonds) costs nothing visible, and the unsynced
     * flag resetting to false is CORRECT — the recordings are gone too.
     * This heals the bloated/garbage settings file that makes every save
     * a multi-second full-file rewrite (slow poweroff / self-reboot). */
    if (config_reformat_settings() == 0) {
        /* Fuel-gauge state lives in the wiped file: re-persist it. */
        battery_save_fg_state();
    }

    int64_t settings_ms = k_uptime_get() - start - bonds_ms;
    err = storage_format_card();
    if (err != 0 && err != -ENODEV) {
        LOG_DBG("SD erase (pair reset) %d", err);
    }
    LOG_DBG("pair reset: bonds %d ms, settings rebuilt %d ms, card erased %d ms (%d)",
            (int)bonds_ms, (int)settings_ms,
            (int)(k_uptime_get() - start - bonds_ms - settings_ms), err);

    /* The AT reply went out before this worker started. Reboot only after
     * the bonds, the settings and the card are done. */
    schedule_reboot(500, false);
}

/* Helper: Extract integer from string */
static int extract_int(const char *str, int *value)
{
    if (!str || !value) {
        return -EINVAL;
    }
    char *end;
    long val = strtol(str, &end, 10);
    if (end == str || *end != '\0') {
        return -EINVAL;
    }
    *value = (int)val;
    return 0;
}

/* Helper: Create JSON response */
static int create_json_response(bool success, const char *message,
                                const char *data, char *response, size_t len)
{
    int n = 0;
    if (success) {
        n = snprintf(response, len, "{\"ok\":true");
    } else {
        n = snprintf(response, len, "{\"ok\":false");
    }
    if (n < 0 || n >= len) {
        return AT_ERR_NOMEM;
    }
    if (message) {
        int ret = snprintf(response + n, len - n, ",\"msg\":\"%s\"", message);
        if (ret < 0 || ret >= (len - n)) {
            return AT_ERR_NOMEM;
        }
        n += ret;
    }
    if (data) {
        int ret = snprintf(response + n, len - n, ",\"data\":%s", data);
        if (ret < 0 || ret >= (len - n)) {
            return AT_ERR_NOMEM;
        }
        n += ret;
    }
    if (n + 3 < len) {
        response[n] = '}';
        response[n + 1] = '\n';
        return n + 2;
    }
    return AT_ERR_NOMEM;
}

/*
 * While USB MSC is enabled the SD card is unmounted and owned by the host.
 * Any AT command that would call storage_ensure_mounted() (LIST/DOWNLOAD/
 * DELETE/FORMAT/MARKS/LOG/FACTORY/PAIR) must refuse instead of racing the
 * host's filesystem accesses.
 *
 * @return true when the command was rejected (response already filled in).
 */
static bool reject_if_usb_msc(char *response, size_t len)
{
    if (!usb_cdc_is_enabled()) {
        return false;
    }

    (void)create_json_response(false, "USB MSC active, disable USB first",
                               NULL, response, len);
    return true;
}

/* Validate session_id: must be exactly 14 digits (YYYYMMDDHHMMSS) */
static bool is_valid_session_id(const char *id)
{
    if (!id || strlen(id) != 14) {
        return false;
    }
    for (int i = 0; i < 14; i++) {
        if (id[i] < '0' || id[i] > '9') {
            return false;
        }
    }
    return true;
}

/*
 * Parse a decimal int with an explicit range. atoi() has undefined
 * behaviour on overflow, so pagination/channel arguments go through this
 * (strtol saturates and sets ERANGE). Returns @p fallback for malformed
 * input; values outside [min_v, max_v] are clamped.
 */
static int parse_int_clamped(const char *s, int min_v, int max_v, int fallback)
{
    if (!s || s[0] == '\0') {
        return fallback;
    }

    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || errno == ERANGE) {
        return fallback;
    }
    if (v < min_v) {
        return min_v;
    }
    if (v > max_v) {
        return max_v;
    }
    return (int)v;
}

/*
 * Copy @p src into @p dst with JSON string escaping (" -> \", \ -> \\,
 * control bytes -> \u00XX). AT has no escaping layer of its own, so a
 * user-supplied device name containing a quote would otherwise make every
 * response that echoes it invalid JSON.
 *
 * @return 0 on success, -ENOMEM if the escaped form does not fit.
 */
static int json_escape_string(char *dst, size_t dst_len, const char *src)
{
    size_t out = 0;

    for (const char *p = src; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        char tmp[8];
        size_t n;

        if (c == '"' || c == '\\') {
            tmp[0] = '\\';
            tmp[1] = (char)c;
            tmp[2] = '\0';
            n = 2;
        } else if (c < 0x20) {
            snprintf(tmp, sizeof(tmp), "\\u%04x", c);
            n = strlen(tmp);
        } else {
            tmp[0] = (char)c;
            tmp[1] = '\0';
            n = 1;
        }

        if (out + n >= dst_len) {
            return -ENOMEM;
        }
        memcpy(&dst[out], tmp, n);
        out += n;
    }

    dst[out] = '\0';
    return 0;
}

/* DOWNLOAD filenames are logical protocol names, not paths. */
static bool is_valid_download_filename(const char *filename)
{
    uint32_t index = 0;

    if (!filename || strlen(filename) != 9 ||
        strcmp(filename + 4, ".opus") != 0) {
        return false;
    }

    for (size_t i = 0; i < 4; i++) {
        if (filename[i] < '0' || filename[i] > '9') {
            return false;
        }
        index = index * 10U + (uint32_t)(filename[i] - '0');
    }

    return index > 0 && index <= CONFIG_CLIP_STORAGE_MAX_CHUNKS;
}

/* GSTAT Command Handler - Get device status */
/* BATT Command Handler - Get battery status (%, charging, voltage, temp).
 * Exposes the NPM1300 voltage + NTC temperature that battery.c refreshes every
 * poll, alongside the SoC % and charging state. Useful for field/debug thermal
 * monitoring and verifying the 45C charge cutoff.
 * The chg_* fields are the raw charger registers from the last poll: they
 * show WHY charging is false (no VBUS, charger idle/error, complete/full,
 * thermal gate) without a debug build. */
static int cmd_batt_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    struct clip_context *c = clip_get_context();
    struct battery_diag d;
    int n;

    battery_get_diag(&d);
    n = snprintf(response, len,
        "{\"ok\":true,\"data\":{\"battery\":%u,\"soc_raw\":%u,\"charging\":%s,"
        "\"voltage\":%u,\"temp\":%d,"
        "\"vbus\":%s,\"chg_status\":%d,\"chg_error\":%d,\"err_boot\":%d,"
        "\"trickle\":%s,\"cc\":%s,\"cv\":%s,\"complete\":%s,"
        "\"thermal_off\":%s,\"i2c_fail\":%u}}",
        c->status.battery_percent,
        c->status.battery_soc_raw,
        c->status.battery_charging ? "true" : "false",
        c->status.battery_mv,
        c->status.battery_temp,
        d.vbus ? "true" : "false",
        (int)d.chg_status,
        (int)d.chg_error,
        (int)d.chg_error_boot,
        d.is_trickle ? "true" : "false",
        d.is_cc ? "true" : "false",
        d.is_cv ? "true" : "false",
        d.complete ? "true" : "false",
        d.thermal_disabled ? "true" : "false",
        (unsigned)d.sensor_fail);
    if (n < 0 || n >= (int)len - 2) {
        return AT_ERR_NOMEM;
    }
    response[n] = '\n';
    return n + 1;
}

/* STORAGE - SD card storage info: total/free/used MB, used %, recorded MB */
static int cmd_storage_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    struct storage_stats stats;

    /* AT+STORAGE? is the documented form and what every client sends. The
     * READ type used to be refused here, with a message telling the caller
     * to use exactly that form (the SDK's storage() never worked). */
    if (ctx->type != AT_CMD_TYPE_TEST && ctx->type != AT_CMD_TYPE_EXEC &&
        ctx->type != AT_CMD_TYPE_READ) {
        return create_json_response(false, "Use AT+STORAGE?", NULL, response, len);
    }

    if (storage_get_stats(&stats) != 0) {
        return create_json_response(false, "Storage unavailable", NULL, response, len);
    }

    /* Report storage even when the SD is currently unmounted (idle power-
     * gate): free_space_mb / total_mb are the last-known cached values, and
     * "mounted" tells whether they are live or cached. total/free=0 means
     * the card was never seen at boot. */
    uint32_t total = stats.total_mb;
    uint32_t free_mb = stats.free_space_mb;
    uint32_t used = (total > free_mb) ? (total - free_mb) : 0;
    uint32_t used_pct = (total > 0) ? (used * 100U / total) : 0;
    uint32_t recorded_mb = (uint32_t)(stats.total_bytes / (1024U * 1024U));
    /* What the "not synced" symbol on the display goes by: whether the card
     * holds recordings that were not downloaded yet. */
    bool unsynced = storage_has_unsynced_sessions();

    char data[256];
    int n = snprintf(data, sizeof(data),
                     "{\"mounted\":%s,\"total_mb\":%u,\"free_mb\":%u,"
                     "\"used_mb\":%u,\"used_pct\":%u,\"recorded_mb\":%u,"
                     "\"unsynced\":%s,\"mount_ms\":%u,"
                     "\"mount_attempts\":%u,\"mount_error\":%d}",
                     stats.is_mounted ? "true" : "false",
                     total, free_mb, used, used_pct, recorded_mb,
                     unsynced ? "true" : "false", stats.mount_ms,
                     (unsigned)stats.mount_attempts, stats.mount_error);
    if (n < 0 || n >= (int)sizeof(data)) {
        return AT_ERR_NOMEM;
    }
    return create_json_response(true, NULL, data, response, len);
}

static int cmd_gstat_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    struct clip_context *c = clip_get_context();
    struct storage_stats stats;
    struct audio_stats audio_stats;
    uint32_t free_space = 0;
    uint32_t recording_duration = 0;
    const char *session_id = NULL;
    const char *mode_str = (c->config.mode == MODE_NORMAL) ? "normal" : "enhanced";
    const char *device_name = ble_get_device_name();

    /* Get storage statistics */
    if (storage_get_stats(&stats) == 0) {
        free_space = stats.free_space_mb;
    }

    /* Get recording duration and session ID — ONLY while audio is
     * actually running. audio_get_session_id()/stats deliberately keep
     * the LAST recording's values after stop (the IDLE notification
     * needs them), but leaking them here made hosts polling GSTAT after
     * a stop (e.g. re-connecting after a link drop) show the previous
     * recording's session and seconds as if it were still going. */
    if (audio_is_recording()) {
        session_id = audio_get_session_id();
        /* session_id first: startup window where recording is
         * initializing but session_id is already set */
        if (session_id != NULL && audio_get_stats(&audio_stats) == 0) {
            recording_duration = (uint32_t)(audio_stats.recording_time_ms / 1000);
        }
    }

    /* Build response - format matches clip for compatibility
     * Clip wraps data in "data" field: {"ok":true,"data":{...}}
     */
    char data_buf[512];
    int data_len = snprintf(data_buf, sizeof(data_buf),
                     "{\"state\":\"%s\","
                     "\"recording\":%s,"
                     "\"session\":%s%s%s,"
                     "\"duration\":%u,"
                     "\"battery\":%u,"
                     "\"charging\":%s,"
                     "\"temp\":%d,"
                     "\"voltage\":%u,"
                     "\"mode\":\"%s\","
                     "\"bitrate\":%u,"
                     "\"free_space\":%u,"
                     "\"device\":\"%s\"}",
                     clip_state_to_string(clip_event_get_state()),
                     audio_is_recording() ? "true" : "false",
                     session_id ? "\"" : "", session_id ? session_id : "null", session_id ? "\"" : "",
                     recording_duration,
                     c->status.battery_percent,
                     c->status.battery_charging ? "true" : "false",
                     c->status.battery_temp,
                     c->status.battery_mv,
                     mode_str,
                     (c->config.mode == MODE_NORMAL) ? CONFIG_CLIP_NORMAL_BITRATE : CONFIG_CLIP_ENHANCED_BITRATE,
                     free_space,
                     device_name ? device_name : "Unknown");

    if (data_len < 0 || data_len >= sizeof(data_buf)) {
        return AT_ERR_NOMEM;
    }

    /* Wrap in {"ok":true,"data":...} format to match clip */
    int n = snprintf(response, len, "{\"ok\":true,\"data\":%s}", data_buf);
    if (n < 0 || n >= len - 2) {
        return AT_ERR_NOMEM;
    }
    response[n] = '\n';

    /* Log GSTAT response for debugging */
    LOG_DBG("GSTAT: %s", response);

    return n + 1;
}

/* DEVICE Command Handler - Get device name */
static int cmd_device_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    const char *device_name = ble_get_device_name();
    char name_buf[32];
    char dev[17];
    const char *sn = config_get_sn();

    snprintf(name_buf, sizeof(name_buf), "\"%s\"", device_name ? device_name : "Unknown");
    udp_push_device_id(dev, sizeof(dev));
    int n = snprintf(response, len,
                     "{\"ok\":true,\"device\":%s,\"dev\":\"%s\",\"sn\":\"%s\"}",
                     name_buf, dev, sn ? sn : "");
    if (n < 0 || n >= len - 2) {
        return AT_ERR_NOMEM;
    }
    response[n] = '\n';
    return n + 1;
}

/* VERSION Command Handler - Get firmware version */
static int cmd_version_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    char version_str[32];
    snprintf(version_str, sizeof(version_str), "\"%s\"", CLIP_VERSION);
    int n = snprintf(response, len, "{\"ok\":true,\"firmware\":%s}", version_str);
    if (n < 0 || n >= len - 2) {
        return AT_ERR_NOMEM;
    }
    response[n] = '\n';
    return n + 1;
}

/* TIME Command Handler - Get/Set time */
static int cmd_time_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    struct clip_context *c = clip_get_context();

    if (ctx->type == AT_CMD_TYPE_SET || ctx->type == AT_CMD_TYPE_EXEC) {
        /* Set time: AT+TIME=<unix_timestamp> */
        if (!ctx->args || strlen(ctx->args) == 0) {
            return create_json_response(false, "Missing timestamp", NULL, response, len);
        }

        /* Parse 64-bit timestamp directly (extract_int only handles 32-bit) */
        char *end;
        errno = 0;
        int64_t timestamp = strtoll(ctx->args, &end, 10);
        if (end == ctx->args || *end != '\0' || errno == ERANGE) {
            return create_json_response(false, "Invalid timestamp", NULL, response, len);
        }
        /* -INT64_MIN is UB; reject it before localtime()/the manual
         * negative-to-string conversion below. */
        if (timestamp == INT64_MIN) {
            return create_json_response(false, "Invalid timestamp", NULL, response, len);
        }

        /* Convert Unix timestamp to YMDHMS */
        time_t ts = (time_t)timestamp;
        struct tm *tm_info = localtime(&ts);
        if (!tm_info) {
            return create_json_response(false, "Invalid time", NULL, response, len);
        }

        uint16_t year = tm_info->tm_year + 1900;
        uint8_t month = tm_info->tm_mon + 1;
        uint8_t day = tm_info->tm_mday;
        uint8_t hour = tm_info->tm_hour;
        uint8_t min = tm_info->tm_min;
        uint8_t sec = tm_info->tm_sec;

        c->time.year = year;
        c->time.month = month;
        c->time.day = day;
        c->time.hour = hour;
        c->time.min = min;
        c->time.sec = sec;
        c->time.base_uptime_ms = k_uptime_get();
        c->time.valid = true;
        c->time.restored = false;   /* live sync arrived */

        /* Save to storage */
        config_set_time_ymd(year, month, day, hour, min, sec);

        char data[64];
        /* Manual int64 to string conversion - Zephyr snprintf doesn't support %lld */
        char ts_str[32];
        int64_t ts_val = timestamp;
        int ts_idx = 0;
        bool negative = ts_val < 0;
        if (negative) ts_val = -ts_val;

        /* Convert to string (reverse order) */
        if (ts_val == 0) {
            ts_str[ts_idx++] = '0';
        } else {
            while (ts_val > 0) {
                ts_str[ts_idx++] = '0' + (ts_val % 10);
                ts_val /= 10;
            }
        }
        if (negative) ts_str[ts_idx++] = '-';

        /* Reverse to get correct order */
        for (int i = 0; i < ts_idx / 2; i++) {
            char tmp = ts_str[i];
            ts_str[i] = ts_str[ts_idx - 1 - i];
            ts_str[ts_idx - 1 - i] = tmp;
        }
        ts_str[ts_idx] = '\0';

        snprintf(data, sizeof(data), "{\"time\":%s}", ts_str);
        return create_json_response(true, NULL, data, response, len);
    } else {
        /* Get time: AT+TIME? */
        if (!c->time.valid) {
            return create_json_response(false, "Time not set (use AT+TIME=<timestamp>)", NULL, response, len);
        }

        uint16_t year;
        uint8_t month, day, hour, min, sec;
        if (!clip_get_current_time(&year, &month, &day, &hour, &min, &sec)) {
            return create_json_response(false, "Time error", NULL, response, len);
        }

        /* Return ISO 8601 format to be compatible with clip.
         * "restored":true — clock came from the boot settings restore, no
         * live sync since; the power-off gap is unknowable (no RTC), so
         * the app should push AT+TIME=<ts> to correct it.
         * "uptime": seconds since boot — if this is small while the device
         * has "been on for days", it silently rebooted (crash/brownout),
         * which is how a stale clock appears without a user power-off. */
        char time_buf[64];
        snprintf(time_buf, sizeof(time_buf),
                 "\"%04u-%02u-%02uT%02u:%02u:%02uZ\"",
                 year, month, day, hour, min, sec);

        char data[144];
        snprintf(data, sizeof(data),
                 "{\"time\":%s,\"restored\":%s,\"uptime\":%lu}",
                 time_buf, c->time.restored ? "true" : "false",
                 (unsigned long)(k_uptime_get() / 1000));
        return create_json_response(true, NULL, data, response, len);
    }
}

/* MODE Command Handler - Get/Set recording mode */
static int cmd_mode_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    struct clip_context *c = clip_get_context();

    if (ctx->type == AT_CMD_TYPE_SET) {
        /* Set mode: AT+MODE=<normal|enhanced> */
        if (!ctx->args || strlen(ctx->args) == 0) {
            return create_json_response(false, "Missing mode value", NULL, response, len);
        }

        /* Convert to lowercase for comparison */
        char mode_str[32];
        strncpy(mode_str, ctx->args, sizeof(mode_str) - 1);
        mode_str[sizeof(mode_str) - 1] = '\0';
        for (char *p = mode_str; *p; p++) {
            if (*p >= 'A' && *p <= 'Z') {
                *p = *p - 'A' + 'a';
            }
        }

        enum recording_mode mode;
        if (strcmp(mode_str, "normal") == 0) {
            mode = MODE_NORMAL;
        } else if (strcmp(mode_str, "enhanced") == 0) {
            mode = MODE_ENHANCED;
        } else {
            return create_json_response(false, "Mode must be normal or enhanced", NULL, response, len);
        }

        c->config.mode = mode;
        config_set_mode(mode);

        char data[32];
        snprintf(data, sizeof(data), "{\"mode\":\"%s\"}", mode_str);
        return create_json_response(true, NULL, data, response, len);
    } else {
        /* Get mode: AT+MODE? */
        const char *mode_str = (c->config.mode == MODE_NORMAL) ? "normal" : "enhanced";
        char data[32];
        snprintf(data, sizeof(data), "{\"mode\":\"%s\"}", mode_str);
        return create_json_response(true, NULL, data, response, len);
    }
}

/* LOG Command Handler - control the FS (SD card) log backend.
 * AT+LOG=off (default) | info | debug. Default off so the SD can idle-power-off;
 * when on, INF (or DBG) level logs persist to /SD:/LOG. */
static int cmd_log_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    if (ctx->type == AT_CMD_TYPE_SET) {
        if (!ctx->args || strlen(ctx->args) == 0) {
            return create_json_response(false, "Missing log mode", NULL, response, len);
        }

        char mode[32];
        strncpy(mode, ctx->args, sizeof(mode) - 1);
        mode[sizeof(mode) - 1] = '\0';
        for (char *p = mode; *p; p++) {
            if (*p >= 'A' && *p <= 'Z') {
                *p = *p - 'A' + 'a';
            }
        }

        if (strcmp(mode, "off") == 0) {
            log_fs_active = false;
            log_fs_debug = false;
            const struct log_backend *fs_be = log_backend_get_by_name("log_backend_fs");
            if (fs_be) {
                log_backend_deactivate(fs_be);
            }
            char data[32];
            snprintf(data, sizeof(data), "{\"log\":\"off\"}");
            return create_json_response(true, NULL, data, response, len);
        }

        if (strcmp(mode, "info") != 0 && strcmp(mode, "debug") != 0) {
            return create_json_response(false, "Log mode must be off, info or debug",
                                        NULL, response, len);
        }

        /* Production caps LOG_MAX_LEVEL at INF (DBG not compiled). Reject
         * instead of silently accepting a level that cannot emit records. */
        if (strcmp(mode, "debug") == 0 &&
            CONFIG_LOG_MAX_LEVEL < LOG_LEVEL_DBG) {
            return create_json_response(false,
                                        "Debug log not available in this build",
                                        NULL, response, len);
        }

        uint32_t level = (strcmp(mode, "debug") == 0) ? LOG_LEVEL_DBG : LOG_LEVEL_INF;

        if (reject_if_usb_msc(response, len)) {
            return 0;
        }

        /* SD may be idle-powered-off; bring it up before enabling the backend */
        if (storage_ensure_mounted() != 0) {
            return create_json_response(false, "SD card not available", NULL, response, len);
        }

        const struct log_backend *fs_be = log_backend_get_by_name("log_backend_fs");
        if (!fs_be) {
            return create_json_response(false, "FS log backend unavailable", NULL, response, len);
        }

        log_backend_activate(fs_be, NULL);
        uint32_t src_cnt = log_src_cnt_get(0);
        for (uint32_t i = 0; i < src_cnt; i++) {
            log_filter_set(fs_be, 0, (int16_t)i, level);
        }
        log_fs_active = true;
        log_fs_debug = (level == LOG_LEVEL_DBG);
        clip_storage_activity_notify();

        char data[32];
        snprintf(data, sizeof(data), "{\"log\":\"%s\"}", mode);
        return create_json_response(true, NULL, data, response, len);
    } else {
        /* AT+LOG? */
        const char *m = log_fs_active ? (log_fs_debug ? "debug" : "info") : "off";
        char data[32];
        snprintf(data, sizeof(data), "{\"log\":\"%s\"}", m);
        return create_json_response(true, NULL, data, response, len);
    }
}

bool clip_log_fs_active(void)
{
    return log_fs_active;
}

/*
 * Reflect the backend's actual state. main.c activates/deactivates the FS
 * backend at boot (and skips it entirely when the SD failed to mount), so
 * the idle-power-off gate must follow main rather than the Kconfig default.
 */
void clip_log_fs_set_active(bool active)
{
    log_fs_active = active;
    if (!active) {
        log_fs_debug = false;
    }
}

/*
 * Release the FS log backend and wait for it to close its file.
 *
 * Any operation that unmounts/formats the SD card (AT+FORMAT, AT+FACTORY)
 * or hands the raw card to USB MSC must call this first: the backend holds
 * an open file in /SD:/LOG, fs_unmount then fails with no error checked,
 * and the card ends up mounted while the caller believes it is not.
 */
void clip_log_fs_disable(void)
{
    if (!log_fs_active) {
        return;
    }

    log_fs_active = false;
    log_fs_debug = false;
    const struct log_backend *fs_be = log_backend_get_by_name("log_backend_fs");
    if (fs_be) {
        log_backend_deactivate(fs_be);
    }
    /* Give the backend a moment to close its file. */
    k_sleep(K_MSEC(100));
}

/* Keep AT+TEXT literal, including numeric prefixes and commas. */
static uint8_t display_seconds(const char **args, bool *priority)
{
    const char *p = *args;
    unsigned int value = 0;

    while (*p >= '0' && *p <= '9') {
        value = value * 10 + (*p++ - '0');
        if (value > 60) {
            return 0;
        }
    }
    if (p[0] == ':' && (p[1] == '0' || p[1] == '1')) {
        *priority = p[1] == '1';
        p += 2;
    }
    if (!value || *p != ',') {
        return 0;
    }
    *args = p + 1;
    return value;
}

/* The AT worker serializes uploads. Only a complete frame reaches the UI. */
static struct {
    uint8_t pixels[DISPLAY_PAGE_COUNT * DISPLAY_PAGE_BYTES];
    uint8_t format, frame;
    uint16_t used;
    uint8_t next, transport, seconds;
    bool priority;
    int64_t deadline;
} bitmap_upload;

/* Header: 89 4f, version/encoding, frame ID, final flag + sequence, seconds.
 * The shared staging area holds either six AT pages or one binary frame. */
int at_bitmap_packet(const uint8_t *p, size_t size, char *response, size_t len)
{
    /* Bit 7 of the duration byte opts into replacing the recording page.
     * Old firmware rejects it as an out-of-range duration. */
    if (size <= 6 || size > 182 || (p[2] < DISPLAY_RAW || p[2] > DISPLAY_DELTA) ||
        !(p[5] & 0x7f) || (p[5] & 0x7f) > 60) {
        goto invalid;
    }
    unsigned int seq = p[4] & 0x7f;
    bool final = (p[4] & 0x80) != 0;
    if (!seq) {
        bitmap_upload.used = 0;
        bitmap_upload.frame = p[3];
        bitmap_upload.format = p[2];
        bitmap_upload.seconds = p[5];
    } else if (seq != bitmap_upload.next || p[2] != bitmap_upload.format ||
               p[3] != bitmap_upload.frame || p[5] != bitmap_upload.seconds ||
               k_uptime_get() >= bitmap_upload.deadline) {
        goto invalid;
    }
    if (size - 6 > sizeof(bitmap_upload.pixels) - bitmap_upload.used) {
        goto invalid;
    }
    memcpy(bitmap_upload.pixels + bitmap_upload.used, p + 6, size - 6);
    bitmap_upload.used += size - 6;
    if (final) {
        bitmap_upload.next = 0;
        int err = display_post_frame(bitmap_upload.pixels, bitmap_upload.used,
                                     p[2], p[5] & 0x7f, (p[5] & 0x80) != 0);
        if (err == -ESTALE) {
            return create_json_response(false, "OLED base mismatch", NULL, response, len);
        }
        if (err == -EINVAL) {
            goto invalid;
        }
        if (err) {
            return create_json_response(false, "Display busy", NULL, response, len);
        }
    } else {
        if (seq == 127 || bitmap_upload.used == sizeof(bitmap_upload.pixels)) {
            goto invalid;
        }
        bitmap_upload.next = seq + 1;
        bitmap_upload.deadline = k_uptime_get() + 10000;
    }
    return create_json_response(true, NULL, NULL, response, len);

invalid:
    bitmap_upload.next = 0;
    return create_json_response(false, "Invalid OLED frame", NULL, response, len);
}

static int cmd_bitmap_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    const char *p = ctx->args;
    bool priority = false;
    uint8_t seconds = display_seconds(&p, &priority);
    int page = p[0] - '0';

    if (!seconds || page < 0 || page >= DISPLAY_PAGE_COUNT || p[1] != ',' ||
        strlen(p + 2) != DISPLAY_PAGE_BYTES * 2) {
        return create_json_response(false, "Expected seconds 1-60,page 0-5,176 hex digits", NULL, response, len);
    }
    if (page && (priority != bitmap_upload.priority || bitmap_upload.format || page != bitmap_upload.next || seconds != bitmap_upload.seconds ||
                 ctx->transport_type != bitmap_upload.transport ||
                 k_uptime_get() >= bitmap_upload.deadline)) {
        return create_json_response(false, "Restart bitmap at page 0", NULL, response, len);
    }
    bitmap_upload.next = 0;
    bitmap_upload.format = 0;
    if (hex2bin(p + 2, DISPLAY_PAGE_BYTES * 2, bitmap_upload.pixels + page * DISPLAY_PAGE_BYTES,
                DISPLAY_PAGE_BYTES) != DISPLAY_PAGE_BYTES) {
        return create_json_response(false, "Invalid hex", NULL, response, len);
    }
    if (page + 1 == DISPLAY_PAGE_COUNT) {
        if (display_post_frame(bitmap_upload.pixels, sizeof(bitmap_upload.pixels), DISPLAY_RAW, seconds, priority)) {
            return create_json_response(false, "Display busy", NULL, response, len);
        }
    } else {
        bitmap_upload.next = page + 1;
        bitmap_upload.priority = priority;
        bitmap_upload.seconds = seconds;
        bitmap_upload.transport = ctx->transport_type;
        bitmap_upload.deadline = k_uptime_get() + 10000;
    }
    return create_json_response(true, NULL, NULL, response, len);
}

static int cmd_clear_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    bitmap_upload.next = 0;
    int err = display_post_event(UI_EVENT_TEXT_CLEAR);
    return create_json_response(!err, err ? "Display busy" : NULL, NULL, response, len);
}

static int cmd_text_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    const char *text = ctx->args;
    bool priority = false;
    uint8_t seconds = strcmp(ctx->name, "TEXT") == 0 ? 5 : display_seconds(&text, &priority);

    if (!seconds) {
        return create_json_response(false, "Expected seconds 1-60,text", NULL, response, len);
    }
    int err = display_post_text(text, seconds, priority);
    if (err) {
        const char *reason = err == -EINVAL ? "Expected 1-2 ASCII lines, 1-64 chars each, separated by |"
                                            : "Display busy";
        return create_json_response(false, reason, NULL, response, len);
    }
    return create_json_response(true, NULL, NULL, response, len);
}

/* BRIGHTNESS Command Handler - Get/Set OLED brightness */
static int cmd_brightness_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    struct clip_context *c = clip_get_context();

    if (ctx->type == AT_CMD_TYPE_SET) {
        /* Set brightness: AT+BRIGHTNESS=<0-255> */
        if (!ctx->args || strlen(ctx->args) == 0) {
            return create_json_response(false, "Missing brightness value", NULL, response, len);
        }

        int brightness;
        if (extract_int(ctx->args, &brightness) != 0) {
            return create_json_response(false, "Invalid brightness", NULL, response, len);
        }

        /* Validate brightness range */
        if (brightness < 0 || brightness > 255) {
            return create_json_response(false, "Brightness must be 0-255", NULL, response, len);
        }

        c->config.oled_brightness = brightness;
        config_set_oled_brightness(brightness);
        clip_display_set_brightness((uint8_t)brightness);

        /* Show status bar briefly to confirm brightness change */
        clip_post_event(CLIP_EVENT_STATUS_SHOW);

        char data[32];
        snprintf(data, sizeof(data), "{\"brightness\":%u}", brightness);
        return create_json_response(true, NULL, data, response, len);
    } else {
        /* Get brightness: AT+BRIGHTNESS? */
        char data[32];
        snprintf(data, sizeof(data), "{\"brightness\":%u}", c->config.oled_brightness);
        return create_json_response(true, NULL, data, response, len);
    }
}

/* POWEROFF Command Handler - Shutdown the device */
static int cmd_poweroff_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /* The PMIC will not enter ship mode while VBUS is present: the EXEC
     * handler would fail, recover and notify "failed". Refuse up-front
     * with a clear message instead. Gate on VBUS presence, NOT on
     * battery_charging — a FULL pack on USB reports charging=false but
     * ship mode is still refused. (The button path uses the same gate.) */
    if (battery_vbus_present()) {
        return create_json_response(false, "USB power present — unplug USB first",
                                    NULL, response, len);
    }

    /* Send success response first */
    int ret = create_json_response(true, NULL, "{\"poweroff\":\"shutting down\"}", response, len);

    k_sleep(K_MSEC(500));

    /* Direct wake of the dedicated shutdown thread — bypasses the
     * event queue entirely (no drop, no retry needed). */
    clip_request_shutdown();

    return ret;
}

/* FACTORY Command Handler - Factory reset */
static int cmd_factory_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    if (reject_if_usb_msc(response, len)) {
        return 0;
    }

    /* Check for confirmation parameter */
    char confirm_str[32];
    if (ctx->args && strlen(ctx->args) > 0) {
        strncpy(confirm_str, ctx->args, sizeof(confirm_str) - 1);
        confirm_str[sizeof(confirm_str) - 1] = '\0';
        for (char *p = confirm_str; *p; p++) {
            if (*p >= 'A' && *p <= 'Z') {
                *p = *p - 'A' + 'a';
            }
        }

        if (strcmp(confirm_str, "confirm") != 0 && strcmp(confirm_str, "yes") != 0) {
            return create_json_response(false, "Add 'confirm' or 'yes' to proceed", NULL, response, len);
        }
    } else {
        return create_json_response(false, "Add 'confirm' or 'yes' to proceed", NULL, response, len);
    }

    /* Destructive guard: formatting under an active recording/transfer
     * fails (f_mkfs on a held volume) — and previously still replied
     * ok:true while the erase was silently skipped. */
    if (audio_is_recording() || audio_start_pending() || transfer_is_active()) {
        return create_json_response(false, "Recording or transfer active, stop first",
                                    NULL, response, len);
    }

    /* The format runs right here while the event thread keeps dispatching
     * button presses: from now on no recording may start. */
    atomic_set(&data_reset_pending, 1);

    /* Perform factory reset (clear LittleFS config) */
    int err = config_factory_reset();
    if (err) {
        atomic_clear(&data_reset_pending);
        return create_json_response(false, "Factory reset failed", NULL, response, len);
    }

    /* Release the SD log file before formatting: the FS log backend holds
     * /SD:/LOG open, so fs_unmount fails and f_mkfs runs on a still-mounted
     * volume. clip_log_fs_disable() also waits for the file to close. */
    clip_log_fs_disable();

    /* Format SD card (clear FATFS recordings) */
    err = storage_format_card();

    if (err) {
        /* Format failed: settings were already reset, but the SD erase did
         * NOT happen. Reply failure and do NOT clear bonds or reboot — the
         * half-reset state stays visible and the recordings are provably
         * intact (previously this replied ok:true and continued). */
        LOG_ERR("Factory reset: SD format %d", err);
        /* No reboot follows this failure: the device stays usable. */
        atomic_clear(&data_reset_pending);
        return create_json_response(false,
            "Factory reset failed (SD format) — recordings NOT erased",
            NULL, response, len);
    }

    /* Send response before clearing bonds (which may drop BLE link) */
    int ret = create_json_response(true, "Factory reset complete, rebooting...",
                                   NULL, response, len);

    /* Schedule: clear bonds then reboot */
    schedule_reboot(500, true);

    return ret;
}

/* AT+WIFI=off and AT+WSTA=off sent over UDP: the reply travels over the
 * WiFi the command turns off, so after the teardown it never arrives. The
 * handler answers first and the teardown runs here, on the AT server thread,
 * as soon as the response is out. */
static bool wifi_off_back_to_ap;   /* AT+WSTA=off: the next AT+WIFI=on is AP again */

static void wifi_off_after_reply(void)
{
    struct clip_event_result_info info;

    k_sleep(K_MSEC(300));   /* the datagram leaves the radio first */
    if (clip_post_event_sync(CLIP_EVENT_WIFI_OFF, &info) == 0) {
        wifi_wait_ops_done(K_SECONDS(10));
    }
    if (wifi_ap_is_running()) {
        LOG_WRN("wifi off after reply: still running");
    }
    if (wifi_off_back_to_ap) {
        wifi_off_back_to_ap = false;
        wifi_set_mode_sta(false);
    }
}

/* WSTA Command Handler - STA mode (device joins the user's router).
 *
 * AT+WSTA=<ssid>,<psk>   Store router credentials, switch to STA, connect
 * AT+WSTA=on             Connect with the stored credentials
 * AT+WSTA=off            Disconnect; the mode falls back to AP (AT+WIFI)
 * AT+WSTA?               Status (running, ssid, LAN ip, port)
 *
 * Why a separate command: AT+WIFI keeps its exact AP-only contract (legacy
 * clients are untouched); only additive JSON keys ("mode") were added there.
 * The whole event/state-machine/worker flow is shared with AP mode — the
 * dispatcher still commits WIFI_SYNC, the worker still runs wifi_on(), and
 * wifi_on() branches on the mode set here.
 */
static int cmd_wsta_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    if (ctx->type == AT_CMD_TYPE_SET || ctx->type == AT_CMD_TYPE_EXEC) {
        char args[128];

        if (!ctx->args || strlen(ctx->args) == 0) {
            return create_json_response(false, "Usage: AT+WSTA=<ssid>,<psk> | on | off", NULL, response, len);
        }
        strncpy(args, ctx->args, sizeof(args) - 1);
        args[sizeof(args) - 1] = '\0';

        char arg[16];
        strncpy(arg, args, sizeof(arg) - 1);
        arg[sizeof(arg) - 1] = '\0';
        for (char *p = arg; *p; p++) {
            if (*p >= 'A' && *p <= 'Z') {
                *p = *p - 'A' + 'a';
            }
        }

        bool want_connect = false;
        bool have_creds = false;

        /* Diagnostics (there is no console in the field). */
        if (strcmp(arg, "scan") == 0) {
            char out[176];
            char data[224];

            wifi_scan_probe(out, sizeof(out));
            snprintf(data, sizeof(data), "{\"scan\":\"%s\"}", out);
            return create_json_response(true, NULL, data, response, len);
        }
        /* ps<ms>, digits only: a network whose name starts with "ps"
         * (AT+WSTA=ps-home,<psk>) is still a network. */
        if (strncmp(arg, "ps", 2) == 0 && arg[2] != '\0' &&
            strspn(args + 2, "0123456789") == strlen(args + 2)) {
            /* 0 disables power save, otherwise the stay-awake time
             * after a TX. Takes effect at the next association. */
            char data[96];
            long v = strtol(arg + 2, NULL, 10);

            if (v < 0 || v > 10000) {
                return create_json_response(false, "Usage: AT+WSTA=ps<ms 0-10000>", NULL, response, len);
            }
            snprintf(data, sizeof(data), "{\"ps_timeout_ms\":%u}",
                     (unsigned)wifi_sta_ps_config((unsigned)v));
            return create_json_response(true, NULL, data, response, len);
        }
        if (strcmp(arg, "diag") == 0) {
            size_t heap_free = 0, heap_max = 0;
            uint16_t ev_conn = 0, ev_disc = 0, ev_addr = 0;
            int conn_ms = 0;
            char data[400];

            wifi_heap_stats(&heap_free, &heap_max);
            wifi_sta_event_stats(&ev_conn, &ev_disc, &ev_addr, &conn_ms);
            uint16_t c_on = 0, c_off = 0, c_conn = 0;

            wifi_call_stats(&c_on, &c_off, &c_conn);
            snprintf(data, sizeof(data),
                     "{\"supp\":\"%s\",\"ev\":\"%u/%u/%u\",\"conn_ms\":%d,"
                     "\"calls\":\"%u/%u/%u\",\"idle_offs\":%u,\"heap_free\":%u,"
                     "\"heap_max_used\":%u,\"audio_stack_free\":%u,"
                     "\"resetreas\":%u,\"fault\":\"%s\"}",
                     wifi_supp_state_name(), (unsigned)ev_conn, (unsigned)ev_disc,
                     (unsigned)ev_addr, conn_ms, (unsigned)c_on, (unsigned)c_off,
                     (unsigned)c_conn, (unsigned)wifi_idle_off_count(),
                     (unsigned)heap_free, (unsigned)heap_max,
                     (unsigned)audio_thread_stack_free(),
                     (unsigned)fault_record_resetreas(), fault_record_get());
            return create_json_response(true, NULL, data, response, len);
        }

        if (strcmp(arg, "off") == 0 || strcmp(arg, "0") == 0) {
            if (wifi_ap_is_running()) {
                if (ctx->transport_type == TRANSPORT_TYPE_UDP) {
                    wifi_off_back_to_ap = true;
                    ctx->after_reply = wifi_off_after_reply;
                    return create_json_response(true, NULL, "{\"mode\":\"ap\"}",
                                                response, len);
                }
                struct clip_event_result_info info;
                int ret = clip_post_event_sync(CLIP_EVENT_WIFI_OFF, &info);
                if (ret == 0) {
                    wifi_wait_ops_done(K_SECONDS(10));
                }
            }
            wifi_set_mode_sta(false);   /* AT+WIFI=on is AP again */
            return create_json_response(true, NULL, "{\"mode\":\"ap\"}", response, len);
        } else if (strcmp(arg, "on") == 0 || strcmp(arg, "1") == 0) {
            if (!config_get_wifi_sta_ssid()[0]) {
                return create_json_response(false, "No credentials, use AT+WSTA=<ssid>,<psk>", NULL, response, len);
            }
            want_connect = true;
        } else {
            /* <ssid>,<psk> — split on the FIRST comma so a psk may contain
             * commas; an ssid may not (documented limitation). */
            char *comma = strchr(args, ',');
            if (!comma) {
                return create_json_response(false, "Usage: AT+WSTA=<ssid>,<psk>", NULL, response, len);
            }
            *comma = '\0';
            const char *ssid = args;
            const char *psk = comma + 1;
            size_t slen = strlen(ssid);
            size_t plen = strlen(psk);

            if (slen == 0 || slen > 32) {
                return create_json_response(false, "Invalid SSID (1-32 chars)", NULL, response, len);
            }
            if (plen != 0 && (plen < 8 || plen > 64)) {
                return create_json_response(false, "Invalid PSK (8-64 chars, or empty for open)", NULL, response, len);
            }
            if (config_set_wifi_sta_creds(ssid, psk) != 0) {
                return create_json_response(false, "Failed to save credentials", NULL, response, len);
            }
            have_creds = true;
            want_connect = true;
        }

        if (want_connect) {
            /* Same power gate as AP mode: WiFi is a tens-of-mA load. */
            if (!wifi_ap_is_running() && !battery_wifi_allowed()) {
                return create_json_response(false, "Battery too low, charge first", NULL, response, len);
            }

            /* Already up in the other mode: tear down first so wifi_on()
             * runs the STA path. Same mode already up: just reconnect. */
            if (wifi_ap_is_running() && !wifi_is_sta_mode()) {
                struct clip_event_result_info info;
                int ret = clip_post_event_sync(CLIP_EVENT_WIFI_OFF, &info);
                if (ret == 0) {
                    wifi_wait_ops_done(K_SECONDS(10));
                }
            } else if (wifi_ap_is_running() && wifi_is_sta_mode()) {
                struct clip_event_result_info info;
                int ret = clip_post_event_sync(CLIP_EVENT_WIFI_OFF, &info);
                if (ret == 0) {
                    wifi_wait_ops_done(K_SECONDS(10));
                }
            }

            wifi_set_mode_sta(true);

            struct clip_event_result_info info;
            int ret = clip_post_event_sync(CLIP_EVENT_WIFI_ON, &info);
            if (ret != 0 || info.result != CLIP_EVENT_OK) {
                if (info.result == CLIP_EVENT_INVALID) {
                    return create_json_response(false, "Cannot start WiFi in current state", NULL, response, len);
                }
                char msg[96];

                snprintf(msg, sizeof(msg), "Failed to start STA (%s)", wifi_get_last_error());
                return create_json_response(false, msg, NULL, response, len);
            }

            /* STA bring-up budget: up to 3 associate attempts x 20 s +
             * DHCP 20 s. The worker answers well inside this. */
            ret = wifi_wait_ops_done(K_SECONDS(40));

            /* Same rule as AT+WIFI=on: the verdict is the COMPLETED
             * OPERATION. The up-flag is also written from the mgmt
             * thread (lease event) and was seen still down a moment after
             * the worker reported success — give it a short grace window
             * before answering failure for an op that succeeded. */
            for (int i = 0; i < 20 && ret == 0 && !wifi_ap_is_running(); i++) {
                k_sleep(K_MSEC(100));
            }

            if (!wifi_ap_is_running()) {
                char msg[160];
                uint16_t c_on = 0, c_off = 0, c_conn = 0;

                wifi_call_stats(&c_on, &c_off, &c_conn);
                /* wifi_last_error names the stage (request refused, no
                 * association result, association status, DHCP timeout);
                 * rc / call counts follow a false failure once seen after
                 * a successful association. */
                if (ret == -EAGAIN) {
                    snprintf(msg, sizeof(msg), "STA start timed out (%s rc=%d c=%u/%u/%u m=%u)",
                             wifi_get_last_error(), ret, (unsigned)c_on,
                             (unsigned)c_off, (unsigned)c_conn,
                             (unsigned)wifi_ap_run_mark());
                } else {
                    snprintf(msg, sizeof(msg), "Failed to connect (%s rc=%d c=%u/%u/%u m=%u)",
                             wifi_get_last_error(), ret, (unsigned)c_on,
                             (unsigned)c_off, (unsigned)c_conn,
                             (unsigned)wifi_ap_run_mark());
                }
                return create_json_response(false, msg, NULL, response, len);
            }

            char data[256];
            snprintf(data, sizeof(data),
                     "{\"mode\":\"sta\",\"ssid\":\"%s\",\"ip\":\"%s\",\"port\":%d}",
                     config_get_wifi_sta_ssid(), wifi_get_ip_address(), WIFI_AP_UDP_PORT);
            return create_json_response(true, NULL, data, response, len);
        }

        (void)have_creds;
        return create_json_response(false, "Usage: AT+WSTA=<ssid>,<psk> | on | off", NULL, response, len);
    }

    /* Query */
    char data[288];
    if (wifi_ap_is_running() && wifi_is_sta_mode()) {
        snprintf(data, sizeof(data),
                 "{\"running\":true,\"mode\":\"sta\",\"ssid\":\"%s\",\"ip\":\"%s\",\"port\":%d,"
                 "\"supp\":\"%s\",\"last_error\":\"%s\"}",
                 config_get_wifi_sta_ssid(), wifi_get_ip_address(), WIFI_AP_UDP_PORT,
                 wifi_supp_state_name(), wifi_get_last_error());
    } else {
        snprintf(data, sizeof(data),
                 "{\"running\":false,\"mode\":\"%s\",\"ssid\":\"%s\",\"supp\":\"%s\","
                 "\"last_error\":\"%s\"}",
                 wifi_is_sta_mode() ? "sta" : "ap", config_get_wifi_sta_ssid(),
                 wifi_supp_state_name(), wifi_get_last_error());
    }
    return create_json_response(true, NULL, data, response, len);
}

/*
 * AT+WSCAN          Scan both bands, list the strongest networks (page 1)
 * AT+WSCAN?<page>   A page of that scan, without scanning again
 * AT+WSCAN?         Page 1 of that scan
 *
 * What a phone needs to set router mode (AT+WSTA=<ssid>,<psk>) from a list
 * instead of a typed name: per network the name, the band, the channel, the
 * signal and the security of its strongest BSS. A network on both bands is
 * one entry, as the stronger BSS. Hidden networks are not listed. "wpa2" is
 * what AT+WSTA joins with a password, a WPA2/WPA3 network included; "wpa3"
 * is WPA3-only, which this build cannot join, as it cannot "wpa", "wep" or
 * "enterprise".
 *
 * A scan powers the radio for a few seconds: it is refused while a recording
 * runs or is paused and below the Wi-Fi battery floor, and it cannot run
 * while the Wi-Fi is up.
 */
static int cmd_wscan_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    int page = 1;
    /* A page must fit the response buffer even with 32-byte SSIDs: about
     * 128 bytes per network and 96 for the frame around them. */
    int per_page = (int)((len - 96) / 128);
    int64_t offset;
    int total, end, i, n;
    char *p = response;
    size_t rem = len;
    bool first = true;

    if (per_page < 1) {
        per_page = 1;
    }

    if (ctx->type == AT_CMD_TYPE_EXEC) {
        enum clip_state state = clip_event_get_state();
        char why[24];
        int ret;

        if (state == CLIP_STATE_RECORDING || state == CLIP_STATE_PAUSED) {
            return create_json_response(false, "Recording active, stop first",
                                        NULL, response, len);
        }
        if (!battery_wifi_allowed()) {
            return create_json_response(false, "Battery too low, charge first",
                                        NULL, response, len);
        }
        ret = wifi_scan_networks(why, sizeof(why));
        if (ret == -EBUSY) {
            return create_json_response(false, "WiFi is running, turn it off first",
                                        NULL, response, len);
        }
        if (ret != 0) {
            char msg[48];

            /* why[] names the stage, as AT+WSTA=scan reports it. */
            snprintf(msg, sizeof(msg), "Scan failed: %s", why);
            return create_json_response(false, msg, NULL, response, len);
        }
    } else if (ctx->type == AT_CMD_TYPE_SET) {        /* AT+WSCAN?<page> */
        if (ctx->args[0] != '?') {
            return create_json_response(false, "Usage: AT+WSCAN | AT+WSCAN?<page>",
                                        NULL, response, len);
        }
        page = parse_int_clamped(ctx->args + 1, 1, INT_MAX, 1);
    }
    /* AT+WSCAN? and AT+WSCAN=? read page 1 of the last scan. */

    total = wifi_scan_network_count();
    offset = (int64_t)(page - 1) * per_page;
    if (offset > total) {
        offset = total;   /* a page far beyond the end: no overflow below */
    }
    end = offset + per_page < total ? (int)(offset + per_page) : total;

    n = snprintf(p, rem,
                 "{\"ok\":true,\"data\":{\"total\":%d,\"page\":%d,\"per_page\":%d,"
                 "\"age_s\":%d,\"networks\":[",
                 total, page, per_page, wifi_scan_age_s());
    if (n < 0 || n >= rem) {
        return AT_ERR_NOMEM;
    }
    p += n;
    rem -= n;

    for (i = (int)offset; i < end; i++) {
        const struct wifi_scan_net *net = wifi_scan_network(i);

        if (net == NULL) {
            break;
        }
        n = snprintf(p, rem,
                     "%s{\"ssid\":\"%s\",\"band\":\"%s\",\"ch\":%u,\"rssi\":%d,\"sec\":\"%s\"}",
                     first ? "" : ",", net->ssid, wifi_band_name(net->band),
                     (unsigned)net->channel, (int)net->rssi,
                     wifi_sec_name(net->security, net->mfp));
        if (n < 0 || n >= rem) {
            break;   /* a short page, never a broken frame */
        }
        p += n;
        rem -= n;
        first = false;
    }

    n = snprintf(p, rem, "]}}\n");
    if (n < 0 || n >= rem) {
        return AT_ERR_NOMEM;
    }
    return (int)(p + n - response);
}

/* UDP - sync server for phone-less LAN sync (see udp_push.c):
 *   AT+UDP=<ip>,<port>   set the server (announcements + pull source)
 *   AT+UDP=auto,<0|1>    unattended sync: join the router by itself when
 *                        there is something to upload
 *   AT+UDP=off           clear the server (and auto)
 *   AT+UDP?              query */
static int cmd_udp_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    char data[160];

    if (ctx->type == AT_CMD_TYPE_SET || ctx->type == AT_CMD_TYPE_EXEC) {
        if (!ctx->args || strlen(ctx->args) == 0) {
            return create_json_response(false, "Usage: AT+UDP=<ip>,<port> | auto,<0|1> | off",
                                        NULL, response, len);
        }
        char args[80];

        strncpy(args, ctx->args, sizeof(args) - 1);
        args[sizeof(args) - 1] = '\0';
        for (char *q = args; *q; q++) {
            if (*q >= 'A' && *q <= 'Z') {
                *q = *q - 'A' + 'a';
            }
        }

        int rc = 0;

        if (strncmp(args, "auto,", 5) == 0) {
            if (strcmp(args + 5, "1") == 0) {
                if (!config_get_udp_host()[0]) {
                    return create_json_response(false, "No server, use AT+UDP=<ip>,<port> first",
                                               NULL, response, len);
                }
                rc = config_set_wifi_auto(true);
            } else if (strcmp(args + 5, "0") == 0) {
                rc = config_set_wifi_auto(false);
            } else {
                return create_json_response(false, "Usage: AT+UDP=auto,<0|1>", NULL, response, len);
            }
        } else if (strcmp(args, "off") == 0) {
            (void)config_set_wifi_auto(false);
            rc = config_set_udp_target("", config_get_udp_port());
        } else {
            /* <ip>,<port> */
            char *comma = strchr(args, ',');
            struct in_addr addr;
            long port = 8089;

            if (!comma) {
                return create_json_response(false, "Usage: AT+UDP=<ip>,<port> (IPv4 dotted quad)",
                                           NULL, response, len);
            }
            *comma = '\0';   /* split first: the address ends at the comma */
            if (net_addr_pton(AF_INET, args, &addr) != 0) {
                return create_json_response(false, "Usage: AT+UDP=<ip>,<port> (IPv4 dotted quad)",
                                           NULL, response, len);
            }
            if (comma[1] != '\0') {
                port = strtol(comma + 1, NULL, 10);
            }
            if (port < 1 || port > 65535) {
                return create_json_response(false, "Invalid port (1-65535)", NULL, response, len);
            }
            rc = config_set_udp_target(args, (uint16_t)port);
        }
        if (rc != 0) {
            return create_json_response(false, "Failed to save setting", NULL, response, len);
        }
        /* Target changed: re-parse it, and if unattended sync is on and
         * the card holds recordings, open a window right away. */
        udp_push_refresh();
        udp_push_auto_kick();
    }

    snprintf(data, sizeof(data),
             "{\"host\":\"%s\",\"port\":%u,\"auto\":%s,\"window_s\":%d}",
             config_get_udp_host(), (unsigned)config_get_udp_port(),
             config_get_wifi_auto() ? "true" : "false",
             CONFIG_CLIP_STA_WINDOW_S);
    return create_json_response(true, NULL, data, response, len);
}

/* REBOOT Command Handler - Reboot the device */
static int cmd_reboot_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /* Send success response first */
    int ret = create_json_response(true, NULL, "{\"reboot\":\"restarting\"}", response, len);

    /* Schedule reboot after response is sent */
    schedule_reboot(500, false);

    return ret;
}

/* DFU Command Handler - Reboot into MCUboot recovery mode */
static int cmd_dfu_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /* Set boot mode to bootloader before rebooting */
    int ret = bootmode_set(BOOT_MODE_TYPE_BOOTLOADER);
    if (ret != 0) {
        return create_json_response(false, "Failed to set boot mode", NULL, response, len);
    }

    clip_post_event(CLIP_EVENT_OTA_START);

    ret = create_json_response(true, NULL, "{\"dfu\":\"rebooting\"}", response, len);

    /* Schedule reboot after response is sent */
    schedule_reboot(500, false);

    return ret;
}

/* PAIR Command Handler - Query or reset BLE pairing */
/* AT+AUTODEL - auto-delete policy (days, or off).
 *
 * Restored for backward compatibility: every firmware up to v0.1.4 accepted
 * it and the Python SDK still sends it. As it always was, the value is stored
 * and reported and nothing is deleted — enforcing it was never implemented. */
static int cmd_autodel_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    if (ctx->type == AT_CMD_TYPE_SET) {
        char arg[32];
        int days;

        if (!ctx->args || strlen(ctx->args) == 0) {
            return create_json_response(false, "Missing autodel value", NULL, response, len);
        }

        strncpy(arg, ctx->args, sizeof(arg) - 1);
        arg[sizeof(arg) - 1] = '\0';
        for (char *p = arg; *p; p++) {
            if (*p >= 'A' && *p <= 'Z') {
                *p = *p - 'A' + 'a';
            }
        }

        if (strcmp(arg, "off") == 0 || strcmp(arg, "-1") == 0) {
            if (config_set_auto_delete_days(-1) != 0) {
                return create_json_response(false, "Failed to save setting", NULL, response, len);
            }
            return create_json_response(true, NULL, "{\"autodel\":\"off\"}", response, len);
        }

        if (extract_int(ctx->args, &days) != 0) {
            return create_json_response(false, "Invalid autodel value", NULL, response, len);
        }
        if (days < 0 || days > 30) {
            return create_json_response(false, "Auto-delete must be 0-30 days or off",
                                        NULL, response, len);
        }
        if (config_set_auto_delete_days((int8_t)days) != 0) {
            return create_json_response(false, "Failed to save setting", NULL, response, len);
        }
        char data[32];
        snprintf(data, sizeof(data), "{\"autodel\":%d}", days);
        return create_json_response(true, NULL, data, response, len);
    } else {
        /* AT+AUTODEL? and AT+AUTODEL */
        int8_t days = config_get_auto_delete_days();
        char data[32];

        if (days < 0) {
            snprintf(data, sizeof(data), "{\"autodel\":\"off\"}");
        } else {
            snprintf(data, sizeof(data), "{\"autodel\":%d}", (int)days);
        }
        return create_json_response(true, NULL, data, response, len);
    }
}

static int cmd_pair_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    if (ctx->type == AT_CMD_TYPE_SET) {
        /* AT+PAIR=reset - Clear bonds and reboot */
        if (!ctx->args || strcmp(ctx->args, "reset") != 0) {
            return create_json_response(false, "Use AT+PAIR=reset", NULL, response, len);
        }

        if (reject_if_usb_msc(response, len)) {
            return 0;
        }

        /* Destructive guard: the reset wipes the SD card in the background
         * — refuse while a recording or transfer holds the card. A start
         * still initialising holds it too. */
        if (audio_is_recording() || audio_start_pending() || transfer_is_active()) {
            return create_json_response(false, "Recording or transfer active, stop first",
                                        NULL, response, len);
        }
        atomic_set(&data_reset_pending, 1);

        /* Acknowledge first. bt_unpair() drops the very link this reply
         * travels on, so the bonds are cleared by the worker below — after
         * the 500 ms that gives the reply the same window a reboot has.
         * Cleared here, the reply went out after the link was gone: no BLE
         * client ever saw it and every app sat out its whole command
         * timeout, which is what "unpair takes forever" was. The card erase
         * is deferred for the same reason as before: FATFS may take seconds
         * to remove a card full of old recordings. A failed bond clear or
         * settings write is logged by the worker. */
        int err = k_work_schedule(&pair_reset_work, K_MSEC(500));
        if (err < 0) {
            LOG_ERR("schedule pair reset: %d", err);
            atomic_clear(&data_reset_pending);
            return create_json_response(false, "Failed to schedule SD erase", NULL,
                                        response, len);
        }

        return create_json_response(true, NULL,
                                    "{\"rebooting\":true,\"sd_erase\":\"pending\"}",
                                    response, len);
    } else {
        /* AT+PAIR? - Query pairing status. `value` and `addr` at the top
         * level: that is what every client reads (the app, the Flutter /
         * Android / iOS SDKs and the Python library). The payload used to be
         * passed where a message belongs, which produced
         * {"ok":true,"msg":""paired","addr":"..""} — not JSON, so the reply
         * failed to parse on every client. */
        char addr[18] = {0};
        bool bonded = (ble_get_bond_addr(addr, sizeof(addr)) == 0);

        if (bonded) {
            char data[64];
            snprintf(data, sizeof(data), "{\"value\":\"paired\",\"addr\":\"%s\"}", addr);
            return create_json_response(true, NULL, data, response, len);
        } else {
            return create_json_response(true, NULL, "{\"value\":\"unpaired\"}",
                                        response, len);
        }
    }
}

/* Per-request session ID buffer for LIST commands (no persistent cache) */
static char list_ids[50][16];

/* A response needs at most one page. For deeper pages keep the old
 * 200-ID scan window when possible. With a busy heap the storage cursor
 * can advance in smaller windows without skipping any sessions. */
static int list_session_page(int64_t offset, int limit, int *total)
{
    const int capacity = ARRAY_SIZE(list_ids);
    const int window = 200;

    if (limit <= 0 || limit > capacity) {
        return -EINVAL;
    }
    if (offset > capacity - limit && !audio_is_recording() && !audio_start_pending()) {
        char (*ids)[16] = k_malloc(window * sizeof(*ids));
        if (ids) {
            int n = storage_list_id_page(ids, window, offset, limit, total);
            if (n > 0) {
                memcpy(list_ids, ids, n * sizeof(*ids));
            }
            k_free(ids);
            return n;
        }
    }
    return storage_list_id_page(list_ids, capacity, offset, limit, total);
}

static int parse_pagination(const char *query, int *page, int *per_page, int max_pp)
{
    *page = 1;
    *per_page = 10;

    if (!query) return 0;

    char buf[32];
    strncpy(buf, query, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    char *token = strtok(buf, "&");
    if (token) {
        *page = parse_int_clamped(token, 1, INT_MAX, 1);
    }
    token = strtok(NULL, "&");
    if (token) {
        int pp = parse_int_clamped(token, 1, max_pp, 10);
        *per_page = pp;
    }
    return 0;
}

/* FORMAT Command Handler - Format SD card (delete all sessions) */
static int cmd_format_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    if (reject_if_usb_msc(response, len)) {
        return 0;
    }

    if (storage_ensure_mounted() != 0) {
        return create_json_response(false, "SD card not mounted", NULL, response, len);
    }

    /* Refuse while anything still owns the card: formatting unmounts it and
     * f_mkfs on a volume the transfer thread is still reading corrupts FAT
     * or leaves the card unmounted. FACTORY and PAIR already guard this. A
     * start still initialising owns it too (the pipeline is not up yet). */
    if (audio_is_recording() || audio_start_pending() || transfer_is_active()) {
        return create_json_response(false, "Recording or transfer active, stop first",
                                    NULL, response, len);
    }

    /* The FS log backend keeps /SD:/LOG open, which makes fs_unmount fail.
     * Release it before formatting (same as AT+FACTORY). */
    clip_log_fs_disable();

    int err = storage_format_card();
    if (err) {
        return create_json_response(false, "Format failed", NULL, response, len);
    }

    return create_json_response(true, NULL, NULL, response, len);
}

/* START Command Handler - Start recording */
static int cmd_start_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    struct clip_context *c = clip_get_context();
    enum recording_mode rec_mode;
    enum recording_mode previous_mode = c->config.mode;
    bool rtc_request = false;

    if (clip_data_reset_pending()) {
        return create_json_response(false, "Data reset in progress, wait for the reboot",
                                    NULL, response, len);
    }

    /* Critical-battery lockout (see battery.c): answer with a clear
     * message up-front; the event-layer guard covers the button path. */
    if (!battery_recording_allowed()) {
        return create_json_response(false, "Battery too low, charge first",
                                    NULL, response, len);
    }

    /* Parse mode parameter if provided */
    if (ctx->args && strlen(ctx->args) > 0) {
        char mode_str[32];
        strncpy(mode_str, ctx->args, sizeof(mode_str) - 1);
        mode_str[sizeof(mode_str) - 1] = '\0';

        for (char *p = mode_str; *p; p++) {
            if (*p >= 'A' && *p <= 'Z') {
                *p = *p - 'A' + 'a';
            }
        }

        /* "stereo" removed: the firmware records merged mono in every
         * mode (L+R pipeline); the alias falsely implied stereo output. */
        if (strcmp(mode_str, "normal") == 0) {
            rec_mode = MODE_NORMAL;
        } else if (strcmp(mode_str, "enhanced") == 0 || strcmp(mode_str, "merge") == 0) {
            rec_mode = MODE_ENHANCED;
        } else if (strcmp(mode_str, "rtc") == 0) {
            /* RTC: live Opus stream over BLE, nothing written to SD.
             * The persistent recording mode config is left untouched. */
            rtc_request = true;
            rec_mode = c->config.mode;
        } else {
            return create_json_response(false, "invalid mode (normal/enhanced/merge/rtc)", NULL, response, len);
        }

        /* Apply mode for this session */
        c->config.mode = rec_mode;
    } else {
        rec_mode = c->config.mode;
    }

    if (rtc_request) {
        /* RTC streams over BLE or Wi-Fi UDP (non-enhanced beside Wi-Fi).
         * Validate transport readiness before the confirmation buzz. */
        if (ctx->transport_type == TRANSPORT_TYPE_UDP) {
            if (!wifi_ap_is_running() || !transport_udp_is_active()) {
                return create_json_response(false,
                    "RTC over UDP requires WiFi active",
                    NULL, response, len);
            }
        } else if (ctx->transport_type == TRANSPORT_TYPE_BLE) {
            if (!ble_is_connected() || !ble_is_file_data_notify_enabled()) {
                return create_json_response(false,
                    "RTC requires BLE connected and file data notify enabled",
                    NULL, response, len);
            }
        } else {
            return create_json_response(false,
                "RTC streaming requires BLE or WiFi UDP",
                NULL, response, len);
        }
        /* The stream shares the transport with file transfer: mutually
         * exclusive (CLIP-015-002). */
        if (transfer_is_active()) {
            return create_json_response(false, "Transfer active, stop it first",
                                        NULL, response, len);
        }
    }

    /* Buzz BEFORE starting capture: the motor noise couples into the
     * mics (audio also waits for haptic quiet before powering them on). */
    haptic_play_pattern(HAPTIC_SHORT);

    struct clip_event_result_info info;
    int ret = clip_post_start_event_sync(rtc_request, ctx->transport_type, &info);

    if (ret != 0 || info.result != CLIP_EVENT_OK) {
        /* Nothing started, so nobody asked for that mode. Left in place it
         * stayed the reported mode and the mode of the next plain START and
         * of button recordings until a reboot (seen on the bench: a refused
         * AT+START=enhanced turned AT+MODE? to "enhanced"). */
        c->config.mode = previous_mode;
        if (info.result == CLIP_EVENT_INVALID) {
            if (clip_event_get_state() == CLIP_STATE_WIFI_SYNC) {
                return create_json_response(false, "WiFi active, cannot record",
                                           NULL, response, len);
            }
            if (usb_cdc_is_enabled()) {
                return create_json_response(false, "USB MSC active, disable USB first",
                                           NULL, response, len);
            }
            if (rtc_request) {
                return create_json_response(false,
                    "RTC start refused (already recording or BLE not ready)",
                    NULL, response, len);
            }
            return create_json_response(false, "Already recording or invalid state",
                                       NULL, response, len);
        }
        if (info.result == CLIP_EVENT_BUSY) {
            return create_json_response(false, "Audio module busy",
                                       NULL, response, len);
        }
        return create_json_response(false, "Failed to start recording",
                                   NULL, response, len);
    }

    const char *session_id = audio_get_session_id();
    char data[96];
    if (session_id) {
        if (rtc_request) {
            snprintf(data, sizeof(data),
                     "{\"session\":\"%s\",\"mode\":\"rtc\"}", session_id);
        } else {
            snprintf(data, sizeof(data), "{\"session\":\"%s\"}", session_id);
        }
    } else {
        snprintf(data, sizeof(data), "{}");
    }

    return create_json_response(true, NULL, data, response, len);
}

/* STOP Command Handler - Stop recording */
static int cmd_stop_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    const char *active = audio_get_session_id();
    if (!active) {
        return create_json_response(false, "No active session", NULL, response, len);
    }
    char session_id[STORAGE_SESSION_ID_LEN];
    snprintf(session_id, sizeof(session_id), "%s", active);

    struct clip_event_result_info info;
    int ret = clip_post_event_sync(CLIP_EVENT_STOP, &info);
    if (ret || info.result == CLIP_EVENT_BUSY) {
        return create_json_response(false, "Stop busy", NULL, response, len);
    }
    if (info.result == CLIP_EVENT_INVALID) {
        if (!audio_is_recording()) {
            return create_json_response(false, "Not recording", NULL, response, len);
        }
        /* Recover a state/audio mismatch without hiding failed cleanup. */
        ret = audio_stop_recording();
        if (!ret) {
            audio_get_stats(&info.stopped);
            ret = info.stopped.storage_error;
        }
    } else {
        ret = info.result == CLIP_EVENT_OK ? info.error_code : -EIO;
    }
    if (ret) {
        return create_json_response(false, ret == -ETIMEDOUT ?
                                    "Stop timeout, save unconfirmed" : "Recording save failed",
                                    NULL, response, len);
    }
    const struct audio_stats *audio_stats = &info.stopped;
    char data[256];
    snprintf(data, sizeof(data),
            "{\"session\":\"%s\","
            "\"duration\":%u,"
            "\"frames\":%u,"
            "\"file_count\":%u,"
            "\"total_size\":%u}",
            session_id,
            (uint32_t)(audio_stats->recording_time_ms / 1000),
            audio_stats->frames_encoded,
            audio_stats->file_count,
            audio_stats->total_bytes);

    /* No haptic here: the STOP event handler already gives the stop
     * feedback (HAPTIC_DOUBLE) for both button and AT paths. */

    return create_json_response(true, NULL, data, response, len);
}

/* PAUSE Command Handler - Pause recording */
static int cmd_pause_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /* RTC: pause the stream (audio pipeline keeps running). The state
     * machine stays in RECORDING because nothing on-card changes. */
    if (rtc_stream_session_active()) {
        rtc_stream_pause();
        return create_json_response(true, NULL,
                                    "{\"paused\":true,\"stream\":true}",
                                    response, len);
    }

    struct clip_event_result_info info;
    int ret = clip_post_event_sync(CLIP_EVENT_PAUSE, &info);

    if (ret != 0 || info.result != CLIP_EVENT_OK) {
        if (info.result == CLIP_EVENT_INVALID) {
            return create_json_response(false, "Not recording", NULL, response, len);
        }
        return create_json_response(false, "Failed to pause recording",
                                   NULL, response, len);
    }

    return create_json_response(true, NULL, "{\"paused\":true}", response, len);
}

/* RESUME Command Handler - Resume recording */
static int cmd_resume_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    if (rtc_stream_session_active()) {
        if (!rtc_stream_is_paused()) {
            return create_json_response(false, "Not paused", NULL, response, len);
        }
        rtc_stream_resume();
        return create_json_response(true, NULL,
                                    "{\"resumed\":true,\"stream\":true}",
                                    response, len);
    }

    struct clip_event_result_info info;
    int ret = clip_post_event_sync(CLIP_EVENT_RESUME, &info);

    if (ret != 0 || info.result != CLIP_EVENT_OK) {
        if (info.result == CLIP_EVENT_INVALID) {
            return create_json_response(false, "Not paused", NULL, response, len);
        }
        return create_json_response(false, "Failed to resume recording",
                                   NULL, response, len);
    }

    return create_json_response(true, NULL, "{\"resumed\":true}", response, len);
}

/* MARK Command Handler - Add bookmark */
static int cmd_mark_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    const char *session_id = audio_get_session_id();
    if (!session_id) {
        return create_json_response(false, "No active session", NULL, response, len);
    }

    /* RTC first: its session is active from START=RTC on, while the
     * audio thread may still be initialising — answering "Not recording"
     * there was misleading (bug report CLIP-015-001, note 8). */
    if (rtc_stream_session_active()) {
        LOG_DBG("MARK not supported in RTC mode");
        return create_json_response(false, "MARK not supported in RTC mode",
                                   NULL, response, len);
    }
    if (!audio_is_recording()) {
        if (audio_start_pending()) {
            return create_json_response(false, "Still starting, retry",
                                       NULL, response, len);
        }
        return create_json_response(false, "Not recording", NULL, response, len);
    }

    /* A queued event is not a committed bookmark. Return the timestamp
     * from the writer, even when dispatch crosses a second boundary. */
    struct clip_event_result_info info;
    int rc = clip_post_event_sync(CLIP_EVENT_MARK, &info);
    if (rc || info.result != CLIP_EVENT_OK) {
        return create_json_response(false, "Failed to save bookmark", NULL, response, len);
    }

    char data[64];
    snprintf(data, sizeof(data), "{\"offset\":%u}", info.mark_offset);

    return create_json_response(true, NULL, data, response, len);
}

/* LIST Command Handler - List sessions or chunks (matches clip protocol) */

static int cmd_list_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /*
     * AT+LIST command formats:
     * 1. AT+LIST or AT+LIST?page&per_page - List sessions with pagination
     * 2. AT+LIST=session_id - Session details
     * 3. AT+LIST=session_id?page&per_page - Paginated file list
     */

    LOG_DBG("AT+LIST: args='%s'", ctx->args ? ctx->args : "(null)");

    if (reject_if_usb_msc(response, len)) {
        return 0;
    }

    if (storage_ensure_mounted() != 0) {
        LOG_DBG("SD card not mounted for AT+LIST");
        return create_json_response(false, "SD card not mounted", NULL, response, len);
    }

    /* Parse arguments */
    if (ctx->args && strlen(ctx->args) > 0) {
        /* AT+LIST?page&per_page - session list with pagination */
        if (ctx->args[0] == '?') {
            int page, per_page;
            parse_pagination(ctx->args + 1, &page, &per_page, ARRAY_SIZE(list_ids));

            /* A page must fit the response buffer (~76 bytes per entry).
             * Clamp the page size to what fits and report it, so a client
             * pages with the same arithmetic. With per_page=50 the loop
             * below emitted only the ~15 entries that fit, and page 2 then
             * started at offset 50 — sessions 16..50 were never listed
             * (the sync server only ever saw the newest 15). */
            int max_fit = (int)((len - 96) / 76);
            if (max_fit < 1) {
                max_fit = 1;
            }
            if (per_page > max_fit) {
                per_page = max_fit;
            }

            /* Do the multiply in 64 bits even for an out-of-range page. */
            int64_t offset64 = (int64_t)(page - 1) * per_page;
            int total_count;
            int page_count = list_session_page(offset64, per_page, &total_count);
            if (page_count < 0) {
                return create_json_response(false, "Failed to list sessions", NULL, response, len);
            }
            if (!page_count) {
                int n = snprintf(response, len,
                    "{\"ok\":true,\"data\":{\"total\":%d,\"page\":%d,\"per_page\":%d,\"sessions\":[]}}\n",
                    total_count, page, per_page);
                return (n < 0 || n >= len) ? AT_ERR_NOMEM : n;
            }

            char *p = response;
            size_t rem = len;
            int written = 0;

            int n = snprintf(p, rem,
                "{\"ok\":true,\"data\":{\"total\":%d,\"page\":%d,\"per_page\":%d,\"sessions\":[",
                total_count, page, per_page);
            if (n < 0 || n >= rem) return AT_ERR_NOMEM;
            p += n; rem -= n; written += n;

            /* Track whether an object was actually emitted: the first
             * entries can be skipped (unreadable session.json or
             * empty session), and keying the comma off "i > offset" then
             * produced a leading comma and invalid JSON. */
            bool first = true;

            for (int i = 0; i < page_count && rem > 100; i++) {
                struct storage_session_info info;
                if (storage_get_session_info(list_ids[i], &info) != 0) continue;

                /* A failed card scan must never turn a LIST into a delete. */
                if (info.file_count == 0 && info.total_bytes == 0) {
                    continue;
                }

                int bm = storage_count_bookmarks(list_ids[i]);
                /* Keep audio discoverable with a malformed legacy header.
                 * A media error, though, must not masquerade as zero marks. */
                if (bm < 0 && bm != -EBADMSG) {
                    return create_json_response(false, "Failed to get bookmark count", NULL, response, len);
                }
                if (bm < 0) bm = 0;

                if (!first) {
                    n = snprintf(p, rem, ",");
                    if (n < 0 || n >= rem) return AT_ERR_NOMEM;
                    p += n; rem -= n; written += n;
                }
                first = false;

                n = snprintf(p, rem,
                    "{\"id\":\"%s\",\"files\":%u,\"size\":%u,\"bookmarks\":%d}",
                    list_ids[i], info.file_count,
                    (unsigned int)info.total_bytes, bm);
                if (n < 0 || n >= rem) return AT_ERR_NOMEM;
                p += n; rem -= n; written += n;
            }

            n = snprintf(p, rem, "]}}\n");
            if (n < 0 || n >= rem) return AT_ERR_NOMEM;
            written += n;
            return written;
        }

        /* Parse session_id and optional pagination */
        char args_copy[64];
        strncpy(args_copy, ctx->args, sizeof(args_copy) - 1);
        args_copy[sizeof(args_copy) - 1] = '\0';

        char *query = strchr(args_copy, '?');
        char *session_id = args_copy;

        size_t sid_len = query ? (size_t)(query - session_id) : strlen(session_id);
        if (sid_len != 14) {
            return create_json_response(false, "Invalid session ID", NULL, response, len);
        }

        /* Null-terminate session_id before validation */
        if (query) {
            *query = '\0';
        }

        if (!is_valid_session_id(session_id)) {
            return create_json_response(false, "Invalid session ID", NULL, response, len);
        }

        if (query) {
            /* AT+LIST=id?page&per_page - file list with pagination */
            query++;

            int page, per_page;
            parse_pagination(query, &page, &per_page, 20);

            struct storage_session_info info;
            int err = storage_get_session_info(session_id, &info);
            if (err != 0) {
                return create_json_response(false, "Session not found", NULL, response, len);
            }

            if (info.file_count == 0) {
                return create_json_response(true, NULL,
                    "{\"files\":0,\"size\":0,\"synced\":0,\"bookmarks\":0,"
                    "\"channels\":0,\"sample_rate\":0,\"mode\":\"\"}",
                    response, len);
            }

            uint32_t chunks[20];
            int skip = (page - 1) * per_page;
            int file_count = storage_list_chunks(session_id, chunks, per_page, skip);
            if (file_count < 0) {
                return create_json_response(false, "Session not found", NULL, response, len);
            }

            char *p = response;
            size_t rem = len;
            int written = 0;

            int n = snprintf(p, rem,
                "{\"ok\":true,\"data\":{\"total\":%d,\"page\":%d,\"per_page\":%d,\"files\":[",
                info.file_count, page, per_page);
            if (n < 0 || n >= rem) return AT_ERR_NOMEM;
            p += n; rem -= n; written += n;

            for (int i = 0; i < file_count && rem > 50; i++) {
                if (i > 0) {
                    n = snprintf(p, rem, ",");
                    if (n < 0 || n >= rem) return AT_ERR_NOMEM;
                    p += n; rem -= n; written += n;
                }
                n = snprintf(p, rem, "\"%04u.opus\"", (unsigned int)chunks[i]);
                if (n < 0 || n >= rem) return AT_ERR_NOMEM;
                p += n; rem -= n; written += n;
            }

            n = snprintf(p, rem, "]}}\n");
            if (n < 0 || n >= rem) return AT_ERR_NOMEM;
            written += n;
            return written;
        }

        /* AT+LIST=id - session details */
        struct storage_session_info info;
        int err = storage_get_session_info(session_id, &info);
        if (err != 0) {
            return create_json_response(false, "Session not found", NULL, response, len);
        }

        int bm = storage_count_bookmarks(session_id);
        /* Keep audio discoverable with a malformed legacy header.
         * A media error, though, must not masquerade as zero marks. */
        if (bm < 0 && bm != -EBADMSG) {
            return create_json_response(false, "Failed to get bookmark count", NULL, response, len);
        }
        if (bm < 0) bm = 0;

        char data[256];
        int n = snprintf(data, sizeof(data),
            "{\"files\":%u,\"size\":%u,\"synced\":%u,\"bookmarks\":%d,\"channels\":%u,\"sample_rate\":%u,\"mode\":\"%s\"}",
            info.file_count,
            (unsigned int)info.total_bytes,
            info.synced_files,
            bm,
            info.channels,
            info.sample_rate_khz * 1000,
            info.mode);
        if (n < 0 || n >= (int)sizeof(data)) {
            return create_json_response(false, "Response too large", NULL, response, len);
        }

        return create_json_response(true, NULL, data, response, len);
    }

    /* No arguments - list first page (default: page=1, per_page=10) */
    int total_count;
    const int per_page = 10;
    int result_count = list_session_page(0, per_page, &total_count);
    if (result_count < 0) {
        return create_json_response(false, "Failed to list sessions", NULL, response, len);
    }

    char *p = response;
    size_t rem = len;
    int written = 0;

    int n = snprintf(p, rem,
        "{\"ok\":true,\"data\":{\"total\":%d,\"page\":1,\"per_page\":%d,\"sessions\":[",
        total_count, per_page);
    if (n < 0 || n >= rem) return AT_ERR_NOMEM;
    p += n; rem -= n; written += n;

    bool first = true;
    for (int i = 0; i < result_count && rem > 100; i++) {
        struct storage_session_info info;
        if (storage_get_session_info(list_ids[i], &info) != 0) continue;

        /* Skip empty sessions (deleted or no files) */
        if (info.file_count == 0 && info.total_bytes == 0) {
            continue;
        }

        int bm = storage_count_bookmarks(list_ids[i]);
        /* Keep audio discoverable with a malformed legacy header.
         * A media error, though, must not masquerade as zero marks. */
        if (bm < 0 && bm != -EBADMSG) {
            return create_json_response(false, "Failed to get bookmark count", NULL, response, len);
        }
        if (bm < 0) bm = 0;

        if (!first) {
            n = snprintf(p, rem, ",");
            if (n < 0 || n >= rem) return AT_ERR_NOMEM;
            p += n; rem -= n; written += n;
        }
        first = false;

        n = snprintf(p, rem,
            "{\"id\":\"%s\",\"files\":%u,\"size\":%u,\"bookmarks\":%d}",
            list_ids[i], info.file_count,
            (unsigned int)info.total_bytes, bm);
        if (n < 0 || n >= rem) return AT_ERR_NOMEM;
        p += n; rem -= n; written += n;
    }

    n = snprintf(p, rem, "]}}\n");
    if (n < 0 || n >= rem) return AT_ERR_NOMEM;
    written += n;
    return written;
}

/* MARKS Command Handler - List bookmarks */
static int cmd_marks_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /* Format: AT+MARKS=<session_id>?page&per_page */
    /* Without query: return summary (total count) */
    /* With query: return paginated bookmark list */

    if (!ctx->args || ctx->args[0] == '\0') {
        return create_json_response(false, "Missing session_id", NULL, response, len);
    }

    if (reject_if_usb_msc(response, len)) {
        return 0;
    }

    /* Check if SD card is mounted */
    if (storage_ensure_mounted() != 0) {
        return create_json_response(false, "SD card not mounted", NULL, response, len);
    }

    char args_copy[128];
    strncpy(args_copy, ctx->args, sizeof(args_copy) - 1);
    args_copy[sizeof(args_copy) - 1] = '\0';

    /* Split by '?' to get session_id and query */
    char *question_mark = strchr(args_copy, '?');
    char *session_id = args_copy;
    char *query = NULL;
    int page = 1;
    int per_page = 20;

    if (question_mark) {
        *question_mark = '\0';
        query = question_mark + 1;

        /* Validate session_id */
        if (!is_valid_session_id(session_id)) {
            return create_json_response(false, "Invalid session ID", NULL, response, len);
        }

        /* Parse pagination: page&per_page */
        char *token = strtok(query, "&");
        if (token) {
            page = parse_int_clamped(token, 1, INT_MAX, 1);
        }
        token = strtok(NULL, "&");
        if (token) {
            per_page = parse_int_clamped(token, 1, 100, 20);
        }
        /* Preserve the existing AT page number for oversized requests. */
        if (page > INT_MAX / per_page) {
            page = INT_MAX / per_page;
        }
    }

    /* Validate session_id (covers both query and no-query paths) */
    if (!is_valid_session_id(session_id)) {
        return create_json_response(false, "Invalid session ID", NULL, response, len);
    }

    /* If no query, return summary */
    if (!query) {
        int count = storage_count_bookmarks(session_id);
        if (count < 0) {
            return create_json_response(false, "Failed to get bookmark count", NULL, response, len);
        }

        char data[64];
        snprintf(data, sizeof(data), "{\"session\":\"%s\",\"total\":%d}", session_id, count);
        return create_json_response(true, NULL, data, response, len);
    }

    /* Get bookmarks with pagination */
    struct storage_bookmark bookmarks[per_page];
    int total;
    int count = storage_read_bookmark_page(session_id, page, per_page, bookmarks,
                                           per_page, &total);
    if (count < 0) {
        return create_json_response(false, "Failed to get bookmarks", NULL, response, len);
    }

    /* Build JSON response - wrap in data field to match clip format */
    char *json_data = response;
    size_t remaining = len;
    int total_written = 0;

    int n = snprintf(json_data, remaining,
        "{\"ok\":true,\"data\":{\"total\":%d,\"page\":%d,\"per_page\":%d,\"bookmarks\":[",
        total, page, per_page);
    if (n < 0 || n >= (int)remaining) {
        return AT_ERR_NOMEM;
    }
    json_data += n;
    remaining -= n;
    total_written += n;

    for (int i = 0; i < count; i++) {
        if (i > 0) {
            n = snprintf(json_data, remaining, ",");
            if (n < 0 || n >= (int)remaining) {
                return AT_ERR_NOMEM;
            }
            json_data += n;
            remaining -= n;
            total_written += n;
        }

        n = snprintf(json_data, remaining, "{\"offset\":%u}", bookmarks[i].offset_sec);
        if (n < 0 || n >= (int)remaining) {
            return AT_ERR_NOMEM;
        }
        json_data += n;
        remaining -= n;
        total_written += n;
    }

    n = snprintf(json_data, remaining, "]}}\n");
    if (n < 0 || n >= (int)remaining) {
        return AT_ERR_NOMEM;
    }
    total_written += n;

    return total_written;
}

/* DOWNLOAD Command Handler - Start file transfer */
/* Decimal byte offset and eight hex digits of IEEE CRC32. */
static bool parse_resume_prefix(const char *text, uint32_t *offset, uint32_t *crc)
{
    size_t digits = strspn(text, "0123456789");
    if (!digits || digits > 10 || text[digits] != ':') {
        return false;
    }
    const char *hex = text + digits + 1;
    if (strlen(hex) != 8 || strspn(hex, "0123456789abcdefABCDEF") != 8) {
        return false;
    }
    uint64_t n = strtoull(text, NULL, 10);
    if (!n || n > UINT32_MAX) {
        return false;
    }
    *offset = (uint32_t)n;
    *crc = (uint32_t)strtoul(hex, NULL, 16);
    return true;
}

static int cmd_download_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /*
     * AT+DOWNLOAD command formats:
     * 1. AT+DOWNLOAD=<session_id> - Transfer entire session
     * 2. AT+DOWNLOAD=<session_id>:<filename> - Start with this file
     * 3. AT+DOWNLOAD=<session_id>:<filename>:<offset>:<prefix_crc32>
     *
     * Response: {"ok":true,"data":{"state":"transmitting","session":"...","file":"...","total":X}}
     */

    struct transport *tp = NULL;

    if (!ctx->args || ctx->args[0] == '\0') {
        return create_json_response(false, "Missing session_id", NULL, response, len);
    }

    /* Parse and validate before accessing storage or starting a transfer. */
    char args_copy[128];
    size_t args_len = strnlen(ctx->args, sizeof(args_copy));
    if (args_len == sizeof(args_copy)) {
        return create_json_response(false, "DOWNLOAD argument too long", NULL,
                                    response, len);
    }
    memcpy(args_copy, ctx->args, args_len + 1);

    char *colon = strchr(args_copy, ':');
    char *session_id = args_copy;
    char *filename = NULL;
    uint32_t offset = 0, crc = 0;

    if (colon) {
        *colon = '\0';
        filename = colon + 1;
        char *prefix = strchr(filename, ':');
        if (prefix) {
            *prefix++ = '\0';
            if (!parse_resume_prefix(prefix, &offset, &crc)) {
                return create_json_response(false, "Invalid resume prefix", NULL, response, len);
            }
        }
        if (!is_valid_download_filename(filename)) {
            return create_json_response(false, "Invalid download filename", NULL,
                                        response, len);
        }
    }

    if (!is_valid_session_id(session_id)) {
        return create_json_response(false, "Invalid session ID", NULL, response, len);
    }

    if (clip_data_reset_pending()) {
        return create_json_response(false, "Data reset in progress, wait for the reboot",
                                    NULL, response, len);
    }

    /* RTC live stream: the session lives in RAM, not on the SD card.
     * Check before any storage access. */
    if (rtc_stream_session_active()) {
        int rtc_tp = rtc_stream_transport_type();

        if (ctx->transport_type != TRANSPORT_TYPE_BLE &&
            ctx->transport_type != TRANSPORT_TYPE_UDP) {
            return create_json_response(false, "RTC streaming requires BLE or WiFi UDP",
                                       NULL, response, len);
        }
        if (ctx->transport_type != rtc_tp) {
            return create_json_response(false, "RTC stream belongs to another transport",
                                       NULL, response, len);
        }
        if (strcmp(session_id, rtc_stream_session_id()) != 0) {
            return create_json_response(false, "RTC stream active, stop it first",
                                       NULL, response, len);
        }
        if (filename) {
            return create_json_response(false, "RTC session has no files",
                                       NULL, response, len);
        }
        if (rtc_tp == TRANSPORT_TYPE_BLE && !ble_is_file_data_notify_enabled()) {
            return create_json_response(false, "File data notification not enabled",
                                       NULL, response, len);
        }
        if (rtc_tp == TRANSPORT_TYPE_UDP &&
            (!wifi_ap_is_running() || !transport_udp_is_active())) {
            return create_json_response(false, "WiFi UDP not active",
                                       NULL, response, len);
        }
        /* Same transport as the file transfer: never both (CLIP-015-002). */
        if (transfer_is_active()) {
            return create_json_response(false, "Transfer active, stop it first",
                                        NULL, response, len);
        }

        int rtc_err = rtc_stream_start();
        if (rtc_err) {
            return create_json_response(false, "Failed to start RTC stream",
                                       NULL, response, len);
        }

        char rtc_data[128];
        snprintf(rtc_data, sizeof(rtc_data),
                 "{\"state\":\"streaming\",\"session\":\"%s\"}", session_id);
        return create_json_response(true, NULL, rtc_data, response, len);
    }

    /* Check if SD card is mounted */
    if (reject_if_usb_msc(response, len)) {
        return 0;
    }

    if (storage_ensure_mounted() != 0) {
        return create_json_response(false, "SD card not mounted", NULL, response, len);
    }

    /* Check if file data notify is enabled (required for BLE transfer only) */
    if (ctx->transport_type == TRANSPORT_TYPE_BLE && !ble_is_file_data_notify_enabled()) {
        return create_json_response(false, "File data notification not enabled", NULL, response, len);
    }

    /* Get transport based on where the command came from */
    tp = transport_get(ctx->transport_type);
    if (!tp) {
        return create_json_response(false, "Transport not available", NULL, response, len);
    }

    /* Start transfer using the transport that received the command */
    int err;
    if (filename) {
        /* Resume from specific file — transfer all remaining files */
        err = transfer_resume_from(session_id, filename, tp, offset, crc);
    } else {
        /* Transfer entire session */
        err = transfer_start(session_id, NULL, tp);
    }
    if (err) {
        const char *msg = "Failed to start transfer";
        if (err == -ERANGE) msg = "Invalid resume offset";
        if (err == -EBADMSG) msg = "Resume prefix CRC mismatch";
        if (err == -ENOENT) msg = "Session or file not found";
        if (err == -EBUSY) msg = "Transfer already in progress";
        if (err == -ENOTCONN) msg = "No transport available";
        return create_json_response(false, msg, NULL, response, len);
    }

    /* Get transfer info for response */
    struct transfer_info info;
    transfer_get_progress(&info);

    char data[256];
    if (offset) {
        snprintf(data, sizeof(data),
                 "{\"state\":\"transmitting\",\"session\":\"%s\",\"file\":\"%s\",\"offset\":%u}",
                 session_id, filename, offset);
    } else if (filename) {
        snprintf(data, sizeof(data),
                 "{\"state\":\"transmitting\",\"session\":\"%s\",\"file\":\"%s\",\"total\":%u,\"bytes\":%u}",
                 info.session_id, info.current_file, (unsigned int)info.total_files,
                 (unsigned int)info.total_bytes);
    } else {
        snprintf(data, sizeof(data),
                 "{\"state\":\"transmitting\",\"session\":\"%s\",\"total\":%u,\"bytes\":%u}",
                 info.session_id, (unsigned int)info.total_files,
                 (unsigned int)info.total_bytes);
    }

    return create_json_response(true, NULL, data, response, len);
}


/* CANCEL Command Handler - Cancel transfer */
static int cmd_cancel_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /*
     * AT+CANCEL - Cancel ongoing transfer
     *
     * Response: {"ok":true,"data":{"canceled":true}}
     */

    if (!transfer_is_active()) {
        return create_json_response(false, "No active transfer", NULL, response, len);
    }

    int err = transfer_cancel();
    if (err) {
        return create_json_response(false, "Failed to cancel transfer", NULL, response, len);
    }

    return create_json_response(true, NULL, "{\"canceled\":true}", response, len);
}

/* DELETE Command Handler - Delete a session */
static int cmd_delete_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /*
     * AT+DELETE=<session_id> - Delete a recording session
     *
     * Response: {"ok":true,"data":{"deleted":true}}
     * Error: {"ok":false,"error":"..."}
     */

    if (!ctx->args || strlen(ctx->args) == 0) {
        return create_json_response(false, "Missing session_id", NULL, response, len);
    }

    if (reject_if_usb_msc(response, len)) {
        return 0;
    }

    /* Check if SD card is mounted */
    if (storage_ensure_mounted() != 0) {
        return create_json_response(false, "SD card not mounted", NULL, response, len);
    }

    /* Parse session_id */
    char session_id[32];
    strncpy(session_id, ctx->args, sizeof(session_id) - 1);
    session_id[sizeof(session_id) - 1] = '\0';

    /* Trim trailing whitespace. Use a length, not session_id + strlen - 1:
     * for an empty string the old expression formed a pointer before the
     * array (UB) even though the loop short-circuited. */
    size_t sid_len = strlen(session_id);
    while (sid_len > 0 &&
           (session_id[sid_len - 1] == ' ' || session_id[sid_len - 1] == '\t' ||
            session_id[sid_len - 1] == '\r' || session_id[sid_len - 1] == '\n')) {
        session_id[--sid_len] = '\0';
    }

    /* Validate session_id: must be exactly 14 digits */
    if (!is_valid_session_id(session_id)) {
        return create_json_response(false, "Invalid session ID", NULL, response, len);
    }

    /* Deleting the session a transfer is reading from frees its clusters
     * under the transfer thread's open file; subsequent reads return stale
     * data or errors and the host sees a corrupt download. storage.c only
     * protects the ACTIVE RECORDING session, not the transfer one. */
    if (transfer_is_active()) {
        char xfer_sid[32] = {0};
        if (transfer_get_current_session(xfer_sid, sizeof(xfer_sid), NULL, 0) == 0 &&
            strcmp(xfer_sid, session_id) == 0) {
            return create_json_response(false, "Transfer active",
                                       NULL, response, len);
        }
    }

    int err = storage_delete_session(session_id);
    if (err == -EBUSY) {
        return create_json_response(false, "cannot delete active session", NULL, response, len);
    } else if (err == -ENOENT) {
        return create_json_response(false, "Session not found", NULL, response, len);
    } else if (err != 0) {
        return create_json_response(false, "Failed to delete session", NULL, response, len);
    }

    /* The "not synced" symbol follows the card, not only a transfer: after
     * the app deleted what it had merged it used to stay on until the next
     * reboot. */
    display_check_untransferred();

    return create_json_response(true, NULL, "{\"deleted\":true}", response, len);
}

/* NAME Command Handler - Set/Get device name */
static int cmd_name_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    if (ctx->type == AT_CMD_TYPE_SET || ctx->type == AT_CMD_TYPE_EXEC) {
        if (!ctx->args || strlen(ctx->args) == 0) {
            return create_json_response(false, "Missing name", NULL, response, len);
        }

        if (strncasecmp(ctx->args, "CLEAR", 5) == 0) {
            config_set_device_name("");
            return create_json_response(true, "Name cleared", NULL, response, len);
        }

        /* Strip surrounding quotes if present (AT+NAME="value" → value) */
        char name_buf[257];
        const char *src = ctx->args;
        size_t src_len = strlen(src);
        if (src_len >= 2 && src[0] == '"' && src[src_len - 1] == '"') {
            src++;
            src_len -= 2;
        }

        if (src_len > 256) {
            return create_json_response(false, "Name too long (max 256 bytes)", NULL, response, len);
        }

        memcpy(name_buf, src, src_len);
        name_buf[src_len] = '\0';

        bool has_printable = false;
        for (size_t i = 0; i < src_len; i++) {
            unsigned char c = (unsigned char)name_buf[i];
            /* Control characters are invalid in a device name; quotes and
             * backslashes are allowed and escaped when the name is echoed
             * in JSON below. */
            if (c < 0x20) {
                return create_json_response(false, "Invalid characters", NULL, response, len);
            }
            has_printable = true;
        }

        if (!has_printable) {
            return create_json_response(false, "Name cannot be empty", NULL, response, len);
        }

        int err = config_set_device_name(name_buf);
        if (err) {
            return create_json_response(false, "Save failed", NULL, response, len);
        }

        char escaped[520];
        char data[560];
        if (json_escape_string(escaped, sizeof(escaped), name_buf) != 0) {
            return create_json_response(false, "Name too long", NULL, response, len);
        }
        snprintf(data, sizeof(data), "{\"name\":\"%s\"}", escaped);
        return create_json_response(true, NULL, data, response, len);
    }

    const char *name = config_get_device_name();
    char escaped[520];
    char data[560];
    if (json_escape_string(escaped, sizeof(escaped), name) != 0) {
        return create_json_response(false, "Name too long", NULL, response, len);
    }
    snprintf(data, sizeof(data), "{\"name\":\"%s\"}", escaped);
    return create_json_response(true, NULL, data, response, len);
}

/* SN rewrite verification: AT+SN=<sn>,<mac>. Once an SN is set, rewriting
 * requires echoing the device's own MAC — casual users can't produce it
 * (phones don't show BLE MACs, the app console has no SN writer), while
 * the factory station already holds it from its AT+SN? query. Matches
 * with or without ':' separators, case-insensitive. */
static bool sn_mac_match(const char *input, const char *own)
{
    char a[18], b[18];
    size_t ia = 0, ib = 0;

    for (const char *p = input; *p && ia < sizeof(a) - 1; p++) {
        char c = (*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : *p;
        if (c == ':' || c == '-' || c == ' ') {
            continue;
        }
        a[ia++] = c;
    }
    a[ia] = '\0';

    for (const char *p = own; *p && ib < sizeof(b) - 1; p++) {
        char c = (*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : *p;
        if (c == ':' || c == '-' || c == ' ') {
            continue;
        }
        b[ib++] = c;
    }
    b[ib] = '\0';

    return ia > 0 && strcmp(a, b) == 0;
}

static int cmd_sn_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /*
     * AT+SN=<sn>       - Write the product SN (first write)
     * AT+SN=<sn>,<mac> - Rewrite: requires the device's own MAC as proof
     *                    (see sn_mac_match above)
     * AT+SN?           - Read SN + the device MAC (factory tooling queries
     *                    this, asks its system for the SN bound to that
     *                    MAC, writes it)
     *
     * Charset [A-Za-z0-9._-], 1-32 chars. Stored under the "sn" settings
     * subtree — survives AT+FACTORY and app reflash.
     */

    if (ctx->type == AT_CMD_TYPE_SET || ctx->type == AT_CMD_TYPE_EXEC) {
        if (!ctx->args || strlen(ctx->args) == 0) {
            return create_json_response(false, "Missing argument (SN)", NULL, response, len);
        }

        char args[64];
        strncpy(args, ctx->args, sizeof(args) - 1);
        args[sizeof(args) - 1] = '\0';

        /* Optional second parameter: the device MAC (rewrite proof). */
        char *mac_arg = strchr(args, ',');
        if (mac_arg) {
            *mac_arg++ = '\0';
        }

        if (config_sn_is_set()) {
            /* Rewrite path: requires the MAC. */
            if (mac_arg == NULL) {
                return create_json_response(false, "SN locked (rewrite needs ,<mac>)",
                                           NULL, response, len);
            }
            char mac[18];
            if (ble_get_mac_str(mac, sizeof(mac)) != 0) {
                return create_json_response(false, "MAC unavailable", NULL, response, len);
            }
            if (!sn_mac_match(mac_arg, mac)) {
                return create_json_response(false, "MAC mismatch", NULL, response, len);
            }
            /* Do NOT clear the old SN here: config_set_sn_force() validates
             * the new value first and overwrites the settings key in one
             * write. The previous clear-then-set sequence deleted the SN
             * even when the new value was rejected (e.g. AT+SN=,<mac>), and
             * a flash failure after the clear lost it as well. */
        } else if (mac_arg != NULL) {
            /* First write with a MAC supplied: verify it too (catches a
             * station addressing the wrong device). */
            char mac[18];
            if (ble_get_mac_str(mac, sizeof(mac)) != 0 ||
                !sn_mac_match(mac_arg, mac)) {
                return create_json_response(false, "MAC mismatch", NULL, response, len);
            }
        }

        int err = config_set_sn_force(args);
        if (err == -EINVAL) {
            return create_json_response(false, "Invalid SN", NULL, response, len);
        }
        if (err) {
            return create_json_response(false, "SN write failed", NULL, response, len);
        }

        char data[64];
        snprintf(data, sizeof(data), "{\"sn\":\"%s\"}", config_get_sn());
        return create_json_response(true, NULL, data, response, len);
    } else {
        char mac[18];
        bool have_mac = (ble_get_mac_str(mac, sizeof(mac)) == 0);

        char data[96];
        if (config_sn_is_set()) {
            snprintf(data, sizeof(data), "{\"mac\":\"%s\",\"sn\":\"%s\"}",
                     have_mac ? mac : "", config_get_sn());
        } else {
            snprintf(data, sizeof(data), "{\"mac\":\"%s\",\"sn\":null}",
                     have_mac ? mac : "");
        }
        return create_json_response(true, NULL, data, response, len);
    }
}

/* Refuse while anything still owns the card. AT+GC and AT+PURGE share it.
 *
 * @return true when the command was rejected (response already filled in).
 */
static bool reject_if_card_busy(char *response, size_t len)
{
    enum clip_state state = clip_event_get_state();

    if (clip_data_reset_pending()) {
        return create_json_response(false, "Data reset in progress, wait for the reboot",
                                    NULL, response, len) != 0;
    }
    if (audio_is_recording() || audio_start_pending() || state == CLIP_STATE_PAUSED) {
        return create_json_response(false, "Recording active, stop first",
                                    NULL, response, len) != 0;
    }
    if (transfer_is_active()) {
        return create_json_response(false, "Transfer active, wait for it to finish",
                                    NULL, response, len) != 0;
    }
    if (usb_cdc_is_enabled()) {
        return create_json_response(false, "USB MSC active, eject first",
                                    NULL, response, len) != 0;
    }
    if (clip_event_ota_in_progress()) {
        return create_json_response(false, "OTA in progress", NULL, response, len) != 0;
    }
    return false;
}

/* GC - On-demand cleanup of empty session leftovers (AT+GC) */
static int cmd_gc_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /*
     * Reclaims two classes of sessions and prunes empty
     * REC/date/hour/minute buckets:
     *  - empty leftovers (power-cut starts, husks, stale-json phantoms —
     *    the disk walk is the authority; no audio bytes anywhere.
     *    Bookmarks never block reclamation: a mark is a position inside
     *    audio and without the audio it points at nothing)
     *  - fully-synced sessions (every audio file already on the host;
     *    bookmarks do NOT protect this class — a synced session's marks
     *    were delivered with it. The app deletes on merge, leftovers are
     *    reclaimed here)
     * Live sessions are excluded by the current-id and creating guards
     * inside storage.
     */
    int removed = 0;
    int err;

    if (ctx->type != AT_CMD_TYPE_EXEC && ctx->type != AT_CMD_TYPE_TEST) {
        return create_json_response(false, "Use AT+GC", NULL, response, len);
    }
    if (reject_if_card_busy(response, len)) {
        return 0;
    }
    /* The idle power-gate unmounts the card after 45 s: mount it back. */
    if (storage_ensure_mounted() != 0) {
        return create_json_response(false, "SD not mounted", NULL, response, len);
    }

    err = storage_cleanup_empty(&removed);
    if (err == -ENODEV) {
        return create_json_response(false, "SD not mounted", NULL, response, len);
    }
    if (err == -EBUSY) {
        return create_json_response(false, "Audio file open, retry in a moment",
                                    NULL, response, len);
    }
    if (err) {
        return create_json_response(false, "Cleanup failed", NULL, response, len);
    }

    display_check_untransferred();

    int removed_empty = 0;
    int removed_synced = 0;

    storage_gc_breakdown(&removed_empty, &removed_synced);
    char data[72];
    snprintf(data, sizeof(data),
             "{\"removed\":%d,\"empty\":%d,\"synced\":%d}",
             removed, removed_empty, removed_synced);
    return create_json_response(true, NULL, data, response, len);
}

/* PURGE - Delete every recording on the card (AT+PURGE) */
static int cmd_purge_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /*
     * AT+PURGE deletes every session, synced or not: AT+GC keeps the
     * unsynced ones, AT+FORMAT also recreates the filesystem. There is no
     * confirm argument — the app sends the bare command — so nothing else
     * may ever be spelled like it. The reply comes when the last session
     * is gone; a card with many recordings takes seconds per hundred.
     *
     * Response: {"ok":true,"data":{"purged":N,"failed":M}}
     */
    int purged = 0;
    int failed = 0;
    int err;

    ARG_UNUSED(ctx);
    if (reject_if_card_busy(response, len)) {
        return 0;
    }
    err = storage_ensure_mounted() != 0 ? -ENODEV : storage_purge_all(&purged, &failed);
    if (err == -ENODEV) {
        return create_json_response(false, "SD not mounted", NULL, response, len);
    }
    if (err) {
        return create_json_response(false, "Purge failed", NULL, response, len);
    }

    display_check_untransferred();

    char data[48];
    snprintf(data, sizeof(data), "{\"purged\":%d,\"failed\":%d}", purged, failed);
    return create_json_response(true, NULL, data, response, len);
}

static int cmd_wifi_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    /*
     * AT+WIFI=on  - Start WiFi AP
     * AT+WIFI=off - Stop WiFi AP
     * AT+WIFI?    - Query WiFi AP status
     *
     * Response (on success) - the password is generated per device at
     * first boot, there is no universal default:
     * {"ok":true,"data":{"ssid":"ClipAP_xxxx","password":"<8 chars>","ip":"192.168.4.1","port":8089,"mode":"ap"}}
     */

    if (ctx->type == AT_CMD_TYPE_SET || ctx->type == AT_CMD_TYPE_EXEC) {
        if (!ctx->args || strlen(ctx->args) == 0) {
            return create_json_response(false, "Missing argument (on/off)", NULL, response, len);
        }

        char arg[16];
        strncpy(arg, ctx->args, sizeof(arg) - 1);
        arg[sizeof(arg) - 1] = '\0';
        for (char *p = arg; *p; p++) {
            if (*p >= 'A' && *p <= 'Z') {
                *p = *p - 'A' + 'a';
            }
        }

        if (strcmp(arg, "on") == 0 || strcmp(arg, "1") == 0) {
            /* AT+WIFI always means AP mode: a previous AT+WSTA may have
             * left the mode on STA. Reset it so the legacy command keeps
             * its exact pre-STA behaviour. A STA session that is still
             * connected counts as "running" too — tear it down first,
             * otherwise the bring-up below would short-circuit and answer
             * with AP credentials while no AP exists. */
            if (wifi_ap_is_running() && wifi_is_sta_mode()) {
                struct clip_event_result_info info;

                if (clip_post_event_sync(CLIP_EVENT_WIFI_OFF, &info) == 0) {
                    wifi_wait_ops_done(K_SECONDS(10));
                }
            }
            wifi_set_mode_sta(false);

            /* WiFi AP is a tens-of-mA load; don't let a host start it on a
             * low cell (brown-out risk). Charging/VBUS bypasses the check
             * inside battery_wifi_allowed(). If the AP is already up, keep
             * answering with its credentials instead of failing. */
            if (!wifi_ap_is_running() && !battery_wifi_allowed()) {
                return create_json_response(false, "Battery too low, charge first",
                                           NULL, response, len);
            }

            struct clip_event_result_info info;
            int ret = clip_post_event_sync(CLIP_EVENT_WIFI_ON, &info);

            if (ret != 0 || info.result != CLIP_EVENT_OK) {
                if (info.result == CLIP_EVENT_INVALID) {
                    return create_json_response(false, "Cannot start WiFi in current state",
                                               NULL, response, len);
                }
                return create_json_response(false, "Failed to start WiFi AP",
                                           NULL, response, len);
            }

            /* Bring-up runs on the WiFi worker now (dispatcher stays
             * responsive for buttons/UI). Block THIS thread until the
             * worker drains so the response keeps its old meaning. The
             * verdict comes from the AP's actual state — the worker's
             * global rc can be overwritten by a follow-up op (e.g. the
             * failure revert) before it is read. */
            /* 40 s: wifi_enable_ap now waits up to 12 s per AP-enable
             * attempt plus a late-success grace window — a slow first
             * bring-up must not outrun this budget (the old 30 s cut
             * off legit slow successes and answered failure). */
            ret = wifi_wait_ops_done(K_SECONDS(40));

            /* The verdict trusts the COMPLETED OPERATION, not a single
             * instant of the ap_running flag. Field log: the worker
             * finished wifi_on() successfully — it had verified the AP
             * internally and sent the {"event":"wifi","status":"on"}
             * notify — and this check still read ap_running==false in
             * the same burst, answering "Failed to start WiFi AP" while
             * the AP was demonstrably up. Whatever straggler event
             * cleared the flag, the response must never contradict the
             * notify the device itself just emitted. Fail only when the
             * op failed AND the AP is really not running. */
            if (ret != 0 && !wifi_ap_is_running()) {
                if (ret == -EAGAIN) {
                    return create_json_response(false, "WiFi start timed out",
                                               NULL, response, len);
                }
                return create_json_response(false, "Failed to start WiFi AP",
                                           NULL, response, len);
            }
            if (ret == 0 && !wifi_ap_is_running()) {
                /* Successful op but the flag wobbled — surface it; the
                 * underlying clearer (a straggler mgmt event?) is what
                 * the next reproduction should name. */
                LOG_WRN("wifi on ok but flag down (event race?)");
            }

            char data[256];
            snprintf(data, sizeof(data),
                     "{\"ssid\":\"%s\",\"password\":\"%s\",\"ip\":\"%s\",\"port\":%d,\"mode\":\"ap\"}",
                     wifi_get_ssid(), wifi_get_password(), wifi_get_ip_address(), WIFI_AP_UDP_PORT);
            return create_json_response(true, NULL, data, response, len);

        } else if (strcmp(arg, "off") == 0 || strcmp(arg, "0") == 0) {
            if (wifi_ap_is_running() && ctx->transport_type == TRANSPORT_TYPE_UDP) {
                wifi_off_back_to_ap = false;
                ctx->after_reply = wifi_off_after_reply;
                return create_json_response(true, NULL, "{\"wifi\":\"off\"}", response, len);
            }
            struct clip_event_result_info info;
            int ret = clip_post_event_sync(CLIP_EVENT_WIFI_OFF, &info);

            if (ret != 0 || info.result != CLIP_EVENT_OK) {
                if (info.result == CLIP_EVENT_BUSY) {
                    /* A newer WIFI_ON bring-up is queued/in flight; this
                     * OFF was dropped, not failed. Say so instead of the
                     * generic "Failed to stop" (hosts otherwise retry OFF
                     * and tear down the AP they just asked for). */
                    return create_json_response(false, "WiFi busy",
                                               NULL, response, len);
                }
                return create_json_response(false, "Failed to stop WiFi AP",
                                           NULL, response, len);
            }

            /* Same as above: wait for the worker's teardown (AP disable
             * round trip ~3 s + UDP stop), then verify the AP is actually
             * down before claiming success. */
            wifi_wait_ops_done(K_SECONDS(10));
            if (wifi_ap_is_running()) {
                return create_json_response(false, "Failed to stop WiFi AP",
                                           NULL, response, len);
            }

            return create_json_response(true, NULL, "{\"wifi\":\"off\"}", response, len);

        } else {
            return create_json_response(false, "Invalid argument (use on/off)", NULL, response, len);
        }
    } else {
        /* Query status */
        char data[288];

        /* last_error: outcome of the most recent bring-up (empty after a
         * success) — the field has no console. */
        if (wifi_ap_is_running() && wifi_is_sta_mode()) {
            snprintf(data, sizeof(data),
                     "{\"running\":true,\"mode\":\"sta\",\"ssid\":\"%s\",\"ip\":\"%s\",\"port\":%d,"
                     "\"supp\":\"%s\",\"last_error\":\"%s\"}",
                     config_get_wifi_sta_ssid(), wifi_get_ip_address(), WIFI_AP_UDP_PORT,
                     wifi_supp_state_name(), wifi_get_last_error());
        } else if (wifi_ap_is_running()) {
            snprintf(data, sizeof(data),
                     "{\"running\":true,\"ssid\":\"%s\",\"password\":\"%s\",\"ip\":\"%s\",\"port\":%d,\"connected\":%s,\"mode\":\"ap\",\"last_error\":\"%s\"}",
                     wifi_get_ssid(), wifi_get_password(), wifi_get_ip_address(), WIFI_AP_UDP_PORT,
                     wifi_is_sta_connected() ? "true" : "false",
                     wifi_get_last_error());
        } else {
            snprintf(data, sizeof(data),
                     "{\"running\":false,\"mode\":\"%s\",\"supp\":\"%s\","
                     "\"last_error\":\"%s\"}",
                     wifi_is_sta_mode() ? "sta" : "ap", wifi_supp_state_name(),
                     wifi_get_last_error());
        }
        return create_json_response(true, NULL, data, response, len);
    }
}

static int cmd_wificfg_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    if (ctx->type == AT_CMD_TYPE_SET || ctx->type == AT_CMD_TYPE_EXEC) {
        if (!ctx->args || strlen(ctx->args) == 0) {
            return create_json_response(false, "Missing argument (format: channel:CC)", NULL, response, len);
        }

        /* Parse channel:CC (e.g., "36:US" or "149:CN") */
        char args[32];
        strncpy(args, ctx->args, sizeof(args) - 1);
        args[sizeof(args) - 1] = '\0';

        char *colon = strchr(args, ':');
        if (!colon || colon == args || strlen(colon + 1) != 2) {
            return create_json_response(false, "usage: channel:CC e.g. 36:US",
                                       NULL, response, len);
        }

        *colon = '\0';
        int channel = atoi(args);
        char *reg_domain = colon + 1;

        /* Validate channel: 1-13 (2.4GHz) or 36-165 (5GHz) */
        if (!((channel >= 1 && channel <= 13) || (channel >= 36 && channel <= 165))) {
            return create_json_response(false, "channel: 1-13 (2.4G) or 36-165 (5G)",
                                       NULL, response, len);
        }

        /* Validate reg_domain (2 uppercase letters) */
        for (int i = 0; i < 2; i++) {
            if (reg_domain[i] < 'A' || reg_domain[i] > 'Z') {
                if (reg_domain[i] >= 'a' && reg_domain[i] <= 'z') {
                    reg_domain[i] = reg_domain[i] - 'a' + 'A';
                } else {
                    return create_json_response(false, "reg domain: 2-letter country",
                                               NULL, response, len);
                }
            }
        }

        config_set_wifi_channel((uint8_t)channel);
        config_set_wifi_reg_domain(reg_domain);

        char data[64];
        snprintf(data, sizeof(data), "{\"channel\":%d,\"reg_domain\":\"%s\"}", channel, reg_domain);
        return create_json_response(true, "Saved (apply on next WiFi start)", data, response, len);
    } else {
        /* Query */
        char data[64];
        snprintf(data, sizeof(data), "{\"channel\":%u,\"reg_domain\":\"%s\"}",
                 config_get_wifi_channel(), config_get_wifi_reg_domain());
        return create_json_response(true, NULL, data, response, len);
    }
}

static int cmd_usb_handler(struct at_cmd_ctx *ctx, char *response, size_t len)
{
    if (ctx->type == AT_CMD_TYPE_SET || ctx->type == AT_CMD_TYPE_EXEC) {
	if (!ctx->args || strlen(ctx->args) == 0) {
	    return create_json_response(false, "Missing argument (on/off)", NULL, response, len);
	}

	char arg[16];
	strncpy(arg, ctx->args, sizeof(arg) - 1);
	arg[sizeof(arg) - 1] = '\0';
	for (char *p = arg; *p; p++) {
	    if (*p >= 'A' && *p <= 'Z') {
		*p = *p - 'A' + 'a';
	    }
	}

	if (strcmp(arg, "on") == 0 || strcmp(arg, "1") == 0) {
	    int err = usb_cdc_enable();
	    if (err == -EBUSY) {
		const char *reason = "Busy";
		if (audio_is_recording()) {
		    reason = "recording active, stop first";
		} else if (transfer_is_active()) {
		    reason = "transfer active, cancel first";
		}
		return create_json_response(false, reason, NULL, response, len);
	    } else if (err) {
		return create_json_response(false, "Failed to enable USB", NULL, response, len);
	    }
	    return create_json_response(true, NULL, "{\"status\":\"on\"}", response, len);
	} else if (strcmp(arg, "off") == 0 || strcmp(arg, "0") == 0) {
	    int err = usb_cdc_disable();
	    if (err) {
		return create_json_response(false, "Failed to disable USB", NULL, response, len);
	    }
	    return create_json_response(true, NULL, "{\"status\":\"off\"}", response, len);
	} else {
	    return create_json_response(false, "Invalid argument (use on/off)", NULL, response, len);
	}
    } else {
	return create_json_response(true, NULL,
				   usb_cdc_is_enabled() ? "{\"status\":\"on\"}" : "{\"status\":\"off\"}",
				   response, len);
    }
}

/* Register all AT commands */
int at_commands_register(void)
{
    int err;

    k_work_init_delayable(&reboot_work, reboot_work_handler);
    k_work_init_delayable(&pair_reset_work, pair_reset_work_handler);

    /* GSTAT - Get device status */
    static const struct at_command gstat_cmd = {
        .name = "GSTAT",
        .flags = AT_CMD_EXEC,
        .handler = cmd_gstat_handler,
    };
    err = at_server_register_cmd(&gstat_cmd);
    if (err) return err;

    /* BATT - Get battery status (%, charging, voltage mV, temp C) */
    static const struct at_command batt_cmd = {
        .name = "BATT",
        .flags = AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_batt_handler,
    };
    err = at_server_register_cmd(&batt_cmd);
    if (err) return err;

    /* STORAGE - SD card storage info (total/free/used MB, used %, recorded MB) */
    static const struct at_command storage_cmd = {
        .name = "STORAGE",
        .flags = AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_storage_handler,
    };
    err = at_server_register_cmd(&storage_cmd);
    if (err) return err;

    /* DEVICE - Get device name */
    static const struct at_command device_cmd = {
        .name = "DEVICE",
        .flags = AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_device_handler,
    };
    err = at_server_register_cmd(&device_cmd);
    if (err) return err;

    /* VERSION - Get firmware version */
    static const struct at_command version_cmd = {
        .name = "VERSION",
        .flags = AT_CMD_EXEC,
        .handler = cmd_version_handler,
    };
    err = at_server_register_cmd(&version_cmd);
    if (err) return err;

    /* TIME - Get/Set time */
    static const struct at_command time_cmd = {
        .name = "TIME",
        .flags = AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_time_handler,
    };
    err = at_server_register_cmd(&time_cmd);
    if (err) return err;

    /* MODE - Get/Set recording mode */
    static const struct at_command mode_cmd = {
        .name = "MODE",
        .flags = AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_mode_handler,
    };
    err = at_server_register_cmd(&mode_cmd);
    if (err) return err;



    static const struct at_command bitmap_cmd = {
        .name = "BITMAP",
        .flags = AT_CMD_SET,
        .handler = cmd_bitmap_handler,
    };
    err = at_server_register_cmd(&bitmap_cmd);
    if (err) return err;

    static const struct at_command clear_cmd = {
        .name = "CLEAR",
        .flags = AT_CMD_EXEC,
        .handler = cmd_clear_handler,
    };
    err = at_server_register_cmd(&clear_cmd);
    if (err) return err;

    static const struct at_command textfor_cmd = {
        .name = "TEXTFOR",
        .flags = AT_CMD_SET,
        .handler = cmd_text_handler,
    };
    err = at_server_register_cmd(&textfor_cmd);
    if (err) return err;

    static const struct at_command text_cmd = {
        .name = "TEXT",
        .flags = AT_CMD_SET,
        .handler = cmd_text_handler,
    };
    err = at_server_register_cmd(&text_cmd);
    if (err) return err;

    /* BRIGHTNESS - Get/Set OLED brightness */
    static const struct at_command brightness_cmd = {
        .name = "BRIGHTNESS",
        .flags = AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_brightness_handler,
    };
    err = at_server_register_cmd(&brightness_cmd);
    if (err) return err;

    /* POWEROFF - Shutdown the device */
    static const struct at_command poweroff_cmd = {
        .name = "POWEROFF",
        .flags = AT_CMD_EXEC,
        .handler = cmd_poweroff_handler,
    };
    err = at_server_register_cmd(&poweroff_cmd);
    if (err) return err;

    /* FACTORY - Factory reset (requires confirmation) */
    static const struct at_command factory_cmd = {
        .name = "FACTORY",
        .flags = AT_CMD_SET | AT_CMD_EXEC,
        .handler = cmd_factory_handler,
    };
    err = at_server_register_cmd(&factory_cmd);
    if (err) return err;

    /* PAIR - BLE pairing query/reset */
    static const struct at_command pair_cmd = {
        .name = "PAIR",
        .flags = AT_CMD_SET | AT_CMD_QUERY,
        .handler = cmd_pair_handler,
    };
    err = at_server_register_cmd(&pair_cmd);
    if (err) return err;

    /* AUTODEL - auto-delete policy (stored, reported, not enforced) */
    static const struct at_command autodel_cmd = {
        .name = "AUTODEL",
        .flags = AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_autodel_handler,
    };
    err = at_server_register_cmd(&autodel_cmd);
    if (err) return err;

    /* GC - On-demand cleanup of empty session leftovers */
    static const struct at_command gc_cmd = {
        .name = "GC",
        .flags = AT_CMD_EXEC,
        .handler = cmd_gc_handler,
    };
    err = at_server_register_cmd(&gc_cmd);
    if (err) return err;

    /* PURGE - Delete every recording on the card, synced or not */
    static const struct at_command purge_cmd = {
        .name = "PURGE",
        .flags = AT_CMD_EXEC,
        .handler = cmd_purge_handler,
    };
    err = at_server_register_cmd(&purge_cmd);
    if (err) return err;

    /* SN - Product serial number (factory write-once) */
    static const struct at_command sn_cmd = {
        .name = "SN",
        .flags = AT_CMD_SET | AT_CMD_QUERY,
        .handler = cmd_sn_handler,
    };
    err = at_server_register_cmd(&sn_cmd);
    if (err) return err;

    /* REBOOT - Reboot the device */
    static const struct at_command reboot_cmd = {
        .name = "REBOOT",
        .flags = AT_CMD_EXEC,
        .handler = cmd_reboot_handler,
    };
    err = at_server_register_cmd(&reboot_cmd);
    if (err) return err;

    /* DFU - Reboot into MCUboot recovery mode */
    static const struct at_command dfu_cmd = {
        .name = "DFU",
        .flags = AT_CMD_EXEC,
        .handler = cmd_dfu_handler,
    };
    err = at_server_register_cmd(&dfu_cmd);
    if (err) return err;

    /* START - Start recording */
    static const struct at_command start_cmd = {
        .name = "START",
        .flags = AT_CMD_EXEC | AT_CMD_SET,
        .handler = cmd_start_handler,
    };
    err = at_server_register_cmd(&start_cmd);
    if (err) return err;

    /* STOP - Stop recording */
    static const struct at_command stop_cmd = {
        .name = "STOP",
        .flags = AT_CMD_EXEC,
        .handler = cmd_stop_handler,
    };
    err = at_server_register_cmd(&stop_cmd);
    if (err) return err;

    /* PAUSE - Pause recording */
    static const struct at_command pause_cmd = {
        .name = "PAUSE",
        .flags = AT_CMD_EXEC,
        .handler = cmd_pause_handler,
    };
    err = at_server_register_cmd(&pause_cmd);
    if (err) return err;

    /* RESUME - Resume recording */
    static const struct at_command resume_cmd = {
        .name = "RESUME",
        .flags = AT_CMD_EXEC,
        .handler = cmd_resume_handler,
    };
    err = at_server_register_cmd(&resume_cmd);
    if (err) return err;

    /* MARK - Add bookmark */
    static const struct at_command mark_cmd = {
        .name = "MARK",
        .flags = AT_CMD_EXEC,
        .handler = cmd_mark_handler,
    };
    err = at_server_register_cmd(&mark_cmd);
    if (err) return err;

    /* LIST - List sessions or chunks */
    static const struct at_command list_cmd = {
        .name = "LIST",
        .flags = AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_list_handler,
    };
    err = at_server_register_cmd(&list_cmd);
    if (err) return err;

    /* MARKS - List bookmarks */
    static const struct at_command marks_cmd = {
        .name = "MARKS",
        .flags = AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_marks_handler,
    };
    err = at_server_register_cmd(&marks_cmd);
    if (err) return err;

    /* DOWNLOAD - Start file transfer */
    static const struct at_command download_cmd = {
        .name = "DOWNLOAD",
        .flags = AT_CMD_SET | AT_CMD_EXEC,
        .handler = cmd_download_handler,
    };
    err = at_server_register_cmd(&download_cmd);
    if (err) return err;

    /* CANCEL - Cancel transfer */
    static const struct at_command cancel_cmd = {
        .name = "CANCEL",
        .flags = AT_CMD_EXEC,
        .handler = cmd_cancel_handler,
    };
    err = at_server_register_cmd(&cancel_cmd);
    if (err) return err;

    /* DELETE - Delete a session */
    static const struct at_command delete_cmd = {
        .name = "DELETE",
        .flags = AT_CMD_SET,
        .handler = cmd_delete_handler,
    };
    err = at_server_register_cmd(&delete_cmd);
    if (err) return err;
    /* FORMAT - Format SD card */
    static const struct at_command format_cmd = {
        .name = "FORMAT",
        .flags = AT_CMD_EXEC,
        .handler = cmd_format_handler,
    };
    err = at_server_register_cmd(&format_cmd);
    if (err) return err;

    /* WIFI - Control WiFi AP */
    static const struct at_command wifi_cmd = {
        .name = "WIFI",
        .flags = AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_wifi_handler,
    };
    err = at_server_register_cmd(&wifi_cmd);
    if (err) return err;

    /* WSTA - STA mode (device joins the user's router) */
    static const struct at_command wsta_cmd = {
        .name = "WSTA",
        .flags = AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_wsta_handler,
    };
    err = at_server_register_cmd(&wsta_cmd);
    if (err) return err;

    /* WSCAN - the networks in range, to choose a router from a list */
    static const struct at_command wscan_cmd = {
        .name = "WSCAN",
        .flags = AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_wscan_handler,
    };
    err = at_server_register_cmd(&wscan_cmd);
    if (err) return err;

    /* UDP - sync server (phone-less LAN sync) */
    static const struct at_command udp_cmd = {
        .name = "UDP",
        .flags = AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_udp_handler,
    };
    err = at_server_register_cmd(&udp_cmd);
    if (err) return err;

    /* WIFICFG - WiFi AP channel/regulatory domain */
    static const struct at_command wificfg_cmd = {
        .name = "WIFICFG",
        .flags = AT_CMD_SET | AT_CMD_QUERY,
        .handler = cmd_wificfg_handler,
    };
    err = at_server_register_cmd(&wificfg_cmd);
    if (err) return err;

    /* NAME - Set/Get device name */
    static const struct at_command name_cmd = {
        .name = "NAME",
        .flags = AT_CMD_SET | AT_CMD_QUERY,
        .handler = cmd_name_handler,
    };
    err = at_server_register_cmd(&name_cmd);
    if (err) return err;

    /* USB - Control USB CDC+MSC */
    static const struct at_command usb_cmd = {
        .name = "USB",
        .flags = AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_usb_handler,
    };
    err = at_server_register_cmd(&usb_cmd);
    if (err) return err;

    /* LOG - control FS (SD) log backend (AT+LOG=off|info|debug) */
    static const struct at_command log_cmd = {
        .name = "LOG",
        .flags = AT_CMD_SET | AT_CMD_QUERY | AT_CMD_EXEC,
        .handler = cmd_log_handler,
    };
    err = at_server_register_cmd(&log_cmd);
    if (err) return err;

    LOG_INF("AT commands registered");
    return 0;
}
