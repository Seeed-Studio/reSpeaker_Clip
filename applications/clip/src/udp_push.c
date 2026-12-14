/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Sync server — phone-less LAN sync.
 *
 * The device never uploads by itself. When WiFi comes up it announces
 * itself to the configured server (AT+UDP) with the same event the phone
 * gets over BLE, plus its id and how many recordings are on the card; the
 * server then pulls with the regular UDP protocol and the Python SDK
 * (WiFiSync) — CRC32, ACK and retransmission stay exactly as they are.
 *
 * Unattended mode (AT+UDP=auto,1) additionally brings the STA link up by
 * itself after a recording stops, at boot, and after the router dropped the
 * device. Recording and WiFi are mutually exclusive, so such a session is a
 * short window: it closes CLIP_STA_WINDOW_S after the last transfer. */

#include <stdio.h>
#include <string.h>

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_ip.h>

#include "clip.h"
#include "clip_event.h"
#include "config.h"
#include "display.h"
#include "rtc_stream.h"
#include "storage.h"
#include "transfer.h"
#include "transport_udp.h"
#include "udp_push.h"
#include "wifi.h"

LOG_MODULE_REGISTER(udp_push, LOG_LEVEL_WRN);

#define ANNOUNCE_COPIES      3     /* datagrams are unreliable; stagger them */
#define ANNOUNCE_GAP_MS      300
#define RETRY_BASE_S         15
#define RETRY_MAX_S          300
#define RETRY_MAX_ATTEMPTS   8
#define PREEMPT_TIMEOUT_MS   15000
#define PREEMPT_POLL_MS      100

static struct sockaddr_in server_addr;
static bool server_valid;
static volatile bool window_expected; /* the next/running STA session is an upload window */
static atomic_t preempt_active = ATOMIC_INIT(0);
static bool preempt_off_sent;
static int64_t preempt_deadline_ms;
static uint8_t retry_attempts;
static uint8_t announce_left;
static char announce_json[320];

static struct k_work_delayable announce_work;
static struct k_work_delayable kick_work;
static struct k_work_delayable retry_work;
static struct k_work_delayable window_work;
static struct k_work_delayable preempt_work;

void udp_push_refresh(void)
{
	const char *host = config_get_udp_host();
	struct in_addr addr;

	server_valid = false;
	memset(&server_addr, 0, sizeof(server_addr));
	if (host[0] == '\0' || net_addr_pton(AF_INET, host, &addr) != 0) {
		return;
	}
	server_addr.sin_family = AF_INET;
	server_addr.sin_addr = addr;
	server_addr.sin_port = htons(config_get_udp_port());
	server_valid = true;
}

bool udp_push_server_configured(void)
{
	return server_valid;
}

bool udp_push_source_ok(const struct sockaddr *addr)
{
	static uint16_t dropped;

	if (!server_valid || addr == NULL || addr->sa_family != AF_INET) {
		return true;
	}
	const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;

	if (sin->sin_addr.s_addr == server_addr.sin_addr.s_addr) {
		return true;
	}
	if (++dropped % 20 == 1) {
		LOG_DBG("UDP datagram from a host other than the sync server dropped");
	}
	return false;
}

void udp_push_device_id(char *out, size_t len)
{
	uint8_t id[8];
	ssize_t n = hwinfo_get_device_id(id, sizeof(id));
	size_t pos = 0;

	if (n <= 0) {
		strncpy(out, "unknown", len - 1);
		out[len - 1] = '\0';
		return;
	}
	for (ssize_t i = 0; i < n && pos + 2 < len; i++) {
		pos += snprintk(out + pos, len - pos, "%02x", id[i]);
	}
	out[pos] = '\0';
}

static bool auto_wanted(void)
{
	return server_valid && config_get_wifi_auto() &&
	       config_get_wifi_sta_ssid()[0] != '\0';
}

