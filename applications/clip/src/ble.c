/*
 * Copyright (c) 2025 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/reboot.h>
#include <string.h>
#include <stdio.h>
#include <zephyr/settings/settings.h>
#include <hal/nrf_ficr.h>

#include "ble.h"
#include "clip.h"
#include "at_server.h"
#include "transport.h"
#include "transport_ble.h"
#include "transfer.h"
#include "display.h"
#include "config.h"
#include "clip_event.h"
#include "rtc_stream.h"

LOG_MODULE_REGISTER(ble, LOG_LEVEL_WRN); /* flash budget: INF kept for battery/wifi/storage/button/audio/main */

/* BLE context */
static struct ble_context ble_ctx = {
    .conn = NULL,
    .notify_enabled = false,
    .file_data_notify_enabled = false,
    .audio_vis_notify_enabled = false,
    .device_name = "Clip",
};

/* Only hold the lock while acquiring or detaching the context reference.
 * Notification retries can sleep across a disconnect. */
static struct k_spinlock conn_lock;

static struct bt_conn *active_conn_ref(void)
{
    k_spinlock_key_t key = k_spin_lock(&conn_lock);
    struct bt_conn *conn = ble_ctx.conn ? bt_conn_ref(ble_ctx.conn) : NULL;
    k_spin_unlock(&conn_lock, key);
    return conn;
}

/* Command callback */
static ble_cmd_callback_t cmd_callback = NULL;

/* Response buffer */
static char response_buffer[BLE_RESPONSE_BUFFER_SIZE];

/* Service UUID: 6E400001-B5A3-F393-E0A9-E50E24DCCA9E */
static const struct bt_uuid_128 svc_uuid = BT_UUID_INIT_128(
    BT_UUID_128_ENCODE(0x6E400001, 0xB5A3, 0xF393, 0xE0A9, 0xE50E24DCCA9E));

/* Characteristic UUIDs */
static const struct bt_uuid_128 cmd_recv_uuid = BT_UUID_INIT_128(
    BT_UUID_128_ENCODE(0x6E400002, 0xB5A3, 0xF393, 0xE0A9, 0xE50E24DCCA9E));

static const struct bt_uuid_128 resp_send_uuid = BT_UUID_INIT_128(
    BT_UUID_128_ENCODE(0x6E400003, 0xB5A3, 0xF393, 0xE0A9, 0xE50E24DCCA9E));

/* File Data UUID: 6E400004-B5A3-F393-E0A9-E50E24DCCA9E */
static const struct bt_uuid_128 file_data_uuid = BT_UUID_INIT_128(
    BT_UUID_128_ENCODE(0x6E400004, 0xB5A3, 0xF393, 0xE0A9, 0xE50E24DCCA9E));

/* Audio Visualization UUID: 6E400005-B5A3-F393-E0A9-E50E24DCCA9E */
static const struct bt_uuid_128 audio_vis_uuid = BT_UUID_INIT_128(
    BT_UUID_128_ENCODE(0x6E400005, 0xB5A3, 0xF393, 0xE0A9, 0xE50E24DCCA9E));

/* Advertising data - dynamically built */
static struct bt_data ad[2];
static struct bt_data sd[1];
static uint8_t adv_flags = BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR;
static uint8_t svc_uuid_bytes[16];

/* Bond count before current connection (for detecting new pairing) */
static int prev_bond_count;

/* Work queue for advertising restart */
/* Advertising must be on whenever no peer is connected. Zephyr does not
 * restart legacy advertising after a connection attempt that failed to be
 * established (HCI 0x3e), and a start that fails is not retried anywhere
 * else. Both were seen on the bench after a WiFi bring-up had dropped the
 * BLE link: the device stayed invisible until its button was pressed. So
 * this looks again every ADV_ENSURE_PERIOD while nobody is connected; with
 * advertising already on it costs no HCI command (bt_le_adv_start() then
 * answers -EALREADY in the host). */
#define ADV_ENSURE_PERIOD K_SECONDS(5)

static void adv_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(adv_work, adv_work_handler);

/* Track current advertising speed */
static bool is_fast_adv;

/* Fast advertising: for initial pairing discovery (100-150ms) */
static const struct bt_le_adv_param adv_param_fast =
    BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN, BT_GAP_ADV_FAST_INT_MIN_1,
                         BT_GAP_ADV_FAST_INT_MAX_1, NULL);

/* "Slow" advertising: ~100-150ms — a middle ground. Connection-friendly
 * (a scanning phone connects within ~1 adv interval) but ~2x slower than
 * the 30-60ms fast bug. 1-2s was too slow to connect reliably. */
static const struct bt_le_adv_param adv_param_slow =
    BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN,
                         BT_GAP_ADV_FAST_INT_MIN_2,
                         BT_GAP_ADV_FAST_INT_MAX_2, NULL);

#define ADV_FAST_TIMEOUT_MS  CONFIG_CLIP_ADV_FAST_TIMEOUT_MS   /* Switch to slow advertising after N ms */
#define BLE_INACTIVITY_TIMEOUT_MS (5 * 60 * 1000)  /* 5 minutes */

static struct k_work_delayable adv_timeout_work;
static struct k_work_delayable inactivity_work;

/* Work for security timeout */
static struct k_work_delayable security_timeout_work;

/* Work for requesting security */
static struct k_work_delayable security_request_work;

