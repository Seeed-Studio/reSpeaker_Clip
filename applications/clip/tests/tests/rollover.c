#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define CLIP_AUDIO_SEGMENT_DURATION_SYNC 60
#define CLIP_AUDIO_SEGMENT_DURATION_NO_SYNC 300
#define AUDIO_FRAME_MS 20
static struct storage_file { bool is_open; unsigned frames_written; } current_storage_file;
static unsigned files_created, frames;
static const char *current_session_id = "session";
static int open_error;

static int storage_create_file(struct storage_file *f, const char *sid, unsigned n)
{
    assert(!f->is_open && n == files_created + 1);
    if (open_error)
        return open_error;
    f->is_open = true;
    f->frames_written = 0;
    return 0;
}
static int storage_write_frame(struct storage_file *f, const uint8_t *data, size_t n)
{
    assert(f->is_open);
    f->frames_written++;
    frames++;
    return 0;
}
static int storage_close_file(struct storage_file *f)
{
    assert(f->is_open && f->frames_written);
    f->is_open = false;
    return 0;
}
#include "rollover.inc"

int main(void)
{
    uint8_t packet = 1;
    for (int segment = 1; segment <= 24; segment++) {
        for (int i = 0; i < 15000; i++)
            assert(!persist_packet(&packet, 1, false));
        assert(files_created == segment && !current_storage_file.is_open);
    }
    assert(frames == 360000);
    for (int i = 0; i < 3000; i++)
        assert(!persist_packet(&packet, 1, false));
    assert(!persist_packet(&packet, 1, true));
    assert(!current_storage_file.is_open && files_created == 25);
    open_error = -ENOSPC;
    assert(persist_packet(&packet, 1, true) == -ENOSPC);
    assert(files_created == 25 && frames == 363001);
}
