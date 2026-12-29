/* Exercise recovery with in-memory, variable-length Clip packets. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
#include <string.h>

#define STORAGE_PATH_MAX 128
#define FS_O_READ 1
#define CONFIG_CLIP_ENHANCED_BITRATE 32000
#define SESSION_RECOVERED 2
#define MIN(a,b) ((a) < (b) ? (a) : (b))

struct storage_session_info {
    char session_id[16];
    uint32_t file_count, duration_sec;
    uint64_t total_bytes;
};
struct fs_file_t { unsigned id, pos; };
static uint8_t data[3][64000];
static size_t size[3];
static int opens, closes, read_error, close_error, fault, updates;
static uint32_t now, step, persisted;
static uint32_t k_uptime_get_32(void) { return now += step; }
static void storage_note_sd_result(int rc) { fault = rc; }
static int update_session_json(const char *id, uint32_t sec, uint32_t files,
                               uint64_t bytes, int state)
{
    assert(state == SESSION_RECOVERED);
    updates++;
    persisted = sec;
    return 0;
}
static int storage_build_chunk_path(const char *id, uint32_t i, char *p, size_t cap)
{
    assert(i == 1 || i == 2);
    *p = i;
    return 0;
}
static void fs_file_t_init(struct fs_file_t *f) { f->pos = 0; }
static int fs_open(struct fs_file_t *f, char *p, int mode)
{
    f->id = *p;
    opens++;
    return 0;
}
static int fs_close(struct fs_file_t *f) { closes++; return close_error; }
static ssize_t fs_read(struct fs_file_t *f, uint8_t *buf, size_t cap)
{
    if (read_error) return read_error;
    size_t n = MIN(cap, size[f->id] - f->pos);
    memcpy(buf, data[f->id] + f->pos, n);
    f->pos += n;
    return n;
}
#include "duration.inc"

static void packets(unsigned id, unsigned count)
{
    size[id] = 0;
    for (unsigned i = 0; i < count; ++i) {
        size_t len = i % 13 ? 17 : 310;
        data[id][size[id]] = len & 255;
        data[id][size[id] + 1] = len >> 8;
        size[id] += 2 + len;
        assert(size[id] < sizeof(data[id]));
    }
}

int main(void)
{
    uint8_t buf[512];
    struct storage_session_info info = { .file_count = 2 };
    packets(1, 800);
    packets(2, 500);
    info.total_bytes = size[1] + size[2];
    for (int n = 1; n <= 512; ++n) {
        /* Legacy sessions have no reliable prefix duration. */
        info.duration_sec = 0;
        opens = closes = 0;
        settle_interrupted_session(&info, 1, size[1], buf, n);
        assert(opens == 2 && closes == 2 && persisted == 26 && info.duration_sec == 26);
    }
    /* New recordings need only the last segment. */
    info.duration_sec = 16;
    opens = closes = 0;
    settle_interrupted_session(&info, 1, size[1], buf, sizeof(buf));
    assert(opens == 1 && closes == 1 && persisted == 26);
    settle_interrupted_session(&info, 2, info.total_bytes, buf, sizeof(buf));
    assert(opens == 1 && persisted == 26);

    /* Neither half a header nor an unfinished 50th packet makes a second. */
    info.file_count = 1;
    packets(1, 50);
    for (int missing = 1; missing <= 18; ++missing) {
        packets(1, 50);
        size[1] -= missing;
        info.total_bytes = size[1];
        settle_interrupted_session(&info, 0, 0, buf, 7);
        assert(!persisted && !info.duration_sec);
    }
    updates = 0;
    read_error = -EIO;
    settle_interrupted_session(&info, 0, 0, buf, 7);
    assert(!updates && fault == -EIO);
    read_error = 0;
    close_error = -ETIMEDOUT;
    settle_interrupted_session(&info, 0, 0, buf, 7);
    assert(!updates && fault == -ETIMEDOUT);
    close_error = 0;
    info.total_bytes++;
    settle_interrupted_session(&info, 0, 0, buf, 7);
    assert(!updates && fault == -EIO);

    /* Bound work without losing the duration of previous segments. */
    info.file_count = 2;
    info.duration_sec = 7200;
    info.total_bytes = 30000000 + 40000;
    step = RECOVERY_SCAN_MS;
    settle_interrupted_session(&info, 1, 30000000, buf, sizeof(buf));
    assert(persisted == 7210);
    opens = 0;
    settle_interrupted_session(&info, 0, 0, buf, sizeof(buf));
    assert(!opens && persisted == info.total_bytes / 4000);
    return 0;
}