/* Security request handler - called from work queue */
static void security_request_handler(struct k_work *work)
{
    struct bt_conn *conn = active_conn_ref();
    if (conn) {
        char addr[BT_ADDR_LE_STR_LEN];
        bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
        LOG_INF("sec req: %s", addr);

        int sec_err = bt_conn_set_security(conn, BT_SECURITY_L2);
        if (sec_err) {
            LOG_ERR("Security request failed: %d", sec_err);
            if (sec_err == -ENOMEM) {
                /* Keys pool is full of stale/unloadable bonds. This happens
                 * after an incompatible upgrade with
                 * MAX_PAIRED=1: a bond for this peer exists in settings but
                 * can't be loaded into the single RAM slot, which another
                 * (stale) bond occupies -> bt_keys_get_addr() returns NULL.
                 *
                 * This path only runs for a peer we consider bonded (we only
                 * request security for bonded peers); a stranger is not
                 * bonded, never gets a security request, and so can never
                 * reach here. So clearing here cannot be used to evict an
                 * owner — it only drops bonds that are already unusable.
                 * Clear them and disconnect so the peer re-pairs fresh. */
                LOG_WRN("bond pool full, clearing stale");
                (void)ble_clear_bonds();
                (void)bt_conn_disconnect(conn,
                                         BT_HCI_ERR_REMOTE_USER_TERM_CONN);
            }
        } else {
            LOG_INF("sec req sent");
            /* Start 10 second timeout for security establishment */
            k_work_schedule(&security_timeout_work, K_SECONDS(10));
        }
        bt_conn_unref(conn);
    }
}

/* MTU exchange */
static volatile bool mtu_exchanged;
static struct k_work_delayable mtu_work;

/* MTU exchange callback */
static void mtu_exchange_cb(struct bt_conn *conn, uint8_t err,
                            struct bt_gatt_exchange_params *params)
{
    if (!err) {
        mtu_exchanged = true;
        LOG_DBG("MTU: %u", bt_gatt_get_mtu(conn));
    } else {
        LOG_WRN("MTU fail: %d", err);
        mtu_exchanged = true;
    }
}

/* MTU exchange params */
static struct bt_gatt_exchange_params mtu_params = {
    .func = mtu_exchange_cb,
};

/* Request MTU exchange. The host stack only invokes the completion
 * callback when this device sends the MTU request itself. If the central
 * already exchanged the MTU, bt_gatt_exchange_mtu() returns -EALREADY
 * without calling the callback, so mark the exchange as done here.
 * Otherwise mtu_exchanged would stay false forever and a later connection
 * parameter update would re-trigger the connect-time default parameter
 * request (overriding e.g. tight RTC parameters). */
static void ble_mtu_exchange_try(struct bt_conn *conn)
{
    int err = bt_gatt_exchange_mtu(conn, &mtu_params);

    if (err == -EALREADY) {
        mtu_exchanged = true;
    }
}

/* Delayed MTU exchange handler */
static void mtu_work_handler(struct k_work *work)
{
    struct bt_conn *conn = active_conn_ref();
    if (conn) {
        ble_mtu_exchange_try(conn);
        bt_conn_unref(conn);
    }
}

/* Coexistence-friendly defaults: moderate interval + long supervision
 * timeout so a WiFi-AP cold start doesn't supervise the BLE link out.
 * History: interval=6/timeout=500 (5 s) disconnected on WiFi-on; 8 s
 * survived a normal AP start but not the RPU cold-boot path now used to
 * recover a wedged RPU (down + 2 s settle + up + ready wait can exceed
 * 10 s of effectively unavailable airtime). 16 s covers that with margin
 * while still dropping a genuinely dead link in reasonable time. */
static const struct bt_le_conn_param conn_params_default = {
    .interval_min = 15,   /* 18.75 ms */
    .interval_max = 30,   /* 37.5 ms */
    .latency = 0,
    .timeout = 1600,      /* 16 s */
};

/* Tight params for the duration of an RTC stream: 20 ms Opus frames need a
 * sub-20 ms connection cadence. Same generous supervision timeout keeps the
 * WiFi coexistence margin. */
static volatile uint16_t conn_interval_units;

static const struct bt_le_conn_param conn_params_rtc = {
    .interval_min = 6,    /* 7.5 ms */
    .interval_max = 12,   /* 15 ms */
    .latency = 0,
    .timeout = 1600,      /* 16 s */
};

/* True while tight RTC connection parameters are in effect. Prevents the
 * connect-time default parameter request from overriding them. */
static bool rtc_params_active;

/* Relaxed params for as long as a Wi-Fi session is up: the nRF70 RPU holds
 * the radio for seconds at a time while it is brought up or cold-booted,
 * so BLE demands as little airtime as possible. The long interval also
 * means fewer anchor points that could be missed while the coexistence
 * arbiter favours WiFi. */
static const struct bt_le_conn_param conn_params_wifi_busy = {
    .interval_min = 60,   /* 75 ms */
    .interval_max = 90,   /* 112.5 ms */
    .latency = 0,
    .timeout = 1600,      /* 16 s */
};

/* True while a Wi-Fi session wants the relaxed parameters. */
static bool wifi_busy_params;

/* Given whenever the link has applied a connection parameter update. */
static K_SEM_DEFINE(param_updated_sem, 0, 1);

/* LE parameters updated callback */
static void le_param_updated(struct bt_conn *conn, uint16_t interval,
                             uint16_t latency, uint16_t timeout)
{

    conn_interval_units = interval;
    k_sem_give(&param_updated_sem);

    if (!mtu_exchanged && ble_ctx.conn == conn) {
        ble_mtu_exchange_try(conn);
        /* After MTU exchange, request the parameters of the moment: the
         * fast default ones, or the relaxed Wi-Fi ones for a peer that
         * connects while a Wi-Fi session is up. Never override tight RTC
         * parameters while a stream is active. */
        if (!rtc_params_active) {
            bt_conn_le_param_update(conn,
                    wifi_busy_params ? &conn_params_wifi_busy : &conn_params_default);
        }
    }
}

