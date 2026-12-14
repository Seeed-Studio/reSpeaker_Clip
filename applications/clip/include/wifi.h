/*
 * Copyright (c) 2025 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef CLIP_WIFI_H
#define CLIP_WIFI_H

#include <stdbool.h>
#include <zephyr/kernel.h>   /* k_timeout_t for wifi_wait_ops_done */
#include <stdint.h>

/**
 * @brief WiFi AP configuration
 */
#define WIFI_AP_SSID_PREFIX "ClipAP_"
/* No WIFI_AP_PASSWORD: the key is a per-device random string generated at
 * first boot (config_get_wifi_password()), read with AT+WIFI?. */
#define WIFI_AP_CHANNEL 36          /* 5GHz channel */
#define WIFI_AP_MAX_CLIENTS 1
#define WIFI_AP_REG_DOMAIN "US"

/**
 * @brief UDP file transfer server configuration
 */
#define WIFI_AP_UDP_PORT 8089

/**
 * @brief Initialize WiFi module
 *
 * Initializes the WiFi subsystem and generates AP SSID.
 * Must be called before any other WiFi functions.
 *
 * @return 0 on success, negative error code on failure
 */
int wifi_init(void);

/**
 * @brief Queue an AP on/off request on the WiFi worker thread
 *
 * The actual bring-up/teardown blocks for seconds (nRF70 RPU boot,
 * AP-enable round trips and retries) and must never run on the event
 * dispatcher — the worker exists so buttons/UI stay responsive during
 * it. Callers that need the old synchronous timing (AT+WIFI) follow up
 * with wifi_wait_ops_done().
 *
 * @param on true to start the AP, false to stop it
 *
 * @return 0 once queued, negative error code if the request queue is full
 */
int wifi_request_async(bool on);

/**
 * @brief Block until every queued WiFi operation has finished
 *
 * Worst-case bring-up is ~3 s ready wait + 3 x 5 s AP-enable retries —
 * pass a timeout >= 25 s for "on" requests.
 *
 * @param timeout maximum wait
 *
 * @return 0 if the last operation succeeded
 * @return negative error code from the operation, or -EAGAIN on timeout
 */
int wifi_wait_ops_done(k_timeout_t timeout);

/**
 * @brief Check whether an AP bring-up is queued or in flight
 *
 * Lets the event dispatcher distinguish a stale failure-revert WIFI_OFF
 * (a newer ON supersedes it) and see through the ap_running window while
 * an ON is still mid-flight.
 *
 * @return true if at least one ON request has not executed yet
 */
bool wifi_on_pending(void);

/* True while the WiFi worker is running or has queued on/off requests. */
bool wifi_ops_busy(void);

/**
 * @brief Check if WiFi interface is up
 *
 * @return true if interface is up (radio powered on), false otherwise
 */
bool wifi_is_interface_up(void);

/**
 * @brief Check if WiFi AP is running
 *
 * @return true if AP is running, false otherwise
 */
bool wifi_ap_is_running(void);

/* The Wi-Fi closes itself CONFIG_CLIP_WIFI_IDLE_TIMEOUT_S after the last
 * thing that used it (on battery; see wifi.c). Anything that uses it calls
 * wifi_activity_touch(): every datagram received over UDP, every frame sent
 * in a transfer, a client joining or leaving. Cheap enough per frame. */
void wifi_activity_touch(void);

/* How many times the Wi-Fi was switched off for idling (AT+WSTA=diag). */
uint16_t wifi_idle_off_count(void);

/* Called by the battery poll: below the Wi-Fi battery floor an open session
 * is looked at again at once instead of at the end of the idle period. */
void wifi_battery_changed(void);

/**
 * @brief Get AP SSID
 *
 * @return Pointer to SSID string (static buffer)
 */
const char *wifi_get_ssid(void);

/**
 * @brief Get AP password
 *
 * @return Pointer to password string
 */
const char *wifi_get_password(void);

/**
 * @brief Get AP IP address
 *
 * @return Pointer to IP address string
 */
const char *wifi_get_ip_address(void);

/* Last STA/AP bring-up outcome for AT+WIFI? ("last_error"), e.g.
 * "ok sta 192.168.4.99@9100ms", "sta:assoc=-110@1,20300ms", "sta:dhcp_to@0".
 * Empty before the first bring-up. */
