/*
 * Copyright (c) 2025 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/fs/fs.h>
#include <zephyr/sys/crc.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "transfer.h"
#include "storage.h"
#include "transport.h"
#include "clip.h"
#include "ble.h"
#include "audio.h"
#include "opus_frame_scan.h"
#include "display.h"

LOG_MODULE_REGISTER(transfer, LOG_LEVEL_WRN); /* chatty transfer-progress logs */

/* Transfer thread stack - uses Kconfig value */
K_THREAD_STACK_DEFINE(transfer_thread_stack, CONFIG_CLIP_TRANSFER_STACK_SIZE);

/* Static chunk buffer - avoids stack allocation for large buffer */
static uint8_t chunk_buffer[CONFIG_CLIP_TRANSFER_CHUNK_SIZE];

/* Transfer thread state */
static struct k_thread transfer_thread_data;
static k_tid_t transfer_thread_id;
static K_SEM_DEFINE(transfer_trigger_sem, 0, 1);
static K_SEM_DEFINE(transfer_idle_sem, 0, 1);
static K_MUTEX_DEFINE(transfer_cleanup_mutex);
static volatile bool transfer_thread_running = false;
static volatile bool transfer_thread_waiting = false;
static volatile bool transfer_thread_ready = false;

/* Helper: transfer thread signals idle then waits for trigger */
static void transfer_thread_wait_idle(void)
{
	transfer_thread_waiting = true;
	k_sem_give(&transfer_idle_sem);
	k_sem_take(&transfer_trigger_sem, K_FOREVER);
	transfer_thread_waiting = false;
}

/* Transfer state */
static struct transfer_info current_transfer = {0};
static struct fs_file_t transfer_file;
static bool transfer_file_open = false;
static struct transport *current_transport = NULL;  /* Transport for current transfer */

/* Track last successfully transferred file */
static char last_transferred_file[32] = {0};

/* Transfer rate tracking */
static int64_t file_transfer_start_ms = 0;

/* Static counters reset at start of each transfer */
static int consecutive_file_errors = 0;
static int chunk_count = 0;

/* Transfer control flags (atomic for thread safety) */
static atomic_t transfer_pause_requested = ATOMIC_INIT(0);
static atomic_t transfer_cancel_requested = ATOMIC_INIT(0);
static atomic_t transfer_complete_sent = ATOMIC_INIT(0);

/* The prefix snapshot also covers offsets inside a length header or
 * payload. Restore it when a UDP retry restarts the same suffix. */
static struct opus_frame_scan frame_scan;
static struct {
    uint32_t index, offset, crc;
    struct opus_frame_scan scan;
} resume_prefix;

static uint32_t file_offset(void)
{
    return current_transfer.file_index == resume_prefix.index ? resume_prefix.offset : 0;
}

/* Forward declarations */
static void transfer_thread_main(void *, void *, void *);
static int transfer_next_file(void);
static int transfer_send_chunk(void);
static void transfer_cleanup(void);
static int send_file_ready_event(const char *session_id, const char *filename, uint64_t size);

/* A reconnect reuses the transport object. Only the worker owning the
 * original generation may finish this transfer. A delayed cancellation
 * from a disconnect callback could instead cancel a new or unrelated job. */
static atomic_val_t current_generation;
static atomic_t transfer_stopping;

void transfer_prepare_poweroff(void)
{
    atomic_set(&transfer_stopping, 1);
}

void transfer_cancel_poweroff(void)
{
    atomic_clear(&transfer_stopping);
}

/* The worker publishes idle only after closing files and saving sync state.
 * A cancelled transfer can already report inactive during this interval. */
int transfer_wait_poweroff(void)
{
    if (!transfer_thread_running) {
        return 0;
    }
    if (k_sem_take(&transfer_idle_sem, K_SECONDS(5)) != 0) {
        return -ETIMEDOUT;
    }
    k_sem_give(&transfer_idle_sem);
    return 0;
}

static bool link_ready(struct transport *tp, atomic_val_t generation)
{
    return tp && tp->ready && tp->ops && tp->ops->is_connected &&
           tp->ops->is_connected() && atomic_get(&tp->generation) == generation;
}

bool transfer_link_ready(void)
{
    return !atomic_get(&transfer_stopping) && link_ready(current_transport, current_generation);
}

static int begin_transfer(struct transport *tp, atomic_val_t generation)
{
    /* The idle semaphore is held and all fallible setup is complete. */
    if (atomic_get(&transfer_stopping)) {
        return -ESHUTDOWN;
    }
    if (!link_ready(tp, generation)) {
        return -ENOTCONN;
    }
    current_transport = tp;
    current_generation = generation;
    current_transfer.state = TRANSFER_STATE_TRANSMITTING;
    display_set_transferring(true);
    k_sem_give(&transfer_trigger_sem);
    return 0;
}

/* Called by transfer_start()/transfer_resume_from() BEFORE acquiring the
 * idle sem. Returns 0 when the caller should just answer OK (re-issue of
 * the transfer that is already streaming exactly what was asked), -EBUSY
 * for any other active transfer, -EALREADY when no transfer is active
 * (caller proceeds with the start handshake).
 *
 * Hosts legitimately re-send AT+DOWNLOAD (response timeout, resume logic,
 * UI retry). Answering an identical re-issue with an error either aborts
 * the host's sync (-ETIMEDOUT carries no busy keyword, the app gives up
 * after one retry) or triggers its cancel-and-restart self-heal (-EBUSY)
 * — both interrupt a transfer already delivering what was asked. A
 * cross-leg re-issue (different session or different transport, e.g. the
 * stale-BLE-leg race the app's self-heal targets) still gets -EBUSY. */
static int transfer_busy_check(const char *session_id, struct transport *tp)
{
    if (!transfer_is_active() || !transfer_link_ready()) {
        return -EALREADY;
    }
    if (resume_prefix.offset) {
        return -EBUSY;
    }
    bool same_leg =
        current_transfer.state == TRANSFER_STATE_TRANSMITTING &&
        current_transport && tp &&
        current_transport->type == tp->type &&
        strcmp(current_transfer.session_id, session_id) == 0;

    if (same_leg) {
        LOG_DBG("xfer reissue %s ignored", session_id);
        return 0;
    }
    LOG_DBG("Transfer already active");
    return -EBUSY;
}
static int send_file_complete_event(const char *filename);
static void send_transfer_complete_once(const char *session_id, int file_count);
static void generate_filename(uint32_t file_num, char *filename);
static int build_transfer_path(char *buf, size_t size, const char *session_id,
                               uint32_t file_num);

static bool is_valid_session_id(const char *session_id)
{
    if (!session_id || strlen(session_id) != 14) {
        return false;
    }
    for (const char *p = session_id; *p; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
    }
    return true;
}