uint16_t ble_get_conn_interval(void)
{
    return conn_interval_units;
}

/* True once the link runs on the relaxed timing. */
static bool wifi_params_relaxed(void)
{
    return conn_interval_units >= conn_params_wifi_busy.interval_min &&
           conn_interval_units <= conn_params_wifi_busy.interval_max;
}

/* How long wifi_on() waits for the link to have changed its timing before
 * it touches the RPU. On a connection younger than
 * CONFIG_BT_CONN_PARAM_UPDATE_TIMEOUT (5 s) the host holds the request
 * until its own timer fires; the central then picks the instant (0.2-1.3 s
 * on the bench). */
#define WIFI_BUSY_PARAMS_WAIT K_SECONDS(7)

void ble_set_wifi_busy(bool busy)
{
    wifi_busy_params = busy;

    if (!ble_ctx.conn) {
        return;
    }

    /* RTC streaming keeps its tight cadence: its audio would starve at
     * 75 ms intervals. The generous supervision timeout is its shield. */
    if (rtc_params_active) {
        return;
    }

    k_sem_reset(&param_updated_sem);
    struct bt_conn *conn = active_conn_ref();
    if (!conn) {
        return;
    }
    int err = bt_conn_le_param_update(conn, busy ? &conn_params_wifi_busy : &conn_params_default);
    bt_conn_unref(conn);
    if (err) {
        if (err != -EALREADY) {
            LOG_DBG("wifi-busy param update (%d) failed: %d", busy, err);
            wifi_busy_params = false;
        }
        return;
    }
    if (!busy) {
        return;
    }

    if (wifi_params_relaxed()) {
        return;
    }

    /* Wait for the update before the RPU is powered. A change of timing
     * still in flight when the bring-up starts was lost on the bench, and
     * a link whose two sides disagree on the timing is dead: 4 of 14
     * AT+WIFI=on ended in a supervision timeout 16 s later, the reply to
     * the command included. The restore at wifi_off() needs no such care,
     * the radio is quiet there. */
    k_timepoint_t end = sys_timepoint_calc(WIFI_BUSY_PARAMS_WAIT);

    while (ble_ctx.conn) {
        k_timeout_t left = sys_timepoint_timeout(end);

        if (K_TIMEOUT_EQ(left, K_NO_WAIT) ||
            k_sem_take(&param_updated_sem, left) != 0) {
            LOG_WRN("wifi-busy conn params: no update in time");
            break;
        }
        if (wifi_params_relaxed()) {
            break;
        }
        /* An update that was not ours (the connect-time one on a young
         * link): ours is still to come. */
    }
}

void ble_request_rtc_conn_params(bool rtc)
{
    if (!ble_ctx.conn) {
        return;
    }

    struct bt_conn *conn = active_conn_ref();
    if (!conn) {
        return;
    }
    int err = bt_conn_le_param_update(conn, rtc ? &conn_params_rtc : &conn_params_default);
    bt_conn_unref(conn);
    if (err && err != -EALREADY) {
        LOG_DBG("conn param update (%s) failed: %d", rtc ? "rtc" : "default", err);
    } else {
        rtc_params_active = rtc;
    }
}

/* Reject connection parameters that are too aggressive */
static bool le_param_req(struct bt_conn *conn, struct bt_le_conn_param *param)
{
    /* Require a coexistence-friendly minimum so WiFi AP bring-up (and the
     * RPU cold-boot recovery path, which can hold the radio for 10 s+)
     * can't supervise the link out. */
    if (param->timeout < 1600) {
        LOG_DBG("Clamping conn params: timeout %u", param->timeout);
        param->timeout = 1600;
        param->interval_min = 30;
        param->interval_max = 50;
        param->latency = 0;
        return true; /* accept the clamped counter-proposal (false = reject) */
    }

    LOG_DBG("accept: int=%u-%u lat=%u to=%u",
            param->interval_min, param->interval_max, param->latency, param->timeout);
    return true;
}

/* Security timeout handler */
static void security_timeout_handler(struct k_work *work)
{
    struct bt_conn *conn = active_conn_ref();
    if (conn) {
        char addr[BT_ADDR_LE_STR_LEN];
        bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
        LOG_WRN("sec timeout: %s", addr);
        bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL);
        bt_conn_unref(conn);
    }
}

/* Forward declarations */
static ssize_t cmd_recv_write(struct bt_conn *conn,
                              const struct bt_gatt_attr *attr,
                              const void *buf, uint16_t len,
                              uint16_t offset, uint8_t flags);
static void resp_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value);
static void file_data_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value);
static void audio_vis_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value);

/* GATT service definition */
BT_GATT_SERVICE_DEFINE(clip_svc,
    /* Primary Service */
    BT_GATT_PRIMARY_SERVICE(&svc_uuid.uuid),

    /* Command Receive Characteristic (Write) */
    BT_GATT_CHARACTERISTIC(&cmd_recv_uuid.uuid,
                           BT_GATT_CHRC_WRITE_WITHOUT_RESP,
                           BT_GATT_PERM_WRITE_ENCRYPT,
                           NULL, cmd_recv_write, NULL),

    /* Response Send Characteristic (Notify) */
    BT_GATT_CHARACTERISTIC(&resp_send_uuid.uuid,
                           BT_GATT_CHRC_NOTIFY,
                           BT_GATT_PERM_READ,
                           NULL, NULL, NULL),
    BT_GATT_CCC(resp_ccc_cfg_changed,
                BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT),

    /* File Data Characteristic (Notify) */
    BT_GATT_CHARACTERISTIC(&file_data_uuid.uuid,
                           BT_GATT_CHRC_NOTIFY,
                           BT_GATT_PERM_READ,
                           NULL, NULL, NULL),
    BT_GATT_CCC(file_data_ccc_cfg_changed,
                BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT),

    /* Audio Visualization Characteristic (Notify) */
    BT_GATT_CHARACTERISTIC(&audio_vis_uuid.uuid,
                           BT_GATT_CHRC_NOTIFY,
                           BT_GATT_PERM_READ,
                           NULL, NULL, NULL),
    BT_GATT_CCC(audio_vis_ccc_cfg_changed,
                BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT),
);

