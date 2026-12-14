/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Wi-Fi Dual-Band Scanner & STA Client for reSpeaker Clip:
 *   - Uses the on-board nRF7002 (2.4 GHz + 5 GHz)
 *   - USB CDC shell commands:
 *       clip_wifi scan
 *       clip_wifi connect <ssid> [password]
 *       clip_wifi disconnect
 *       clip_wifi status
 *   - OLED shows live scan count, SSID, and DHCP IPv4 address
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/net/net_event.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/dhcpv4.h>
#include <zephyr/net/wifi_mgmt.h>
#include <zephyr/shell/shell.h>
#include <stdio.h>
#include <string.h>

#include <clip_board.h>
#include <clip_oled.h>

LOG_MODULE_REGISTER(wifi_sta_scanner, LOG_LEVEL_INF);

static struct clip_oled g_oled;
static struct net_mgmt_event_callback g_wifi_cb;
static struct net_mgmt_event_callback g_ipv4_cb;

static K_SEM_DEFINE(g_scan_sem, 0, 1);
static K_SEM_DEFINE(g_conn_sem, 0, 1);
static K_SEM_DEFINE(g_ip_sem, 0, 1);

static volatile bool g_connected;
static int g_scan_count;
static char g_ssid[WIFI_SSID_MAX_LEN + 1];
static char g_ip[NET_IPV4_ADDR_LEN] = "0.0.0.0";

static void oled_show(const char *hdr, const char *l0, const char *l1, const char *l2)
{
	if (!g_oled.dev) {
		return;
	}
	clip_oled_clear(&g_oled);
	clip_oled_header(&g_oled, hdr);
	clip_oled_row(&g_oled, 0, "%s", l0);
	clip_oled_row(&g_oled, 1, "%s", l1);
	clip_oled_row(&g_oled, 2, "%s", l2);
	clip_oled_flush(&g_oled);
}

static const char *sec_str(enum wifi_security_type s)
{
	switch (s) {
	case WIFI_SECURITY_TYPE_NONE:
		return "OPEN";
	case WIFI_SECURITY_TYPE_PSK:
	case WIFI_SECURITY_TYPE_PSK_SHA256:
		return "WPA2";
	case WIFI_SECURITY_TYPE_SAE:
		return "WPA3";
	default:
		return "OTHER";
	}
}

static void on_wifi_event(struct net_mgmt_event_callback *cb, uint64_t event,
			  struct net_if *iface)
{
	ARG_UNUSED(iface);

	if (event == NET_EVENT_WIFI_SCAN_RESULT) {
		const struct wifi_scan_result *r = (const struct wifi_scan_result *)cb->info;

		if (r && r->ssid_length > 0) {
			g_scan_count++;
			printk("  %2d. %-24s  ch=%-3u  %4d dBm  %s\n",
			       g_scan_count, r->ssid, (unsigned int)r->channel,
			       (int)r->rssi, sec_str(r->security));
		}
	} else if (event == NET_EVENT_WIFI_SCAN_DONE) {
		k_sem_give(&g_scan_sem);
	} else if (event == NET_EVENT_WIFI_CONNECT_RESULT) {
		const struct wifi_status *st = (const struct wifi_status *)cb->info;

		g_connected = (st && st->status == 0);
		k_sem_give(&g_conn_sem);
	} else if (event == NET_EVENT_WIFI_DISCONNECT_RESULT) {
		g_connected = false;
		snprintf(g_ip, sizeof(g_ip), "0.0.0.0");
		oled_show("WIFI STA", "Disconnected", "", "clip_wifi scan");
	}
}

static void on_ipv4_event(struct net_mgmt_event_callback *cb, uint64_t event,
			  struct net_if *iface)
{
	ARG_UNUSED(iface);
	if (event == NET_EVENT_IPV4_ADDR_ADD && cb->info) {
		const struct in_addr *addr = (const struct in_addr *)cb->info;

		if (!net_ipv4_is_ll_addr(addr)) {
			net_addr_ntop(AF_INET, addr, g_ip, sizeof(g_ip));
			k_sem_give(&g_ip_sem);
		}
	}
}

static int cmd_scan(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	struct net_if *iface = net_if_get_first_wifi();

	if (!iface) {
		shell_error(sh, "No Wi-Fi interface");
		return -ENODEV;
	}
	g_scan_count = 0;
	k_sem_reset(&g_scan_sem);
	oled_show("WIFI SCAN", "Scanning...", "2.4G + 5G", "");
	shell_print(sh, "Scanning 2.4 GHz + 5 GHz networks...");

	int rc = net_mgmt(NET_REQUEST_WIFI_SCAN, iface, NULL, 0);

	if (rc != 0) {
		shell_error(sh, "Scan request failed (%d)", rc);
		return rc;
	}
	if (k_sem_take(&g_scan_sem, K_SECONDS(15)) != 0) {
		shell_warn(sh, "Scan timed out");
		return -ETIMEDOUT;
	}
	shell_print(sh, "Scan complete: %d networks found.", g_scan_count);
	char l1[20];

	snprintf(l1, sizeof(l1), "Found %d APs", g_scan_count);
	oled_show("WIFI SCAN", l1, "See USB shell", "");
	return 0;
}

