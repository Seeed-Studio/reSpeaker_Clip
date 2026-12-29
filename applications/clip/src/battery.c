/*
 * Copyright (c) 2025 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/sensor/npm13xx_charger.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/mfd/npm13xx.h>
#include <zephyr/bluetooth/services/bas.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/crc.h>
#include <nrf_fuel_gauge.h>
#include <zephyr/settings/settings.h>

#include <stddef.h>
#include <limits.h>
#include <string.h>

#include "battery.h"
#include "clip.h"
#include "clip_event.h"
#include "display.h"
#include "ble.h"
#include "transfer.h"
#include "wifi.h"
#include "audio.h"

LOG_MODULE_REGISTER(battery, LOG_LEVEL_INF); /* flash budget (SN page, see linker/sn_reserve.ld): DBG is compiled for audio/wifi only */

/* Charger status bitmasks (BCHGCHARGESTATUS register) */
#define CHG_STATUS_COMPLETE_MASK BIT(1)
#define CHG_STATUS_TRICKLE_MASK  BIT(2)
#define CHG_STATUS_CC_MASK       BIT(3)
#define CHG_STATUS_CV_MASK       BIT(4)

/* Battery full threshold (SoC %) */
#define BATTERY_FULL_THRESHOLD  99

/* Automatic power-off is voltage-based (not SoC-based): at/below
 * CONFIG_CLIP_BATTERY_SHUTDOWN_MV for CONFIG_CLIP_BATTERY_SHUTDOWN_CONFIRM_MS,
 * valid readings, no charging/VBUS. This avoids the old SoC-based false
 * shutdowns (unreliable PMIC I2C/SoC) while still preventing a deep
 * over-discharge. Low battery also shows the 15% UI warning; manual
 * AT+POWEROFF / button power-off still works. */

/* Low-battery warning threshold (displayed % = actual SoC; no reserve). */
#define BATTERY_LOW_WARNING_THRESHOLD  15

/* Display re-anchor gap (%) and stale-state heal threshold.
 *
 * The directional display latch intentionally holds small upward gauge
 * corrections while discharging (anti-churn). But a value far below reality
 * must not be latched forever: if the persisted state was phantom-drained
 * (e.g. 0% shown at 4.0 V), it would stay wrong until the next charge.
 *
 * While discharging, an upward gap to the gauge >= this threshold is a
 * re-anchor, not churn — catch up at MAX_STEP instead of holding. At boot,
 * a persisted display seed >= this threshold below the voltage-curve
 * estimate invalidates the restored coulomb-counter state (see the heal in
 * battery_init). */
#define BATTERY_DISPLAY_REANCHOR_THRESHOLD  20

/* Display rate limiting is TIME-based: MAX_STEP applies per this window,
 * not per call — UI refreshes and VBUS events trigger extra
 * read_and_update() calls, and a per-call cap let those bursts step the
 * display several times within seconds (e.g. 68%->78% "instantly" on
 * charger plug-in). */
#define BATTERY_DISPLAY_RATE_WINDOW_MS  60000

/* On charger plug-in the terminal voltage instantly rises by I*R (~+10%
 * on the OCV curve at CC currents) and the fuel-gauge model re-anchors
 * upward — no real charge has flowed yet. Hold the display for this long
 * after the VBUS rising edge before following the gauge again. */
#define BATTERY_PLUGIN_HOLD_MS  120000

/* Post-full hold: charge completion forces the display to 100% (the
 * gauge model itself plateaus at ~99), so on unplug the display would
 * drop to 99 within one poll — visibly wrong. Hold 100% briefly after
 * unplugging from a completed charge; keep it SHORT (the gap to the
 * gauge grows with hold time, and a long hold would later show a cliff).
 * 10 min of real discharge is ~0.2% idle / ~1-2% recording. */
#define BATTERY_POST_FULL_HOLD_MS  (10 * 60 * MSEC_PER_SEC)

/* High-temperature charge cutoff. The NPM1300 hot threshold
 * (thermistor-hot-millidegrees=45C in DTS) is the autonomous HW safety net
 * (trips even if the MCU hangs, within the 60s poll window). Because the NTC
 * path has no register hysteresis, software latches charging OFF at STOP and
 * only re-enables at RESUME (5C below) to stop rapid on/off oscillation right
 * at the boundary. Defense-in-depth: HW hot threshold + this SW hysteresis. */
#define CHARGE_STOP_TEMP_C     45.0f
#define CHARGE_RESUME_TEMP_C   40.0f   /* 5C hysteresis */
#define CHARGE_CURRENT_MA      220     /* matches DTS current-microamp; any non-zero re-enables */

/* Charger error recovery. Of BCHGERRREASON only the two safety timers are
 * documented triggers (nPM1300 PS 6.2.7): a cell that did not cross the
 * trickle threshold in 10 min (bit 6), a charge that did not terminate in
 * 7 h (bit 5). Both latch the charger off until VBUS is cycled. The sensor
 * bits (NTC, VBAT, ...) have no documented trigger, so they are left latched
 * for AT+BATT to show. Bounded per VBUS session: a cell that trips the timer
 * again and again is not restarted forever. */
#define CHG_ERR_TIMER_MASK         (BIT(5) | BIT(6))
#define CHG_RECOVERY_COOLDOWN_MS   (30 * MSEC_PER_SEC)
#define CHG_RECOVERY_MAX_ATTEMPTS  3

/* Battery model - using Nordic's preset model */
static const struct battery_model battery_model = {
#include "battery_model.inc"
};

/* Device references */
static const struct device *pmic_dev;
static const struct device *charger_dev;

/* Cached state */
static uint8_t last_percent = 255; /* Sentinel: forces first update to always trigger */
static bool last_charging;
static bool low_battery_warned;
static bool thermal_charge_disabled;  /* sticky: latched hot, held off until resume temp */
static uint8_t chg_recovery_attempts; /* since VBUS appeared */
static int64_t chg_recovery_last_ms;
static int64_t fg_ref_time;
static float last_wifi_load_a = -1.0f;  /* logs WiFi-comp state transitions */

/* Fuel-gauge state persistence. The library state is only valid with the
 * exact battery model from which it was captured. Keep a small envelope around
 * the opaque library blob so a model or library-state layout change cannot
 * make a new firmware resume an incompatible estimate. */
#define FG_STATE_KEY             "battery/fg_state"
#define FG_STATE_MAGIC           0x46475331U /* "FGS1" */
#define FG_STATE_FORMAT_VERSION  4U  /* v4: idle feed 250 -> 350 uA (measured at 3.7 V) */
#define FG_STATE_BUF_SIZE        512U

struct fg_state_record {
	uint32_t magic;
	uint16_t format_version;
	uint16_t state_size;
	uint32_t model_crc;
	uint8_t displayed_soc; /* last displayed (directional-smoothed) SoC, for the boot seed */
	uint8_t state[FG_STATE_BUF_SIZE];
};