/* CCC callback */
static void resp_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
    ble_ctx.notify_enabled = (value & BT_GATT_CCC_NOTIFY);
    LOG_DBG("Notify: %d", ble_ctx.notify_enabled);

    /* Update transport when connection and notification are both ready */
    if (ble_ctx.notify_enabled && ble_ctx.conn) {
        transport_ble_update_connection(ble_ctx.conn, true);
        LOG_DBG("BLE: conn+notify ready");
    } else if (!ble_ctx.notify_enabled && ble_ctx.conn) {
        /* Notification disabled - clear transport */
        transport_ble_update_connection(ble_ctx.conn, false);
        LOG_DBG("BLE transport: notification disabled");
    }
    /* Note: if CCC is written before connection, transport will be set in connected() callback */
}

static void file_data_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
    if (ble_ctx.file_data_notify_enabled && !(value & BT_GATT_CCC_NOTIFY)) {
        atomic_inc(&transport_ble_get()->generation);
    }
    ble_ctx.file_data_notify_enabled = (value & BT_GATT_CCC_NOTIFY);
    LOG_DBG("File data notify: %d", ble_ctx.file_data_notify_enabled);
}

static void audio_vis_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
    ble_ctx.audio_vis_notify_enabled = (value & BT_GATT_CCC_NOTIFY);
    LOG_DBG("Audio vis notify: %d", ble_ctx.audio_vis_notify_enabled);
}

/* Generate device name from FICR device ID */
static void generate_device_name(void)
{
    uint32_t device_id_low = nrf_ficr_deviceid_get(NRF_FICR, 0);
    uint16_t id_suffix = device_id_low & 0xFFFF;
    snprintf(ble_ctx.device_name, sizeof(ble_ctx.device_name),
             "Clip %04X", id_suffix);
    LOG_DBG("Device name: %s", ble_ctx.device_name);
}

/* Advertising fast→slow timeout handler */
static void adv_timeout_handler(struct k_work *work)
{
	/* Skip if already connected (no advertising active) */
	if (ble_is_connected()) {
		return;
	}

	/* Drop to slow advertising when idle — applies to bonded AND unbonded.
	 * Slow adv is still discoverable/connitable (just ~1-2s to find vs
	 * instant); staying fast forever wastes too much idle current. */
	enum clip_state state = clip_event_get_state();
	if (state != CLIP_STATE_IDLE) {
		k_work_reschedule(&adv_timeout_work, K_MSEC(ADV_FAST_TIMEOUT_MS));
		return;
	}

	LOG_INF("slow adv");
	is_fast_adv = false;
	bt_le_adv_stop();
	int err = bt_le_adv_start(&adv_param_slow, ad, ARRAY_SIZE(ad),
				  sd, ARRAY_SIZE(sd));
	if (err && err != -EALREADY) {
		LOG_ERR("slow adv start failed: %d", err);
	}
}

/* BLE inactivity timeout handler - disconnect after 5 minutes idle */
static void inactivity_timeout_handler(struct k_work *work)
{
    struct bt_conn *conn = active_conn_ref();
    if (conn) {
        bt_conn_disconnect(conn,
                   BT_HCI_ERR_REMOTE_USER_TERM_CONN);
        bt_conn_unref(conn);
    }
}

/* Advertising (re)start: after a disconnect, and every ADV_ENSURE_PERIOD
 * while disconnected (see above). */
