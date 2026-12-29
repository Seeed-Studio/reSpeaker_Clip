/* Test doubles for Zephyr storage calls. No device or SD card access. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIN(a,b) ((a)<(b)?(a):(b))
#define STORAGE_PATH_MAX 128
#define CONFIG_CLIP_STORAGE_FILES_PER_GROUP 100
#define LOG_ERR(...)
#define LOG_DBG(...)
#define storage_path_format(p,n,...) (snprintf(p,n,__VA_ARGS__) < (int)(n) ? 0 : -ENAMETOOLONG)
#define storage_set_writing_file(a,b) ((void)0)
#define storage_note_sd_result(x) ((void)0)
#define FS_DIR_ENTRY_DIR 1
#define FS_DIR_ENTRY_FILE 2
struct fs_dir_t { int group, pos; };
struct fs_dirent { int type, size; char name[32]; };
#define CONFIG_CLIP_STORAGE_CHUNK_SIZE 32
#define CONFIG_CLIP_STORAGE_FULL_PERCENT 95
#define k_mutex_lock(m,t) ((void)0)
#define k_mutex_unlock(m) ((void)0)
static uint32_t sd_total_mb = 1000, free_space_mb = 51;
static int space_error, space_checks;
static int update_free_space(void) { space_checks++; return space_error; }
struct storage_file { bool is_open; int internal_file; uint32_t bytes_written, frames_written; };
static uint64_t total_bytes;
static uint32_t closed_frames;
static int syncs;
static int *current_file_ptr, pending_write_error, file_closed_sem;
static int writes, closes, sync_rc, close_rc, write_rc;
static unsigned buffer_pos;
static char write_buffer[32];
static bool segment_failed, sd_full, sd_mounted = true;
static int fs_write(int *f, char *b, unsigned n) { writes++; return write_rc; }
static int fs_sync(int *f) { syncs++; return sync_rc; }
static int fs_close(void *f) { closes++; return close_rc; }
static void k_sem_give(int *s) { ++*s; }
static int build_bucket_session_dir(const char *s, char *p, size_t n)
{
    strcpy(p, "d");
    return 0;
}
static void fs_dir_t_init(struct fs_dir_t *d) { d->pos = 0; }
static int fs_opendir(struct fs_dir_t *d, char *p)
{
    d->group = strchr(p, '/') != NULL;
    return 0;
}
static void fs_closedir(struct fs_dir_t *d) {}
static const char *chunk;
static int fail_level = -1;
static int fs_readdir(struct fs_dir_t *d, struct fs_dirent *e)
{
    if (d->pos++) {
        e->name[0] = 0;
        return d->group == fail_level ? -EIO : 0;
    }
    e->type = d->group ? FS_DIR_ENTRY_FILE : FS_DIR_ENTRY_DIR;
    e->size = 42;
    strcpy(e->name, d->group ? chunk : "0");
    return 0;
}
static int scan_session_ids(char ids[][16], int cap, int *total, const char *before);
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
static bool recording, starting, low_heap;
static int requests, allocated;
static bool audio_is_recording(void) { return recording; }
static bool audio_start_pending(void) { return starting; }
static void *k_malloc(size_t bytes)
{
    requests++;
    if (low_heap) return NULL;
    allocated++;
    return malloc(bytes);
}
static void k_free(void *p) { allocated--; free(p); }
struct storage_session_info {
    char session_id[16], mode[16];
    uint32_t duration_sec, file_count, synced_files;
    uint64_t total_bytes;
    uint8_t channels, sample_rate_khz;
    bool sync_confirmed;
};
struct fs_file_t { size_t pos; };
static size_t length, read_limit = 512;
static const char *json;
static int repairs;
#define fs_file_t_init(f) ((f)->pos = 0)
#define fs_open(f,p,m) 0
#define validate_session_id(id) 0
#define build_session_metadata_path build_bucket_session_dir
#define session_is_live(id) recording
#define storage_card_hold() ((void)0)
#define storage_card_release() ((void)0)
static ssize_t fs_read(struct fs_file_t *file, char *buf, size_t len)
{
    size_t n = MIN(MIN(length - file->pos, len), read_limit);
    memcpy(buf, json + file->pos, n);
    file->pos += n;
    return n;
}
static void settle_interrupted_session(struct storage_session_info *info,
                                       uint32_t closed, uint64_t bytes,
                                       uint8_t *scratch, size_t capacity)
{
    assert(!closed && !bytes && !info->sync_confirmed && !info->synced_files);
    assert(info->file_count == 1 && info->total_bytes == 42);
    repairs++;
}
#include "storage.inc"

static int rows;
static int scan_session_ids(char ids[][16], int cap, int *total, const char *before)
{
    int stored = 0;
    *total = 0;
    /* Even IDs first, to force replacement of entries in a full window. */
    for (int parity = 0; parity < 2; parity++) {
        for (int i = parity; i < rows; i += 2) {
            char id[16];
            snprintf(id, sizeof(id), "%014d", i);
            if (!before || strcmp(id, before) < 0)
                add_session_id(ids, cap, &stored, total, id);
        }
    }
    return stored;
}