static bool is_valid_chunk_filename(const char *filename)
{
    uint32_t index = 0;

    if (!filename || strlen(filename) != 9 ||
        strcmp(filename + 4, ".opus") != 0) {
        return false;
    }
    for (size_t i = 0; i < 4; i++) {
        if (filename[i] < '0' || filename[i] > '9') {
            return false;
        }
        index = index * 10U + (uint32_t)(filename[i] - '0');
    }
    return index > 0 && index <= CONFIG_CLIP_STORAGE_MAX_CHUNKS;
}

/**
 * @brief Build the physical file path while preserving logical 0001.opus names
 *        on the transfer protocol.
 */
static int build_transfer_path(char *buf, size_t size, const char *session_id,
                               uint32_t file_num)
{
	return storage_build_chunk_path(session_id, file_num, buf, size);
}

/**
 * @brief Generate filename from file number
 *
 * Files are numbered sequentially: 0001.opus, 0002.opus, etc.
 */
static void generate_filename(uint32_t file_num, char *filename)
{
    snprintf(filename, 16, "%04u.opus", file_num);
}

/* Continuous ("live sync") mode is for a session the microphone is recording
 * into right now. audio_get_session_id() keeps the id of the last recording
 * after its stop, and testing the id alone flagged every "stop, then
 * download" transfer as live: AT+DOWNLOAD answered total 0 and the transfer
 * waited 2.5 s for a next file that could never come. */
static bool session_is_being_recorded(const char *session_id)
{
    const char *recording_session = audio_get_session_id();

    return recording_session != NULL &&
           (audio_is_recording() || audio_start_pending()) &&
           strcmp(recording_session, session_id) == 0;
}

int transfer_init(void)
{
    memset(&resume_prefix, 0, sizeof(resume_prefix));
    memset(&current_transfer, 0, sizeof(current_transfer));
    memset(last_transferred_file, 0, sizeof(last_transferred_file));

    /* Set thread running flag BEFORE creating thread */
    transfer_thread_running = true;

    /* Create transfer thread */
    transfer_thread_id = k_thread_create(&transfer_thread_data,
                                         transfer_thread_stack,
                                         K_KERNEL_STACK_SIZEOF(transfer_thread_stack),
                                         transfer_thread_main,
                                         NULL, NULL, NULL,
                                         CONFIG_CLIP_TRANSFER_THREAD_PRIORITY,
                                         0, K_NO_WAIT);
    if (transfer_thread_id == NULL) {
        LOG_ERR("Failed to create transfer thread");
        transfer_thread_running = false;
        return -ENOMEM;
    }
    k_thread_name_set(&transfer_thread_data, "transfer");
    LOG_INF("xfer thread created");

    /* Wait for thread to reach idle state */
    if (k_sem_take(&transfer_idle_sem, K_SECONDS(1)) != 0) {
        LOG_ERR("Transfer thread not ready after 1s");
        return -ETIMEDOUT;
    }
    /* Give back so transfer_start() can take it — thread is idle on trigger_sem */
    k_sem_give(&transfer_idle_sem);

    return 0;
}

int transfer_start(const char *session_id, const char *filename, struct transport *tp)
{
    int err;

    if (!is_valid_session_id(session_id) ||
        (filename && !is_valid_chunk_filename(filename))) {
        return -EINVAL;
    }

    /* Use active transport if none specified */
    if (!tp) {
        tp = transport_get_active();
        if (!tp) {
            LOG_ERR("No transport available for transfer");
            return -ENOTCONN;
        }
    }

    if (atomic_get(&transfer_stopping)) {
        return -ESHUTDOWN;
    }
    atomic_val_t generation = atomic_get(&tp->generation);

    clip_cpu_boost_acquire();

    /* Busy/idempotent gate: 0 = re-issue of the running transfer
     * (answer OK), -EBUSY = other active transfer, -EALREADY = free. */
    int busy = transfer_busy_check(session_id, tp);
    if (busy != -EALREADY) {
        clip_cpu_boost_release();
        return busy;
    }

    /* Wait for transfer thread to be idle — this now only covers the
     * short window where a finished transfer is parking (state already
     * left TRANSMITTING). */
    if (k_sem_take(&transfer_idle_sem, K_SECONDS(3)) != 0) {
        clip_cpu_boost_release();
        LOG_ERR("Transfer thread not idle after 3s");
        return -ETIMEDOUT;
    }
    if (atomic_get(&transfer_stopping)) {
        k_sem_give(&transfer_idle_sem);
        clip_cpu_boost_release();
        return -ESHUTDOWN;
    }

    if (storage_ensure_mounted() != 0) {
        LOG_ERR("SD card not mounted");
        err = -ENODEV;
        goto fail;
    }

    /* Check if session exists */
    struct storage_session_info session_info;
    if (storage_get_session_info(session_id, &session_info) != 0) {
        LOG_ERR("Session not found: %s", session_id);
        err = -ENOENT;
        goto fail;
    }

    /* A scan can fail on a transient card error. Refuse the transfer
     * without deleting anything and let the AT layer answer ok:false. Entering
     * TRANSMITTING for a session with nothing to send left the host
     * waiting on a transfer that only ever completed with zero files.
     * NEVER the ACTIVE recording session: the open file's directory
     * size reads 0 until its first fs_sync/close, so has_audio() is
     * blind for it — and live-syncing the active session is exactly
     * continuous mode, a legitimate transfer. */
    {
        const char *recording_session = audio_get_session_id();

        if (!storage_session_has_audio(session_id) &&
            (recording_session == NULL ||
             strcmp(recording_session, session_id) != 0)) {
            LOG_WRN("session %s has no readable audio", session_id);
            err = -ENOENT;
            goto fail;
        }
    }

    /* Skip empty sessions (0 files) */
    if (session_info.file_count == 0) {
        LOG_INF("Empty session, skipping: %s", session_id);
        err = -ENOENT;
        goto fail;
    }

    atomic_set(&transfer_complete_sent, 0);
    atomic_set(&transfer_pause_requested, 0);
    atomic_set(&transfer_cancel_requested, 0);

    /* Close any leaked file handle from interrupted transfer */
    if (transfer_file_open) {
        LOG_DBG("Closing leaked file handle");
        fs_close(&transfer_file);
        transfer_file_open = false;
    }

    /* Initialize transfer state */
    memset(&resume_prefix, 0, sizeof(resume_prefix));
    memset(&current_transfer, 0, sizeof(current_transfer));
    memset(last_transferred_file, 0, sizeof(last_transferred_file));
    consecutive_file_errors = 0;
    chunk_count = 0;
    current_transfer.direction = TRANSFER_DIR_UPLOAD;

    strncpy(current_transfer.session_id, session_id, sizeof(current_transfer.session_id) - 1);

    if (filename) {
        /* Transfer single file */
        char filepath[128];
        struct fs_dirent entry;
        uint32_t file_num = (uint32_t)atoi(filename);

        err = build_transfer_path(filepath, sizeof(filepath), session_id,
                                  file_num > 0 ? file_num : 1);
        if (err != 0) {
            goto fail;
        }
        if (fs_stat(filepath, &entry) != 0) {
            LOG_ERR("File not found: %s", filepath);
            err = -ENOENT;
            goto fail;
        }

        strncpy(current_transfer.current_file, filename, sizeof(current_transfer.current_file) - 1);
        current_transfer.total_files = 1;
        current_transfer.total_bytes = entry.size;
        current_transfer.continuous = false;  /* Single file - not continuous */
        LOG_INF("xfer: %s (%u KB)", filename, (uint32_t)entry.size/1024);
    } else {
        /* Transfer entire session */
        struct storage_session_info session_info;
        err = storage_get_session_info(session_id, &session_info);
        if (err < 0) {
            LOG_ERR("get session info: %d", err);
            goto fail;
        }
        current_transfer.total_files = session_info.file_count;
        current_transfer.total_bytes = session_info.total_bytes;
        current_transfer.file_index = 0;
        current_transfer.first_file_num = 1;
        current_transfer.last_file_num = session_info.file_count;

        /* Check if this session is currently being recorded (continuous mode) */
        current_transfer.continuous = session_is_being_recorded(session_id);

        /* For continuous mode, total files unknown until recording stops */
        if (current_transfer.continuous) {
            current_transfer.total_files = 0;
        }

        LOG_INF("xfer: %s (%u files, %s)",
                session_id, current_transfer.total_files,
                current_transfer.continuous ? "continuous" : "normal");
    }

    err = begin_transfer(tp, generation);
    if (!err) {
        return 0;
    }

fail:
    clip_cpu_boost_release();
    k_sem_give(&transfer_trigger_sem);  /* Release thread from idle */
    return err;
}

