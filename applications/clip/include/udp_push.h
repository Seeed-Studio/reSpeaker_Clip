/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef UDP_PUSH_H
#define UDP_PUSH_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/socket.h>

/* "Sync server" support for phone-less LAN deployments (see udp_push.c). */

/* Initialize the module's work items and the cached server address. Call
 * after settings are loaded (wifi_init() does). */
int udp_push_init(void);

/* Parse the configured server (AT+UDP) into the cached address. Call after
 * settings load and whenever the target changes. */
void udp_push_refresh(void);

/* True when a server is configured (announcements are sent to it). */
bool udp_push_server_configured(void);

/* Source filter for the UDP receive path: with a server configured, only
 * datagrams from that host are accepted (the AT port has no
 * authentication and STA mode is reachable from the whole LAN). */
bool udp_push_source_ok(const struct sockaddr *addr);

/* Device id: 16 hex chars of the chip's FICR device id (out must hold 17). */
void udp_push_device_id(char *out, size_t len);

/* WiFi came up / is about to go down: announce to the server. Called from
 * wifi.c on every session, AP or STA. */
void udp_push_announce(bool up);

/* Unattended sync: join the router by itself when there is something to
 * upload. Called after a recording stops, at boot, and after the router
 * dropped us. */
void udp_push_auto_kick(void);
void udp_push_link_lost(void);

/* A session started by udp_push_auto_kick() stays up only while a transfer
 * runs and for CLIP_STA_WINDOW_S afterwards. Called from wifi_on(). */
void udp_push_window_start(void);

/* True while an unattended upload window (AT+UDP=auto,1) owns the WiFi link. */
bool udp_push_window_active(void);

/* Preempt an unattended upload window so a button press can start recording
 * right away: cancels any transfer, closes STA asynchronously without
 * blocking the caller, and posts CLIP_EVENT_START once WiFi is down. */
void udp_push_preempt_for_recording(void);

#endif /* UDP_PUSH_H */
