/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Custom BLE GATT Peripheral Demo for reSpeaker Clip:
 *   Advertises as "ClipDemo_XXXX" (no pairing required for quick prototyping).
 *   Custom 128-bit GATT service (53454544-434C-4950-0001-000000000000):
 *     - ...0001 (Read)   : JSON status {"up":<sec>,"mv":<batt_mv>,"btn":<cnt>}
 *     - ...0002 (Write)  : UTF-8 command: "buzz", "text:<msg>", or "clear"
 *     - ...0003 (Notify) : button events ("click", "double", "long")
 *   OLED shows device name, connection state, and latest message.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <stdio.h>
#include <string.h>

#include <clip_board.h>
#include <clip_oled.h>

LOG_MODULE_REGISTER(ble_peripheral, LOG_LEVEL_INF);

/* Custom demo service & characteristics: "SEED-CLIP-0001-...". The last
 * field must be a 64-bit literal: the encoder shifts it by 32, and a hex
 * value small enough to fit an int would be shifted past its width. */
#define BT_UUID_DEMO_SVC_VAL \
	BT_UUID_128_ENCODE(0x53454544, 0x434C, 0x4950, 0x0001, 0x000000000000ULL)
#define BT_UUID_DEMO_STATUS_VAL \
	BT_UUID_128_ENCODE(0x53454544, 0x434C, 0x4950, 0x0001, 0x000000000001ULL)
#define BT_UUID_DEMO_CMD_VAL \
	BT_UUID_128_ENCODE(0x53454544, 0x434C, 0x4950, 0x0001, 0x000000000002ULL)
#define BT_UUID_DEMO_BTN_VAL \
	BT_UUID_128_ENCODE(0x53454544, 0x434C, 0x4950, 0x0001, 0x000000000003ULL)

static struct bt_uuid_128 uuid_demo_svc = BT_UUID_INIT_128(BT_UUID_DEMO_SVC_VAL);
static struct bt_uuid_128 uuid_demo_status = BT_UUID_INIT_128(BT_UUID_DEMO_STATUS_VAL);
static struct bt_uuid_128 uuid_demo_cmd = BT_UUID_INIT_128(BT_UUID_DEMO_CMD_VAL);
static struct bt_uuid_128 uuid_demo_btn = BT_UUID_INIT_128(BT_UUID_DEMO_BTN_VAL);

static const struct device *const charger_dev = DEVICE_DT_GET(DT_NODELABEL(npm1300_charger));
static struct clip_oled g_oled;
static char g_adv_name[20] = "ClipDemo";
static char g_msg[24] = "Waiting...";
static struct bt_conn *g_conn;
static atomic_t g_notify_on = ATOMIC_INIT(0);
static atomic_t g_btn_count = ATOMIC_INIT(0);
static atomic_t g_ui_dirty = ATOMIC_INIT(1);
static atomic_t g_buzz_req = ATOMIC_INIT(0);

static void adv_restart_fn(struct k_work *work);

static K_WORK_DELAYABLE_DEFINE(adv_restart_work, adv_restart_fn);

static int read_battery_mv(void)
{
	struct sensor_value v = {0};

	if (!device_is_ready(charger_dev) || sensor_sample_fetch(charger_dev) != 0) {
		return 0;
	}
	if (sensor_channel_get(charger_dev, SENSOR_CHAN_GAUGE_VOLTAGE, &v) != 0) {
		return 0;
	}
	return v.val1 * 1000 + v.val2 / 1000;
}

static ssize_t read_status_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			      void *buf, uint16_t len, uint16_t offset)
{
	char json[80];
	int n = snprintf(json, sizeof(json),
			 "{\"up\":%u,\"mv\":%d,\"btn\":%d}",
			 (unsigned int)(k_uptime_get() / 1000),
			 read_battery_mv(),
			 (int)atomic_get(&g_btn_count));

	return bt_gatt_attr_read(conn, attr, buf, len, offset, json, (uint16_t)n);
}

static ssize_t write_cmd_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			    const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(offset);
	ARG_UNUSED(flags);

	char cmd[48];
	size_t n = MIN(len, sizeof(cmd) - 1);

	memcpy(cmd, buf, n);
	cmd[n] = '\0';
	while (n > 0 && (cmd[n - 1] == '\r' || cmd[n - 1] == '\n')) {
		cmd[--n] = '\0';
	}

	LOG_INF("BLE write: \"%s\"", cmd);
	if (strcmp(cmd, "buzz") == 0) {
		atomic_set(&g_buzz_req, 1);
		snprintf(g_msg, sizeof(g_msg), "Buzz!");
	} else if (strcmp(cmd, "clear") == 0) {
		snprintf(g_msg, sizeof(g_msg), "(cleared)");
	} else if (strncmp(cmd, "text:", 5) == 0) {
		snprintf(g_msg, sizeof(g_msg), "%.23s", cmd + 5);
	} else {
		snprintf(g_msg, sizeof(g_msg), "%.23s", cmd);
	}
	atomic_set(&g_ui_dirty, 1);
	return len;
}

static void btn_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	atomic_set(&g_notify_on, (value == BT_GATT_CCC_NOTIFY) ? 1 : 0);
	LOG_INF("Button notifications %s", value == BT_GATT_CCC_NOTIFY ? "enabled" : "disabled");
}