static struct fg_state_record fg_state_record;
static bool fg_state_loaded;
static uint8_t last_saved_soc = 255U;  /* last SoC% persisted (255 = force first save) */
static atomic_t last_fg_save_ms = ATOMIC_INIT(INT_MIN); /* 0.1s ticks, see battery_fg_state_age_ms */

/* Directional-smoothed display SoC. Persisted across reboot so it resumes from
 * the value shown before reboot (no cross-reboot lag accumulation). 0xFF means
 * "not seeded yet" — the first poll seeds it from the gauge. */
static uint8_t displayed_percent = 0xFF;

/* Time-based display rate limiting and plug-in hold (see
 * BATTERY_DISPLAY_RATE_WINDOW_MS / BATTERY_PLUGIN_HOLD_MS). */
static int64_t last_display_change_ms = -BATTERY_DISPLAY_RATE_WINDOW_MS;
static int64_t vbus_plugin_ms = -1;
static bool charger_complete_seen;   /* charge completed this VBUS session */
static int64_t post_full_until_ms;    /* hold 100% until this (unplug from full) */
/* Cached VBUS presence, refreshed each poll (and seeded at init) —
 * battery_vbus_present() consumers need it OUTSIDE the poll cadence. */
static bool vbus_present_cached;

/* Diagnostic snapshot of the last poll, exposed through AT+BATT so a
 * "not charging" report can be diagnosed without a debug build: the raw
 * charger status/error registers and the charger-mode decomposition that
 * feeds the `charging` flag. */
static struct {
	int32_t chg_status;      /* BCHGCHARGESTATUS raw */
	int32_t chg_error;       /* BCHGERRORSTATUS raw (current) */
	int32_t chg_error_boot;  /* BCHGERRORSTATUS as first read at boot -
	                          * latched here BEFORE any recovery clears it,
	                          * so AT+BATT can show what was stuck even
	                          * after the charger has been released. */
	bool vbus;
	bool is_trickle, is_cc, is_cv, complete;
	bool thermal_disabled;
	uint8_t sensor_fail;    /* count of failed sensor_channel_get calls
	                         * (I2C trouble) since boot */
	uint8_t temp_code;      /* raw NTC ADC code (TS pin) */
} batt_diag;

/* Recording lockout thresholds (see the poll-side latch logic):
 * latch below 3% raw SoC or 3.45V, unlock on charge/VBUS or >=8%. */
#define BATTERY_REC_MIN_SOC     3
#define BATTERY_REC_UNLOCK_SOC  8
#define BATTERY_REC_MIN_MV      3450
static atomic_t rec_lockout = ATOMIC_INIT(0);

#if CONFIG_CLIP_BATTERY_SHUTDOWN_ENABLE
/* Time-based critical-voltage confirmation. Deliberately not a poll count:
 * AT+BATT / UI refresh also call read_and_update(), and a poll counter would
 * let repeated reads collapse the confirmation window. The voltage must stay
 * at/below the threshold for CONFIRM_MS of wall time. */
static int64_t shutdown_low_since_ms;
static bool shutdown_requested;
static atomic_t shutdown_failed;
#endif

void battery_shutdown_failed(void)
{
#if CONFIG_CLIP_BATTERY_SHUTDOWN_ENABLE
	/* Only the battery reader updates the confirmation window. */
	atomic_set(&shutdown_failed, 1);
#endif
}

#if CONFIG_CLIP_BATTERY_SHUTDOWN_ENABLE
static bool shutdown_due(int mv, bool external_power, int64_t now)
{
	if (atomic_clear(&shutdown_failed)) {
		/* Require a fresh low-voltage interval after a failed attempt. */
		shutdown_requested = false;
		shutdown_low_since_ms = 0;
	}
	if (external_power || mv > CONFIG_CLIP_BATTERY_SHUTDOWN_MV) {
		shutdown_low_since_ms = 0;
		shutdown_requested = false;
		return false;
	}
	if (!shutdown_low_since_ms) {
		shutdown_low_since_ms = now;
	}
	if (shutdown_requested ||
	    now - shutdown_low_since_ms < CONFIG_CLIP_BATTERY_SHUTDOWN_CONFIRM_MS) {
		return false;
	}
	shutdown_requested = true;
	return true;
}
#endif

static uint32_t fg_model_crc(void)
{
	return crc32_ieee((const uint8_t *)&battery_model, sizeof(battery_model));
}

static void fg_state_reset(void)
{
	memset(&fg_state_record, 0, sizeof(fg_state_record));
	fg_state_loaded = false;
}

static int fg_state_settings_set(const char *key, size_t len,
				 settings_read_cb read_cb, void *cb_arg)
{
	ARG_UNUSED(key);
	const size_t expected_len = offsetof(struct fg_state_record, state) +
				    nrf_fuel_gauge_state_size;

	/* The old raw-blob format deliberately does not pass this check. A raw
	 * blob may have been generated with a different model and is unsafe to
	 * restore after the model update. */
	if (len != expected_len) {
		LOG_WRN("fg state incompatible (size %u)",
			(unsigned int)len);
		fg_state_reset();
		return 0;
	}

	fg_state_reset();
	ssize_t n = read_cb(cb_arg, &fg_state_record, len);
	if (n != (ssize_t)len) {
		LOG_WRN("Fuel-gauge state read failed: %d", (int)n);
		fg_state_reset();
		return 0;
	}

	if (fg_state_record.magic != FG_STATE_MAGIC ||
	    fg_state_record.format_version != FG_STATE_FORMAT_VERSION ||
	    fg_state_record.state_size != nrf_fuel_gauge_state_size ||
	    fg_state_record.model_crc != fg_model_crc()) {
		LOG_WRN("fg state: model/version mismatch, ignored");
		fg_state_reset();
		return 0;
	}

	fg_state_loaded = true;
	return 0;
}
SETTINGS_STATIC_HANDLER_DEFINE(fg_state, "battery/fg_state", NULL,
			      fg_state_settings_set, NULL, NULL);

static void fg_state_load(void)
{
	/* config_init() initializes settings before battery_init(). It only loads
	 * config/time, though, so explicitly load the battery subtree before using
	 * the saved state. */
	fg_state_reset();
	int ret = settings_load_subtree("battery");
	if (ret != 0) {
		LOG_WRN("Fuel-gauge state load failed: %d", ret);
	}
}

/* Fuel gauge state */
static bool fg_initialized;

/* Mutex serializing read_and_update() — called from display_thread and the
 * system workqueue; the nRF Fuel Gauge is non-reentrant and fg_ref_time is
 * shared. */
static K_MUTEX_DEFINE(battery_mutex);

/* Check every five seconds while recording, every minute when idle. */
static struct k_work_delayable battery_level_work;

/* Delayed update after VBUS detection (charger needs time to start) */
static struct k_work_delayable battery_delayed_update_work;

/* True once battery_init() has completed; prevents posting events before
 * the event dispatcher (semaphore) is initialized. */
static bool init_complete;

static void read_and_update_locked(void);
static void read_and_update(void);
static uint8_t voltage_soc_estimate(float voltage);

void battery_poll(void)
{
	read_and_update();
}