static void check_close(int written, int sync_error, int close_error, int expected)
{
    struct storage_file file = { .is_open = true, .frames_written = 73 };
    closed_frames = 500;
    current_file_ptr = &file.internal_file;
    buffer_pos = 12;
    writes = closes = file_closed_sem = pending_write_error = 0;
    segment_failed = false;
    write_rc = written;
    sync_rc = sync_error;
    close_rc = close_error;
    if (written != 12)
        assert(flush_write_buffer() == expected);
    assert(storage_close_file(&file) == expected);
    assert(!file.is_open && !current_file_ptr && writes == 1 && closes == 1);
    assert(segment_failed == !!expected);
    assert(file_closed_sem == !expected);
    assert(closed_frames == (expected ? 500 : 573));
}

static void check_opus_framing(void)
{
    /* A 3-byte payload followed by a 258-byte payload, split at every
     * possible byte boundary, including between the length bytes. */
    uint8_t raw[265] = {3, 0, 1, 2, 3, 2, 1};
    for (size_t split = 0; split <= sizeof(raw); split++) {
        struct opus_frame_scan scan = {0};
        scan_opus_chunk(&scan, raw, split);
        assert(opus_frames_complete(&scan) == (split == 5 || split == sizeof(raw)));
        scan_opus_chunk(&scan, raw + split, sizeof(raw) - split);
        assert(opus_frames_complete(&scan) && scan.frames == 2);
    }
    struct opus_frame_scan scan = {0};
    for (size_t i = 0; i < sizeof(raw); i++)
        scan_opus_chunk(&scan, raw + i, 1);
    assert(opus_frames_complete(&scan));
    uint8_t zero[2] = {0};
    scan_opus_chunk(&scan, zero, 2);
    scan_opus_chunk(&scan, raw, 5);
    assert(!opus_frames_complete(&scan));
    scan = (struct opus_frame_scan){0};
    uint8_t oversized[2] = {255, 255};
    scan_opus_chunk(&scan, oversized, 2);
    assert(scan.invalid && !opus_frames_complete(&scan));
}

static void check_checkpoint(unsigned frame, int failure)
{
    struct storage_file f = { .is_open = true, .frames_written = frame - 2 };
    const uint8_t payload[] = {1, 2, 3, 4};
    current_file_ptr = &f.internal_file;
    buffer_pos = pending_write_error = syncs = writes = close_rc = 0;
    space_checks = 0;
    sync_rc = failure;
    write_rc = 12;
    assert(!storage_write_frame(&f, payload, sizeof(payload)));
    assert(!syncs && !writes && !space_checks);
    bool check_space = !failure && frame % 450 == 0;
    int expected = failure ? failure : (check_space && free_space_mb <= 50 ? -ENOSPC : 0);
    assert(storage_write_frame(&f, payload, sizeof(payload)) == expected);
    assert(syncs == 1 && writes == 1 && !buffer_pos);
    assert(space_checks == check_space);
    assert(f.frames_written == (failure ? frame - 1 : frame));
    assert(storage_close_file(&f) == failure && writes == 1);
}

static void check_torn_session(void)
{
    struct storage_session_info info;
    chunk = "0001.opus";
    json = "{\"files\":2,\"size\":100,\"synced\":2,\"recording\":false}";
    for (length = 0; length < strlen(json); length++) {
        repairs = 0;
        assert(!storage_get_session_info("s", &info));
        assert(repairs == 1);
    }
    repairs = 0;
    assert(!storage_get_session_info("s", &info));
    assert(info.sync_confirmed && info.synced_files == 2 && !repairs);
    read_limit = 12;
    assert(storage_get_session_info("s", &info) == -EIO && !repairs);
    read_limit = 512;
    length--;
    recording = true;
    assert(!storage_get_session_info("s", &info) && !repairs);
    recording = false;
    close_rc = -EIO;
    assert(storage_get_session_info("s", &info) == -EIO && !repairs);
    close_rc = 0;
    json = "{\"files\":2}";
    length = strlen(json);
    assert(!storage_get_session_info("s", &info));
    assert(info.synced_files == 2 && !info.sync_confirmed && !repairs);
}

