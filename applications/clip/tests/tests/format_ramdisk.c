/* FatFs integration test: the only disk is process memory. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "ff.h"
#include "diskio.h"

#define __aligned(n) __attribute__((aligned(n)))
#define SECTORS 262144U
static BYTE *disk;
static int low_heap, write_error, outstanding;

static void *k_malloc(size_t bytes)
{
    if (low_heap) return NULL;
    assert(bytes == 4096);
    outstanding++;
    return malloc(bytes);
}
static void k_free(void *ptr) { free(ptr); outstanding--; }
#include "format.inc"

DSTATUS disk_initialize(BYTE drive) { return 0; }
DSTATUS disk_status(BYTE drive) { return 0; }
DRESULT disk_read(BYTE drive, BYTE *buf, LBA_t sector, UINT count)
{
    assert(sector < SECTORS && count <= SECTORS - sector);
    memcpy(buf, disk + 512 * sector, 512 * count);
    return RES_OK;
}
DRESULT disk_write(BYTE drive, const BYTE *buf, LBA_t sector, UINT count)
{
    if (write_error) return RES_ERROR;
    assert(sector < SECTORS && count <= SECTORS - sector);
    memcpy(disk + 512 * sector, buf, 512 * count);
    return RES_OK;
}
DRESULT disk_ioctl(BYTE drive, BYTE cmd, void *buf)
{
    switch (cmd) {
    case GET_SECTOR_COUNT: *(LBA_t *)buf = SECTORS; break;
    case GET_BLOCK_SIZE: *(DWORD *)buf = 1; break;
    case CTRL_SYNC: break;
    default: return RES_PARERR;
    }
    return RES_OK;
}

int main(void)
{
    for (low_heap = 0; low_heap <= 1; low_heap++) {
        FATFS fs;
        FIL f;
        UINT n;
        char buf[5];
        disk = calloc(SECTORS, 512);
        assert(disk);
        write_error = 1;
        assert(format_fat32() == FR_DISK_ERR && !outstanding);
        write_error = 0;
        assert(format_fat32() == FR_OK && !outstanding);
        assert(f_mount(&fs, "SD:", 1) == FR_OK && fs.fs_type == FS_FAT32);
        assert(f_open(&f, "SD:/TEST.BIN", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK);
        assert(f_write(&f, "hello", 5, &n) == FR_OK && n == 5);
        assert(f_close(&f) == FR_OK);
        assert(f_mount(NULL, "SD:", 0) == FR_OK);
        assert(f_mount(&fs, "SD:", 1) == FR_OK);
        assert(f_open(&f, "SD:/TEST.BIN", FA_READ) == FR_OK);
        assert(f_read(&f, buf, 5, &n) == FR_OK && n == 5 && !memcmp(buf, "hello", 5));
        assert(f_close(&f) == FR_OK);
        assert(f_mount(NULL, "SD:", 0) == FR_OK);
        free(disk);
    }
}