/* Save the fuel gauge state to settings (LittleFS). Call on SoC change + on
 * graceful shutdown/reboot so the SoC is continuous across reboots. */
/* Internal: assumes the caller holds battery_mutex (the nRF Fuel Gauge is
 * non-reentrant, and nrf_fuel_gauge_state_get() here must not race
 * nrf_fuel_gauge_process() in read_and_update_locked()). */
static void battery_save_fg_state_unlocked(void)
{
	const size_t save_len = offsetof(struct fg_state_record, state) +
				nrf_fuel_gauge_state_size;

	if (!fg_initialized) {
		return;
	}
	if (nrf_fuel_gauge_state_size > sizeof(fg_state_record.state)) {
		LOG_WRN("fg_state buf too small (%u < %u)",
			(unsigned)sizeof(fg_state_record.state), (unsigned)nrf_fuel_gauge_state_size);
		return;
	}

	fg_state_record.magic = FG_STATE_MAGIC;
	fg_state_record.format_version = FG_STATE_FORMAT_VERSION;
	fg_state_record.state_size = nrf_fuel_gauge_state_size;
	fg_state_record.model_crc = fg_model_crc();
	fg_state_record.displayed_soc =
		(displayed_percent != 0xFF) ? displayed_percent : (uint8_t)last_percent;

	int ret = nrf_fuel_gauge_state_get(fg_state_record.state,
					   sizeof(fg_state_record.state));
	if (ret != 0) {
		LOG_WRN("fg_state_get failed: %d", ret);
		return;
	}
	ret = settings_save_one(FG_STATE_KEY, &fg_state_record, save_len);
	if (ret) {
		LOG_WRN("fg_state save failed: %d", ret);
	} else {
		fg_state_loaded = true;
		/* Stamp in 0.1 s ticks (atomic_t is 32-bit; raw uptime ms would
		 * overflow it). battery_fg_state_age_ms() uses this to skip
		 * redundant synchronous saves. */
		atomic_set(&last_fg_save_ms, (int32_t)(k_uptime_get_32() / 100));
	}
}

/* Public: serializes against the battery poll (battery_mutex) so the gauge
 * state_get here can't race nrf_fuel_gauge_process() on another thread. Safe
 * to call from any context (e.g. the power-off work item). */
int64_t battery_fg_state_age_ms(void)
{
	/* Time since the last completed fg-state save (INT64_MAX-ish when
	 * never). Callers use this to skip a redundant synchronous save
	 * when a recent one already persisted the state. */
	int32_t stamp = atomic_get(&last_fg_save_ms);
	if (stamp == (int32_t)INT_MIN) {
		return INT64_MAX;
	}
	return (int64_t)(k_uptime_get_32() - (uint32_t)stamp * 100U);
}

void battery_save_fg_state(void)
{
	k_mutex_lock(&battery_mutex, K_FOREVER);
	battery_save_fg_state_unlocked();
	k_mutex_unlock(&battery_mutex);
}

/* VBUS present (USB plugged), regardless of whether the charger is actively
 * charging — a full battery on USB still has VBUS up, and the PMIC will not
 * enter ship mode in that state. Power-off paths gate on THIS, not on
 * status.battery_charging (which reads false once the charge completes). */
bool battery_vbus_present(void)
{
	return vbus_present_cached;
}


static bool recording_lockout(bool locked, bool external_power, unsigned int soc, int mv)
{
	if (external_power) {
		return false;
	}
	if (mv <= BATTERY_REC_MIN_MV || soc <= BATTERY_REC_MIN_SOC) {
		return true;
	}
	return locked && soc < BATTERY_REC_UNLOCK_SOC;
}

void battery_recording_started(void)
{
	if (init_complete) {
		k_work_reschedule(&battery_level_work, K_SECONDS(5));
	}
}

/* Recording allowed? Cleared at critical battery (a graceful STOP ran
 * there); latched until charging/VBUS or recovery — the latch is what
 * stops a hovering SoC from flapping start/stop. VBUS alone unlocks
 * recording (external power, the charger feeds the system). */
bool battery_recording_allowed(void)
{
	return !atomic_get(&rec_lockout) || vbus_present_cached;
}

/* WiFi is a tens-of-mA load; starting the AP on a low cell can brown the
 * board out. Refuse below the configured SoC/voltage floors unless external
 * power (VBUS/charging) is present. The critical recording lockout also
 * applies: it is latched from the raw gauge, so it catches a sag even when
 * the rate-limited displayed SoC has not caught up. */
bool battery_wifi_allowed(void)
{
	struct clip_context *ctx = clip_get_context();

	if (vbus_present_cached || ctx->status.battery_charging) {
		return true;
	}
	if (!battery_recording_allowed()) {
		return false;
	}

	/* Use the raw gauge SoC, not the directional display value: at low SoC
	 * the display can sit below the gauge while it waits to re-anchor.
	 * If the gauge has no reading yet, fall back to the resting-voltage
	 * estimate so a boot-time 0 does not block a healthy pack. */
	uint8_t soc = ctx->status.battery_soc_raw;
	if (soc == 0 && ctx->status.battery_mv > 0) {
		soc = voltage_soc_estimate((float)ctx->status.battery_mv / 1000.0f);
	}
	if (CONFIG_CLIP_WIFI_MIN_BATTERY_PERCENT > 0 &&
	    soc < CONFIG_CLIP_WIFI_MIN_BATTERY_PERCENT) {
		return false;
	}
	if (CONFIG_CLIP_WIFI_MIN_BATTERY_MV > 0 &&
	    ctx->status.battery_mv > 0 &&
	    ctx->status.battery_mv < CONFIG_CLIP_WIFI_MIN_BATTERY_MV) {
		return false;
	}
	return true;
}