/* Caller owns transfer_idle_sem, including the fixed-size chunk buffer.
 * Check the local prefix before allowing a tail to advance sync state. */
static int verify_resume_prefix(const char *session, uint32_t index, uint32_t offset,
                                uint32_t expected, struct transport *tp, atomic_val_t gen)
{
    char path[STORAGE_PATH_MAX];
    struct fs_dirent entry;
    struct fs_file_t file;
    int rc = build_transfer_path(path, sizeof(path), session, index);
    if (rc || (rc = fs_stat(path, &entry)) != 0) {
        return rc;
    }
    if (offset >= entry.size) {
        return -ERANGE;
    }
    fs_file_t_init(&file);
    rc = fs_open(&file, path, FS_O_READ);
    if (rc) {
        return rc;
    }
    uint32_t crc = 0;
    for (uint32_t left = offset; left;) {
        if (atomic_get(&transfer_stopping) || !link_ready(tp, gen)) {
            rc = -ENOTCONN;
            break;
        }
        ssize_t n = fs_read(&file, chunk_buffer, MIN(left, sizeof(chunk_buffer)));
        if (n <= 0) {
            rc = n ? (int)n : -EIO;
            break;
        }
        crc = crc32_ieee_update(crc, chunk_buffer, n);
        scan_opus_chunk(&resume_prefix.scan, chunk_buffer, n);
        left -= n;
    }
    int close_rc = fs_close(&file);
    if (rc || close_rc) {
        return rc ? rc : close_rc;
    }
    if (crc != expected) {
        return -EBADMSG;
    }
    resume_prefix.index = index;
    resume_prefix.offset = offset;
    resume_prefix.crc = crc;
    return 0;
}

int transfer_resume_from(const char *session_id, const char *start_file, struct transport *tp,
                         uint32_t offset, uint32_t prefix_crc)
{
    int err;

    if (!is_valid_session_id(session_id) ||
        !is_valid_chunk_filename(start_file)) {
        return -EINVAL;
    }

    /* Use active transport if none specified */
    if (!tp) {
        tp = transport_get_active();
        if (!tp) {
            LOG_ERR("No transport available for transfer");
            return -ENOTCONN;
        }
    }

    if (atomic_get(&transfer_stopping)) {
        return -ESHUTDOWN;
    }
    atomic_val_t generation = atomic_get(&tp->generation);

    clip_cpu_boost_acquire();

    /* Busy/idempotent gate: 0 = re-issue of the running transfer
     * (answer OK), -EBUSY = other active transfer, -EALREADY = free. */
    int busy = transfer_busy_check(session_id, tp);
    if (!busy && offset) {
        busy = -EBUSY;
    }
    if (busy != -EALREADY) {
        clip_cpu_boost_release();
        return busy;
    }

    /* Wait for transfer thread to be idle — short park window only. */
    if (k_sem_take(&transfer_idle_sem, K_SECONDS(3)) != 0) {
        clip_cpu_boost_release();
        LOG_ERR("Transfer thread not idle after 3s");
        return -ETIMEDOUT;
    }
    if (atomic_get(&transfer_stopping)) {
        k_sem_give(&transfer_idle_sem);
        clip_cpu_boost_release();
        return -ESHUTDOWN;
    }

    if (transfer_is_active()) {
        err = -EBUSY;
        goto fail;
    }

    if (storage_ensure_mounted() != 0) {
        LOG_ERR("SD card not mounted");
        err = -ENODEV;
        goto fail;
    }

    struct storage_session_info tmp_info;
    if (storage_get_session_info(session_id, &tmp_info) != 0) {
        LOG_ERR("Session not found: %s", session_id);
        err = -ENOENT;
        goto fail;
    }

    if (tmp_info.file_count == 0) {
        LOG_INF("Empty session, skipping: %s", session_id);
        err = -ENOENT;
        goto fail;
    }

    atomic_set(&transfer_complete_sent, 0);
    atomic_set(&transfer_pause_requested, 0);
    atomic_set(&transfer_cancel_requested, 0);

    /* Close any leaked file handle from interrupted transfer */
    if (transfer_file_open) {
        LOG_DBG("Closing leaked file handle");
        fs_close(&transfer_file);
        transfer_file_open = false;
    }

    /* Initialize transfer state */
    memset(&resume_prefix, 0, sizeof(resume_prefix));
    memset(&current_transfer, 0, sizeof(current_transfer));
    consecutive_file_errors = 0;
    chunk_count = 0;
    current_transfer.direction = TRANSFER_DIR_UPLOAD;
    strncpy(current_transfer.session_id, session_id, sizeof(current_transfer.session_id) - 1);

    /* Get total file count */
    struct storage_session_info session_info;
    err = storage_get_session_info(session_id, &session_info);
    if (err < 0) {
        LOG_ERR("get session info: %d", err);
        goto fail;
    }

    current_transfer.total_files = session_info.file_count;
    current_transfer.total_bytes = session_info.total_bytes;
    current_transfer.first_file_num = 1;
    current_transfer.last_file_num = session_info.file_count;

    /* Check if this session is currently being recorded (continuous mode) */
    current_transfer.continuous = session_is_being_recorded(session_id);

    /* Extract number from filename (e.g., "0023.opus" -> 23) */
    int start_num = atoi(start_file);
    if (offset) {
        if (current_transfer.continuous || start_num > (int)current_transfer.total_files) {
            err = -ERANGE;
            goto fail;
        }
        err = verify_resume_prefix(session_id, start_num, offset, prefix_crc, tp, generation);
        if (err) {
            goto fail;
        }
    }
    if (start_num > 0 && start_num <= (int)current_transfer.total_files) {
        current_transfer.file_index = start_num - 1;
        LOG_DBG("Starting from file %s (index=%u)", start_file, current_transfer.file_index);
    } else if (start_num > (int)current_transfer.total_files) {
        current_transfer.file_index = current_transfer.total_files ? current_transfer.total_files - 1 : 0;
        LOG_DBG("start file %s absent, waiting", start_file);
        if (current_transfer.total_files > 0) {
            generate_filename(current_transfer.total_files, last_transferred_file);
        }
    } else {
        LOG_DBG("bad start file %s, from begin", start_file);
        current_transfer.file_index = 0;
    }

    err = begin_transfer(tp, generation);
    if (!err) {
        return 0;
    }

fail:
    clip_cpu_boost_release();
    k_sem_give(&transfer_trigger_sem);  /* Release thread from idle */
    return err;
}

