/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include "audio.h"

/* Stream the existing little-endian length-prefixed recording format.
 * A completed payload is one AUDIO_FRAME_MS frame. */
struct opus_frame_scan {
    uint16_t remaining;
    uint8_t low;
    bool half_header;
    bool invalid;
    uint32_t frames;
};

static inline void scan_opus_chunk(struct opus_frame_scan *scan, const uint8_t *data, size_t len)
{
    while (len && !scan->invalid) {
        if (scan->remaining) {
            size_t skip = MIN(len, scan->remaining);
            scan->remaining -= skip;
            if (!scan->remaining) {
                scan->frames++;
            }
            data += skip;
            len -= skip;
            continue;
        }
        if (!scan->half_header) {
            scan->low = *data++;
            scan->half_header = true;
            len--;
            continue;
        }
        scan->remaining = scan->low | ((uint16_t)*data++ << 8);
        len--;
        scan->half_header = false;
        scan->invalid = !scan->remaining || scan->remaining > AUDIO_MAX_PACKET_SIZE;
    }
}

static inline bool opus_frames_complete(const struct opus_frame_scan *scan)
{
    return scan->frames && !scan->invalid && !scan->half_header && !scan->remaining;
}