static int read_sensors(float *voltage, float *current, float *temp, int32_t *chg_status)
{
	struct sensor_value val;
	int ret;

	ret = sensor_sample_fetch(charger_dev);
	if (ret < 0) {
		/* The ONLY call in read_sensors that touches the I2C bus
		 * (npm13xx_charger.c sample_fetch); the channel_get calls below
		 * are cache-only. Count it here or AT+BATT's i2c_fail reads 0 on
		 * a dead bus and misleads the field diagnosis. */
		batt_diag.sensor_fail++;
		LOG_WRN("battery sample failed: %d", ret);
		return ret;
	}

	ret = sensor_channel_get(charger_dev, SENSOR_CHAN_GAUGE_VOLTAGE, &val);
	if (ret < 0) {
		batt_diag.sensor_fail++;
		return ret;
	}
	*voltage = (float)val.val1 + ((float)val.val2 / 1000000);

	ret = sensor_channel_get(charger_dev, SENSOR_CHAN_GAUGE_TEMP, &val);
	if (ret < 0) {
		batt_diag.sensor_fail++;
		return ret;
	}
	*temp = (float)val.val1 + ((float)val.val2 / 1000000);

	ret = sensor_channel_get(charger_dev, SENSOR_CHAN_GAUGE_AVG_CURRENT, &val);
	if (ret < 0) {
		batt_diag.sensor_fail++;
		return ret;
	}
	*current = (float)val.val1 + ((float)val.val2 / 1000000);

	ret = sensor_channel_get(charger_dev, SENSOR_CHAN_NPM13XX_CHARGER_STATUS, &val);
	if (ret < 0) {
		batt_diag.sensor_fail++;
		return ret;
	}
	*chg_status = val.val1;

	/* Charger error register (VBUS OV, battery OV, NTC fault, safety
	 * timer, ...). A latched error stops the charger and is NOT cleared by
	 * the driver's init (which only sets CHGR_EN), so it survives an MCU
	 * reboot — read it every poll for diagnostics and recovery. On a failed
	 * read val still holds the status, so the poll is abandoned instead. */
	ret = sensor_channel_get(charger_dev, SENSOR_CHAN_NPM13XX_CHARGER_ERROR, &val);
	if (ret < 0) {
		batt_diag.sensor_fail++;
		return ret;
	}
	batt_diag.chg_error = val.val1;
	/* Latch the first error seen this boot so the recovery below cannot
	 * erase the evidence before it is read out with AT+BATT. */
	if (batt_diag.chg_error_boot == 0 && val.val1 != 0) {
		batt_diag.chg_error_boot = val.val1;
	}

	return 0;
}

static int charge_status_inform(int32_t chg_status)
{
	union nrf_fuel_gauge_ext_state_info_data state_info;

	if (chg_status & CHG_STATUS_COMPLETE_MASK) {
		state_info.charge_state = NRF_FUEL_GAUGE_CHARGE_STATE_COMPLETE;
	} else if (chg_status & CHG_STATUS_TRICKLE_MASK) {
		state_info.charge_state = NRF_FUEL_GAUGE_CHARGE_STATE_TRICKLE;
	} else if (chg_status & CHG_STATUS_CC_MASK) {
		state_info.charge_state = NRF_FUEL_GAUGE_CHARGE_STATE_CC;
	} else if (chg_status & CHG_STATUS_CV_MASK) {
		state_info.charge_state = NRF_FUEL_GAUGE_CHARGE_STATE_CV;
	} else {
		state_info.charge_state = NRF_FUEL_GAUGE_CHARGE_STATE_IDLE;
	}

	return nrf_fuel_gauge_ext_state_update(NRF_FUEL_GAUGE_EXT_STATE_INFO_CHARGE_STATE_CHANGE,
					       &state_info);
}

static bool poll_vbus_status(void)
{
	struct sensor_value val;
	int ret;

	/* MUST go through sensor_attr_get(VBUS_PRESENT): channel_get returns
	 * the RAW VBUSSTATUS register (a bitfield of presence/current-limit/
	 * over-/under-voltage flags) and "!= 0" misread any set status bit
	 * as VBUS present — power-off was refused on battery ("USB power
	 * present" false positive). The attr variant applies the presence
	 * mask inside the driver. */
	ret = sensor_attr_get(charger_dev,
			      SENSOR_CHAN_NPM13XX_CHARGER_VBUS_STATUS,
			      SENSOR_ATTR_NPM13XX_CHARGER_VBUS_PRESENT, &val);
	if (ret < 0) {
		return false;
	}
	return val.val1 != 0;
}

/* WiFi radio load the NPM1300 IBAT sense cannot see, in amperes.
 *
 * The nRF7002 main VDD (BUCKVBAT) taps VBAT upstream of the NPM1300, so the
 * radio's TX/RX/internal-buck current never passes through the PMIC's IBAT
 * sense resistor — GAUGE_AVG_CURRENT is blind to it in both charge and
 * discharge states. This returns a state-keyed estimate (AP idle / active
 * UDP transfer / off) so it can be folded into the current fed to
 * nrf_fuel_gauge_process() as extra discharge. Calibrate the two mA values
 * from CLIP_BATTERY_WIFI_*_LOAD_MA against (total_battery - |IBAT|). */
static float wifi_load_estimate_a(void)
{
	if (!IS_ENABLED(CONFIG_CLIP_BATTERY_WIFI_LOAD_COMPENSATION)) {
		return 0.0f;
	}

	/* Two calibrated tiers — both are REAL current the PMIC IBAT cannot
	 * see (nRF7002 is fed from VBAT upstream of the sense resistor), so
	 * both must be billed while the AP is up:
	 * AP idle (beaconing/standby) and active UDP transfer. */
	int ma = 0;
	if (wifi_ap_is_running()) {
		ma = transfer_is_active() ? CONFIG_CLIP_BATTERY_WIFI_TX_LOAD_MA
					  : CONFIG_CLIP_BATTERY_WIFI_AP_LOAD_MA;
	}
	return (float)ma / 1000.0f;
}

/* Piecewise-linear voltage-to-SoC estimate for the HSZ 362123 Li-Po.
 * Coarse (no load/temperature correction) — used as the fallback SoC
 * source and as a sanity reference for the persisted fuel-gauge state. */
static uint8_t voltage_soc_estimate(float voltage)
{
	if (voltage >= 4.15f) {
		return 100;
	} else if (voltage >= 3.75f) {
		/* 3.75-4.15V: 50-100% (upper plateau) */
		return (uint8_t)(50.0f + (voltage - 3.75f) / (4.15f - 3.75f) * 50.0f);
	} else if (voltage >= 3.45f) {
		/* 3.45-3.75V: 10-50% (mid plateau, relatively flat) */
		return (uint8_t)(10.0f + (voltage - 3.45f) / (3.75f - 3.45f) * 40.0f);
	} else if (voltage > 3.3f) {
		/* 3.3-3.45V: 0-10% (steep drop at end) */
		return (uint8_t)((voltage - 3.3f) / (3.45f - 3.3f) * 10.0f);
	}
	return 0;
}