static void build_announce(bool up)
{
	char dev[17];
	int sessions = storage_count_sessions();
	const struct clip_context *c = clip_get_context();
	const char *sn = config_get_sn();

	if (sessions < 0) {
		sessions = -1;   /* card not mounted: let the server list for itself */
	}
	udp_push_device_id(dev, sizeof(dev));
	snprintk(announce_json, sizeof(announce_json),
		 "{\"event\":\"wifi\",\"status\":\"%s\",\"dev\":\"%s\",\"sn\":\"%s\","
		 "\"fw\":\"%s\",\"mode\":\"%s\",\"ip\":\"%s\",\"port\":%d,"
		 "\"sessions\":%d,\"bat\":%u}",
		 up ? "on" : "off", dev, sn ? sn : "", CLIP_VERSION,
		 wifi_is_sta_mode() ? "sta" : "ap", wifi_get_ip_address(),
		 WIFI_AP_UDP_PORT, sessions,
		 (unsigned)c->status.battery_percent);
}

static void announce_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!server_valid || announce_left == 0) {
		return;
	}
	/* Always to the server's listen port. Announcing at the peer the
	 * transport learned from the server's last pull reaches nobody: that
	 * is the socket's ephemeral source port, which the server closes
	 * after the pull (seen on the bench: the "device online" of the
	 * second window went to a dead port and the server never pulled).
	 * The transport itself is left alone on purpose. It used to be
	 * re-pointed at the server here, so the answer to a request that
	 * arrived between two copies went to the listen port instead of the
	 * socket that asked: the server's first AT+LIST (it answers an
	 * announcement within milliseconds, a list takes >1 s) was lost, and
	 * the legacy server fell back to the default page of 10 sessions. */
	(void)transport_udp_send_event_to((struct sockaddr *)&server_addr,
					   sizeof(server_addr), announce_json);
	announce_left--;
	if (announce_left > 0) {
		k_work_reschedule(&announce_work, K_MSEC(ANNOUNCE_GAP_MS));
	}
}

void udp_push_announce(bool up)
{
	if (!up) {
		/* Any teardown (window expiry, manual off, router drop, preempt)
		 * ends the upload window so a later manual WiFi session is not
		 * mistaken for an auto window. */
		window_expected = false;
		k_work_cancel_delayable(&window_work);
	}
	if (!server_valid) {
		return;
	}
	build_announce(up);
	if (!up) {
		/* Best effort, before the socket goes away — to the listen port
		 * (see announce_work_fn). */
		transport_udp_send_event_to((struct sockaddr *)&server_addr,
					    sizeof(server_addr), announce_json);
		return;
	}
	/* The link is up again: restart the reconnect back-off. */
	retry_attempts = 0;
	k_work_cancel_delayable(&announce_work);
	announce_left = ANNOUNCE_COPIES;
	k_work_reschedule(&announce_work, K_MSEC(50));
}

/* Bring the STA link up if an upload window is due. Runs on the system
 * workqueue: never call wifi_on() here (it blocks for seconds), post the
 * event and let the dispatcher/worker do it. */
static void start_window(void)
{
	if (!auto_wanted() || atomic_get(&preempt_active) != 0 ||
	    wifi_ap_is_running() || wifi_on_pending() ||
	    clip_event_get_state() != CLIP_STATE_IDLE ||
	    !storage_has_unsynced_sessions()) {
		return;
	}
	wifi_set_mode_sta(true);
	window_expected = true;
	(void)clip_post_event(CLIP_EVENT_WIFI_ON);
}

static void kick_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	start_window();
}

static void retry_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	if (retry_attempts++ >= RETRY_MAX_ATTEMPTS) {
		LOG_WRN("auto sync: giving up after %u retries", retry_attempts);
		return;
	}
	start_window();
}

void udp_push_auto_kick(void)
{
	if (!auto_wanted()) {
		return;
	}
	/* Let the recording's file close / the boot settle first. */
	k_work_reschedule(&kick_work, K_SECONDS(2));
}

