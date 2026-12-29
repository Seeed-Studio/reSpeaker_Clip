#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define LOG_INF(...) ((void)0)
#define LOG_ERR(...) ((void)0)
#define LOG_WRN(...) (++warnings)
#define SETTINGS_LOAD_TIMEOUT_MS 3000
#define FS_MOUNT_FLAG_NO_FORMAT 2
#define FIXED_PARTITION_ID(x) 1
static int warnings, attempts, failures, formats, read_error, status;
static int64_t now;
static struct { int flags; } lfs_mnt;
static uint8_t flash[131072];
static struct flash_area { size_t fa_size; } area = { sizeof(flash) };
static int flash_area_open(int id, const struct flash_area **fa) { *fa = &area; return 0; }
static void flash_area_close(const struct flash_area *fa) {}
static int flash_area_erased_val(const struct flash_area *fa) { return 255; }
static int flash_area_read(const struct flash_area *fa, size_t off, void *buf, size_t len)
{
    assert(off + len <= sizeof(flash));
    memcpy(buf, flash + off, len);
    return read_error;
}
static int fs_mount(void *mnt)
{
    if (!(lfs_mnt.flags & FS_MOUNT_FLAG_NO_FORMAT)) {
        formats++;
        return 0;
    }
    return ++attempts <= failures ? -EIO : 0;
}
static void k_msleep(int ms) {}
static int64_t k_uptime_get(void) { return now; }
static int settings_load_subtree(const char *name) { now += 4200; return status; }
#include "settings.inc"

int main(void)
{
    failures = 1;
    assert(!mount_littlefs() && attempts == 2 && !formats);
    failures = 100;
    memset(flash, 255, sizeof(flash));
    flash[sizeof(flash)-1] = 0;
    assert(mount_littlefs() == -EIO && !formats);
    flash[sizeof(flash)-1] = 255;
    read_error = -EIO;
    assert(mount_littlefs() == -EIO && !formats);
    read_error = 0;
    assert(!mount_littlefs() && formats == 1);
    assert(lfs_mnt.flags & FS_MOUNT_FLAG_NO_FORMAT);
    assert(!config_load_subtree("config") && warnings == 1);
    status = -EIO;
    assert(config_load_subtree("bt") == -EIO && warnings == 2);
}