BT_GATT_SERVICE_DEFINE(demo_svc,
	BT_GATT_PRIMARY_SERVICE(&uuid_demo_svc),
	BT_GATT_CHARACTERISTIC(&uuid_demo_status.uuid, BT_GATT_CHRC_READ,
			       BT_GATT_PERM_READ, read_status_cb, NULL, NULL),
	BT_GATT_CHARACTERISTIC(&uuid_demo_cmd.uuid,
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP,
			       BT_GATT_PERM_WRITE, NULL, write_cmd_cb, NULL),
	BT_GATT_CHARACTERISTIC(&uuid_demo_btn.uuid, BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_NONE, NULL, NULL, NULL),
	BT_GATT_CCC(btn_ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);

static void start_advertising(void)
{
	struct bt_le_adv_param param = BT_LE_ADV_PARAM_INIT(
		BT_LE_ADV_OPT_CONN,
		BT_GAP_ADV_FAST_INT_MIN_2,
		BT_GAP_ADV_FAST_INT_MAX_2,
		NULL);
	struct bt_data ad[] = {
		BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
		BT_DATA(BT_DATA_NAME_COMPLETE, g_adv_name, strlen(g_adv_name)),
	};
	struct bt_data sd[] = {
		BT_DATA_BYTES(BT_DATA_UUID128_ALL, BT_UUID_DEMO_SVC_VAL),
	};

	int rc = bt_le_adv_start(&param, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));

	if (rc != 0 && rc != -EALREADY) {
		LOG_ERR("Adv start failed: %d", rc);
	} else {
		LOG_INF("Advertising as \"%s\"", g_adv_name);
	}
}

static void adv_restart_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	start_advertising();
}

static void on_connected(struct bt_conn *conn, uint8_t err)
{
	if (err) {
		LOG_WRN("Connect failed (0x%02x)", err);
		k_work_schedule(&adv_restart_work, K_MSEC(200));
		return;
	}
	g_conn = bt_conn_ref(conn);
	snprintf(g_msg, sizeof(g_msg), "Connected!");
	atomic_set(&g_buzz_req, 1);
	atomic_set(&g_ui_dirty, 1);
	LOG_INF("BLE client connected");
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(conn);
	if (g_conn) {
		bt_conn_unref(g_conn);
		g_conn = NULL;
	}
	atomic_set(&g_notify_on, 0);
	snprintf(g_msg, sizeof(g_msg), "Waiting...");
	atomic_set(&g_ui_dirty, 1);
	LOG_INF("BLE client disconnected (0x%02x)", reason);
	k_work_schedule(&adv_restart_work, K_MSEC(200));
}

BT_CONN_CB_DEFINE(conn_cbs) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
};

static void button_cb(const struct device *dev, enum button_action action)
{
	ARG_UNUSED(dev);
	const char *evt = NULL;

	if (action == BUTTON_SINGLE_CLICK) {
		evt = "click";
	} else if (action == BUTTON_DOUBLE_CLICK) {
		evt = "double";
	} else if (action == BUTTON_LONG_PRESS) {
		evt = "long";
	} else {
		return;
	}

	atomic_inc(&g_btn_count);
	LOG_INF("Button: %s (notify=%d)", evt, (int)atomic_get(&g_notify_on));
	if (g_conn && atomic_get(&g_notify_on)) {
		(void)bt_gatt_notify(g_conn, &demo_svc.attrs[6], evt, (uint16_t)strlen(evt));
	}
	snprintf(g_msg, sizeof(g_msg), "Btn: %s", evt);
	atomic_set(&g_ui_dirty, 1);
}

static void render_oled(void)
{
	clip_oled_clear(&g_oled);
	clip_oled_header(&g_oled, g_conn ? "BLE CONNECTED" : "BLE READY");
	clip_oled_row(&g_oled, 0, "%s", g_adv_name);
	clip_oled_row(&g_oled, 1, "%s", g_msg);
	clip_oled_row(&g_oled, 2, "Btn:%d %dmV",
		      (int)atomic_get(&g_btn_count), read_battery_mv());
	clip_oled_flush(&g_oled);
}

int main(void)
{
	const struct device *btn = DEVICE_DT_GET(DT_ALIAS(sw0));
	char chip_hex[10];

	clip_haptic_init();
	clip_chip_id_hex(chip_hex, sizeof(chip_hex));
	snprintf(g_adv_name, sizeof(g_adv_name), "ClipDemo_%s", chip_hex + 4);

	(void)clip_oled_init(&g_oled);
	if (device_is_ready(btn)) {
		(void)button_callback_register(btn, button_cb);
	}

	clip_console_wait_for_host(2500);
	LOG_INF("=== reSpeaker Clip: Custom BLE GATT Peripheral ===");

	int rc = bt_enable(NULL);

	if (rc != 0) {
		LOG_ERR("bt_enable failed: %d", rc);
		return rc;
	}
	(void)bt_set_name(g_adv_name);
	start_advertising();

	int tick = 0;

	while (1) {
		if (atomic_cas(&g_buzz_req, 1, 0)) {
			clip_haptic_pulse(60);
		}
		if (atomic_cas(&g_ui_dirty, 1, 0) || (tick % 30 == 0)) {
			render_oled();
		}
		tick++;
		k_msleep(100);
	}
}
