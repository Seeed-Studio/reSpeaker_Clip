#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

#define LOG_WRN(...)
#define LOG_ERR(...)
#define FS_O_CREATE 1
#define FS_O_WRITE 2
struct fs_file_t { int open; };
static int sd_fault, notified, closes, close_error, write_error;
static int atomic_cas(int *v, int old, int value)
{
    if (*v != old) return 0;
    *v = value;
    return 1;
}
static void notify(void) { notified++; }
static void (*sd_activity_cb)(void) = notify;
static void fs_file_t_init(struct fs_file_t *f) { f->open = 0; }
static int fs_open(struct fs_file_t *f, const char *path, int flags)
{
    assert(!f->open && flags == (FS_O_CREATE | FS_O_WRITE));
    f->open = 1;
    return 0;
}
static ssize_t fs_write(struct fs_file_t *f, const void *data, size_t len)
{
    assert(f->open);
    if (len == 6) assert(!memcmp(data, "BMRK\0\0", 6));
    else assert(strstr(data, "\"recording\": true"));
    if (write_error) return write_error;
    return len;
}
static int fs_close(struct fs_file_t *f)
{
    assert(f->open);
    f->open = 0;
    closes++;
    return close_error;
}
#include "metadata.inc"

int main(void)
{
    for (int json = 0; json < 2; json++) {
        const int cases[][4] = {
            /* write, close, result, recovery reason */
            {0, 0, 0, 0}, {0, -EIO, -EIO, -EIO}, {3, 0, -ENOSPC, 0},
            {-ENOSPC, 0, -ENOSPC, 0}, {-ENOSPC, -EIO, -ENOSPC, -EIO},
            {-ETIMEDOUT, -EIO, -ETIMEDOUT, -ETIMEDOUT},
        };
        for (unsigned i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
            closes = notified = sd_fault = 0;
            write_error = cases[i][0];
            close_error = cases[i][1];
            int rc = json ? create_session_json("session.json", "20261229000000",
                                                1, 16000, "mono")
                          : create_marks_file("marks.bin");
            assert(rc == cases[i][2] && sd_fault == cases[i][3]);
            assert(closes == 1 && notified == !!sd_fault);
        }
    }
}