static void read_and_update_locked(void)
{
	struct clip_context *ctx = clip_get_context();
	float voltage, current, temp;
	int32_t chg_status;
	int ret;
	uint8_t percent;
	bool charging;
	bool charger_connected;
	bool vbus_connected;
	bool is_trickle, is_cc, is_cv, charger_complete;

	if (!device_is_ready(charger_dev)) {
		return;
	}

	/* Read sensors */
	ret = read_sensors(&voltage, &current, &temp, &chg_status);
	if (ret < 0) {
#if CONFIG_CLIP_BATTERY_SHUTDOWN_ENABLE
		/* Invalid reading breaks the continuous-low confirmation. */
		shutdown_low_since_ms = 0;
#endif
		return;
	}

	/* Get VBUS status */
	vbus_connected = poll_vbus_status();
	vbus_present_cached = vbus_connected;

	/* ---- High-temperature charge gating (software hysteresis) ----
	 * The HW hot threshold (45C, thermistor-hot-millidegrees in DTS)
	 * autonomously inhibits charging, but the NTC path has no silicon
	 * hysteresis so a cell resting at ~45C would oscillate charge on/off.
	 * Latch charging OFF once temp hits STOP, and only re-enable once temp
	 * drops to RESUME (5C below). vbus_connected is checked so we never
	 * toggle the charger enable while unplugged. The HW threshold remains
	 * as a safety net if this poll is late. */
	if (vbus_connected) {
		struct sensor_value cur = {0};
		if (temp >= CHARGE_STOP_TEMP_C && !thermal_charge_disabled) {
			cur.val1 = 0;  /* GAUGE_DESIRED_CHARGING_CURRENT=0 -> CHGR_EN_CLR */
			if (sensor_attr_set(charger_dev,
					    SENSOR_CHAN_GAUGE_DESIRED_CHARGING_CURRENT,
					    SENSOR_ATTR_CONFIGURATION, &cur) == 0) {
				thermal_charge_disabled = true;
				LOG_WRN("charge off: temp %dC>=%dC (hot)",
					(int)temp, (int)CHARGE_STOP_TEMP_C);
			} else {
				LOG_ERR("Charge disable failed (temp %dC)", (int)temp);
			}
		} else if (temp < CHARGE_RESUME_TEMP_C && thermal_charge_disabled) {
			/* non-zero -> ERR_CLR + EN_SET; chip uses DTS current (220mA) */
			cur.val1 = CHARGE_CURRENT_MA;
			if (sensor_attr_set(charger_dev,
					    SENSOR_CHAN_GAUGE_DESIRED_CHARGING_CURRENT,
					    SENSOR_ATTR_CONFIGURATION, &cur) == 0) {
				thermal_charge_disabled = false;
				LOG_INF("charge resume: temp %dC<%dC",
					(int)temp, (int)CHARGE_RESUME_TEMP_C);
			}
		}
	}

	/* Parse charger status bits */
	is_trickle = (chg_status & CHG_STATUS_TRICKLE_MASK) != 0;
	is_cc = (chg_status & CHG_STATUS_CC_MASK) != 0;
	is_cv = (chg_status & CHG_STATUS_CV_MASK) != 0;
	charger_complete = (chg_status & CHG_STATUS_COMPLETE_MASK) != 0;

	/* Charger error recovery. A latched error stops the charger; the driver
	 * init only sets CHGR_EN and never clears errors, so the latch survives
	 * an MCU reboot and the unit stays on "not charging" until something
	 * writes ERR_CLR. The thermal gate above already uses this exact write
	 * to resume. Only a timer error with no charge phase running counts as
	 * latched right now; a phase still active means the bits are stale, and
	 * a charger the thermal gate switched off must stay off. */
	if (IS_ENABLED(CONFIG_CLIP_CHARGE_ERROR_RECOVERY)) {
		if (!vbus_connected) {
			/* VBUS reconnect clears the latch in hardware (PS 6.2.7). */
			chg_recovery_attempts = 0;
		} else if (batt_diag.chg_error != 0 &&
			   (batt_diag.chg_error & ~CHG_ERR_TIMER_MASK) == 0 &&
			   !(is_trickle || is_cc || is_cv || charger_complete) &&
			   !thermal_charge_disabled &&
			   chg_recovery_attempts < CHG_RECOVERY_MAX_ATTEMPTS &&
			   k_uptime_get() - chg_recovery_last_ms >= CHG_RECOVERY_COOLDOWN_MS) {
			struct sensor_value cur = { .val1 = CHARGE_CURRENT_MA };
			chg_recovery_attempts++;
			chg_recovery_last_ms = k_uptime_get();
			if (sensor_attr_set(charger_dev,
					    SENSOR_CHAN_GAUGE_DESIRED_CHARGING_CURRENT,
					    SENSOR_ATTR_CONFIGURATION, &cur) == 0) {
				LOG_WRN("charge error 0x%x cleared, charger re-enabled (try %u)",
					(unsigned)batt_diag.chg_error,
					(unsigned)chg_recovery_attempts);
			} else {
				LOG_ERR("charge error 0x%x clear failed",
					(unsigned)batt_diag.chg_error);
			}
		}
	}

	/* Diagnostic snapshot (AT+BATT) */
	batt_diag.chg_status = chg_status;
	batt_diag.vbus = vbus_connected;
	batt_diag.is_trickle = is_trickle;
	batt_diag.is_cc = is_cc;
	batt_diag.is_cv = is_cv;
	batt_diag.complete = charger_complete;
	batt_diag.thermal_disabled = thermal_charge_disabled;

	/* Determine charger connected status */
	charger_connected = vbus_connected && (is_trickle || is_cc || is_cv || charger_complete);

	/* Update VBUS state in fuel gauge */
	if (fg_initialized) {
		ret = nrf_fuel_gauge_ext_state_update(
			vbus_connected ? NRF_FUEL_GAUGE_EXT_STATE_INFO_VBUS_CONNECTED
				       : NRF_FUEL_GAUGE_EXT_STATE_INFO_VBUS_DISCONNECTED,
			NULL);
		if (ret < 0) {
			LOG_WRN("VBUS state update failed: %d", ret);
		}

		/* Update charge status if changed */
		static int32_t chg_status_prev;
		if (chg_status != chg_status_prev) {
			chg_status_prev = chg_status;
			charge_status_inform(chg_status);
		}

		/* Calculate time delta */
		float delta = (float)k_uptime_delta(&fg_ref_time) / 1000.f;

		/* Feed the gauge a current it can trust.
		 *
		 * ACTIVE (charging / recording / transfer): the one-shot IBAT
		 * sample is representative — use it, plus the transfer-only WiFi
		 * compensation for the nRF70 current that bypasses the PMIC
		 * sense resistor.
		 *
		 * IDLE: the single IBAT snapshot is taken while the CPU runs this
		 * very poll (mA-level, ~1.09 mA LSB — true idle reads 0), and
		 * integrating that one sample over the whole 60 s delta wildly
		 * over-counts discharge (~3%/h phantom at 1%/20min scale).
		 * Nordic's guidance for low-power periods is that the idle
		 * current is known ahead of time: feed the configured average
		 * instead, keep V/T real, and mirror it into idle_set() so the
		 * library's predictions agree. */
		bool fg_active = charger_connected || audio_is_recording() ||
				 transfer_is_active();
		float i_feed;
		if (fg_active) {
			/* nrf_fuel_gauge lib expects negative = charging;
			 * GAUGE_AVG_CURRENT is negative = discharging, so negate.
			 * Without this the coulomb count runs backwards. */
			float wifi_load_a = wifi_load_estimate_a();
			if (wifi_load_a != last_wifi_load_a) {
				last_wifi_load_a = wifi_load_a;
				LOG_DBG("Battery fg: ibat=%d mA, wifi_comp=%d mA",
					(int)(current * 1000.0f),
					(int)(wifi_load_a * 1000.0f));
			}
			i_feed = -current + wifi_load_a;
		} else {
			/* Idle feed: configured average + any unseen WiFi load.
			 * A client merely ASSOCIATED keeps the AP up (auto-off only
			 * fires with no STA) without being fg_active — without
			 * folding the estimate in here too, the AP-idle tier
			 * (~59 mA) goes un-billed (~24%/h on the 240 mAh pack)
			 * and SoC reads high. wifi_load_estimate_a() is 0 when
			 * the AP is down. */
			i_feed = (float)CONFIG_CLIP_BATTERY_IDLE_CURRENT_UA /
					 1000000.0f +
				 wifi_load_estimate_a();
			nrf_fuel_gauge_idle_set(voltage, temp, i_feed);
		}

		float soc = nrf_fuel_gauge_process(voltage, i_feed, temp, delta, NULL);
		percent = (uint8_t)soc;

		/* Determine charging status for display/BLE:
		 * - Charging if VBUS connected AND (trickle/CC/CV active OR not yet full)
		 * - Not charging only if VBUS disconnected OR (charger_complete AND soc >= 99%)
		 */
		bool battery_full = (percent >= BATTERY_FULL_THRESHOLD);
		charging = charger_connected && (!charger_complete || !battery_full);

		/* Debug log for charging state */
		if (charger_connected && !last_charging) {
			LOG_DBG("Chg: VBUS=%d trk=%d CC=%d CV=%d done=%d SoC=%u%% full=%d",
				vbus_connected, is_trickle, is_cc, is_cv, charger_complete, percent, battery_full);
		}
	} else {
		/* Fallback: piecewise-linear voltage-SoC curve for HSZ 362123 Li-Po */
		percent = voltage_soc_estimate(voltage);
		bool battery_full = (percent >= BATTERY_FULL_THRESHOLD);
		charging = charger_connected && (!charger_complete || !battery_full);
	}

	/* Use the raw gauge or voltage fallback before display smoothing.
	 * Retry STOP on later polls if the event queue was full. */
	bool locked = atomic_get(&rec_lockout);
	int mv = (int)(voltage * 1000.0f + 0.5f);
	bool block = recording_lockout(locked, vbus_connected || charging, percent, mv);
	atomic_set(&rec_lockout, block);
	if (block && !locked) {
		LOG_WRN("battery critical (%u%%, %dmV): recording lockout", percent, mv);
		ble_notify_event("battery", "low");
	}
	if (block && init_complete && (audio_is_recording() || audio_start_pending())) {
		clip_post_event(CLIP_EVENT_STOP);
	}

#if CONFIG_CLIP_BATTERY_SHUTDOWN_ENABLE
	/* Critical-voltage auto power-off. Voltage only — never SoC. A single
	 * reading above the floor, charging/VBUS, or a failed sensor read
	 * resets the confirmation window. 3.1 V sustained for 2 minutes is
	 * already far below the recording lockout (3.45 V). */
	int shutdown_mv = (int)(voltage * 1000.0f);
	int64_t shutdown_now_ms = k_uptime_get();

	if (shutdown_due(shutdown_mv, vbus_connected || charging, shutdown_now_ms)) {
		LOG_WRN("battery shutdown: %dmV sustained %us",
			shutdown_mv,
			(unsigned int)((shutdown_now_ms - shutdown_low_since_ms) / 1000));
		display_post_notice("Powering Off", "Battery Empty");
		ble_notify_event("battery", "critical");
		clip_request_shutdown();
	}
#endif

	/* Raw gauge SoC before display smoothing. Exposed as AT+BATT soc_raw
	 * and used by policy checks (WiFi) so a rate-limited/latched display
	 * value cannot make a healthy pack look empty. */
	ctx->status.battery_soc_raw = percent;

	/* Directional-smoothed display SoC (CLIP_BATTERY_DISPLAY_MAX_STEP).
	 * The gauge already estimates SoC from V/I/T/time; we only smooth the
	 * DISPLAY value so it doesn't churn or jump:
	 *  - charging: move UP toward the gauge only (catch up + track charge),
	 *  - discharging/idle: move DOWN toward the gauge only (track depletion).
	 * So a normal charge/discharge (<= MAX_STEP/poll) tracks with ZERO lag,
	 * and the gauge's voltage-reconciliation up-correction (the ~5-15% jump
	 * on the first reboot after cycling) is HELD while discharging (no upward
	 * creep on a discharging battery) and only corrected on the next charge.
	 * `displayed_percent` is persisted (seed on boot) so there is no
	 * cross-reboot lag accumulation. The raw gauge value (percent) is still
	 * logged as "actual" for calibration. */
	uint8_t display_percent;
	int64_t now_ms = k_uptime_get();

	/* VBUS rising/falling edge tracking for the plug-in hold and the
	 * post-full hold. */
	if (vbus_connected) {
		if (vbus_plugin_ms < 0) {
			vbus_plugin_ms = now_ms;
		}
	} else {
		if (vbus_plugin_ms >= 0 && charger_complete_seen) {
			/* Unplugged from a completed charge: hold 100% briefly. */
			post_full_until_ms = now_ms + BATTERY_POST_FULL_HOLD_MS;
		}
		vbus_plugin_ms = -1;
		charger_complete_seen = false;
	}

	/* Time-based rate limit: MAX_STEP per RATE_WINDOW since the last
	 * DISPLAYED change — however many polls fire in between. */
	int since_change_ms = (int)(now_ms - last_display_change_ms);
	int allowed_step = (int)((int64_t)CONFIG_CLIP_BATTERY_DISPLAY_MAX_STEP *
				 since_change_ms / BATTERY_DISPLAY_RATE_WINDOW_MS);
	/* Plug-in hold: right after VBUS appears, the gauge re-anchors up on
	 * the I*R-elevated charging voltage; don't follow it yet. */
	bool plugin_hold = vbus_plugin_ms >= 0 &&
			   now_ms - vbus_plugin_ms < BATTERY_PLUGIN_HOLD_MS;

	if (vbus_connected && charger_complete) {
		/* Charge complete: force 100% immediately (gauge plateaus ~99%). */
		display_percent = 100;
		displayed_percent = 100;
		charger_complete_seen = true;
		last_display_change_ms = now_ms;
	} else if (displayed_percent == 0xFF) {
		/* First poll with no persisted seed: start at the gauge value. */
		display_percent = percent;
		displayed_percent = percent;
		last_display_change_ms = now_ms;
	} else if (charging) {
		/* Charging: catch up toward the gauge, upward only, time-limited. */
		int diff = (int)percent - (int)displayed_percent;
		if (diff > allowed_step) {
			diff = allowed_step;
		} else if (diff < 0) {
			diff = 0;  /* don't decrease while charging */
		}
		if (plugin_hold && diff > 0) {
			diff = 0;
		}
		displayed_percent = (uint8_t)((int)displayed_percent + diff);
		display_percent = displayed_percent;
	} else {
		/* Discharging/idle: MONOTONIC downward only. The gauge's
		 * coulomb counter drifts up transiently (settling after a
		 * load burst, relaxation); the display must never follow it
		 * up while on battery — a percentage that climbs on its own
		 * reads as a bug, however correct the estimate is. Slow
		 * decline is fine; ascent is not. Gross under-seeds are
		 * corrected at BOOT by the stale-seed heal (voltage
		 * estimate vs persisted seed), never at runtime. */
		int diff = (int)percent - (int)displayed_percent;
		if (now_ms < post_full_until_ms && diff < 0) {
			/* Briefly hold 100% after unplugging from a completed
			 * charge (the ~99 is the termination plateau, not real
			 * discharge). Short by design: afterwards the gap to
			 * the gauge is 1-2% and tracking resumes stepwise. */
			diff = 0;
		}
		if (diff > 0) {
			diff = 0;   /* never upward while discharging */
		}
		if (diff < -allowed_step) {
			diff = -allowed_step;
		}
		displayed_percent = (uint8_t)((int)displayed_percent + diff);
		display_percent = displayed_percent;
	}
	if (display_percent != last_percent) {
		last_display_change_ms = now_ms;
	}

	/* Update battery percent (display value) */
	if (display_percent != last_percent) {
		last_percent = display_percent;
		bt_bas_set_battery_level(display_percent);
		ctx->status.battery_percent = display_percent;
		LOG_DBG("Battery: %u%% (actual %u%%, %u mV)",
			display_percent, percent, (uint32_t)(voltage * 1000));

		/* Low battery warning and auto-shutdown use displayed percentage */
		if (!charging) {
			if (display_percent <= BATTERY_LOW_WARNING_THRESHOLD
			    && !low_battery_warned) {
				display_post_event(UI_EVENT_LOW_BATTERY);
				low_battery_warned = true;
			}
		}
	}

	/* Update charging status */
	if (charging != last_charging) {
		last_charging = charging;
		ctx->status.battery_charging = charging;

		if (charging) {
			low_battery_warned = false;
			bt_bas_bls_set_battery_charge_state(
				BT_BAS_BLS_CHARGE_STATE_CHARGING);

			/* Set charge type */
			if (is_trickle) {
				bt_bas_bls_set_battery_charge_type(
					BT_BAS_BLS_CHARGE_TYPE_TRICKLE);
			} else if (is_cv) {
				bt_bas_bls_set_battery_charge_type(
					BT_BAS_BLS_CHARGE_TYPE_CONSTANT_VOLTAGE);
			} else if (is_cc) {
				bt_bas_bls_set_battery_charge_type(
					BT_BAS_BLS_CHARGE_TYPE_CONSTANT_CURRENT);
			} else {
				/* Charger connected but in trickle/termination phase */
				bt_bas_bls_set_battery_charge_type(
					BT_BAS_BLS_CHARGE_TYPE_TRICKLE);
			}

			LOG_INF("Charging: type=%s",
				is_trickle ? "trickle" : is_cv ? "CV" : is_cc ? "CC" : "trickle");
		} else {
			bt_bas_bls_set_battery_charge_state(
				BT_BAS_BLS_CHARGE_STATE_DISCHARGING_ACTIVE);
			LOG_INF("Discharging");
		}
	}

	/* Expose voltage + temp for AT+GSTAT / AT+BATT (refreshed every poll). */
	ctx->status.battery_mv = (uint16_t)(voltage * 1000.0f);
	ctx->status.battery_temp = (int8_t)temp;

	/* Update display with current status */
	struct display_status ds = {
		.battery_percent = last_percent,
		.battery_charging = last_charging,
		.ble_connected = ble_is_connected(),
		.transferring = transfer_is_active(),
	};
	display_update_status(&ds);
}