static void adv_work_handler(struct k_work *work)
{
	int err;
	const struct bt_le_adv_param *param = ble_is_bonded()
		? &adv_param_slow : &adv_param_fast;

	ARG_UNUSED(work);

	if (ble_ctx.conn) {
		return;
	}

	err = bt_le_adv_start(param, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
	k_work_reschedule(&adv_work, ADV_ENSURE_PERIOD);
	if (err == -EALREADY) {
		/* On, as it should be. The fast-to-slow switch keeps its own
		 * timer: pushed back here, an unbonded device would never
		 * leave the fast interval. */
		return;
	}
	if (err) {
		LOG_ERR("adv restart failed: %d", err);
		return;
	}

	/* Started now, after a disconnect or a connection attempt that was
	 * never established: the fast-to-slow timer starts with it. */
	k_work_reschedule(&adv_timeout_work, K_MSEC(ADV_FAST_TIMEOUT_MS));
	is_fast_adv = true;
}

/* Bond count callback for checking existing bonds */
static void count_bond_cb(const struct bt_bond_info *info, void *user_data)
{
    int *count = (int *)user_data;
    (*count)++;
}

/* Connection callbacks */
static void connected(struct bt_conn *conn, uint8_t err)
{
    char addr[BT_ADDR_LE_STR_LEN];

    if (err) {
        LOG_WRN("Connection failed: err=%u", err);
        return;
    }

    bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
    k_spinlock_key_t key = k_spin_lock(&conn_lock);
    ble_ctx.conn = bt_conn_ref(conn);
    k_spin_unlock(&conn_lock, key);
    mtu_exchanged = false;

    /* Update transport layer with new connection */
    /* Check if CCC was already written (it might have been written before connection callback) */
    if (ble_ctx.notify_enabled) {
        /* CCC already enabled - set transport as ready */
        transport_ble_update_connection(conn, true);
    } else {
        /* CCC not yet written - set transport but not ready */
        transport_ble_update_connection(conn, false);
        LOG_DBG("BLE transport: waiting for CCC");
    }

    /* Check whether this is a known bonded device or a new one */
    int bond_count = 0;
    bt_foreach_bond(BT_ID_DEFAULT, count_bond_cb, &bond_count);
    prev_bond_count = bond_count;

    if (bond_count > 0) {
        LOG_INF("conn: %s (bonded)", addr);
        /* Already bonded: notify display immediately (no pairing_complete
         * callback will fire for re-encryption of an existing bond). */
        display_post_event(UI_EVENT_BONDED);
    } else {
        LOG_INF("conn: %s (new)", addr);
    }

    ble_notify_event("ble", "connected");

    /* Immediately require encryption. If no bond exists, this triggers
     * SMP pairing. If a bond exists, it triggers re-encryption with
     * the stored LTK. Devices that refuse will be disconnected in
     * security_changed().
     * Use work queue to avoid blocking in the connection callback.
     */
    k_work_schedule(&security_request_work, K_NO_WAIT);

    /* Delay MTU exchange until after security is established */
    k_work_schedule(&mtu_work, K_MSEC(1000));

    /* Start BLE inactivity timeout */
    k_work_reschedule(&inactivity_work,
		      K_MSEC(BLE_INACTIVITY_TIMEOUT_MS));
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
    k_spinlock_key_t key = k_spin_lock(&conn_lock);
    bool active = ble_ctx.conn == conn;
    if (active) {
        ble_ctx.conn = NULL;
    }
    k_spin_unlock(&conn_lock, key);
    if (active) {
        char addr[BT_ADDR_LE_STR_LEN];

        bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
        bt_conn_unref(conn);
        conn_interval_units = 0;
        k_sem_give(&param_updated_sem);
        k_work_cancel_delayable(&security_request_work);
        k_work_cancel_delayable(&mtu_work);
        ble_ctx.notify_enabled = false;
        ble_ctx.file_data_notify_enabled = false;
        ble_ctx.audio_vis_notify_enabled = false;
        rtc_params_active = false;

        /* Cancel security timeout */
        k_work_cancel_delayable(&security_timeout_work);
        k_work_cancel_delayable(&inactivity_work);
        k_work_cancel_delayable(&adv_timeout_work);

        LOG_INF("disc: %s r=0x%02x", addr, reason);

        /* Clear transport layer */
        transport_ble_update_connection(NULL, false);

        /* Notify display that BLE disconnected */
        display_post_event(UI_EVENT_BLE_DISCONNECTED);

        /* Cancel OTA if in progress */
        clip_event_ota_cancel();

        ble_notify_event("ble", "disconnected");

        /* Tear down any RTC session — BLE is the RTC lifeline */
        rtc_stream_ble_disconnected();

        /* Restart advertising via work queue */
        k_work_reschedule(&adv_work, K_NO_WAIT);
    }
}

/* Disconnect any connection that did not reach encryption level 2 */
static void security_changed(struct bt_conn *conn, bt_security_t level,
                             enum bt_security_err err)
{
    char addr[BT_ADDR_LE_STR_LEN];

    bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));

    /* Cancel security timeout */
    k_work_cancel_delayable(&security_timeout_work);

    LOG_INF("sec: %s lv=%d err=%d", addr, level, err);

    if (err == BT_SECURITY_ERR_PIN_OR_KEY_MISSING) {
        /* Remote has a stale bond key that we no longer have locally.
         * Do NOT call bt_unpair() here - local bond is already absent,
         * calling it would erase any *other* valid local bonds.
         * Just disconnect; the phone will re-pair on the next connection.
         */
        LOG_WRN("stale bond: %s", addr);
        bt_conn_disconnect(conn, BT_HCI_ERR_PIN_OR_KEY_MISSING);
        return;
    }

    if (err == BT_SECURITY_ERR_AUTH_REQUIREMENT) {
        /* Re-encryption failed. This typically happens when:
         * - The phone deleted the bond but we still have it locally
         * - We try to re-encrypt using the old key, but the phone rejects it
         * Solution: Delete our stale bond and allow re-pairing
         */
        LOG_WRN("re-enc fail: %s", addr);
        int unpair_err = bt_unpair(BT_ID_DEFAULT, bt_conn_get_dst(conn));
        if (unpair_err) {
            LOG_WRN("bt_unpair failed: %d", unpair_err);
        }
        bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL);
        return;
    }

    if (err) {
        LOG_WRN("sec fail: %s lv=%d err=%d",
                addr, level, err);
        bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL);
        return;
    }

    if (level < BT_SECURITY_L2) {
        LOG_WRN("sec low: %s lv=%d",
                addr, level);
        bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL);
        return;
    }

    LOG_INF("sec ok: %s lv=%d", addr, level);
}

/* Auto-confirm Just Works pairing */
static void pairing_confirm(struct bt_conn *conn)
{
	char addr[BT_ADDR_LE_STR_LEN];
	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));

	LOG_INF("Pairing confirm: %s", addr);
	bt_conn_auth_pairing_confirm(conn);
}

static struct bt_conn_auth_cb auth_callbacks = {
    .pairing_confirm = pairing_confirm,
};

/* Pairing info callbacks */
static void pairing_complete(struct bt_conn *conn, bool bonded)
{
    char addr[BT_ADDR_LE_STR_LEN];

    bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
    LOG_INF("paired: %s b=%d", addr, bonded);

    if (bonded) {
        LOG_INF("saving bond keys");
        int err = settings_save();
        if (err) {
            LOG_WRN("settings_save after pairing failed: %d", err);
        } else {
            LOG_INF("keys saved");
        }

        /* Check if this is a new device (bond count increased) */
        int new_bond_count = 0;
        bt_foreach_bond(BT_ID_DEFAULT, count_bond_cb, &new_bond_count);
        if (new_bond_count != prev_bond_count) {
            config_generate_wifi_password();
        }

        display_post_event(UI_EVENT_BONDED);
    }
}