static int cmd_connect(const struct shell *sh, size_t argc, char **argv)
{
	if (argc < 2) {
		shell_error(sh, "Usage: clip_wifi connect <ssid> [password]");
		return -EINVAL;
	}
	struct net_if *iface = net_if_get_first_wifi();

	if (!iface) {
		return -ENODEV;
	}
	struct wifi_connect_req_params req = {0};

	req.ssid = (const uint8_t *)argv[1];
	req.ssid_length = (uint8_t)strlen(argv[1]);
	req.channel = WIFI_CHANNEL_ANY;
	req.band = WIFI_FREQ_BAND_UNKNOWN;
	if (argc >= 3 && argv[2][0] != '\0') {
		req.psk = (const uint8_t *)argv[2];
		req.psk_length = (uint8_t)strlen(argv[2]);
		req.security = WIFI_SECURITY_TYPE_PSK;
	} else {
		req.security = WIFI_SECURITY_TYPE_NONE;
	}

	snprintf(g_ssid, sizeof(g_ssid), "%s", argv[1]);
	g_connected = false;
	k_sem_reset(&g_conn_sem);
	k_sem_reset(&g_ip_sem);
	oled_show("WIFI JOIN", g_ssid, "Associating...", "");

	int rc = net_mgmt(NET_REQUEST_WIFI_CONNECT, iface, &req, sizeof(req));

	if (rc != 0) {
		shell_error(sh, "Connect request failed (%d)", rc);
		return rc;
	}
	if (k_sem_take(&g_conn_sem, K_SECONDS(20)) != 0 || !g_connected) {
		shell_error(sh, "Failed to join \"%s\"", g_ssid);
		oled_show("WIFI ERROR", "Join failed", g_ssid, "");
		return -EIO;
	}

	shell_print(sh, "Associated with \"%s\", requesting DHCP...", g_ssid);
	oled_show("WIFI DHCP", g_ssid, "Waiting IP...", "");
	net_dhcpv4_start(iface);

	if (k_sem_take(&g_ip_sem, K_SECONDS(15)) != 0) {
		shell_warn(sh, "DHCP timed out");
		return -ETIMEDOUT;
	}

	shell_print(sh, "Connected! IPv4: %s", g_ip);
	clip_haptic_pulse(50);
	oled_show("WIFI STA OK", g_ssid, g_ip, "");
	return 0;
}

static int cmd_disconnect(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	struct net_if *iface = net_if_get_first_wifi();

	if (!iface) {
		return -ENODEV;
	}
	net_dhcpv4_stop(iface);
	int rc = net_mgmt(NET_REQUEST_WIFI_DISCONNECT, iface, NULL, 0);

	shell_print(sh, "Disconnect rc=%d", rc);
	return rc;
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "connected=%s ssid=\"%s\" ip=%s",
		    g_connected ? "yes" : "no",
		    g_connected ? g_ssid : "", g_ip);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_clip_wifi,
	SHELL_CMD(scan, NULL, "Scan 2.4 GHz + 5 GHz Wi-Fi networks", cmd_scan),
	SHELL_CMD(connect, NULL, "Connect: clip_wifi connect <ssid> [password]", cmd_connect),
	SHELL_CMD(disconnect, NULL, "Disconnect from router", cmd_disconnect),
	SHELL_CMD(status, NULL, "Show connection status and IPv4 address", cmd_status),
	SHELL_SUBCMD_SET_END
);
SHELL_CMD_REGISTER(clip_wifi, &sub_clip_wifi, "reSpeaker Clip Wi-Fi STA demo", NULL);

int main(void)
{
	clip_haptic_init();
	(void)clip_oled_init(&g_oled);
	oled_show("WIFI STA", "Ready", "Open USB shell", "clip_wifi scan");

	/* Separate callbacks per layer (Zephyr net_mgmt matches layer+code with ==). */
	net_mgmt_init_event_callback(&g_wifi_cb, on_wifi_event,
				     NET_EVENT_WIFI_SCAN_RESULT |
				     NET_EVENT_WIFI_SCAN_DONE |
				     NET_EVENT_WIFI_CONNECT_RESULT |
				     NET_EVENT_WIFI_DISCONNECT_RESULT);
	net_mgmt_add_event_callback(&g_wifi_cb);

	net_mgmt_init_event_callback(&g_ipv4_cb, on_ipv4_event, NET_EVENT_IPV4_ADDR_ADD);
	net_mgmt_add_event_callback(&g_ipv4_cb);

	struct net_if *iface = net_if_get_first_wifi();

	if (iface) {
		struct wifi_reg_domain regd = { .oper = WIFI_MGMT_SET, .country_code = "US" };

		(void)net_mgmt(NET_REQUEST_WIFI_REG_DOMAIN, iface, &regd, sizeof(regd));
	}

	LOG_INF("=== reSpeaker Clip: Wi-Fi STA Scanner ===");
	LOG_INF("Run 'clip_wifi scan' or 'clip_wifi connect <ssid> <pass>' in this shell.");
	return 0;
}