int transfer_cancel(void)
{
    if (!transfer_is_active()) {
        return -EINVAL;
    }

    LOG_INF("xfer canceled");
    atomic_set(&transfer_cancel_requested, 1);
    atomic_set(&transfer_pause_requested, 0);
    /* Mark inactive immediately so a subsequent AT+DOWNLOAD right after a BLE
     * drop isn't rejected as "already in progress" while the thread winds down. */
    current_transfer.state = TRANSFER_STATE_ERROR;

    return 0;
}

int transfer_get_progress(struct transfer_info *info)
{
    if (!info) {
        return -EINVAL;
    }

    memcpy(info, &current_transfer, sizeof(*info));

    return 0;
}

bool transfer_is_active(void)
{
    return (current_transfer.state == TRANSFER_STATE_TRANSMITTING ||
            current_transfer.state == TRANSFER_STATE_PAUSED);
}

enum transfer_state transfer_get_state(void)
{
    return current_transfer.state;
}

int transfer_get_current_session(char *session_id, size_t len, char *filename, size_t filename_len)
{
    if (!transfer_is_active()) {
        return -EINVAL;
    }

    if (session_id && len > 0) {
        strncpy(session_id, current_transfer.session_id, len - 1);
        session_id[len - 1] = '\0';
    }

    if (filename && filename_len > 0) {
        if (current_transfer.current_file[0] != '\0') {
            strncpy(filename, current_transfer.current_file, filename_len - 1);
            filename[filename_len - 1] = '\0';
        } else {
            filename[0] = '\0';
        }
    }

    return 0;
}

uint32_t transfer_get_total_files(void)
{
    if (!transfer_is_active()) {
        return 0;
    }

    return current_transfer.total_files;
}

/* File numbers may jump after a resume, a missing file or an empty
 * segment. Only a contiguous run can extend the persisted prefix. */
static void note_completed_file(uint32_t *first, uint32_t *last, uint32_t number)
{
    if (!number || number > 9999) {
        return;
    }
    if (!*first) {
        *first = *last = number;
    } else if (number == *last + 1) {
        *last = number;
    }
}

/* session.json is a flat object. Preserve unknown fields and don't shrink
 * the file, as the write below deliberately opens without truncating. */
static int update_sync_count(char *json, size_t capacity, uint32_t first, uint32_t count)
{
    const char *ws = " \t\r\n";
    char *key = strstr(json, "\"synced\"");
    char *close = strrchr(json, '}');
    char value[32];

    if (!close || close[1 + strspn(close + 1, ws)] != '\0') {
        return -EINVAL;
    }
    if (!key) {
        key = strstr(json, "\"files\"");
        if (!key) {
            return -EINVAL;
        }
    }
    bool insert = !strncmp(key, "\"files\"", 7);
    char *p = key + (insert ? 7 : 8);
    p += strspn(p, ws);
    if (*p != ':') {
        return -EINVAL;
    }
    p++;
    p += strspn(p, ws);
    char *end = p + strspn(p, "0123456789");
    char *sep = end + strspn(end, ws);
    if (end == p || (*sep != ',' && sep != close)) {
        return -EINVAL;
    }
    if (!first || first > count || count > 9999 || (!insert && end - p > 4)) {
        return -EINVAL;
    }
    unsigned long previous = insert ? 0 : strtoul(p, NULL, 10);
    if (first > previous + 1 || count <= previous) {
        return 1; /* Gap or replay. Leave the card untouched. */
    }
    if (insert) {
        p = end;
        snprintf(value, sizeof(value), ",\n  \"synced\": %u", count);
    } else {
        snprintf(value, sizeof(value), "%u", count);
    }
    size_t old_len = end - p;
    size_t len = strlen(value);
    if (strlen(json) - old_len + len >= capacity) {
        return -ENOMEM;
    }
    if (len > old_len) {
        memmove(p + len, end, strlen(end) + 1);
    } else {
        memset(p + len, ' ', old_len - len);
    }
    memcpy(p, value, len);
    return 0;
}