static void pairing_failed(struct bt_conn *conn, enum bt_security_err reason)
{
    char addr[BT_ADDR_LE_STR_LEN];

    bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
    LOG_WRN("pair fail: %s r=%d", addr, reason);
    bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL);
}

static struct bt_conn_auth_info_cb auth_info_callbacks = {
    .pairing_complete = pairing_complete,
    .pairing_failed = pairing_failed,
};

static struct bt_conn_cb conn_callbacks = {
    .connected = connected,
    .disconnected = disconnected,
    .le_param_updated = le_param_updated,
    .le_param_req = le_param_req,
    .security_changed = security_changed,
};

/* Write callback for command receive */
static ssize_t cmd_recv_write(struct bt_conn *conn,
                              const struct bt_gatt_attr *attr,
                              const void *buf, uint16_t len,
                              uint16_t offset, uint8_t flags)
{
    ARG_UNUSED(conn);
    ARG_UNUSED(attr);
    ARG_UNUSED(flags);

    /* Ignore offset for now */
    if (offset != 0) {
        LOG_DBG("Unexpected offset: %u", offset);
    }

    /* Validate length */
    if (len == 0 || len >= 256) {
        LOG_DBG("Invalid command length: %u", len);
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_PDU);
    }

    /* Submit to AT server queue */
    int ret = at_server_submit_cmd(buf, len, TRANSPORT_TYPE_BLE);
    if (ret != 0) {
        LOG_WRN("AT server submit failed: %d", ret);
        return BT_GATT_ERR(BT_ATT_ERR_INSUFFICIENT_RESOURCES);
    }

    /* Refresh BLE inactivity timeout on activity */
    ble_activity_refresh();

    return len;
}

