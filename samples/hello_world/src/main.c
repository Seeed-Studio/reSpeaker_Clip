/*
 * Copyright (c) 2012-2014 Wind River Systems, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>

int main(void)
{
	const struct device *console = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
	uint32_t dtr = 0;
	uint32_t count = 0;

	/* Wait briefly for a USB serial terminal to attach so the greeting is visible. */
	for (int i = 0; i < 50 && !dtr; i++) {
		(void)uart_line_ctrl_get(console, UART_LINE_CTRL_DTR, &dtr);
		k_msleep(100);
	}

	printf("\nHello World! %s\n", CONFIG_BOARD_TARGET);
	printf("USB CDC console active (touch 1200 baud or run clip.dfu to reflash).\n");

	while (1) {
		k_sleep(K_SECONDS(2));
		printf("[%u] Hello from reSpeaker Clip (uptime %u s)\n",
		       ++count, (unsigned int)(k_uptime_get() / 1000LL));
	}

	return 0;
}