/* Wrapper: serialize read_and_update_locked() across threads (display_thread
 * and system workqueue both call it; the fuel gauge is non-reentrant). */
void battery_get_diag(struct battery_diag *out)
{
	if (out) {
		out->chg_status = batt_diag.chg_status;
		out->chg_error = batt_diag.chg_error;
		out->chg_error_boot = batt_diag.chg_error_boot;
		out->vbus = batt_diag.vbus;
		out->is_trickle = batt_diag.is_trickle;
		out->is_cc = batt_diag.is_cc;
		out->is_cv = batt_diag.is_cv;
		out->complete = batt_diag.complete;
		out->thermal_disabled = batt_diag.thermal_disabled;
		out->sensor_fail = batt_diag.sensor_fail;
	}
}

static void read_and_update(void)
{
	k_mutex_lock(&battery_mutex, K_FOREVER);
	read_and_update_locked();
	k_mutex_unlock(&battery_mutex);
	/* A reading can change what an open Wi-Fi session is allowed to do
	 * (battery below its floor, charger plugged or pulled). */
	wifi_battery_changed();
}

/* NPM1300 event callback — called from system work queue context */
static struct gpio_callback pmic_cb;

static void pmic_event_callback(const struct device *dev, struct gpio_callback *cb,
				uint32_t pins)
{
	/* Don't post events or read sensors before the system is initialized
	 * (event_notify_sem may not be set up yet — battery_init runs before
	 * clip_event_init in main.c). */
	if (!init_complete) {
		return;
	}

	if (pins & BIT(NPM13XX_EVENT_VBUS_DETECTED)) {
		LOG_DBG("PMIC event: VBUS detected");
		clip_post_event(CLIP_EVENT_USB_CONNECTED);
		/* Re-read after charger has started (takes ~2-3s) */
		k_work_schedule(&battery_delayed_update_work, K_SECONDS(3));
	}
	if (pins & BIT(NPM13XX_EVENT_VBUS_REMOVED)) {
		LOG_DBG("PMIC event: VBUS removed");
	}
	if (pins & BIT(NPM13XX_EVENT_CHG_COMPLETED)) {
		LOG_DBG("PMIC: charge complete");
	}
	if (pins & BIT(NPM13XX_EVENT_CHG_ERROR)) {
		LOG_INF("PMIC event: Charge error");
	}

	/* Read and update battery status on any event */
	read_and_update();
}

