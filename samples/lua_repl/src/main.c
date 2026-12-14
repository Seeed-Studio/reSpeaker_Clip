/*
 * Copyright (c) 2025-2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Interactive Lua 5.5.0 REPL over USB CDC with Clip hardware bindings:
 *   clip.oled_clear()         - clear the 88x48 OLED buffer
 *   clip.oled_header(title)   - draw a title bar + divider line
 *   clip.oled_row(row, text)  - draw text on row 0..2 below the header
 *   clip.oled_text(x, y, s)   - draw text at pixel (x, y)
 *   clip.oled_flush()         - push the buffer to the CH1115 OLED
 *   clip.buzz([ms])           - pulse the haptic motor (default 60 ms, max 400 ms)
 *   clip.battery()            - returns voltage_mv, current_ma, temp_c
 *   clip.uptime()             - returns uptime in milliseconds
 *   clip.sleep(ms)            - sleep for ms milliseconds
 *   clip.chip_id()            - returns 8-char hex nRF5340 chip ID
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/logging/log.h>
#include <stdio.h>
#include <string.h>

#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>

#include <clip_board.h>
#include <clip_oled.h>

LOG_MODULE_REGISTER(lua_repl, LOG_LEVEL_INF);

#define INPUT_BUFFER_SIZE 256
#define REPL_STACK_SIZE   8192

static void lua_repl_thread(void *, void *, void *);

static K_THREAD_DEFINE(lua_thread, REPL_STACK_SIZE,
		       lua_repl_thread, NULL, NULL, NULL,
		       5, 0, 0);

static const struct device *uart_dev;
static const struct device *const charger_dev = DEVICE_DT_GET(DT_NODELABEL(npm1300_charger));
static struct clip_oled g_oled;
static lua_State *g_L;

/* ---- Lua `clip` hardware module ---- */

static int l_oled_clear(lua_State *L)
{
	ARG_UNUSED(L);
	clip_oled_clear(&g_oled);
	return 0;
}

static int l_oled_header(lua_State *L)
{
	const char *title = luaL_checkstring(L, 1);

	clip_oled_header(&g_oled, title);
	return 0;
}

static int l_oled_row(lua_State *L)
{
	int row = (int)luaL_checkinteger(L, 1);
	const char *s = luaL_checkstring(L, 2);

	clip_oled_row(&g_oled, row, "%s", s);
	return 0;
}

static int l_oled_text(lua_State *L)
{
	int x = (int)luaL_checkinteger(L, 1);
	int y = (int)luaL_checkinteger(L, 2);
	const char *s = luaL_checkstring(L, 3);

	clip_oled_text(&g_oled, x, y, s);
	return 0;
}

static int l_oled_flush(lua_State *L)
{
	ARG_UNUSED(L);
	clip_oled_flush(&g_oled);
	return 0;
}

static int l_buzz(lua_State *L)
{
	int ms = (int)luaL_optinteger(L, 1, 60);

	if (ms < 1) {
		ms = 1;
	}
	clip_haptic_pulse((uint32_t)ms);
	return 0;
}

static int l_battery(lua_State *L)
{
	struct sensor_value v = {0}, cur = {0}, temp = {0};
	int mv = 0, ma = 0, tc = 0;

	if (device_is_ready(charger_dev) && sensor_sample_fetch(charger_dev) == 0) {
		(void)sensor_channel_get(charger_dev, SENSOR_CHAN_GAUGE_VOLTAGE, &v);
		(void)sensor_channel_get(charger_dev, SENSOR_CHAN_GAUGE_AVG_CURRENT, &cur);
		(void)sensor_channel_get(charger_dev, SENSOR_CHAN_GAUGE_TEMP, &temp);
		mv = v.val1 * 1000 + v.val2 / 1000;
		ma = cur.val1 * 1000 + cur.val2 / 1000;
		tc = temp.val1;
	}
	lua_pushinteger(L, mv);
	lua_pushinteger(L, ma);
	lua_pushinteger(L, tc);
	return 3;
}

static int l_uptime(lua_State *L)
{
	lua_pushinteger(L, (lua_Integer)k_uptime_get());
	return 1;
}

static int l_sleep(lua_State *L)
{
	int ms = (int)luaL_checkinteger(L, 1);

	if (ms > 0) {
		k_msleep((uint32_t)ms);
	}
	return 0;
}

static int l_chip_id(lua_State *L)
{
	char hex[10];

	clip_chip_id_hex(hex, sizeof(hex));
	lua_pushstring(L, hex);
	return 1;
}

static const luaL_Reg clip_lua_funcs[] = {
	{"oled_clear", l_oled_clear},
	{"oled_header", l_oled_header},
	{"oled_row", l_oled_row},
	{"oled_text", l_oled_text},
	{"oled_flush", l_oled_flush},
	{"buzz", l_buzz},
	{"battery", l_battery},
	{"uptime", l_uptime},
	{"sleep", l_sleep},
	{"chip_id", l_chip_id},
	{NULL, NULL}
};

/* ---- Serial line input & REPL loop ---- */