/* Public API implementation */
int ble_init(void)
{
    int err;

    /* Generate device name */
    generate_device_name();

    /* Set GAP device name (shown after connection) */
    err = bt_set_name(ble_ctx.device_name);
    if (err) {
        LOG_ERR("bt_set_device_name failed: %d", err);
        return err;
    }

    /* Build advertising data dynamically */
    adv_flags = BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR;
    ad[0].type = BT_DATA_FLAGS;
    ad[0].data_len = sizeof(adv_flags);
    ad[0].data = &adv_flags;

    ad[1].type = BT_DATA_NAME_COMPLETE;
    ad[1].data_len = strlen(ble_ctx.device_name);
    ad[1].data = (uint8_t *)ble_ctx.device_name;

    /* Build scan response data with service UUID */
    bt_uuid_to_str(&svc_uuid.uuid, (char *)svc_uuid_bytes, sizeof(svc_uuid_bytes));
    sd[0].type = BT_DATA_UUID128_ALL;
    sd[0].data_len = sizeof(svc_uuid_bytes);
    sd[0].data = svc_uuid_bytes;

    /* Initialize work queues */
    k_work_init_delayable(&security_timeout_work, security_timeout_handler);
    k_work_init_delayable(&security_request_work, security_request_handler);
    k_work_init_delayable(&mtu_work, mtu_work_handler);
    k_work_init_delayable(&adv_timeout_work, adv_timeout_handler);
    k_work_init_delayable(&inactivity_work, inactivity_timeout_handler);

    /* Register connection callbacks */
    bt_conn_cb_register(&conn_callbacks);

    /* Register pairing/authentication callbacks */
    bt_conn_auth_cb_register(&auth_callbacks);
    bt_conn_auth_info_cb_register(&auth_info_callbacks);

    /* Enable Bluetooth */
    err = bt_enable(NULL);
    if (err) {
        LOG_ERR("bt_enable: %d", err);
        return err;
    }

    /* Do not advertise as unpaired after a reported bond load failure. */
    err = config_load_subtree("bt");
    if (err) {
        return err;
    }

    /* If not bonded, switch display to pairing guide */
    if (!ble_is_bonded()) {
        display_post_event(UI_EVENT_PAIRING_SHOW);
    }

    /* Start advertising - always fast initially */
    err = bt_le_adv_start(&adv_param_fast, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
    if (err) {
        if (err != -EALREADY) {
            LOG_ERR("adv start failed: %d", err);
        }
    }
    /* And keep it on while no peer is connected (ADV_ENSURE_PERIOD). */
    k_work_reschedule(&adv_work, ADV_ENSURE_PERIOD);

    /* Schedule switch to slow advertising (stays fast if unbonded) */
    k_work_schedule(&adv_timeout_work, K_MSEC(ADV_FAST_TIMEOUT_MS));
    is_fast_adv = true;


    return 0;
}

int ble_register_cmd_callback(ble_cmd_callback_t callback)
{
    if (callback) {
        cmd_callback = callback;
        return 0;
    }
    return -EINVAL;
}

/* Replies and events that are waiting for an ATT buffer. bt_gatt_notify()
 * blocks until a buffer is free, and the transfer thread outranks the AT
 * server thread, so it used to take every buffer as it freed: a command sent
 * during a BLE download was answered only when the download ended.
 * ble_send_file_data() steps aside while this is non-zero. */
static atomic_t g_replies_waiting;

static int ble_send_on_conn(struct bt_conn *conn, const uint8_t *data, uint16_t len)
{
    int err;
    uint16_t max_len;
    size_t offset = 0;
    int chunk_count = 0;

    if (!ble_ctx.notify_enabled) {
        return -ENOTCONN;
    }

    /* Refresh inactivity timeout on outgoing data */
    ble_activity_refresh();

    /* MTU - 3 bytes ATT header = max notify payload */
    max_len = bt_gatt_get_mtu(conn);
    if (max_len <= 3) {
        return -ENOTCONN;
    }
    max_len -= 3;

    /* Split into chunks if needed */
    atomic_inc(&g_replies_waiting);
    while (offset < len)
    {
        size_t chunk_len = len - offset;
        if (chunk_len > max_len) {
            chunk_len = max_len;
        }

        /* Response Send characteristic value is at attrs[4] */
        err = bt_gatt_notify(conn, &clip_svc.attrs[4],
                             data + offset, chunk_len);
        if (err) {
            atomic_dec(&g_replies_waiting);
            LOG_ERR("notify fail chunk %d off %u: %d",
                    chunk_count, (uint32_t)offset, err);
            return err;
        }

        chunk_count++;
        offset += chunk_len;

        /* Small delay between chunks to allow controller to process */
        if (offset < len) {
            k_yield();
        }
    }

    atomic_dec(&g_replies_waiting);
    LOG_DBG("Sent %d chunks, total %u bytes", chunk_count, (uint32_t)len);

    return 0;
}

int ble_send(const uint8_t *data, uint16_t len)
{
    struct bt_conn *conn = active_conn_ref();
    if (!conn) {
        return -ENOTCONN;
    }
    int err = ble_send_on_conn(conn, data, len);
    bt_conn_unref(conn);
    return err;
}

int ble_notify_state_change(const char *state, const char *session_id, int duration)
{
    char buf[128];
    int len;

    if (!ble_ctx.conn || !ble_ctx.notify_enabled) {
        return -ENOTCONN;
    }

    if (duration >= 0) {
        len = snprintf(buf, sizeof(buf),
                       "{\"event\":\"state\",\"state\":\"%s\","
                       "\"session\":\"%s\",\"duration\":%d}",
                       state, session_id, duration);
    } else {
        len = snprintf(buf, sizeof(buf),
                       "{\"event\":\"state\",\"state\":\"%s\","
                       "\"session\":\"%s\"}",
                       state, session_id);
    }

    return ble_send(buf, len);
}

int ble_notify_mark(const char *session_id, int mark_count)
{
    char buf[96];
    int len;

    if (!ble_ctx.conn || !ble_ctx.notify_enabled) {
        return -ENOTCONN;
    }

    len = snprintf(buf, sizeof(buf),
                   "{\"event\":\"mark\",\"session\":\"%s\","
                   "\"mark_count\":%d}",
                   session_id, mark_count);

    return ble_send(buf, len);
}

int ble_notify_event(const char *name, const char *status)
{
    char buf[96];
    int len;

    if (!ble_ctx.conn || !ble_ctx.notify_enabled) {
        return -ENOTCONN;
    }

    len = snprintf(buf, sizeof(buf),
                   "{\"event\":\"%s\",\"status\":\"%s\"}",
                   name, status);

    LOG_INF("Event: %s=%s", name, status);
    return ble_send(buf, len);
}

static int ble_send_file_data_on_conn(struct bt_conn *conn, const uint8_t *data, uint16_t len)
{
    int err;
    int retry_count = 0;
    const int max_retries = 3;
    static uint32_t total_sent = 0;
    static int64_t last_log_time = 0;

    if (!ble_ctx.file_data_notify_enabled) {
        LOG_ERR("BLE file: notify off");
        return -ENOTCONN;
    }

    /* Refresh inactivity timeout on outgoing file data */
    ble_activity_refresh();

    /* Let a waiting reply take the next buffer that frees (see
     * g_replies_waiting above). Sleeping, not yielding: this thread has the
     * higher priority. Bounded, so a count that never drops cannot stall the
     * download for good. */
    for (int i = 0; atomic_get(&g_replies_waiting) > 0 && i < 1000; i++) {
        k_sleep(K_MSEC(1));
    }

    /* Log progress every 100KB */
    total_sent += len;
    int64_t now = k_uptime_get();
    if (now - last_log_time >= 1000) {  /* Every 1 second */
        last_log_time = now;
    }

    /* Send as a single notification — protocol frames must not be split */
    retry_count = 0;
    do
    {
        if (!transfer_link_ready() || !ble_ctx.file_data_notify_enabled) {
            return -ENOTCONN;
        }
        /* File Data characteristic value is at attrs[7] */
        err = bt_gatt_notify(conn, &clip_svc.attrs[7],
                             data, len);

        if (err == 0) {
            /* Yield to let higher-priority audio thread run */
            k_yield();
            break; /* Success */
        }

        /* Retry on temporary errors */
        if (err == -ENOMEM || err == -EAGAIN || err == -EBUSY) {
            retry_count++;
            if (retry_count < max_retries) {
                LOG_WRN("file notify fail (len=%u err=%d) retry %d/%d",
                        len, err, retry_count, max_retries);
                continue;
            }
        }

        /* Fatal error or retries exhausted */
        LOG_ERR("File notify failed: %d (retries: %d)", err, retry_count);
        return err;

    } while (retry_count < max_retries);

    return 0;
}

int ble_send_file_data(const uint8_t *data, uint16_t len)
{
    struct bt_conn *conn = active_conn_ref();
    if (!conn) {
        return -ENOTCONN;
    }
    int err = ble_send_file_data_on_conn(conn, data, len);
    bt_conn_unref(conn);
    return err;
}

static int ble_send_stream_data_on_conn(struct bt_conn *conn, const uint8_t *data, uint16_t len)
{
    if (!ble_ctx.file_data_notify_enabled) {
        return -ENOTCONN;
    }

    /* Refresh inactivity timeout on outgoing stream data */
    ble_activity_refresh();

    /* Single notification, no retry: RTC drops frames on TX backpressure
     * instead of blocking the realtime pipeline. File Data characteristic
     * value is at attrs[7]. */
    return bt_gatt_notify(conn, &clip_svc.attrs[7], data, len);
}

int ble_send_stream_data(const uint8_t *data, uint16_t len)
{
    struct bt_conn *conn = active_conn_ref();
    if (!conn) {
        return -ENOTCONN;
    }
    int err = ble_send_stream_data_on_conn(conn, data, len);
    bt_conn_unref(conn);
    return err;
}

bool ble_is_connected(void)
{
    return ble_ctx.conn != NULL;
}

bool ble_is_notify_enabled(void)
{
    return ble_ctx.notify_enabled;
}

bool ble_is_file_data_notify_enabled(void)
{
    return ble_ctx.file_data_notify_enabled;
}

bool ble_is_bonded(void)
{
    int bond_count = 0;
    bt_foreach_bond(BT_ID_DEFAULT, count_bond_cb, &bond_count);
    return bond_count > 0;
}

bool ble_is_audio_vis_subscribed(void)
{
    return ble_ctx.audio_vis_notify_enabled;
}

static void get_bond_addr_cb(const struct bt_bond_info *info, void *user_data)
{
    char *buf = (char *)user_data;
    if (buf[0] == '\0') {
        bt_addr_le_to_str(&info->addr, buf, 18);
    }
}

int ble_get_bond_addr(char *addr_buf, size_t len)
{
    if (len < 18) {
        return -EINVAL;
    }
    addr_buf[0] = '\0';
    bt_foreach_bond(BT_ID_DEFAULT, get_bond_addr_cb, addr_buf);
    return addr_buf[0] ? 0 : -ENOENT;
}

int ble_get_mac_str(char *buf, size_t len)
{
    if (buf == NULL || len < 18) {
        return -EINVAL;
    }

    /* Own identity (public) address — the MAC the phone sees. */
    bt_addr_le_t addrs[1];
    size_t count = ARRAY_SIZE(addrs);
    bt_id_get(addrs, &count);
    if (count == 0) {
        return -ENODATA;
    }

    bt_addr_le_to_str(&addrs[0], buf, len);   /* "xx:..:xx (public)" */
    char *sp = strchr(buf, ' ');
    if (sp) {
        *sp = '\0';                           /* keep just the MAC */
    }
    return 0;
}

int ble_clear_bonds(void)
{
    return bt_unpair(BT_ID_DEFAULT, NULL);
}

struct bt_conn *ble_get_connection(void)
{
    return ble_ctx.conn;
}

uint16_t ble_get_mtu(struct bt_conn *conn)
{
    struct bt_conn *active = active_conn_ref();
    if (!active) {
        return 23;
    }
    uint16_t mtu = conn == active ? bt_gatt_get_mtu(active) : 23;
    bt_conn_unref(active);
    return mtu;
}

const char *ble_get_device_name(void)
{
    return ble_ctx.device_name;
}

char *ble_get_response_buffer(void)
{
    return response_buffer;
}

size_t ble_get_response_buffer_size(void)
{
    return sizeof(response_buffer);
}

int ble_send_response_buffer(size_t len)
{
    if (len == 0 || len > sizeof(response_buffer)) {
        return -EINVAL;
    }

    /* Null-terminate for safety */
    response_buffer[len] = '\0';

    return ble_send((uint8_t *)response_buffer, len);
}

static int ble_send_audio_vis_on_conn(struct bt_conn *conn, const uint8_t *data, uint16_t len)
{
    int err;
    uint16_t max_len;

    if (!ble_ctx.audio_vis_notify_enabled) {
        return -ENOTCONN;
    }

    /* Refresh inactivity timeout on outgoing audio vis data */
    ble_activity_refresh();

    /* MTU - 3 bytes ATT header = max notify payload */
    max_len = bt_gatt_get_mtu(conn);
    if (max_len <= 3) {
        return -ENOTCONN;
    }
    max_len -= 3;

    if (len > max_len) {
        len = max_len;
    }

    /* Audio Visualization characteristic value is at attrs[10] */
    err = bt_gatt_notify(conn, &clip_svc.attrs[10], data, len);
    if (err) {
        return err;
    }

    return 0;
}

int ble_send_audio_vis(const uint8_t *data, uint16_t len)
{
    struct bt_conn *conn = active_conn_ref();
    if (!conn) {
        return -ENOTCONN;
    }
    int err = ble_send_audio_vis_on_conn(conn, data, len);
    bt_conn_unref(conn);
    return err;
}

void ble_adv_restart_fast(void)
{
    if (ble_is_connected()) {
	return;
    }

    /* If already fast advertising, just extend the timeout */
    if (is_fast_adv) {
	k_work_reschedule(&adv_timeout_work, K_MSEC(ADV_FAST_TIMEOUT_MS));
	LOG_INF("fast adv (extend)");
	return;
    }

    bt_le_adv_stop();
    int err = bt_le_adv_start(&adv_param_fast, ad, ARRAY_SIZE(ad),
				      sd, ARRAY_SIZE(sd));
    if (err && err != -EALREADY) {
	LOG_ERR("fast adv restart failed: %d", err);
    } else {
	LOG_INF("fast adv (button)");
	is_fast_adv = true;
    }

    /* Re-schedule switch to slow advertising */
    k_work_reschedule(&adv_timeout_work, K_MSEC(ADV_FAST_TIMEOUT_MS));
}

void ble_activity_refresh(void)
{
    if (ble_ctx.conn) {
	k_work_reschedule(&inactivity_work,
			  K_MSEC(BLE_INACTIVITY_TIMEOUT_MS));
    }
}