/* Delayed re-read after VBUS detection to catch charger start */
static void battery_delayed_update_handler(struct k_work *work)
{
	read_and_update();
}

/* Check every five seconds while recording, every minute when idle. */
static void battery_level_handler(struct k_work *work)
{
	read_and_update();
	/* Faster safety polls must not turn the ten-minute backup into
	 * a ten-poll backup. */
	if (last_percent != last_saved_soc || battery_fg_state_age_ms() >= 600000) {
		k_mutex_lock(&battery_mutex, K_FOREVER);
		battery_save_fg_state_unlocked();
		k_mutex_unlock(&battery_mutex);
		last_saved_soc = last_percent;
	}
	k_work_schedule(&battery_level_work, K_SECONDS(audio_is_recording() ? 5 : 60));
}

int battery_init(void)
{
	int ret;
	struct nrf_fuel_gauge_init_parameters init_params = {
		.model = &battery_model,
		.opt_params = NULL,
		.state = fg_state_loaded ? fg_state_record.state : NULL,
	};
	float max_charge_current;
	float term_charge_current;
	int32_t chg_status;
	struct sensor_value value;

	pmic_dev = DEVICE_DT_GET(DT_NODELABEL(npm1300));
	charger_dev = DEVICE_DT_GET(DT_NODELABEL(npm1300_charger));

	if (!device_is_ready(charger_dev)) {
		LOG_WRN("NPM1300 charger not ready");
		return -ENODEV;
	}

	/* settings_load_subtree("config") in config_init() does not load this
	 * subtree. Do this before creating the fuel gauge so state is genuinely
	 * resumed instead of silently discarded on every reboot. */
	fg_state_load();

	LOG_DBG("Battery: 240mAh, fuel gauge %s", nrf_fuel_gauge_version);

	/* Read initial sensor values */
	ret = read_sensors(&init_params.v0, &init_params.i0, &init_params.t0, &chg_status);
	if (ret < 0) {
		LOG_WRN("fg init: sensor read %d", ret);
		/* Continue with basic battery monitoring */
	} else {
		/* Print initial readings (sensor convention: I negative = discharging).
		 * Integer formatting on purpose: CONFIG_CBPRINTF_FP_SUPPORT is off
		 * (flash budget) and LOG_MAX_LEVEL still compiles DBG in, so %f
		 * would be silently dropped if debug logging is enabled. */
		LOG_DBG("init: V=%dmV I=%dmA T=%d.%01dC chg=0x%02x",
			(int)(init_params.v0 * 1000.0f),
			(int)(init_params.i0 * 1000.0f),
			(int)init_params.t0,
			((int)(init_params.t0 * 10.0f) % 10 + 10) % 10,
			(unsigned int)chg_status);

		/* Seed the VBUS cache before the first power-off gate read */
		vbus_present_cached = poll_vbus_status();

		/* Zephyr sensor API: negative = discharging; nrf_fuel_gauge expects
		 * negative = charging -- negate i0 so the fuel gauge starts correct. */
		init_params.i0 = -init_params.i0;

		/* Get charge current limits */
		sensor_channel_get(charger_dev, SENSOR_CHAN_GAUGE_DESIRED_CHARGING_CURRENT, &value);
		max_charge_current = (float)value.val1 + ((float)value.val2 / 1000000);
		term_charge_current = max_charge_current / 10.f;

		/* Stale-state heal — MUST run before nrf_fuel_gauge_init():
		 * once init consumes the restored blob there is no way to
		 * discard it. If the persisted display seed is far below what
		 * the boot-time (near-relaxed) voltage says, the restored
		 * coulomb counter was phantom-drained (idle-sampling bias,
		 * WiFi over-compensation, or the pack charged while the device
		 * was off). Drop the blob so init re-estimates from voltage,
		 * and leave the display unseeded so the first poll adopts the
		 * fresh estimate.
		 *
		 * Gated on VBUS absent: while USB is attached the NPM1300
		 * charger runs autonomously and the terminal voltage is
		 * I*R-elevated (CC) or pinned at the CV target — the same
		 * artifact BATTERY_PLUGIN_HOLD_MS documents as ~+10%. A pack
		 * at 75-85% rebooted during late charging would otherwise
		 * show an inflated voltage estimate 20-30 points above the
		 * seed and the heal would wrongly discard a healthy coulomb
		 * counter, un-seeding the display until the next full cycle. */
		/* A persisted display seed at 0-5% must not survive when the resting
		 * voltage says there is meaningful charge left. The normal 20-point
		 * heal threshold is meant to ignore noisy mid-range corrections, but
		 * at 0% a 15-20 point gap is exactly the phantom-drained case: use a
		 * 5-point threshold for a near-empty seed so the gauge re-estimates
		 * from voltage instead of resuming a stale 0%. */
		int seed = (int)fg_state_record.displayed_soc;
		int gap = (int)voltage_soc_estimate(init_params.v0) - seed;
		int heal_threshold = (seed <= 5)
					     ? 5
					     : BATTERY_DISPLAY_REANCHOR_THRESHOLD;

		if (fg_state_loaded &&
		    !poll_vbus_status() &&
		    gap >= heal_threshold) {
			LOG_DBG("stale fg state: %dmV vs seed %u%% -> new estimate",
				(int)(init_params.v0 * 1000.0f),
				(unsigned int)seed);
			fg_state_loaded = false;
			init_params.state = NULL;
			displayed_percent = 0xFF;
		}

		/* Initialize fuel gauge */
		ret = nrf_fuel_gauge_init(&init_params, NULL);
		if (ret < 0) {
			LOG_WRN("fuel gauge init %d, using voltage SoC", ret);
		} else {
			fg_initialized = true;

			LOG_DBG("Fuel-gauge state: %s", fg_state_loaded ? "restored" : "new estimate");

			/* Seed the directional-smoothed display from the persisted value so
			 * it resumes from the pre-reboot reading (no cross-reboot lag). */
			if (fg_state_loaded) {
				displayed_percent = fg_state_record.displayed_soc;
			}

			/* Configure charge current limits */
			nrf_fuel_gauge_ext_state_update(NRF_FUEL_GAUGE_EXT_STATE_INFO_CHARGE_CURRENT_LIMIT,
						      &(union nrf_fuel_gauge_ext_state_info_data){
							      .charge_current_limit = max_charge_current});
			nrf_fuel_gauge_ext_state_update(NRF_FUEL_GAUGE_EXT_STATE_INFO_TERM_CURRENT,
						      &(union nrf_fuel_gauge_ext_state_info_data){
							      .charge_term_current = term_charge_current});

			/* Set initial charge status */
			charge_status_inform(chg_status);

			/* Initialize VBUS state */
			bool vbus_connected = poll_vbus_status();
			nrf_fuel_gauge_ext_state_update(
				vbus_connected ? NRF_FUEL_GAUGE_EXT_STATE_INFO_VBUS_CONNECTED
					       : NRF_FUEL_GAUGE_EXT_STATE_INFO_VBUS_DISCONNECTED,
				NULL);

			fg_ref_time = k_uptime_get();
		}
	}

	/* Register PMIC event callbacks for charging-related events */
	gpio_init_callback(&pmic_cb, pmic_event_callback,
			   BIT(NPM13XX_EVENT_VBUS_DETECTED) |
			   BIT(NPM13XX_EVENT_VBUS_REMOVED) |
			   BIT(NPM13XX_EVENT_CHG_COMPLETED) |
			   BIT(NPM13XX_EVENT_CHG_ERROR));

	ret = mfd_npm13xx_add_callback(pmic_dev, &pmic_cb);
	if (ret != 0) {
		LOG_WRN("PMIC cb failed %d (polling)", ret);
		/* Continue with polling only */
	}

	/* Initial read */
	read_and_update();

	/* Start periodic battery level polling */
	k_work_init_delayable(&battery_level_work, battery_level_handler);
	k_work_schedule(&battery_level_work, K_SECONDS(60));

	/* Initialize delayed update work for VBUS detection */
	k_work_init_delayable(&battery_delayed_update_work, battery_delayed_update_handler);

	LOG_DBG("Battery init (poll=60s, fg=%s)",
		fg_initialized ? "enabled" : "disabled");

	/* Allow read_and_update to post events now that we return to main. */
	init_complete = true;

	return 0;
}