static int read_line(char *buf, int max_len)
{
	uint8_t c;
	int pos = 0;

	printk("> ");

	while (pos < max_len - 1) {
		int ret = uart_poll_in(uart_dev, &c);

		if (ret == 0) {
			if (c == '\r' || c == '\n') {
				printk("\n");
				buf[pos] = '\0';
				if (c == '\r') {
					(void)uart_poll_in(uart_dev, &c);
				}
				return pos;
			} else if (c == '\b' || c == 0x7F) {
				if (pos > 0) {
					pos--;
					printk("\b \b");
				}
			} else if (c >= 32 && c < 127) {
				buf[pos++] = (char)c;
				printk("%c", c);
			}
		} else {
			k_msleep(5);
		}
	}

	buf[pos] = '\0';
	return pos;
}

static void execute_buffer(const char *buf, size_t len)
{
	int result = luaL_loadbuffer(g_L, buf, len, "stdin");

	if (result != LUA_OK) {
		printk("Error: %s\n", lua_tostring(g_L, -1));
		lua_pop(g_L, 1);
		return;
	}

	result = lua_pcall(g_L, 0, LUA_MULTRET, 0);
	if (result != LUA_OK) {
		printk("Error: %s\n", lua_tostring(g_L, -1));
		lua_pop(g_L, 1);
		return;
	}

	int n = lua_gettop(g_L);

	for (int i = 1; i <= n; i++) {
		if (lua_isstring(g_L, i)) {
			printk("%s\n", lua_tostring(g_L, i));
		} else if (lua_isnumber(g_L, i)) {
			printk("%g\n", lua_tonumber(g_L, i));
		} else if (lua_isboolean(g_L, i)) {
			printk("%s\n", lua_toboolean(g_L, i) ? "true" : "false");
		} else if (lua_isnil(g_L, i)) {
			printk("nil\n");
		} else {
			printk("<%s>\n", lua_typename(g_L, lua_type(g_L, i)));
		}
	}
	lua_settop(g_L, 0);
}

static void lua_repl_thread(void *p1, void *p2, void *p3)
{
	char line[INPUT_BUFFER_SIZE];
	char buffer[INPUT_BUFFER_SIZE * 2];
	size_t pos = 0;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	clip_console_wait_for_host(5000);

	printk("\n========================================\n");
	printk("reSpeaker Clip — Lua 5.5.0 REPL\n");
	printk("========================================\n");
	printk("Built-in `clip` hardware module:\n");
	printk("  clip.buzz(80)\n");
	printk("  clip.battery()         -- mv, ma, tempC\n");
	printk("  clip.oled_clear(); clip.oled_header('HI'); clip.oled_flush()\n");
	printk("========================================\n\n");

	while (1) {
		int len = read_line(line, sizeof(line));

		if (len == 0) {
			if (pos > 0) {
				buffer[pos] = '\0';
				execute_buffer(buffer, pos);
				pos = 0;
			}
			continue;
		}

		size_t line_len = strlen(line);

		if (pos + line_len + 2 < sizeof(buffer)) {
			strcpy(buffer + pos, line);
			pos += line_len;
			buffer[pos++] = '\n';

			int result = luaL_loadbuffer(g_L, buffer, pos, "stdin");

			if (result == LUA_OK) {
				lua_pop(g_L, 1);
				execute_buffer(buffer, pos);
				pos = 0;
			} else if (result == LUA_ERRSYNTAX) {
				const char *err = lua_tostring(g_L, -1);

				if (err != NULL && strstr(err, "<eof>") != NULL) {
					printk(">> ");
				} else {
					printk("Error: %s\n", err);
					pos = 0;
				}
				lua_pop(g_L, 1);
			} else {
				printk("Error: %d\n", result);
				lua_pop(g_L, 1);
				pos = 0;
			}
		} else {
			printk("Input too long\n");
			pos = 0;
		}
	}
}

static int lua_print(lua_State *L)
{
	int n = lua_gettop(L);

	for (int i = 1; i <= n; i++) {
		if (lua_isstring(L, i)) {
			printk("%s", lua_tostring(L, i));
		} else if (lua_isnumber(L, i)) {
			printk("%g", lua_tonumber(L, i));
		} else if (lua_isboolean(L, i)) {
			printk("%s", lua_toboolean(L, i) ? "true" : "false");
		} else if (lua_isnil(L, i)) {
			printk("nil");
		}
		if (i < n) {
			printk("\t");
		}
	}
	printk("\n");
	return 0;
}

int main(void)
{
	clip_haptic_init();
	if (clip_oled_init(&g_oled) == 0) {
		clip_oled_clear(&g_oled);
		clip_oled_header(&g_oled, "LUA 5.5 REPL");
		clip_oled_row(&g_oled, 0, "USB CDC ready");
		clip_oled_row(&g_oled, 1, "Try: clip.");
		clip_oled_row(&g_oled, 2, "buzz / oled_*");
		clip_oled_flush(&g_oled);
	}

	uart_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
	if (!device_is_ready(uart_dev)) {
		LOG_ERR("UART device not ready");
		return -ENODEV;
	}

	g_L = luaL_newstate();
	if (!g_L) {
		LOG_ERR("Failed to create Lua state");
		return -ENOMEM;
	}

	luaL_openlibs(g_L);
	lua_register(g_L, "print", lua_print);
	luaL_newlib(g_L, clip_lua_funcs);
	lua_setglobal(g_L, "clip");

	clip_console_arm_rx();
	LOG_INF("Lua 5.5.0 initialized with clip.* bindings");
	return 0;
}
