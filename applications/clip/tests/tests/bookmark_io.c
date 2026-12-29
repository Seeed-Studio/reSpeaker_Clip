#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>
#define STORAGE_PATH_MAX 128
#define FS_O_READ 1
#define FS_O_WRITE 2
#define FS_SEEK_SET 0
#define MIN(a,b) ((a)<(b)?(a):(b))
#define K_MUTEX_DEFINE(x) int x
#define k_mutex_lock(m,t) assert(!(*(m))++)
#define k_mutex_unlock(m) assert((*(m))-- == 1)
#define storage_note_sd_result(rc) ((void)0)
struct storage_bookmark { uint32_t offset_sec; };
struct fs_file_t { size_t pos; };
struct fs_dirent { size_t size; };
static int sd_mounted = 1, stat_error, open_error, close_error, sync_error;
static int short_data, fail_header, writes, fail_read, creates;
static uint8_t disk[6 + 4 * UINT16_MAX];
static size_t length;
static int build_marks_path(const char *id, char *path, size_t n) { return 0; }
static int create_marks_file(const char *path)
{
    creates++;
    memcpy(disk, "BMRK\0\0", 6);
    length = 6;
    stat_error = 0;
    return 0;
}
static int fs_stat(const char *path, struct fs_dirent *d)
{
    d->size = length;
    return stat_error;
}
static void fs_file_t_init(struct fs_file_t *f) { f->pos = 0; }
static int fs_open(struct fs_file_t *f, const char *path, int mode) { return open_error; }
static int fs_close(struct fs_file_t *f) { return close_error; }
static int fs_sync(struct fs_file_t *f) { return sync_error; }
static int fs_seek(struct fs_file_t *f, size_t pos, int mode)
{
    assert(pos <= length);
    f->pos = pos;
    return 0;
}
static ssize_t fs_read(struct fs_file_t *f, void *buf, size_t n)
{
    if (fail_read && f->pos >= 6) return -ETIMEDOUT;
    assert(f->pos + n <= length);
    memcpy(buf, disk + f->pos, n);
    f->pos += n;
    return n;
}
static ssize_t fs_write(struct fs_file_t *f, const void *buf, size_t n)
{
    writes++;
    if (f->pos == 4 && fail_header) return -EIO;
    if (f->pos >= 6 && short_data) n = 2;
    assert(f->pos + n <= sizeof(disk));
    memcpy(disk + f->pos, buf, n);
    f->pos += n;
    if (length < f->pos) length = f->pos;
    return n;
}
#include "marks.inc"

int main(void)
{
    struct storage_bookmark page[4];
    int total;
    stat_error = -ENOENT;
    assert(storage_count_bookmarks("s") == 0 && !creates);
    assert(!storage_add_bookmark("s", 4) && creates == 1);
    assert(length == 10 && !memcmp(disk, "BMRK\1\0\4\0\0\0", 10));
    int before = writes;
    stat_error = -EIO;
    assert(storage_add_bookmark("s", 5) == -EIO);
    assert(storage_count_bookmarks("s") == -EIO);
    stat_error = 0;
    open_error = -EACCES;
    assert(storage_add_bookmark("s", 6) == -EACCES);
    open_error = 0;
    disk[0] = 'X';
    assert(storage_add_bookmark("s", 7) == -EBADMSG);
    assert(writes == before && creates == 1);
    disk[0] = 'B';

    short_data = 1;
    assert(storage_add_bookmark("s", 8) == -ENOSPC);
    short_data = 0;
    assert(storage_count_bookmarks("s") == 1 && length == 12);
    sync_error = -EIO;
    assert(storage_add_bookmark("s", 9) == -EIO);
    sync_error = 0;
    fail_header = 1;
    assert(storage_add_bookmark("s", 10) == -EIO);
    fail_header = 0;
    assert(storage_count_bookmarks("s") == 1 && length == 14);
    assert(!storage_add_bookmark("s", 11) && length == 14);

    /* Old firmware could publish a count before a partial last offset. */
    disk[4] = 3;
    length += 2;
    assert(storage_count_bookmarks("s") == 2);
    assert(!storage_add_bookmark("s", 12));
    assert(storage_read_bookmark_page("s", 1, 3, page, 4, &total) == 3 && total == 3);
    assert(page[0].offset_sec == 4 && page[1].offset_sec == 11 && page[2].offset_sec == 12);
    fail_read = 1;
    assert(storage_get_bookmarks("s", 1, 2, page, 4) == -ETIMEDOUT);
    fail_read = 0;
    close_error = -EIO;
    assert(storage_add_bookmark("s", 13) == -EIO);
    assert(storage_count_bookmarks("s") == -EIO);
    close_error = 0;

    uint16_t count = UINT16_MAX - 1;
    memcpy(disk + 4, &count, 2);
    length = sizeof(disk) - 4;
    assert(!storage_add_bookmark("s", 14));
    assert(storage_add_bookmark("s", 15) == -EOVERFLOW);
    assert(storage_count_bookmarks("s") == UINT16_MAX);
    assert(storage_get_bookmarks("s", UINT16_MAX, 1, page, 1) == 1);
    assert(page[0].offset_sec == 14);
    assert(storage_get_bookmarks("s", INT_MAX, INT_MAX, page, 4) == 0);
    assert(!bookmark_mutex);
}