const char *wifi_get_last_error(void);

/* Supplicant state of the WiFi interface ("SCANNING", "ASSOCIATING", ...,
 * "none" when the interface is not registered with the supplicant). */
const char *wifi_supp_state_name(void);

/* STA event counters seen by the mgmt handler (connect results, disconnect
 * results, DHCP leases) and the request->CONNECT_RESULT time in ms. */
void wifi_sta_event_stats(uint16_t *conn, uint16_t *disc, uint16_t *addr, int *conn_ms);

/* How many times wifi_on()/wifi_off()/wifi_sta_connect() ran (diag). */
void wifi_call_stats(uint16_t *on, uint16_t *off, uint16_t *conn);

/* What ended the previous run of this power cycle: "fatal <n>" (Zephyr's
 * reason) for a recorded fatal error, "wdt: main loop stalled" for the
 * watchdog, "" otherwise. See fault_record.c. */
const char *fault_record_get(void);

/* NRF_RESET->RESETREAS of the current boot: why the previous run ended
 * (bit 0 pin reset, 1 watchdog, 2 debugger, 3 software request, 4 lock-up,
 * 5 woken from off; 0 after a power cycle). */
uint32_t fault_record_resetreas(void);

/* Call once at the very start of main(): captures RESETREAS and reads the
 * code the previous run left (fault_record_get()). */
void fault_record_boot(void);

/* The hardware watchdog says here why it stopped feeding: the next boot
 * answers it in fault_record_get(). A register write, ISR-safe. */
void fault_record_wdt_stall(void);

/* Diag: id of the code that last wrote the "WiFi is up" flag (see wifi.c). */
uint8_t wifi_ap_run_mark(void);

/* STA power save "stay awake after TX" time in ms (0 = PS off). Pass
 * (unsigned)-1 to only read. AT+WSTA=ps<ms> sets it and reconnects. */
unsigned int wifi_sta_ps_config(unsigned int set_ms);

/* Free bytes / high-water mark of the system heap (the supplicant's). */
void wifi_heap_stats(size_t *free_bytes, size_t *max_used);

/* Active dual-band scan; fills out[] with a compact result and returns 0
 * when the scan completed. -EBUSY while WiFi is up. Blocks up to ~30 s. */
int wifi_scan_probe(char *out, size_t out_len);

/* One network of the list AT+WSCAN reads: its strongest BSS. A network that
 * broadcasts on both bands is one entry, the stronger BSS. */
struct wifi_scan_net {
	char ssid[33];         /* NUL-terminated */
	int8_t rssi;
	uint8_t band;          /* enum wifi_frequency_band */
	uint8_t channel;
	uint8_t security;      /* enum wifi_security_type */
	uint8_t mfp;           /* enum wifi_mfp_options */
};

/* Scan both bands for AT+WSCAN and fill the list the pages are read from:
 * the strongest networks, one entry per SSID, strongest first. Returns 0
 * when the scan completed; out[] says why not otherwise (-EBUSY: WiFi is
 * up). The radio is powered down again if this call brought it up. */
int wifi_scan_networks(char *out, size_t out_len);

int wifi_scan_network_count(void);
const struct wifi_scan_net *wifi_scan_network(int index);

/* "2.4", "5" or "6" for the band of a BSS. */
const char *wifi_band_name(uint8_t band);
/* "open", "wpa2" (what AT+WSTA joins with a password), "wpa3", "wpa",
 * "wep", "enterprise" or "other". */
const char *wifi_sec_name(uint8_t security, uint8_t mfp);

/* Seconds since the scan that filled the list; -1 when there was none. */
int wifi_scan_age_s(void);

/* Operating mode: AP (device hosts ClipAP_xxxx) or STA (device joins the
 * user's router; phone and device share the LAN). Set BEFORE WIFI_ON. */
void wifi_set_mode_sta(bool sta);
bool wifi_is_sta_mode(void);

/**
 * @brief Check if a station is connected to the AP
 *
 * @return true if a station is connected, false otherwise
 */
bool wifi_is_sta_connected(void);

#endif /* CLIP_WIFI_H */