static int transfer_set_synced_files(const char *session_id, uint32_t first, uint32_t count)
{
    /* This updates the synced field in session.json */
    char filepath[STORAGE_PATH_MAX];
    struct fs_file_t file;
    char json_buf[512];
    int ret;

    if (!session_id) {
        return -EINVAL;
    }

    ret = storage_build_session_metadata_path(session_id, filepath,
                                              sizeof(filepath));
    if (ret != 0) {
        return ret;
    }

    storage_session_json_lock();

    /* Read existing session.json */
    fs_file_t_init(&file);
    ret = fs_open(&file, filepath, FS_O_READ);
    if (ret != 0) {
        if (ret == -ENOENT) {
            /* Session was deleted (e.g. host deleted right after download) —
             * nothing to persist. */
            storage_session_json_unlock();
            return 0;
        }
        LOG_ERR("open session.json: %d", ret);
        storage_session_json_unlock();
        return ret;
    }

    ssize_t bytes_read = fs_read(&file, json_buf, sizeof(json_buf) - 1);
    fs_close(&file);

    if (bytes_read < 0) {
        LOG_ERR("read session.json: %zd", bytes_read);
        storage_session_json_unlock();
        return bytes_read;
    }
    if (bytes_read >= (ssize_t)(sizeof(json_buf) - 64)) {
        LOG_ERR("session.json too large (%zd bytes)", bytes_read);
        storage_session_json_unlock();
        return -ENOMEM;
    }
    json_buf[bytes_read] = '\0';

    ret = update_sync_count(json_buf, sizeof(json_buf), first, count);
    if (ret) {
        storage_session_json_unlock();
        return ret < 0 ? ret : 0;
    }

    /* Write back to file */
    fs_file_t_init(&file);
    ret = fs_open(&file, filepath, FS_O_WRITE);
    if (ret != 0) {
        if (ret == -ENOENT) {
            /* Session deleted between our read and write — it's gone. */
            storage_session_json_unlock();
            return 0;
        }
        LOG_ERR("session.json open(write) %d", ret);
        storage_session_json_unlock();
        return ret;
    }

    size_t expected = strlen(json_buf);
    ssize_t bytes_written = fs_write(&file, json_buf, expected);
    ret = fs_close(&file);
    if (bytes_written != (ssize_t)expected || ret != 0) {
        LOG_ERR("sync metadata: %zd/%zu, close %d", bytes_written, expected, ret);
        storage_session_json_unlock();
        return bytes_written < 0 ? (int)bytes_written : (ret ? ret : -EIO);
    }

    LOG_DBG("synced=%u (%s)", count, session_id);
    storage_session_json_unlock();
    return 0;
}