void udp_push_link_lost(void)
{
	uint32_t delay;

	if (!auto_wanted()) {
		return;
	}
	delay = RETRY_BASE_S << MIN(retry_attempts, 5);
	delay = MIN(delay, RETRY_MAX_S);
	k_work_reschedule(&retry_work, K_SECONDS(delay));
}

static void window_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!window_expected || !wifi_ap_is_running()) {
		return;
	}
	if (transfer_is_active() || rtc_stream_session_active()) {
		/* A pull or RTC stream is in progress: keep the link up. */
		k_work_reschedule(&window_work, K_SECONDS(30));
		return;
	}
	LOG_DBG("auto sync: window over, leaving the router");
	window_expected = false;
	(void)clip_post_event(CLIP_EVENT_WIFI_OFF);
}

void udp_push_window_start(void)
{
	if (!window_expected || !wifi_is_sta_mode()) {
		return;
	}
	k_work_reschedule(&window_work, K_SECONDS(CONFIG_CLIP_STA_WINDOW_S));
}

bool udp_push_window_active(void)
{
	return window_expected;
}

/* Non-blocking polling state machine on the system workqueue: never block the
 * workqueue waiting on wifi_wait_ops_done() because DHCP / net_mgmt callbacks
 * share this queue. Tears down the unattended STA window and starts recording
 * once the WiFi worker is idle and its heap is back. */
static void preempt_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!atomic_get(&preempt_active)) {
		return;
	}
	if (k_uptime_get() > preempt_deadline_ms) {
		LOG_WRN("auto sync: preempt timed out");
		atomic_set(&preempt_active, 0);
		display_post_error("Cannot Record", "WiFi Is On");
		return;
	}
	if (transfer_is_active()) {
		transfer_cancel();
		k_work_reschedule(&preempt_work, K_MSEC(PREEMPT_POLL_MS));
		return;
	}
	if (wifi_on_pending()) {
		k_work_reschedule(&preempt_work, K_MSEC(PREEMPT_POLL_MS));
		return;
	}
	if (clip_event_get_state() == CLIP_STATE_WIFI_SYNC && !preempt_off_sent) {
		preempt_off_sent = true;
		(void)clip_post_event(CLIP_EVENT_WIFI_OFF);
		k_work_reschedule(&preempt_work, K_MSEC(PREEMPT_POLL_MS));
		return;
	}
	if (wifi_ap_is_running() || wifi_ops_busy() ||
	    clip_event_get_state() == CLIP_STATE_WIFI_SYNC) {
		k_work_reschedule(&preempt_work, K_MSEC(PREEMPT_POLL_MS));
		return;
	}

	atomic_set(&preempt_active, 0);
	if (clip_event_get_state() == CLIP_STATE_IDLE) {
		(void)clip_post_event(CLIP_EVENT_START);
	}
}

void udp_push_preempt_for_recording(void)
{
	window_expected = false;
	k_work_cancel_delayable(&kick_work);
	k_work_cancel_delayable(&retry_work);
	k_work_cancel_delayable(&window_work);
	k_work_cancel_delayable(&announce_work);

	if (!atomic_cas(&preempt_active, 0, 1)) {
		return;
	}
	preempt_off_sent = false;
	preempt_deadline_ms = k_uptime_get() + PREEMPT_TIMEOUT_MS;
	if (transfer_is_active()) {
		transfer_cancel();
	}
	k_work_reschedule(&preempt_work, K_NO_WAIT);
}

int udp_push_init(void)
{
	k_work_init_delayable(&announce_work, announce_work_fn);
	k_work_init_delayable(&kick_work, kick_work_fn);
	k_work_init_delayable(&retry_work, retry_work_fn);
	k_work_init_delayable(&window_work, window_work_fn);
	k_work_init_delayable(&preempt_work, preempt_work_fn);
	udp_push_refresh();
	return 0;
}
