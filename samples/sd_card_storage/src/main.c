/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * SD Card Storage Showcase for reSpeaker Clip:
 *   - Powers the microSD rail (NPM1300 LDO2 3.3V) cleanly on mount and parks
 *     SPI4 + CS + LDO2 on unmount (same power-gating sequence as Clip firmware)
 *   - One-key USB serial menu: l(list) w(write) r(read) x(remove) s(status) u(unmount)
 *   - Live OLED capacity & free-space display
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/fs/fs.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/disk_access.h>
#include <ff.h>
#include <stdio.h>
#include <string.h>

#include <clip_board.h>
#include <clip_oled.h>

LOG_MODULE_REGISTER(sd_card_storage, LOG_LEVEL_INF);

#define SD_MNT      "/SD:"
#define SAMPLE_FILE "/SD:/clip_demo.txt"
#define SAMPLE_TEXT "Hello from reSpeaker Clip!\r\nWritten by samples/sd_card_storage.\r\n"

static FATFS g_fat;
static struct fs_mount_t g_mp = {
	.type = FS_FATFS,
	.fs_data = &g_fat,
	.mnt_point = SD_MNT,
};
static struct clip_oled g_oled;
static bool g_mounted;

static void oled_show(const char *l0, const char *l1, const char *l2)
{
	if (!g_oled.dev) {
		return;
	}
	clip_oled_clear(&g_oled);
	clip_oled_header(&g_oled, "SD CARD");
	clip_oled_row(&g_oled, 0, "%s", l0);
	clip_oled_row(&g_oled, 1, "%s", l1);
	clip_oled_row(&g_oled, 2, "%s", l2);
	clip_oled_flush(&g_oled);
}

static void oled_status(void)
{
	struct fs_statvfs sv;

	if (!g_mounted) {
		oled_show("Unmounted", "LDO2 off", "Press 'l' USB");
		return;
	}
	if (fs_statvfs(SD_MNT, &sv) == 0) {
		unsigned int total_mb = (unsigned int)(((uint64_t)sv.f_frsize * sv.f_blocks) /
						       (1024ULL * 1024ULL));
		unsigned int free_mb = (unsigned int)(((uint64_t)sv.f_frsize * sv.f_bfree) /
						      (1024ULL * 1024ULL));
		char l1[20], l2[20];

		snprintf(l1, sizeof(l1), "Size: %u MB", total_mb);
		snprintf(l2, sizeof(l2), "Free: %u MB", free_mb);
		oled_show("FAT mounted", l1, l2);
	} else {
		oled_show("FAT mounted", "statvfs err", "");
	}
}

static int card_mount(void)
{
	if (g_mounted) {
		return 0;
	}
	clip_sd_power_up();
	int rc = fs_mount(&g_mp);

	if (rc != 0) {
		bool force = true;

		LOG_ERR("mount %s failed: %d", SD_MNT, rc);
		(void)disk_access_ioctl("SD", DISK_IOCTL_CTRL_DEINIT, &force);
		clip_sd_power_down();
		return rc;
	}
	g_mounted = true;
	LOG_INF("Mounted %s", SD_MNT);
	return 0;
}

static void card_unmount(void)
{
	bool force = true;

	if (g_mounted) {
		(void)fs_unmount(&g_mp);
		g_mounted = false;
	}
	(void)disk_access_ioctl("SD", DISK_IOCTL_CTRL_DEINIT, &force);
	clip_sd_power_down();
	LOG_INF("Unmounted and powered down LDO2");
}

static void cmd_list(void)
{
	struct fs_dir_t dir;
	struct fs_dirent ent;
	int count = 0;

	if (card_mount() != 0) {
		oled_show("Mount error", "Check SD card", "");
		return;
	}
	fs_dir_t_init(&dir);
	if (fs_opendir(&dir, SD_MNT) != 0) {
		printk("opendir %s failed\n", SD_MNT);
		return;
	}
	printk("%s/\n", SD_MNT);
	while (fs_readdir(&dir, &ent) == 0 && ent.name[0] != '\0') {
		if (ent.type == FS_DIR_ENTRY_DIR) {
			printk("  [DIR]  %s\n", ent.name);
		} else {
			printk("  %6u %s\n", (unsigned int)ent.size, ent.name);
		}
		count++;
	}
	(void)fs_closedir(&dir);
	if (count == 0) {
		printk("  (empty)\n");
	}
	oled_status();
}