/* Internal functions */
static void transfer_thread_main(void *p1, void *p2, void *p3)
{
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    /* Wait for initial transfer start signal */
    transfer_thread_ready = true;
    transfer_thread_wait_idle();

    LOG_INF("xfer: initial wake, state=%d", current_transfer.state);

    while (transfer_thread_running) {
        /* Check if paused */
        if (current_transfer.state == TRANSFER_STATE_PAUSED) {
            transfer_thread_wait_idle();
            continue;
        }

        /* Process transfer */
        int ret;

process_next_file:
        /* Handle cancel: send TRANSFER_DONE then cleanup */
        if (atomic_get(&transfer_cancel_requested)) {
            LOG_INF("Transfer thread handling cancel");
            if (transfer_file_open) {
                fs_close(&transfer_file);
                transfer_file_open = false;
            }
            if (current_transfer.session_id[0] != '\0') {
                send_transfer_complete_once(current_transfer.session_id,
                                             (int)current_transfer.synced_files);
            }
            atomic_set(&transfer_cancel_requested, 0);
            transfer_cleanup();
            transfer_thread_wait_idle();
            goto process_next_file;
        }

        /* Check if we should be processing transfers */
        if (current_transfer.state != TRANSFER_STATE_TRANSMITTING) {
            /* Not in transmitting state, wait for next transfer */
            if (current_transfer.state == TRANSFER_STATE_IDLE) {
                transfer_thread_wait_idle();
                goto process_next_file;
            }
            /* COMPLETED or ERROR state - wait and recheck */
            k_sleep(K_MSEC(100));
            continue;
        }

        /* Check transport connection */
        if (!transfer_link_ready()) {
            LOG_INF("tp disconnected, stopping xfer");
            send_transfer_complete_once(current_transfer.session_id,
                                         (int)current_transfer.synced_files);
            transfer_cleanup();
            transfer_thread_wait_idle();
            LOG_INF("xfer: re-woke, state=%d tp=%d",
                current_transfer.state, current_transport != NULL);
            goto process_next_file;
        }


        /* Open first file if not already open */
        if (!transfer_file_open) {
            LOG_DBG("xfer: next file (idx=%u/%u)",
                current_transfer.file_index, current_transfer.total_files);
            ret = transfer_next_file();
            LOG_DBG("xfer: next_file ret=%d", ret);
            if (ret == 0) {
                consecutive_file_errors = 0;
            }
            if (ret != 0) {
                if (ret == -ENOENT) {
                    /* No more files */
                    LOG_INF("xfer done: %u files", current_transfer.synced_files);
                    current_transfer.state = TRANSFER_STATE_COMPLETED;
                    send_transfer_complete_once(current_transfer.session_id,
                                                 (int)current_transfer.synced_files);
                    transfer_cleanup();
                    transfer_thread_wait_idle();
                    goto process_next_file;
                } else if (ret == -EAGAIN) {
                    /* Missing file skipped — try next immediately */
                    consecutive_file_errors = 0;
                    goto process_next_file;
                } else {
                    /* Non-ENOENT error */
                    consecutive_file_errors++;
                    LOG_ERR("xfer err: %d (consec: %d)", ret, consecutive_file_errors);

                    if (consecutive_file_errors > 10) {
                        LOG_ERR("too many file errors, abort");
                        current_transfer.state = TRANSFER_STATE_ERROR;
                        send_transfer_complete_once(current_transfer.session_id,
                                                     (int)current_transfer.synced_files);
                        transfer_cleanup();
                        transfer_thread_wait_idle();
                        consecutive_file_errors = 0;
                        goto process_next_file;
                    }

                    k_sleep(K_MSEC(100));
                    goto process_next_file;
                }
            }
        }

        /* Send data chunks */
        while (transfer_thread_running &&
               current_transfer.state == TRANSFER_STATE_TRANSMITTING &&
               !atomic_get(&transfer_cancel_requested)) {

            /* Check if transport is connected before sending */
            if (!transfer_link_ready()) {
                LOG_WRN("Transport disconnected during send");
                if (transfer_file_open) {
                    fs_close(&transfer_file);
                    transfer_file_open = false;
                }
                break;
            }

            ret = transfer_send_chunk();
            if (ret != 0) {
                if (ret == -EOF) {
                    /* File complete — send FILE_END and wait for FILE_ACK */
                    int64_t elapsed_ms = k_uptime_get() - file_transfer_start_ms;
                    uint32_t rate_kbps = 0;
                    if (elapsed_ms > 0) {
                        rate_kbps = (uint32_t)((current_transfer.bytes_transferred * 8) / elapsed_ms);
                    }
                    LOG_INF("sent: %s (%u KB, %u kbps)",
                            current_transfer.current_file,
                            (uint32_t)(current_transfer.bytes_transferred/1024),
                            rate_kbps);

                    strncpy(last_transferred_file, current_transfer.current_file,
                           sizeof(last_transferred_file) - 1);
                    last_transferred_file[sizeof(last_transferred_file) - 1] = '\0';

                    /* Send file_end and wait for FILE_ACK */
                    int file_ret = send_file_complete_event(last_transferred_file);
                    if (file_ret == -EAGAIN) {
                        /* CRC mismatch — retransmit entire file */
                        int file_retry = 0;
                        bool file_ok = false;

                        while (!file_ok && file_retry < TRANSFER_MAX_FILE_RETRIES &&
                               transfer_thread_running &&
                               current_transfer.state == TRANSFER_STATE_TRANSMITTING) {
                            file_retry++;

                            /* Repair pace (递减): halves each round toward 0
                             * (full speed) as the file converges; the next
                             * file's initial send is always full speed. */
                            uint32_t repair_pace = CONFIG_CLIP_UDP_REPAIR_PACE_US;
                            for (int i = 1; i < file_retry && repair_pace > 0; i++) {
                                repair_pace >>= 1;
                            }

                            LOG_DBG("file NACK, retry (%d/%d)", file_retry,
                                    TRANSFER_MAX_FILE_RETRIES);

                            /* Backoff: let WiFi channel settle before retransmit */
                            k_msleep(CONFIG_CLIP_UDP_NACK_BACKOFF_MS * file_retry);

                            if (!transfer_link_ready()) {
                                break;
                            }
                            /* Selective-repeat: retransmit only the frames the
                             * client reported missing in the NACK bitmap. Falls
                             * back to whole-file retransmit if the transport
                             * can't (or the client sent no bitmap). */
                            bool did_selective = false;
                            if (current_transport && current_transport->ops &&
                                current_transport->ops->repair_missing) {
                                int sr = current_transport->ops->repair_missing(
                                    &transfer_file,
                                    current_transfer.total_bytes, repair_pace, file_offset());
                                if (sr < 0) {
                                    break;  /* fatal send error */
                                }
                                did_selective = (sr > 0);
                            }

                            if (!did_selective) {
                                /* Whole-file retransmit (legacy / no bitmap). */
                                if (fs_seek(&transfer_file, file_offset(), FS_SEEK_SET) != 0) {
                                    LOG_ERR("Cannot rewind file for retransmit");
                                    break;
                                }
                                current_transfer.bytes_transferred = file_offset();
                                frame_scan = resume_prefix.scan;

                                /* Resend FILE_START (will reset transport file state) */
                                if (send_file_ready_event(current_transfer.session_id,
                                                          last_transferred_file,
                                                          current_transfer.total_bytes) < 0) {
                                    break;
                                }

                                /* Resend all chunks */
                                bool chunk_error = false;
                                while (transfer_thread_running &&
                                       current_transfer.state == TRANSFER_STATE_TRANSMITTING) {
                                    ret = transfer_send_chunk();
                                    if (ret == -EOF) {
                                        break;
                                    } else if (ret < 0) {
                                        chunk_error = true;
                                        break;
                                    }
                                    /* Pace the retransmit: the link just
                                     * dropped frames, so don't re-blast at
                                     * full speed — give the phone time to
                                     * drain each burst. */
                                    if (CONFIG_CLIP_UDP_REPAIR_PACE_US > 0) {
                                        k_usleep(CONFIG_CLIP_UDP_REPAIR_PACE_US);
                                    }
                                }

                                if (chunk_error) {
                                    break;
                                }
                            }

                            /* Resend FILE_END and wait for FILE_ACK */
                            file_ret = send_file_complete_event(last_transferred_file);
                            if (file_ret == 0) {
                                file_ok = true;
                            } else if (file_ret != -EAGAIN) {
                                /* -ETIMEDOUT or other fatal error */
                                break;
                            }
                        }

                        if (!file_ok) {
                            LOG_ERR("retransmit fail after %d retries", file_retry);
                            fs_close(&transfer_file);
                            transfer_file_open = false;
                            current_transfer.state = TRANSFER_STATE_ERROR;
                            send_transfer_complete_once(current_transfer.session_id,
                                                         (int)current_transfer.synced_files);
                            transfer_cleanup();
                            break;
                        }

                        LOG_INF("retransmit OK attempt %d", file_retry + 1);
                    } else if (file_ret < 0) {
                        /* -ETIMEDOUT or other error */
                        LOG_ERR("FILE_END failed: %d", file_ret);
                        fs_close(&transfer_file);
                        transfer_file_open = false;
                        current_transfer.state = TRANSFER_STATE_ERROR;
                        send_transfer_complete_once(current_transfer.session_id,
                                                     (int)current_transfer.synced_files);
                        transfer_cleanup();
                        break;
                    }

                    /* Keep the v1 DONE position independent of deletion eligibility. */
                    if (opus_frames_complete(&frame_scan)) {
                        note_completed_file(&current_transfer.completed_first,
                                            &current_transfer.completed_last,
                                            (uint32_t)atoi(last_transferred_file));
                    } else {
                        LOG_WRN("Incomplete framing in %s, keeping unsynced", last_transferred_file);
                    }
                    current_transfer.synced_files = current_transfer.file_index;

                    /* Close file */
                    fs_close(&transfer_file);
                    transfer_file_open = false;
                    memset(&current_transfer.current_file, 0, sizeof(current_transfer.current_file));
                    break;
                } else if (ret == -ENOTCONN || ret == -EIO) {
                    /* Connection error, cancel transfer */
                    LOG_INF("conn err in send: %d", ret);
                    /* Close file if open */
                    if (transfer_file_open) {
                        fs_close(&transfer_file);
                        transfer_file_open = false;
                    }
                    /* Do NOT increment synced_files - file was not completed */
                    current_transfer.state = TRANSFER_STATE_ERROR;
                    send_transfer_complete_once(current_transfer.session_id,
                                                 (int)current_transfer.synced_files);
                    transfer_cleanup();
                    break;
                } else {
                    /* Any other error (e.g. -ETIMEDOUT): close file and exit transfer */
                    LOG_ERR("send err: %d, abort", ret);
                    if (transfer_file_open) {
                        fs_close(&transfer_file);
                        transfer_file_open = false;
                    }
                    current_transfer.state = TRANSFER_STATE_ERROR;
                    send_transfer_complete_once(current_transfer.session_id,
                                                 (int)current_transfer.synced_files);
                    transfer_cleanup();
                    break;
                }
            }

            /* Update progress */
            if (current_transfer.total_bytes > 0) {
                current_transfer.progress_percent =
                    (uint8_t)((current_transfer.bytes_transferred * 100) / current_transfer.total_bytes);
            }
        }
    }

    LOG_DBG("Transfer thread exiting");
}