int main(void)
{
    check_torn_session();
    assert(RECORDING_SYNC_FRAMES * AUDIO_FRAME_MS == 3000);
    assert(RECORDING_SPACE_FRAMES * AUDIO_FRAME_MS == 9000);
    for (unsigned frame = 150; frame <= 900; frame += 150) {
        check_checkpoint(frame, 0);
        check_checkpoint(frame, -EIO);
    }
    free_space_mb = 50;
    check_checkpoint(450, 0);
    free_space_mb = 51;
    space_error = -EIO;
    assert(recording_space_status() == -EIO);
    space_error = 0;
    check_opus_framing();
    assert(transfer_read_valid(0, 5000, 4096));
    assert(transfer_read_valid(4096, 5000, 900));
    assert(!transfer_read_valid(4996, 5000, 0));
    assert(!transfer_read_valid(4996, 5000, 5));
    assert(transfer_read_valid(4996, 5000, 4));
    assert(transfer_read_valid(5000, 5000, 0));
    assert(!transfer_read_valid(UINT64_MAX, 5000, 1));
    check_close(5, 0, -EIO, -ENOSPC);
    check_close(-EIO, 0, 0, -EIO);
    check_close(12, -EIO, 0, -EIO);
    check_close(12, 0, -EIO, -EIO);
    check_close(12, 0, 0, 0);
    char legacy[96] = "{\"files\":12,\"mode\":\"normal\"}";
    uint32_t first = 0, last_num = 0;
    note_completed_file(&first, &last_num, 3);
    assert(update_sync_count(legacy, sizeof(legacy), first, last_num) == 1);
    assert(!strstr(legacy, "synced"));
    first = last_num = 0;
    note_completed_file(&first, &last_num, 1);
    note_completed_file(&first, &last_num, 2);
    note_completed_file(&first, &last_num, 4);
    assert(first == 1 && last_num == 2);
    assert(update_sync_count(legacy, sizeof(legacy), first, last_num) == 0);
    assert(update_sync_count(legacy, sizeof(legacy), 4, 12) == 1);
    assert(update_sync_count(legacy, sizeof(legacy), 1, 1) == 1);
    assert(strstr(legacy, "\"synced\": 2,"));
    assert(update_sync_count(legacy, sizeof(legacy), 3, 12) == 0);
    assert(!strcmp(legacy, "{\"files\":12,\n  \"synced\": 12,\"mode\":\"normal\"}"));
    char last[64] = "{\"files\":1}";
    assert(update_sync_count(last, strlen(last) + 1, 1, 1) == -ENOMEM);
    assert(update_sync_count(last, sizeof(last), 1, 1) == 0);
    assert(!strcmp(last, "{\"files\":1,\n  \"synced\": 1}"));
    char bad[] = "{\"synced\":1x}";
    assert(update_sync_count(bad, sizeof(bad), 1, 1) == -EINVAL);
    assert(metadata_recording("{\"recording\": true}"));
    assert(metadata_recording("{\"recording\":true}"));
    assert(!metadata_recording("{\"recording\": false}"));
    chunk = "0001.opus";
    assert(!session_reclaimable("s", 0) && session_reclaimable("s", 1));
    for (fail_level = 0; fail_level <= 1; fail_level++)
        assert(!session_reclaimable("s", 1));
    chunk = "unrecognized.dat";
    assert(!session_reclaimable("s", 0));
    chunk = ".hidden";
    assert(!session_reclaimable("s", 0));

    int sizes[] = {0, 199, 200, 201, 1000};
    int offsets[] = {0, 195, 199, 200, 398, 999, 1000};
    char ids[200][16];
    int total;
    for (unsigned s = 0; s < sizeof(sizes)/sizeof(int); s++) {
        rows = sizes[s];
        for (unsigned j = 0; j < sizeof(offsets)/sizeof(int); j++) {
            int off = offsets[j];
            int n = storage_list_id_page(ids, 200, off, 15, &total);
            assert(total == rows && n == (rows > off ? MIN(15, rows-off) : 0));
            for (int i = 0; i < n; i++)
                assert(atoi(ids[i]) == rows - off - i - 1);
        }
    }
    assert(storage_list_id_page(ids, 200, INT64_MAX, 15, &total) == 0);

    rows = 1000;
    assert(list_session_page(0, 50, &total) == 50 && requests == 0);
    assert(list_session_page(0, 51, &total) == -EINVAL);
    for (int mode = 0; mode < 4; mode++) {
        low_heap = mode == 1;
        recording = mode == 2;
        starting = mode == 3;
        requests = 0;
        for (int offset = 0; offset < rows; offset += 50) {
            int n = list_session_page(offset, 50, &total);
            assert(n == 50 && total == rows && !allocated);
            for (int i = 0; i < n; i++)
                assert(atoi(list_ids[i]) == rows - offset - i - 1);
        }
        assert(requests == (mode < 2 ? 19 : 0));
        assert(list_session_page(49, 12, &total) == 12);
        assert(atoi(list_ids[0]) == 950 && atoi(list_ids[11]) == 939);
        assert(list_session_page(995, 12, &total) == 5);
        assert(list_session_page(INT64_MAX, 12, &total) == 0 && !allocated);
    }
    return 0;
}