static void cmd_write(void)
{
	struct fs_file_t f;

	if (card_mount() != 0) {
		return;
	}
	fs_file_t_init(&f);
	if (fs_open(&f, SAMPLE_FILE, FS_O_CREATE | FS_O_WRITE) != 0) {
		printk("open %s failed\n", SAMPLE_FILE);
		return;
	}
	(void)fs_truncate(&f, 0);
	ssize_t n = fs_write(&f, SAMPLE_TEXT, strlen(SAMPLE_TEXT));

	(void)fs_close(&f);
	if (n < 0) {
		printk("write failed: %d\n", (int)n);
		return;
	}
	printk("Wrote %d bytes -> %s\n", (int)n, SAMPLE_FILE);
	oled_show("Wrote file", "clip_demo.txt", "Press 'r' read");
}

static void cmd_read(void)
{
	struct fs_file_t f;
	char buf[64];
	ssize_t n;

	if (card_mount() != 0) {
		return;
	}
	fs_file_t_init(&f);
	if (fs_open(&f, SAMPLE_FILE, FS_O_READ) != 0) {
		printk("%s not found — press 'w' first\n", SAMPLE_FILE);
		return;
	}
	printk("--- %s ---\n", SAMPLE_FILE);
	while ((n = fs_read(&f, buf, sizeof(buf) - 1)) > 0) {
		buf[n] = '\0';
		printk("%s", buf);
	}
	printk("--- end ---\n");
	(void)fs_close(&f);
	oled_show("Read OK", "clip_demo.txt", "See USB serial");
}

static void cmd_remove(void)
{
	if (card_mount() != 0) {
		return;
	}
	int rc = fs_unlink(SAMPLE_FILE);

	if (rc == 0) {
		printk("Removed %s\n", SAMPLE_FILE);
		oled_show("Removed", "clip_demo.txt", "");
	} else {
		printk("Remove %s failed (%d)\n", SAMPLE_FILE, rc);
	}
}

static void cmd_status(void)
{
	struct fs_statvfs sv;

	if (card_mount() != 0) {
		oled_show("Mount error", "Check SD card", "");
		return;
	}
	if (fs_statvfs(SD_MNT, &sv) == 0) {
		unsigned int total_mb = (unsigned int)(((uint64_t)sv.f_frsize * sv.f_blocks) /
						       (1024ULL * 1024ULL));
		unsigned int free_mb = (unsigned int)(((uint64_t)sv.f_frsize * sv.f_bfree) /
						      (1024ULL * 1024ULL));

		printk("%s: %u MB total, %u MB free\n", SD_MNT, total_mb, free_mb);
	}
	oled_status();
}

int main(void)
{
	if (clip_oled_init(&g_oled) == 0) {
		oled_show("Mounting...", "LDO2 3.3V", "");
	}

	clip_console_arm_rx();
	clip_console_wait_for_host(3000);

	printk("\n=== reSpeaker Clip: SD Card Storage Demo ===\n");
	printk("Keys: [l] list  [w] write  [r] read  [x] remove  [s] status  [u] unmount+poweroff\n\n");

	cmd_status();

	while (1) {
		int key = clip_console_read_key();

		if (key < 0) {
			k_msleep(20);
			continue;
		}
		switch (key) {
		case 'l':
			cmd_list();
			break;
		case 'w':
			cmd_write();
			break;
		case 'r':
			cmd_read();
			break;
		case 'x':
			cmd_remove();
			break;
		case 's':
			cmd_status();
			break;
		case 'u':
			card_unmount();
			oled_status();
			break;
		default:
			break;
		}
	}
}