static int transfer_next_file(void)
{
    char filepath[128];
    struct fs_dirent entry;
    int ret;

    /* If specific filename is set, use it directly */
    if (current_transfer.current_file[0] != '\0') {
        uint32_t file_num = (uint32_t)atoi(current_transfer.current_file);
        ret = build_transfer_path(filepath, sizeof(filepath),
                                  current_transfer.session_id,
                                  file_num > 0 ? file_num : 1);
        if (ret != 0) {
            return ret;
        }
        goto open_file;
    }

    /* Generate next filename from file number */
    uint32_t file_num = current_transfer.file_index + 1;

    if (current_transfer.continuous) {
        /* ========================================
         * CONTINUOUS MODE: Session is being recorded
         * ========================================
         * - Wait for files to be written
         * - Wait for new files to appear
         * - Detect recording stop to end transfer
         */
        generate_filename(file_num, current_transfer.current_file);
        ret = build_transfer_path(filepath, sizeof(filepath),
                                  current_transfer.session_id, file_num);
        if (ret != 0) {
            return ret;
        }

        /* Check if file exists */
        if (fs_stat(filepath, &entry) != 0) {
            /* File doesn't exist yet - wait for it (recording in progress) */
            int wait_count = 0;
            while (wait_count < 600) {  /* Wait up to 5 minutes (600 * 500ms) */
                /* Check if file appeared */
                if (fs_stat(filepath, &entry) == 0) {
                    LOG_INF("Found new file: %s", current_transfer.current_file);
                    goto wait_for_write;
                }

                /* Check if recording stopped - if so, no more files coming */
                if (!audio_is_recording() && wait_count > 4) {
                    /* Check if next file exists (skip missing files) */
                    uint32_t next_num = file_num + 1;
                    char next_name[16];
                    char next_filepath[128];
                    generate_filename(next_num, next_name);
                    ret = build_transfer_path(next_filepath, sizeof(next_filepath),
                                              current_transfer.session_id, next_num);
                    if (ret != 0) {
                        return ret;
                    }
                    if (fs_stat(next_filepath, &entry) == 0) {
                        LOG_WRN("File missing: %s, skipping", current_transfer.current_file);
                        current_transfer.file_index = file_num;
                        current_transfer.current_file[0] = '\0';
                        return -EAGAIN;
                    }
                    LOG_INF("rec stopped, ending xfer");
                    return -ENOENT;
                }

                /* Check if still connected */
                if (!transfer_link_ready()) {
                    LOG_INF("tp disconnected");
                    return -ENOTCONN;
                }

                /* Check if transfer was canceled */
                if (current_transfer.state != TRANSFER_STATE_TRANSMITTING) {
                    LOG_INF("xfer canceled");
                    return -ECANCELED;
                }

                /* Wait for file closed signal with timeout */
                struct k_sem *file_closed_sem = storage_get_file_closed_sem();
                if (file_closed_sem &&
                    k_sem_take(file_closed_sem, K_MSEC(500)) == 0) {
                    /* File closed signal received, check if it's our file */
                    if (fs_stat(filepath, &entry) == 0) {
                        LOG_INF("File ready: %s", current_transfer.current_file);
                        goto wait_for_write;
                    }
                }
                wait_count++;
            }

            LOG_DBG("Timeout waiting for file");
            return -ENOENT;
        }

wait_for_write:
        /* Wait for file to finish writing using semaphore */
        while (storage_file_is_writing(current_transfer.session_id,
                                        current_transfer.current_file)) {
            if (!transfer_link_ready()) {
                LOG_INF("transport gone during write");
                current_transfer.current_file[0] = '\0';
                return -ENOTCONN;
            }
            if (atomic_get(&transfer_cancel_requested)) {
                LOG_INF("xfer canceled while waiting for write");
                return -ECANCELED;
            }
            /* Use semaphore with timeout instead of busy polling */
            struct k_sem *file_closed_sem = storage_get_file_closed_sem();
            if (file_closed_sem) {
                k_sem_take(file_closed_sem, K_MSEC(100));
            } else {
                k_sleep(K_MSEC(100));
            }
        }

    } else {
        /* ========================================
         * NORMAL MODE: Session is complete
         * ========================================
         * - Just read files in sequence
         * - No waiting for writes
         */
        generate_filename(file_num, current_transfer.current_file);
        ret = build_transfer_path(filepath, sizeof(filepath),
                                  current_transfer.session_id, file_num);
        if (ret != 0) {
            return ret;
        }

        /* Check if file exists */
        if (fs_stat(filepath, &entry) != 0) {
            /* Check if we've passed the expected file count */
            if (current_transfer.total_files > 0 &&
                file_num > current_transfer.total_files) {
                LOG_INF("all files sent");
                return -ENOENT;
            }

            /* File missing in sequence — skip and try next */
            LOG_WRN("File missing: %s, skipping", current_transfer.current_file);
            current_transfer.file_index = file_num;  /* Advance past missing file */
            current_transfer.current_file[0] = '\0';  /* Clear so next call generates new filename */
            /* Safety: stop at total_files + 10 missing files */
            if (file_num > current_transfer.total_files + 10) {
                LOG_INF("too many missing files, stopping at %u", file_num);
                return -ENOENT;
            }
            return -EAGAIN;
        }

        /* Check if we've transferred all files */
        if (current_transfer.total_files > 0 &&
            file_num > current_transfer.total_files) {
            LOG_INF("All files transferred");
            return -ENOENT;
        }
    }

open_file:
    /* Verify file exists and get size */
    if (fs_stat(filepath, &entry) != 0) {
        LOG_WRN("File not found: %s", filepath);
        current_transfer.current_file[0] = '\0';
        return -ENOENT;
    }

    /* Skip very small files (might still be flushing) */
    int retry_count = 0;
    while (entry.size <= 100 && retry_count < 10) {
        k_sleep(K_MSEC(100));
        if (fs_stat(filepath, &entry) != 0) {
            return -ENOENT;
        }
        retry_count++;
    }

    /* Open file */
    fs_file_t_init(&transfer_file);
    ret = fs_open(&transfer_file, filepath, FS_O_READ);
    if (ret != 0) {
        LOG_ERR("File open failed: %s (%d)", filepath, ret);
        current_transfer.current_file[0] = '\0';
        return ret;
    }

    /* Skip zero-byte files without changing the card. The old
     * -ENOENT told the caller "session complete" -> the app received
     * TRANSFER_DONE with zero files and re-issued DOWNLOAD forever.
     * -EAGAIN is the existing "skipped, try next immediately" path. */
    if (entry.size == 0) {
        LOG_DBG("Empty file skipped: %s", current_transfer.current_file);
        fs_close(&transfer_file);
        current_transfer.current_file[0] = '\0';
        current_transfer.file_index++;
        return -EAGAIN;
    }

    current_transfer.file_index++;
    transfer_file_open = true;
    current_transfer.total_bytes = entry.size;
    current_transfer.bytes_transferred = file_offset();
    if (file_offset()) {
        if (file_offset() >= entry.size || fs_seek(&transfer_file, file_offset(), FS_SEEK_SET)) {
            fs_close(&transfer_file);
            transfer_file_open = false;
            current_transfer.file_index--;
            return -EIO;
        }
        frame_scan = resume_prefix.scan;
    }
    file_transfer_start_ms = k_uptime_get();

    LOG_INF("sending: %s (%u KB)", current_transfer.current_file, (uint32_t)entry.size/1024);
    ret = send_file_ready_event(current_transfer.session_id, current_transfer.current_file,
                                entry.size);
    if (ret < 0) {
        fs_close(&transfer_file);
        transfer_file_open = false;
        current_transfer.file_index--;
        current_transfer.current_file[0] = '\0';
        return -EIO;
    }
    return 0;
}

