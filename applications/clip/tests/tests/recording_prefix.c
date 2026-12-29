/* Feed numbered fake microphone blocks through the firmware startup buffer.
 * Unlike frame counts alone this also detects overwritten or reordered starts. */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define AUDIO_BLOCK_SIZE 640
#define AUDIO_FRAME_MS 20
#define AUDIO_OPUS_FRAME_SIZE 320
#define K_NO_WAIT 0
#define K_FOREVER -1
#define LOG_WRN(...)
#define k_free free
#define k_mem_slab_free(slab, block) ((void)0)
#define process_pcm_frame(block, n) ((int16_t *)(block))
#define storage_close_session(s, dur, n) ((void)0)
#define storage_abort_session(s) ((void)0)

static int mic_ready, file_ready, mic_result, file_result, recording_frame_count;
static int dmic_dev, opus_encoder, current_storage_file;
static int produced, requested, written, closed, write_error, read_error;
static size_t heap_limit;
static struct { unsigned frames_encoded, total_bytes, recording_time_ms; } stats;
static void *k_malloc(size_t n) { return n <= heap_limit ? malloc(n) : NULL; }
static void k_sem_give(int *sem) { assert(sem == &mic_ready); (*sem)++; }
static int k_sem_take(int *sem, int wait)
{
    assert(sem == &file_ready && mic_ready == 1 && !file_ready);
    if (wait == K_NO_WAIT && produced < requested)
        return -EAGAIN;
    file_ready++;
    return 0;
}
static void sys_put_le16(unsigned n, uint8_t *p) { p[0] = n; p[1] = n >> 8; }
static uint16_t sys_get_le16(uint8_t *p) { return p[0] | (p[1] << 8); }
static int dmic_read(int dev, int channel, void **block, uint32_t *size, int timeout)
{
    static int16_t sample;
    if (read_error)
        return -EIO;
    sample = ++produced;
    *block = &sample;
    *size = AUDIO_BLOCK_SIZE;
    return 0;
}
static int opus_encode(int encoder, int16_t *pcm, int n, uint8_t *dst, int max)
{
    int len = 70 + *pcm % 17;
    assert(max >= 20 && max <= 1275);
    if (len > max) len = max;
    memset(dst, *pcm, len);
    return len;
}
static int storage_write_frame(int *file, uint8_t *bytes, int len)
{
    assert(file_ready && !file_result);
    if (write_error)
        return -ENOSPC;
    written++;
    assert(len >= 20 && len <= 70 + written % 17);
    for (int i = 0; i < len; ++i)
        assert(bytes[i] == (uint8_t)written);
    return 0;
}
static int storage_close_file(int *f) { closed++; return 0; }
#include "prefix.inc"

static void reset(int frames)
{
    mic_ready = file_ready = written = produced = recording_frame_count = 0;
    file_result = read_error = write_error = closed = 0;
    memset(&stats, 0, sizeof(stats));
    requested = frames;
    heap_limit = 16384;
}

int main(void)
{
    reset(150);
    assert(capture_prefix() == 0 && written == 150 && stats.recording_time_ms == 3000);
    for (heap_limit = 8192; heap_limit <= 32768; heap_limit *= 2) {
        size_t limit = heap_limit;
        reset(350);
        heap_limit = limit;
        assert(capture_prefix() == 0 && written == 350 && stats.recording_time_ms == 7000);
    }
    reset(0);
    assert(capture_prefix() == 0 && written == 0);
    reset(500);
    heap_limit = 4096;
    assert(capture_prefix() == 0 && written > 0 && written < 500);
    reset(150);
    heap_limit = 0;
    assert(capture_prefix() == 0 && !produced && file_ready);
    reset(32);
    file_result = -ENODEV;
    assert(capture_prefix() == -ENODEV && !written && !closed);
    reset(32);
    write_error = 1;
    assert(capture_prefix() == -ENOSPC && !written && closed == 1);
    reset(32);
    read_error = 1;
    assert(capture_prefix() == -EIO && !written && closed == 1);
    return 0;
}