/* Validate both initial reads and whole-file retransmissions against
 * the size advertised in FILE_START. A short positive read is legal. */
static bool transfer_read_valid(uint64_t sent, uint64_t expected, size_t bytes)
{
    if (sent > expected) {
        return false;
    }
    return bytes ? bytes <= expected - sent : sent == expected;
}

static int transfer_send_chunk(void)
{
    ssize_t bytes_read;
    int ret;
    int64_t t0, t_read, t_send;

    if (!transfer_file_open) {
        LOG_ERR("File not open!");
        return -EIO;
    }

    if (!current_transport || !current_transport->ops || !current_transport->ops->send_file_data) {
        LOG_ERR("No transport available for sending");
        return -ENOTCONN;
    }

    /* Read chunk from file into static buffer */
    t0 = k_uptime_get();
    bytes_read = fs_read(&transfer_file, chunk_buffer, CONFIG_CLIP_TRANSFER_CHUNK_SIZE);
    t_read = k_uptime_get() - t0;

    if (bytes_read < 0) {
        LOG_ERR("File read error: %zd", bytes_read);
        return bytes_read;
    }

    /* Do not request an ACK for a truncated or growing segment. */
    if (!transfer_read_valid(current_transfer.bytes_transferred,
                             current_transfer.total_bytes, (size_t)bytes_read)) {
        LOG_ERR("File size changed during transfer");
        return -EIO;
    }
    if (bytes_read == 0) {
        /* End of file */
        LOG_DBG("End of file: %u bytes", (unsigned int)current_transfer.bytes_transferred);
        return -EOF;
    }

    /* Offset zero covers both a new file and a full rewind. */
    if (!current_transfer.bytes_transferred) {
        frame_scan = (struct opus_frame_scan){0};
    }
    scan_opus_chunk(&frame_scan, chunk_buffer, (size_t)bytes_read);

    /* Send via the transport that initiated this transfer */
    t0 = k_uptime_get();
    if (!transfer_link_ready()) {
        return -ENOTCONN;
    }
    ret = current_transport->ops->send_file_data(chunk_buffer, bytes_read);
    t_send = k_uptime_get() - t0;

    if (ret < 0) {
        LOG_ERR("Transport send error: %d", ret);
        return ret;
    }

    chunk_count++;

    /* Only increment bytes_transferred if send actually succeeded */
    current_transfer.bytes_transferred += bytes_read;

    return 0;
}

static int send_file_ready_event(const char *session_id, const char *filename, uint64_t size)
{
    if (!transfer_link_ready() || !current_transport->ops->send_file_start) {
        return -ENOTCONN;
    }
    return current_transport->ops->send_file_start(session_id, filename, (uint32_t)size,
                                                    file_offset() ? resume_prefix.crc : 0);
}

static int send_file_complete_event(const char *filename)
{
    if (!filename || filename[0] == '\0') {
        LOG_DBG("file_complete: empty filename");
        return -EINVAL;
    }

    if (!transfer_link_ready()) {
        return -ENOTCONN;
    }

    if (current_transport->ops->send_file_end) {
        return current_transport->ops->send_file_end(filename);
    }

    return 0;
}


static void send_transfer_complete_once(const char *session_id, int file_count)
{
	if (atomic_get(&transfer_complete_sent)) {
		LOG_DBG("transfer_complete dup, skip");
		return;
	}

	if (!session_id || session_id[0] == '\0') {
		LOG_DBG("transfer_complete: empty sid");
		return;
	}

	/* Save synced count to session.json */
	if (current_transfer.completed_first) {
		int rc = transfer_set_synced_files(session_id, current_transfer.completed_first,
		                                   current_transfer.completed_last);
		if (rc != 0) {
			/* v1 DONE describes delivery only. Report persistence separately. */
			LOG_ERR("Sync progress not saved: %d", rc);
			ble_notify_event("storage", "sync_error");
		}
	}

	if (transfer_link_ready() && current_transport->ops->send_transfer_done) {
		current_transport->ops->send_transfer_done(session_id, file_count);
	}

	LOG_INF("xfer done: %s files=%d", session_id, file_count);
	atomic_set(&transfer_complete_sent, 1);
}

static void transfer_cleanup(void)
{
	k_mutex_lock(&transfer_cleanup_mutex, K_FOREVER);

	/* Restore display icon from transfer to arrow */
	display_set_transferring(false);

	clip_cpu_boost_release();

	/* Refresh BLE inactivity timer so it doesn't expire immediately
	 * after a long transfer (or paused transfer that was canceled)
	 */
	ble_activity_refresh();

	if (transfer_file_open) {
		fs_close(&transfer_file);
		transfer_file_open = false;
	}

	/* synced count already saved in send_transfer_complete_once() */

	/* Reset state */
	current_transfer.state = TRANSFER_STATE_IDLE;
	memset(&current_transfer.current_file, 0, sizeof(current_transfer.current_file));
	memset(current_transfer.session_id, 0, sizeof(current_transfer.session_id));
	current_transfer.file_index = 0;
	current_transfer.total_files = 0;
	current_transfer.synced_files = 0;
	current_transfer.bytes_transferred = 0;
	current_transfer.total_bytes = 0;
	current_transfer.progress_percent = 0;
	atomic_set(&transfer_pause_requested, 0);
	atomic_set(&transfer_cancel_requested, 0);
	atomic_set(&transfer_complete_sent, 0);

	k_mutex_unlock(&transfer_cleanup_mutex);
}
