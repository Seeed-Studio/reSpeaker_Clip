/*
 * Copyright (c) 2025 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/storage/disk_access.h>
#include <zephyr/fs/fs.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/pm/device.h>
#include <zephyr/settings/settings.h>
#include <ff.h>
#include <zephyr/logging/log.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>

#include "storage.h"
#include "transfer.h"
#include "audio.h"
#include "opus_frame_scan.h"

LOG_MODULE_REGISTER(storage, LOG_LEVEL_INF); /* flash budget: DBG kept for audio/wifi only (SN page budget) */

BUILD_ASSERT(IS_ENABLED(CONFIG_FS_FATFS_REENTRANT),
             "FatFs must be reentrant: audio, AT, transfer and log threads share /SD:");

/* SD Card and File System */
static FATFS fat_fs;
static struct fs_mount_t mp = {
    .type = FS_FATFS,
    .fs_data = &fat_fs,
    .mnt_point = "/SD:",
    .flags = FS_MOUNT_FLAG_NO_FORMAT,
};
static bool sd_mounted = false;
static bool sd_powered = false;
/* A delete walk over the whole card (AT+GC, AT+PURGE) is running: the idle
 * power-off must not unmount the card under it. A walk takes about a quarter
 * of a second per session, so a full card outlasts the idle delay. volatile:
 * set on the AT thread, read on the workqueue. */
static volatile bool card_walk_active = false;

/* Holders of the card, and how long the last mount counts as a use: the idle
 * power-off leaves the card alone while either says so. An AT command holds
 * the card for its whole run (at_server). The lease covers the callers that
 * only mount (storage_ensure_mounted) and then work without a state of their
 * own: a recording start between the mount and the moment the machine says
 * RECORDING. Both are read under sd_lifecycle_mutex. */
static atomic_t sd_holds;
#define SD_USE_LEASE_MS 3000
static int64_t sd_lease_until_ms;

/* Retry only after a full power cycle. A board with a slower rail gets
 * a longer powered settling interval, not just longer time without power. */
static const uint16_t sd_settle_ms[] = {100, 250, 500};
/* Protected by sd_lifecycle_mutex. Warm accesses preserve the last wake. */
static uint32_t last_mount_ms;
static uint8_t last_mount_attempts;
static int last_mount_error;
static int mount_card(bool boot, bool refresh);

/* A buffered frame says nothing about media health. Only a successful
 * power-down clears a recording I/O fault. */
static atomic_t sd_fault;

bool storage_recovery_pending(void)
{
    return atomic_get(&sd_fault) != 0;
}

static bool sd_full = false;     /* latched on write failure; cleared when free space recovers */

/* SD power-gating handles: LDO2 rail, SPI4 bus, and CS pin parking */
static const struct device *const sd_ldo2 = DEVICE_DT_GET(DT_NODELABEL(npm1300_ldo2));
static const struct device *const sd_spi4 = DEVICE_DT_GET(DT_NODELABEL(spi4));
static const struct device *const sd_gpio0 = DEVICE_DT_GET(DT_NODELABEL(gpio0));
#define STORAGE_SD_CS_PIN 9

/* Serialize SD power lifecycle vs concurrent AT/recording access */
static K_MUTEX_DEFINE(sd_lifecycle_mutex);

/* Activity callback: re-arms the idle power-off timer (set by clip_event) */
static storage_activity_cb_t sd_activity_cb;

static void storage_note_sd_result(int rc)
{
    if ((rc == -EIO || rc == -ENODEV || rc == -ETIMEDOUT || rc == -ENOMEDIUM) &&
        atomic_cas(&sd_fault, 0, rc)) {
        LOG_WRN("SD error %d, waiting for safe idle power-down", rc);
        if (sd_activity_cb) {
            sd_activity_cb();
        }
    }
}

/* Busy callback: returns true if SD must not be powered off (checked under lock) */
static storage_busy_cb_t sd_busy_cb;

/* Base path for recordings */
#define STORAGE_BASE_PATH "/SD:/REC"

/* Write buffer for efficient SD card operations */
static uint8_t write_buffer[CONFIG_CLIP_STORAGE_CHUNK_SIZE];
static uint32_t buffer_pos = 0;
/* A short write already advanced the file cursor. Never replay its prefix. */
static int pending_write_error;
static bool segment_failed;
static struct fs_file_t *current_file_ptr = NULL;

enum session_write { SESSION_ROLLOVER, SESSION_STOPPED, SESSION_RECOVERED };
static uint32_t closed_frames;

/* Publish the FAT length at complete packet boundaries. The SD writer
 * owns the handle throughout, including during this synchronous flush. */
#define RECORDING_SYNC_FRAMES (3000U / AUDIO_FRAME_MS)
/* Keep statvfs near its previous 10 s cadence, on a synced frame. */
#define RECORDING_SPACE_FRAMES (3U * RECORDING_SYNC_FRAMES)

/* Statistics */
static uint32_t total_chunks = 0;
static uint64_t total_bytes = 0;
static uint32_t free_space_mb = 0;
static uint32_t sd_total_mb = 0;
static uint64_t session_bytes_base = 0;  /* total_bytes at session start */

/* Current recording session */
static char current_session_id[STORAGE_SESSION_ID_LEN] = {0};

/* Set before the first mkdir of a new session, cleared only after
 * current_session_id is published or the start is rolled back. Automatic
 * GC/delete must refuse while set: files:0 + no audio looks empty. */
static atomic_t session_creating = ATOMIC_INIT(0);

/* Last cleanup's breakdown (set by storage_cleanup_empty, read by AT+GC). */
static int gc_removed_empty;
static int gc_removed_synced;

/* Serialize directory create/unlink against the empty-bucket GC. */
static K_MUTEX_DEFINE(recdir_mutex);

/* Track current writing file for transfer coordination */
static char writing_session[STORAGE_SESSION_ID_LEN] = {0};
static char writing_filename[STORAGE_FILENAME_MAX_LEN] = {0};

/* Semaphore to signal when a file is closed and ready for transfer */
static K_SEM_DEFINE(file_closed_sem, 0, 1);

/* Mutex to serialize session.json read-modify-write across threads */
static K_MUTEX_DEFINE(session_json_mutex);

/* Persisted "untransferred audio exists" flag - the indicator's fast
 * path. Recording start sets it; a bounded newest-first verification walk
 * (only while it is true, e.g. after a transfer completes) clears it.
 * Boot reads the flag instead of scanning the card. Worst-case drift is
 * conservative (flag stays true until the next verification). */
/* v2: the v1 key was poisoned by the 3-byte-read scan bug (interim test
 * builds only) — a fresh key forces the one-time boot seed scan, which
 * now reads correctly and converges the flag to card truth. */
#define UNSYNCED_KEY "storage/unsynced2"
static bool unsynced_cached;
static bool unsynced_loaded;

static int unsynced_settings_set(const char *key, size_t len,
                                 settings_read_cb read_cb, void *cb_arg)
{
    uint8_t val;

    ARG_UNUSED(key);
    if (len != sizeof(val)) {
        return -EINVAL;
    }
    if (read_cb(cb_arg, &val, sizeof(val)) != sizeof(val)) {
        return -EIO;
    }
    unsynced_cached = val != 0;
    unsynced_loaded = true;
    return 0;
}
SETTINGS_STATIC_HANDLER_DEFINE(unsynced, UNSYNCED_KEY, NULL,
                               unsynced_settings_set, NULL, NULL);

/* Persistence is DEFERRED to the system workqueue: storage_create_session
 * calls this inside the recording-start SD burst, and a
 * synchronous LittleFS write (~100-300 ms) there stalled the pipeline past
 * the DMIC starvation threshold at every start. RAM flag is immediate
 * (indicator semantics unchanged); coalesced write follows. Drift window:
 * a power cut before the deferred write persists loses one flag update —
 * the next verification walk self-heals it (conservative direction). */
static struct k_work_delayable unsynced_save_work_d;

static void unsynced_save_work_handler(struct k_work *w)
{
    uint8_t val = unsynced_cached ? 1U : 0U;
    int rc = settings_save_one(UNSYNCED_KEY, &val, sizeof(val));

    ARG_UNUSED(w);
    if (rc != 0) {
        LOG_WRN("unsynced flag save %d", rc);
    }
}

static void storage_set_unsynced(bool v)
{
    if (unsynced_loaded && unsynced_cached == v) {
        return; /* unchanged - no write at all */
    }
    unsynced_cached = v;
    unsynced_loaded = true;
    /* Delayed, not just deferred: the write shares the global fs mutex
     * with the SD burst, so an immediate workqueue write still puts the
     * audio thread behind it inside the recording-start window. 3 s
     * clears the start burst (and the first 4 KiB flush). */
    k_work_reschedule(&unsynced_save_work_d, K_SECONDS(3));
}

/* Shared session-id window for has_unsynced/sweep — 1 KiB in .bss, NOT on
 * the caller's stack: storage_has_unsynced_sessions() runs on the TRANSFER
 * thread (transfer cleanup) whose 4 KiB stack overflowed with a local
 * ids[64][16] + get_session_info frame — silent memory corruption, device
 * froze on "phone connects and syncs". */
static K_MUTEX_DEFINE(session_scan_mutex);
static char session_scan_ids[64][16];

/* Internal functions */
static int update_free_space(void);
static int create_marks_file(const char *path);
static int create_session_json(const char *path, const char *session_id,
                               uint8_t channels, uint32_t sample_rate,
                               const char *mode);
static int update_session_json(const char *session_id, uint32_t duration_sec,
                               uint32_t chunk_count, uint64_t session_bytes, enum session_write state);
static int flush_write_buffer(void);
static bool delete_dir_contents(const char *dir_path);
static void prune_empty_parents(const char *session_id);
static bool session_is_metadata_only(const char *session_id);
static void prune_empty_time_buckets(void);
static int validate_session_id(const char *session_id);
static int scan_session_ids(char ids[][16], int max_ids, int *total, const char *before);
static bool scan_unsynced_newest(void);

static int storage_path_format(char *path, size_t path_size, const char *fmt, ...)
{
    va_list ap;
    int written;

    if (!path || path_size == 0) {
        return -EINVAL;
    }

    va_start(ap, fmt);
    written = vsnprintf(path, path_size, fmt, ap);
    va_end(ap);

    if (written < 0 || (size_t)written >= path_size) {
        path[0] = '\0';
        return -ENAMETOOLONG;
    }

    return 0;
}

static int build_bucket_dir(const char *session_id, char *path, size_t path_size)
{
    if (validate_session_id(session_id) != 0) {
        return -EINVAL;
    }

    return storage_path_format(path, path_size, "%s/%.8s/%.2s/%.2s",
                               STORAGE_BASE_PATH, session_id, session_id + 8,
                               session_id + 10);
}

static int build_bucket_session_dir(const char *session_id, char *path,
                                    size_t path_size)
{
    char bucket_dir[STORAGE_PATH_MAX];
    int rc;

    rc = build_bucket_dir(session_id, bucket_dir, sizeof(bucket_dir));
    if (rc != 0) {
        return rc;
    }
    return storage_path_format(path, path_size, "%s/%.2s", bucket_dir,
                               session_id + 12);
}

static int build_session_metadata_path(const char *session_id, char *path,
                                       size_t path_size)
{
    char dir[STORAGE_PATH_MAX];
    int rc;

    rc = build_bucket_session_dir(session_id, dir, sizeof(dir));
    if (rc != 0) {
        return rc;
    }
    return storage_path_format(path, path_size, "%s/session.json", dir);
}

static int build_marks_path(const char *session_id, char *path,
                            size_t path_size)
{
    char dir[STORAGE_PATH_MAX];
    int rc;

    rc = build_bucket_session_dir(session_id, dir, sizeof(dir));
    if (rc != 0) {
        return rc;
    }
    return storage_path_format(path, path_size, "%s/marks.bin", dir);
}

int storage_build_chunk_path(const char *session_id, uint32_t chunk_index,
                             char *path, size_t path_size)
{
    char dir[STORAGE_PATH_MAX];
    int rc;

    if (chunk_index == 0 || validate_session_id(session_id) != 0) {
        return -EINVAL;
    }

    rc = build_bucket_session_dir(session_id, dir, sizeof(dir));
    if (rc != 0) {
        return rc;
    }
    return storage_path_format(path, path_size, "%s/%u/%04u.opus", dir,
                               (chunk_index - 1) /
                               CONFIG_CLIP_STORAGE_FILES_PER_GROUP,
                               chunk_index);
}

int storage_build_session_metadata_path(const char *session_id,
                                        char *path, size_t path_size)
{
    return build_session_metadata_path(session_id, path, path_size);
}

static int ensure_directory(const char *path)
{
    struct fs_dirent entry;
    int rc = fs_stat(path, &entry);

    if (rc == 0) {
        return entry.type == FS_DIR_ENTRY_DIR ? 0 : -ENOTDIR;
    }

    if (rc != -ENOENT) {
        return rc;
    }
    rc = fs_mkdir(path);
    return (rc == 0 || rc == -EEXIST) ? 0 : rc;
}

static int ensure_bucket_directories(const char *session_id)
{
    char path[STORAGE_PATH_MAX];
    char session_dir[STORAGE_PATH_MAX];
    int rc;

    rc = storage_path_format(path, sizeof(path), "%s/%.8s", STORAGE_BASE_PATH,
                             session_id);
    if (rc != 0 || (rc = ensure_directory(path)) != 0) {
        return rc;
    }
    rc = storage_path_format(path, sizeof(path), "%s/%.8s/%.2s",
                             STORAGE_BASE_PATH, session_id, session_id + 8);
    if (rc != 0 || (rc = ensure_directory(path)) != 0) {
        return rc;
    }
    rc = build_bucket_dir(session_id, path, sizeof(path));
    if (rc != 0) {
        return rc;
    }
    rc = ensure_directory(path);
    if (rc != 0) {
        return rc;
    }
    rc = build_bucket_session_dir(session_id, session_dir, sizeof(session_dir));
    if (rc != 0) {
        return rc;
    }
    rc = ensure_directory(session_dir);
    if (rc != 0) {
        return rc;
    }
    /* The "0" group is created lazily by
     * ensure_time_bucket_chunk_directory() on the first chunk. Creating it
     * here left SS/0 behind for every zero-file/aborted recording. */
    return 0;
}

static int ensure_time_bucket_chunk_directory(const char *session_id,
                                              uint32_t chunk_index)
{
    char session_dir[STORAGE_PATH_MAX];
    char group_dir[STORAGE_PATH_MAX];
    int rc;

    rc = build_bucket_session_dir(session_id, session_dir, sizeof(session_dir));
    if (rc != 0) {
        return rc;
    }
    rc = storage_path_format(group_dir, sizeof(group_dir), "%s/%u", session_dir,
                             (chunk_index - 1) /
                             CONFIG_CLIP_STORAGE_FILES_PER_GROUP);
    if (rc != 0) {
        return rc;
    }
    return ensure_directory(group_dir);
}

int storage_init(void)
{
    /* A failed boot mount may recover at the first recording. Set up
     * deferred persistence even if the card isn't ready at boot. */
    k_work_init_delayable(&unsynced_save_work_d, unsynced_save_work_handler);
    settings_load_subtree("storage");
    int rc = mount_card(true, false);
    if (!rc && !unsynced_loaded) {
        (void)storage_has_unsynced_sessions();
    }
    return rc;
}

/* On-demand cleanup (AT+GC): sweep metadata-only leftovers and prune
 * empty time buckets. Runs in the caller's (AT server) thread; refuses
 * while an audio file is open. App-level busyness (recording, transfer,
 * MSC, OTA) is checked by the AT layer before calling. */
int storage_cleanup_empty(int *removed_out)
{
    int removed;

    if (!sd_mounted) {
        return -ENODEV;
    }
    {
        char ws[STORAGE_SESSION_ID_LEN], wf[STORAGE_FILENAME_MAX_LEN];

        if (storage_get_writing_file(ws, wf, sizeof(ws), sizeof(wf))) {
            return -EBUSY;
        }
    }

    card_walk_active = true;
    removed = storage_sweep_empty_sessions();
    prune_empty_time_buckets();
    card_walk_active = false;

    /* Synced sessions may have been reclaimed — converge the untransferred
     * indicator with the bounded newest-first verification walk. */
    if (unsynced_cached && !audio_is_recording()) {
        (void)storage_has_unsynced_sessions();
    }

    if (removed_out) {
        *removed_out = removed;
    }
    return 0;
}

void storage_gc_breakdown(int *empty_out, int *synced_out)
{
    if (empty_out) {
        *empty_out = gc_removed_empty;
    }
    if (synced_out) {
        *synced_out = gc_removed_synced;
    }
}

int storage_purge_all(int *purged_out, int *failed_out)
{
    int purged = 0;
    int failed = 0;
    int err = 0;
    int n;

    if (!sd_mounted) {
        return -ENODEV;
    }

    /* Every session, synced or not — unlike the sweep, which keeps the
     * unsynced ones. Only the AT thread calls this, after refusing while a
     * recording or a transfer owns the card, so there is no writer to
     * check for. The id window holds 64, so keep listing until a pass
     * finds nothing; a pass where every delete failed would repeat
     * forever, so that is where it stops. */
    card_walk_active = true;
    k_mutex_lock(&session_scan_mutex, K_FOREVER);
    do {
        n = storage_list_session_ids(session_scan_ids,
                                     ARRAY_SIZE(session_scan_ids));
        if (n < 0) {
            err = n;
            break;
        }
        failed = 0;
        for (int i = 0; i < n; i++) {
            if (storage_delete_session(session_scan_ids[i]) == 0) {
                purged++;
            } else {
                failed++;
            }
        }
    } while (n > 0 && failed == 0);
    k_mutex_unlock(&session_scan_mutex);
    prune_empty_time_buckets();
    card_walk_active = false;

    if (err) {
        return err;
    }

    if (unsynced_cached && !audio_is_recording()) {
        (void)storage_has_unsynced_sessions();
    }

    if (purged_out) {
        *purged_out = purged;
    }
    if (failed_out) {
        *failed_out = failed;
    }
    return 0;
}

int storage_cleanup(void)
{
    int rc = 0;

    k_mutex_lock(&sd_lifecycle_mutex, K_FOREVER);
    if (sd_mounted)
    {
        rc = fs_unmount(&mp);
        if (rc == 0)
        {
            sd_mounted = false;
        }
        else
        {
            /* Keep sd_mounted set: the volume is still in use, so the
             * caller must not hand it to another owner. */
            LOG_ERR("SD unmount failed: %d", rc);
        }
    }
    k_mutex_unlock(&sd_lifecycle_mutex);
    return rc;
}

/* Power the card up: LDO2 with its settle time, SPI4 out of its sleep pinctrl,
 * CS deselected. The caller holds sd_lifecycle_mutex. */
static int sd_power_up(uint16_t settle_ms)
{
    if (!device_is_ready(sd_ldo2) || !device_is_ready(sd_spi4) ||
        !device_is_ready(sd_gpio0)) {
        return -ENODEV;
    }
    int rc = regulator_enable(sd_ldo2);
    if (rc) {
        return rc;
    }
    sd_powered = true;
    k_msleep(settle_ms);
    rc = pm_device_action_run(sd_spi4, PM_DEVICE_ACTION_RESUME);
    if (rc && rc != -EALREADY && rc != -ENOTSUP && rc != -ENOSYS) {
        return rc;
    }
    return gpio_pin_configure(sd_gpio0, STORAGE_SD_CS_PIN,
                              GPIO_OUTPUT_HIGH | GPIO_ACTIVE_LOW);
}

/* Power the card down all the way: unmount, release every reference the disk
 * layer holds, cut the rail. The forced DEINIT is what makes it final. Without
 * it the release is a count: FatFs takes one disk reference per real mount and
 * gives it back at unmount, but f_mkfs() takes one that nothing balances (after
 * AT+FORMAT the count stood at 3 where 2 is normal), a boot mount retry and
 * a failed disk init can also leave references outstanding. The unmount and a plain
 * DEINIT then only decremented, LDO2 was cut on a card the driver still
 * believed initialised, and every later mount read an uninitialised card and
 * failed until a reboot. The caller holds sd_lifecycle_mutex. */
static int sd_power_down(void)
{
    bool force = true;

    if (sd_mounted) {
        int rc = fs_unmount(&mp);
        if (rc) {
            LOG_ERR("SD unmount failed: %d, leaving power on", rc);
            return rc;
        }
        sd_mounted = false;
    }
    (void)disk_access_ioctl("SD", DISK_IOCTL_CTRL_DEINIT, &force);

    /* Park CS low and cut the rail. ORDER: SPI4 suspend (its sleep pinctrl
     * pulls SCK/MOSI/MISO low) -> park CS low -> cut LDO2, so the unpowered
     * card never sees a high level on any pin. SCK/MOSI/MISO are NOT touched
     * here — the SPI4 sleep pinctrl handles them; reconfiguring them raises
     * leakage (matches tests/suspend_to_ram spi4_suspend()). */
    if (device_is_ready(sd_spi4)) {
        /* Usually already suspended by runtime PM (-EALREADY); explicit call
         * is a safety net guaranteeing the sleep pinctrl is applied. */
        (void)pm_device_action_run(sd_spi4, PM_DEVICE_ACTION_SUSPEND);
    }
    if (device_is_ready(sd_gpio0)) {
        (void)gpio_pin_configure(sd_gpio0, STORAGE_SD_CS_PIN,
                                 GPIO_INPUT | GPIO_PULL_DOWN);
    }
    int rc = regulator_disable(sd_ldo2);
    if (rc) {
        LOG_ERR("SD power down failed: %d", rc);
        return rc;
    }
    sd_powered = false;
    atomic_set(&sd_fault, 0);
    return 0;
}

int storage_idle_poweroff(void)
{
    char ws[STORAGE_SESSION_ID_LEN], wf[STORAGE_FILENAME_MAX_LEN];

    k_mutex_lock(&sd_lifecycle_mutex, K_FOREVER);

    if (!sd_powered) {
        k_mutex_unlock(&sd_lifecycle_mutex);
        return 0;                       /* idempotent */
    }
    /* A card walk, a holder or a use inside the lease: re-evaluated on the
     * next tick. The holder and the lease close the race with a mount that
     * lands on this very tick: this handler was already running and waiting
     * for the lock the resume held, so the resume's own re-arm of the timer
     * could not stop it, and it cut the rail from under the list or the
     * recording start that had just asked for the card. */
    if (card_walk_active || atomic_get(&sd_holds) > 0 ||
        k_uptime_get() < sd_lease_until_ms) {
        k_mutex_unlock(&sd_lifecycle_mutex);
        return -EBUSY;                  /* re-evaluated on the next tick */
    }
    /* Re-check everything UNDER the lock: a recording/transfer/AT that starts
     * between the work handler's unlocked tick and here must not have its FAT
     * FS unmounted and rail cut underneath it (closes the TOCTOU). */
    if (storage_get_writing_file(ws, wf, sizeof(ws), sizeof(wf))) {
        k_mutex_unlock(&sd_lifecycle_mutex);
        return -EBUSY;
    }
    if (sd_busy_cb && sd_busy_cb()) {
        k_mutex_unlock(&sd_lifecycle_mutex);
        return -EBUSY;
    }

    if (sd_mounted && !storage_recovery_pending()) {
        /* Refresh the cached free/total right before unmount so status
         * queries while idle report post-write values (e.g. after a
         * recording), not the pre-write cache. */
        (void)update_free_space();
    }
    int rc = sd_power_down();
    k_mutex_unlock(&sd_lifecycle_mutex);
    return rc;
}

void storage_card_hold(void)
{
    atomic_inc(&sd_holds);
}

void storage_card_release(void)
{
    atomic_dec(&sd_holds);
}

/* The caller owns the lifecycle lock. A successful mount includes a
 * readable recording directory and a fresh capacity measurement. */
static int mount_attempt(uint16_t settle_ms, int attempt)
{
    int64_t start = k_uptime_get();
    int rc = sd_power_up(settle_ms);
    const char *stage = "power";

    if (!rc) {
        stage = "disk";
        rc = disk_access_init("SD");
        if (rc == -ENOTSUP) {
            rc = 0; /* Older disk drivers report already initialized. */
        }
    }
    int64_t disk_ready = k_uptime_get();
    if (!rc) {
        stage = "mount";
        rc = fs_mount(&mp);
    }
    if (!rc) {
        sd_mounted = true;
        stage = "REC";
        rc = ensure_directory(STORAGE_BASE_PATH);
    }
    int64_t fs_ready = k_uptime_get();
    if (!rc) {
        stage = "capacity";
        rc = update_free_space();
    }
    if (rc) {
        LOG_WRN("SD attempt %d failed at %s: %d after %u ms", attempt,
                stage, rc, (uint32_t)(k_uptime_get() - start));
    } else {
        LOG_INF("SD attempt %d: power+disk %u ms, FAT+REC %u ms, capacity %u ms",
                attempt, (uint32_t)(disk_ready - start), (uint32_t)(fs_ready - disk_ready),
                (uint32_t)(k_uptime_get() - fs_ready));
    }
    return rc;
}

static int mount_card(bool boot, bool refresh)
{
    int rc = 0;
    k_mutex_lock(&sd_lifecycle_mutex, K_FOREVER);
    if (sd_mounted && sd_powered) {
        rc = atomic_get(&sd_fault);
        if (!rc && refresh) {
            rc = update_free_space();
            storage_note_sd_result(rc);
        }
        goto out;
    }
    uint32_t started = k_uptime_get_32();
    last_mount_attempts = 0;
    last_mount_error = 0;
    if (sd_powered) {
        rc = sd_power_down();
        if (rc) {
            goto finish_mount;
        }
        k_msleep(100);
    }

    /* Preserve the quick boot attempt followed by the normal wake policy. */
    int attempts = ARRAY_SIZE(sd_settle_ms) + (boot ? 1 : 0);
    for (int i = 0; i < attempts; i++) {
        int index = boot ? i - 1 : i;
        last_mount_attempts++;
        rc = mount_attempt(index < 0 ? 20 : sd_settle_ms[index], i + 1);
        if (!rc) {
            break;
        }
        last_mount_error = rc;
        if (sd_powered) {
            int off_rc = sd_power_down();
            if (off_rc) {
                rc = off_rc;
                break;
            }
        }
        if (i + 1 < attempts) {
            k_msleep(100);
        }
    }
finish_mount:
    last_mount_ms = k_uptime_get_32() - started;
    if (rc) {
        last_mount_error = rc;
    }
out:
    if (!rc) {
        sd_lease_until_ms = k_uptime_get() + SD_USE_LEASE_MS;
    }
    k_mutex_unlock(&sd_lifecycle_mutex);
    return rc;
}

int storage_resume(void)
{
    return mount_card(false, false);
}

static int storage_acquire(bool refresh)
{
    int rc = mount_card(false, refresh);
    if (!rc && sd_activity_cb) {
        sd_activity_cb();
    }
    return rc;
}

int storage_remount(void)
{
    return storage_ensure_mounted();
}

int storage_ensure_mounted(void)
{
    return storage_acquire(false);
}

int storage_prepare_recording(void)
{
    /* Cold mount already queried capacity. Refresh exactly once on a
     * warm start as well, before accepting a new recording. */
    int rc = storage_acquire(true);
    if (rc) {
        return rc;
    }
    return storage_is_full() ? -ENOSPC : 0;
}

bool storage_is_sd_powered(void)
{
    return sd_powered;
}

void storage_set_activity_cb(storage_activity_cb_t cb)
{
    sd_activity_cb = cb;
}

void storage_set_busy_cb(storage_busy_cb_t cb)
{
    sd_busy_cb = cb;
}

bool storage_is_mounted(void)
{
    return sd_mounted;
}

bool storage_is_full(void)
{
    if (sd_full) {
        return true;
    }
    if (sd_total_mb == 0) {
        return false;   /* size unknown — don't block recording */
    }
    /* Full when free% <= (100 - threshold), i.e. usage >= threshold */
    return (free_space_mb * 100U) <= ((100U - CONFIG_CLIP_STORAGE_FULL_PERCENT) * sd_total_mb);
}

int storage_get_stats(struct storage_stats *stats)
{
    if (!stats)
    {
        return -EINVAL;
    }

    memset(stats, 0, sizeof(*stats));
    k_mutex_lock(&sd_lifecycle_mutex, K_FOREVER);
    stats->mount_ms = last_mount_ms;
    stats->mount_attempts = last_mount_attempts;
    stats->mount_error = last_mount_error;
    stats->is_mounted = sd_mounted;
    stats->total_chunks = total_chunks;
    stats->total_bytes = total_bytes;

    if (sd_mounted && !storage_recovery_pending())
    {
        storage_note_sd_result(update_free_space());
    }

    /* Report last-known capacity/free even when the card is currently
     * unmounted (idle power-gate). free_space_mb / sd_total_mb survive
     * storage_idle_poweroff (not cleared), and free space does not change
     * while idle, so the cached values are accurate. is_mounted tells the
     * caller whether these are live or cached. Lets status queries
     * (GSTAT free_space, AT+STORAGE) report storage without waking the SD. */
    stats->free_space_mb = free_space_mb;
    stats->total_mb = sd_total_mb;
    k_mutex_unlock(&sd_lifecycle_mutex);

    return 0;
}

/* Session IDs are UTC timestamps: YYYYMMDDHHMMSS. Enforce the complete form
 * because the bucket layout slices it into date/hour/minute path components. */
static int validate_session_id(const char *session_id)
{
    if (!session_id || strlen(session_id) != 14) {
        return -EINVAL;
    }
    for (const char *p = session_id; *p; p++) {
        if (*p < '0' || *p > '9') {
            return -EINVAL;
        }
    }
    return 0;
}

bool storage_session_exists(const char *session_id)
{
    char session_dir[STORAGE_PATH_MAX];
    struct fs_dirent entry;

    /* No mount is attempted: the caller only wants to know. */
    if (!sd_mounted || validate_session_id(session_id) != 0) {
        return false;
    }
    if (build_bucket_session_dir(session_id, session_dir, sizeof(session_dir)) != 0) {
        return false;
    }
    return fs_stat(session_dir, &entry) == 0;
}

int storage_create_session(const char *session_id, uint8_t channels,
                           uint32_t sample_rate, const char *mode)
{
    char metadata_path[STORAGE_PATH_MAX];
    char marks_path[STORAGE_PATH_MAX];
    char session_dir[STORAGE_PATH_MAX];
    struct fs_dirent entry;
    int rc;

    if (!sd_mounted) {
        return -ENODEV;
    }
    if (validate_session_id(session_id) != 0) {
        return -EINVAL;
    }
    if (atomic_get(&session_creating)) {
        return -EBUSY;
    }

    rc = build_bucket_session_dir(session_id, session_dir, sizeof(session_dir));
    if (rc != 0) {
        return rc;
    }
    rc = fs_stat(session_dir, &entry);
    if (rc == 0) {
        /* Never open/truncate an existing session tree. A collision or a
         * leftover must not let a failed start erase real recordings. */
        LOG_WRN("session %s already exists", session_id);
        return -EEXIST;
    }
    if (rc != -ENOENT) {
        storage_note_sd_result(rc);
        return rc;
    }

    /* Publish "creating" before mkdir: GC/delete see a session that has
     * session.json/files:0 but no audio yet. */
    atomic_set(&session_creating, 1);
    k_mutex_lock(&recdir_mutex, K_FOREVER);
    rc = ensure_bucket_directories(session_id);
    k_mutex_unlock(&recdir_mutex);
    if (rc != 0) {
        LOG_ERR("create session bucket: %d", rc);
        goto fail;
    }

    rc = build_session_metadata_path(session_id, metadata_path,
                                     sizeof(metadata_path));
    if (rc == 0) {
        rc = build_marks_path(session_id, marks_path, sizeof(marks_path));
    }
    if (rc != 0) {
        goto fail;
    }

    LOG_DBG("Creating session: %s", session_id);
    rc = create_marks_file(marks_path);
    if (rc != 0) {
        goto fail;
    }
    rc = create_session_json(metadata_path, session_id, channels, sample_rate, mode);
    if (rc != 0) {
        goto fail;
    }

    /* Store current session, then release the creating guard. */
    strncpy(current_session_id, session_id, sizeof(current_session_id) - 1);
    current_session_id[sizeof(current_session_id) - 1] = '\0';
    atomic_set(&session_creating, 0);
    session_bytes_base = total_bytes;
    closed_frames = 0;
    segment_failed = false;

    /* New audio exists -> the untransferred flag goes up immediately
     * (persisted; cleared by the next verification walk). */
    storage_set_unsynced(true);

    return 0;

fail:
    /* The directory was confirmed absent before this call; only this
     * attempt's tree may be removed. */
    atomic_set(&session_creating, 0);
    if (strcmp(current_session_id, session_id) == 0) {
        current_session_id[0] = '\0';
    }
    (void)storage_delete_session(session_id);
    prune_empty_parents(session_id);
    storage_note_sd_result(rc);
    return rc;
}

int storage_close_session(const char *session_id, uint32_t duration_sec,
                          uint32_t chunk_count)
{
    if (!session_id)
    {
        return -EINVAL;
    }

    uint64_t session_bytes = total_bytes - session_bytes_base;

    LOG_INF("session close: %s chunks=%u dur=%us",
            session_id, chunk_count, duration_sec);

    /* Zero audio files (first file create failed and was aborted, or an
     * immediate stop before the first encoded frame): keeping the dir
     * would leave a phantom "untransferred" session forever — session.json
     * is the only thing the scan qualifies sessions by. Remove the tree. */
    if (chunk_count == 0) {
        LOG_DBG("session %s closed with 0 files, removing", session_id);
        if (strcmp(current_session_id, session_id) == 0)
        {
            current_session_id[0] = '\0';
        }
        /* Automatic destructive path: metadata-only sessions only. */
        if (!session_is_metadata_only(session_id)) {
            LOG_WRN("session %s has data, not removing", session_id);
            return 0;
        }
        if (storage_delete_session(session_id) != 0) {
            /* -EBUSY can't happen (current cleared); anything else leaves
             * the dir — the boot sweep finishes the job. */
            LOG_WRN("empty-session remove failed, sweep will retry");
        }
        return 0;
    }

    /* Keep recording:true for the interrupted-session recovery scan. */
    if (segment_failed) {
        current_session_id[0] = '\0';
        /* The failed close already reported the original error. */
        return pending_write_error;
    }

    /* Update session.json with final values */
    int rc = update_session_json(session_id, duration_sec, chunk_count, session_bytes, SESSION_STOPPED);

    storage_note_sd_result(rc);
    /* Clear current session if matching */
    if (strcmp(current_session_id, session_id) == 0)
    {
        current_session_id[0] = '\0';
    }

    return rc;
}

int storage_write_chunk(const char *session_id, uint32_t chunk_index,
                        const uint8_t *data, uint32_t len)
{
    char filepath[STORAGE_PATH_MAX];
    struct fs_file_t file;
    int rc;
    ssize_t written;

    if (!sd_mounted || !data || validate_session_id(session_id) != 0 ||
        chunk_index == 0)
    {
        return -EINVAL;
    }

    if (len == 0)
    {
        return 0;
    }

    rc = ensure_time_bucket_chunk_directory(session_id, chunk_index);
    if (rc != 0) {
        return rc;
    }
    rc = storage_build_chunk_path(session_id, chunk_index, filepath,
                                  sizeof(filepath));
    if (rc != 0) {
        return rc;
    }

    /* Open file for writing */
    fs_file_t_init(&file);
    rc = fs_open(&file, filepath, FS_O_CREATE | FS_O_WRITE);
    if (rc != 0)
    {
        LOG_ERR("create chunk file %s: %d", filepath, rc);
        return rc;
    }

    /* Write data */
    written = fs_write(&file, data, len);
    fs_close(&file);

    if (written != len)
    {
        LOG_ERR("Write incomplete: %zd != %u", written, len);
        sd_full = true;
        return -EIO;
    }

    /* Update statistics */
    total_chunks++;
    total_bytes += len;

    return 0;
}

/* Flush write buffer to SD card */
static int flush_write_buffer(void)
{
    ssize_t written;

    if (pending_write_error) {
        return pending_write_error;
    }
    if (buffer_pos == 0 || !current_file_ptr)
    {
        return 0;
    }

    written = fs_write(current_file_ptr, write_buffer, buffer_pos);
    if (written != buffer_pos)
    {
        LOG_ERR("Buffer flush incomplete: %zd != %u", written, buffer_pos);
        pending_write_error = written < 0 ? (int)written : -ENOSPC;
        sd_full = pending_write_error == -ENOSPC;
        return pending_write_error;
    }

    buffer_pos = 0;
    return 0;
}

/* Check the existing mount only. Never power-cycle an open recording.
 * The reserve leaves room for the final FAT and session metadata writes. */
static int recording_space_status(void)
{
    k_mutex_lock(&sd_lifecycle_mutex, K_FOREVER);
    int rc = update_free_space();
    if (!rc && storage_is_full()) {
        rc = -ENOSPC;
    }
    k_mutex_unlock(&sd_lifecycle_mutex);
    storage_note_sd_result(rc);
    return rc;
}

int storage_create_file(struct storage_file *file, const char *session_id, uint32_t chunk_index)
{
    char filepath[STORAGE_PATH_MAX];
    char filename[32]; /* Just the filename, not full path */
    int rc;

    if (!sd_mounted || !file || validate_session_id(session_id) != 0 ||
        chunk_index == 0)
    {
        return -EINVAL;
    }

    /* Only storage_close_file owns the previous handle. Publish the
     * completed segment count here, including after PAUSE / RESUME. */
    if (current_file_ptr) {
        return -EBUSY;
    }
    if (chunk_index > 1) {
        rc = recording_space_status();
        if (rc) {
            return rc;
        }
        rc = update_session_json(session_id, (uint64_t)closed_frames * AUDIO_FRAME_MS / 1000U,
                                 chunk_index - 1, total_bytes - session_bytes_base,
                                 SESSION_ROLLOVER);
        if (rc != 0) {
            storage_note_sd_result(rc);
            return rc;
        }
    }

    /* Initialize file structure */
    memset(file, 0, sizeof(*file));
    strncpy(file->session_id, session_id, sizeof(file->session_id) - 1);
    file->chunk_index = chunk_index;

    /* Generate filename: 0001.opus (4-digit format) */
    snprintf(filename, sizeof(filename), "%04u.opus", chunk_index);

    rc = ensure_time_bucket_chunk_directory(session_id, chunk_index);
    if (rc != 0) {
        storage_note_sd_result(rc);
        return rc;
    }
    rc = storage_build_chunk_path(session_id, chunk_index, filepath,
                                  sizeof(filepath));
    if (rc != 0) {
        storage_note_sd_result(rc);
        return rc;
    }
    strncpy(file->filename, filename, sizeof(file->filename) - 1);

    /* Open file */
    fs_file_t_init(&file->internal_file);
    LOG_INF("open: %s", filepath);
    rc = fs_open(&file->internal_file, filepath, FS_O_CREATE | FS_O_WRITE);
    if (rc != 0)
    {
        storage_note_sd_result(rc);
        LOG_ERR("create file %s: %d", filepath, rc);
        return rc;
    }

    file->is_open = true;
    pending_write_error = 0;
    current_file_ptr = &file->internal_file;
    buffer_pos = 0;

    /* Mark this file as being written for transfer coordination */
    storage_set_writing_file(session_id, filename);

    LOG_DBG("file: %s (chunk %u)", filepath, chunk_index);
    return 0;
}

int storage_write_frame(struct storage_file *file, const uint8_t *data, uint32_t len)
{
    int rc;
    uint8_t frame_len[2];

    if (!sd_mounted || !file || !file->is_open)
    {
        return -EINVAL;
    }

    if (pending_write_error) {
        return pending_write_error;
    }

    if (!data || !len || len > 65535)
    {
        LOG_ERR("Invalid frame length: %u", len);
        return -EINVAL;
    }

    /* Write frame length as 2-byte little-endian */
    frame_len[0] = len & 0xFF;
    frame_len[1] = (len >> 8) & 0xFF;

    /* Write length to buffer */
    if (buffer_pos + 2 > CONFIG_CLIP_STORAGE_CHUNK_SIZE)
    {
        rc = flush_write_buffer();
        if (rc != 0)
        {
            return rc;
        }
    }

    write_buffer[buffer_pos++] = frame_len[0];
    write_buffer[buffer_pos++] = frame_len[1];

    /* Write frame data */
    uint32_t remaining = len;
    uint32_t offset = 0;

    while (remaining > 0)
    {
        uint32_t space = CONFIG_CLIP_STORAGE_CHUNK_SIZE - buffer_pos;
        uint32_t to_copy = (remaining < space) ? remaining : space;

        memcpy(&write_buffer[buffer_pos], &data[offset], to_copy);
        buffer_pos += to_copy;
        offset += to_copy;
        remaining -= to_copy;

        /* Flush buffer when full */
        if (buffer_pos >= CONFIG_CLIP_STORAGE_CHUNK_SIZE)
        {
            rc = flush_write_buffer();
            if (rc != 0)
            {
                return rc;
            }
        }
    }

    if ((file->frames_written + 1) % RECORDING_SYNC_FRAMES == 0) {
        rc = flush_write_buffer();
        if (!rc) {
            rc = fs_sync(current_file_ptr);
        }
        if (rc) {
            pending_write_error = rc;
            return rc;
        }
    }

    file->bytes_written += len + 2; /* +2 for length header */
    file->frames_written++;
    total_bytes += len + 2;
    /* The frame is durable. Stop normally at the reserve, without
     * marking this segment damaged or replaying its last packet. */
    return file->frames_written % RECORDING_SPACE_FRAMES == 0 ?
           recording_space_status() : 0;
}

int storage_close_file(struct storage_file *file)
{
    int rc;

    if (!file || !file->is_open)
    {
        return -EINVAL;
    }

    if (current_file_ptr != &file->internal_file) {
        return -EINVAL;
    }
    rc = flush_write_buffer();
    if (!rc) {
        rc = fs_sync(current_file_ptr);
    }
    int close_rc = fs_close(current_file_ptr);
    current_file_ptr = NULL;
    file->is_open = false;
    if (!rc) {
        rc = close_rc;
    }
    if (rc) {
        segment_failed = true;
        pending_write_error = rc;
        storage_note_sd_result(rc);
        LOG_ERR("Segment commit failed: %d", rc);
        /* Keep the original .opus path. The interrupted-session scan
         * can rediscover bytes already committed to the card. */
    }
    storage_set_writing_file(NULL, NULL);
    if (rc) {
        return rc;
    }
    closed_frames += file->frames_written;
    k_sem_give(&file_closed_sem);

    LOG_DBG("File closed: %s (%u bytes, %u frames)",
            file->filename, file->bytes_written, file->frames_written);

    return 0;
}

int storage_read_chunk(const char *session_id, uint32_t chunk_index,
                       uint8_t *data, uint32_t len)
{
    char filepath[STORAGE_PATH_MAX];
    struct fs_file_t file;
    int rc;
    ssize_t bytes_read;

    if (!sd_mounted || !data || chunk_index == 0)
    {
        return -EINVAL;
    }

    rc = storage_build_chunk_path(session_id, chunk_index, filepath,
                                  sizeof(filepath));
    if (rc != 0) {
        return rc;
    }

    /* Open file for reading */
    fs_file_t_init(&file);
    rc = fs_open(&file, filepath, FS_O_READ);
    if (rc != 0)
    {
        LOG_ERR("open chunk file %s: %d", filepath, rc);
        return rc;
    }

    /* Read data */
    bytes_read = fs_read(&file, data, len);
    fs_close(&file);

    if (bytes_read < 0)
    {
        LOG_ERR("Read error: %zd", bytes_read);
        return (int)bytes_read;
    }

    return (int)bytes_read;
}

int storage_delete_chunk(const char *session_id, uint32_t chunk_index)
{
    char filepath[STORAGE_PATH_MAX];
    int rc;

    if (!sd_mounted || chunk_index == 0)
    {
        return -EINVAL;
    }

    rc = storage_build_chunk_path(session_id, chunk_index, filepath,
                                  sizeof(filepath));
    if (rc != 0) {
        return rc;
    }

    rc = fs_unlink(filepath);
    if (rc != 0)
    {
        LOG_WRN("delete chunk %s: %d", filepath, rc);
    }

    return rc;
}

int storage_list_sessions(struct storage_session_info *sessions, int max_sessions)
{
    char ids[200][16];
    int limit = MIN(max_sessions, (int)ARRAY_SIZE(ids));
    int id_count;
    int result = 0;

    if (!sd_mounted || !sessions || max_sessions <= 0) {
        return -EINVAL;
    }

    id_count = storage_list_session_ids(ids, limit);
    if (id_count < 0) {
        return id_count;
    }
    for (int i = 0; i < id_count; i++) {
        if (storage_get_session_info(ids[i], &sessions[result]) == 0) {
            result++;
        }
    }
    return result;
}

int storage_count_sessions(void)
{
    int total = 0;
    int scan_rc;

    if (!sd_mounted) {
        return -EINVAL;
    }
    scan_rc = scan_session_ids(NULL, 0, &total, NULL);
    return scan_rc < 0 ? scan_rc : total;
}

static bool is_decimal_name(const char *name, size_t length)
{
    if (!name || strlen(name) != length) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        if (name[i] < '0' || name[i] > '9') {
            return false;
        }
    }
    return true;
}

static void add_session_id(char ids[][16], int max_ids, int *stored,
                           int *total, const char *session_id)
{
    if (total) {
        (*total)++;
    }
    if (!ids || max_ids <= 0 || !stored) {
        return;
    }

    for (int i = 0; i < *stored; i++) {
        if (strcmp(ids[i], session_id) == 0) {
            if (total) {
                (*total)--;
            }
            return;
        }
    }

    if (*stored < max_ids) {
        int pos = *stored;
        for (int i = 0; i < *stored; i++) {
            if (strcmp(session_id, ids[i]) > 0) {
                pos = i;
                break;
            }
        }
        for (int i = *stored; i > pos; i--) {
            memcpy(ids[i], ids[i - 1], 16);
        }
        strncpy(ids[pos], session_id, 15);
        ids[pos][15] = '\0';
        (*stored)++;
        return;
    }

    if (strcmp(session_id, ids[max_ids - 1]) > 0) {
        int pos = max_ids - 1;
        for (int i = 0; i < max_ids - 1; i++) {
            if (strcmp(session_id, ids[i]) > 0) {
                pos = i;
                break;
            }
        }
        for (int i = max_ids - 1; i > pos; i--) {
            memcpy(ids[i], ids[i - 1], 16);
        }
        strncpy(ids[pos], session_id, 15);
        ids[pos][15] = '\0';
    }
}

static int scan_bucket_sessions(const char *day_name, char ids[][16],
                                int max_ids, int *stored, int *total, const char *before)
{
    char day_path[STORAGE_PATH_MAX];
    char hour_path[STORAGE_PATH_MAX];
    char minute_path[STORAGE_PATH_MAX];
    struct fs_dir_t day_dir;
    struct fs_dirent hour_entry;
    int rc;

    rc = storage_path_format(day_path, sizeof(day_path), "%s/%s",
                             STORAGE_BASE_PATH, day_name);
    if (rc != 0) {
        return rc;
    }
    fs_dir_t_init(&day_dir);
    rc = fs_opendir(&day_dir, day_path);
    if (rc != 0) {
        return rc;
    }

    while ((rc = fs_readdir(&day_dir, &hour_entry)) == 0 && hour_entry.name[0] != '\0') {
        if (hour_entry.type != FS_DIR_ENTRY_DIR ||
            !is_decimal_name(hour_entry.name, 2)) {
            continue;
        }
        rc = storage_path_format(hour_path, sizeof(hour_path), "%s/%s",
                                 day_path, hour_entry.name);
        if (rc != 0) {
            fs_closedir(&day_dir);
            return rc;
        }

        struct fs_dir_t hour_dir;
        struct fs_dirent minute_entry;
        fs_dir_t_init(&hour_dir);
        rc = fs_opendir(&hour_dir, hour_path);
        if (rc) {
            break;
        }
        while ((rc = fs_readdir(&hour_dir, &minute_entry)) == 0 &&
               minute_entry.name[0] != '\0') {
            if (minute_entry.type != FS_DIR_ENTRY_DIR ||
                !is_decimal_name(minute_entry.name, 2)) {
                continue;
            }

            rc = storage_path_format(minute_path, sizeof(minute_path), "%s/%s",
                                     hour_path, minute_entry.name);
            if (rc != 0) {
                fs_closedir(&hour_dir);
                fs_closedir(&day_dir);
                return rc;
            }

            struct fs_dir_t minute_dir;
            struct fs_dirent session_entry;
            fs_dir_t_init(&minute_dir);
            rc = fs_opendir(&minute_dir, minute_path);
            if (rc) {
                break;
            }
            while ((rc = fs_readdir(&minute_dir, &session_entry)) == 0 &&
                   session_entry.name[0] != '\0') {
                char metadata_path[STORAGE_PATH_MAX];
                struct fs_dirent metadata_entry;

                if (session_entry.type != FS_DIR_ENTRY_DIR ||
                    !is_decimal_name(session_entry.name, 2)) {
                    continue;
                }
                rc = storage_path_format(metadata_path, sizeof(metadata_path),
                                         "%s/%s/session.json", minute_path,
                                         session_entry.name);
                if (rc != 0) {
                    fs_closedir(&minute_dir);
                    fs_closedir(&hour_dir);
                    fs_closedir(&day_dir);
                    return rc;
                }
                rc = fs_stat(metadata_path, &metadata_entry);
                if (rc == -ENOENT) {
                    continue;
                }
                if (rc) {
                    break;
                }
                if (metadata_entry.type == FS_DIR_ENTRY_FILE) {
                    char session_id[16];

                    rc = storage_path_format(session_id, sizeof(session_id),
                                             "%s%s%s%s", day_name,
                                             hour_entry.name,
                                             minute_entry.name,
                                             session_entry.name);
                    if (rc != 0) {
                        fs_closedir(&minute_dir);
                        fs_closedir(&hour_dir);
                        fs_closedir(&day_dir);
                        return rc;
                    }
                    if (before && strcmp(session_id, before) >= 0) {
                        continue;
                    }
                    add_session_id(ids, max_ids, stored, total, session_id);
                    /* Only bounded maintenance walks may stop early. FAT
                     * enumeration order is unrelated to recording time. */
                    if (!total && max_ids > 0 && *stored >= max_ids) {
                        fs_closedir(&minute_dir);
                        fs_closedir(&hour_dir);
                        fs_closedir(&day_dir);
                        return 0;
                    }
                }
            }
            fs_closedir(&minute_dir);
            if (rc) {
                break;
            }
        }
        fs_closedir(&hour_dir);
        if (rc) {
            break;
        }
    }
    fs_closedir(&day_dir);
    return rc;
}

static int scan_session_ids(char ids[][16], int max_ids, int *total, const char *before)
{
    struct fs_dir_t root_dir;
    struct fs_dirent entry;
    int stored = 0;
    int count = 0;
    int rc;

    fs_dir_t_init(&root_dir);
    rc = fs_opendir(&root_dir, STORAGE_BASE_PATH);
    if (rc != 0) {
        return rc;
    }

    while ((rc = fs_readdir(&root_dir, &entry)) == 0 && entry.name[0] != '\0') {
        if (entry.type != FS_DIR_ENTRY_DIR) {
            continue;
        }
        if (is_decimal_name(entry.name, 8)) {
            rc = scan_bucket_sessions(entry.name, ids, max_ids, &stored,
                                      total ? &count : NULL, before);
            if (rc != 0) {
                fs_closedir(&root_dir);
                return rc;
            }
            if (!total && max_ids > 0 && stored >= max_ids) {
                break;
            }
        }
    }
    fs_closedir(&root_dir);
    if (rc) {
        return rc;
    }
    if (total) {
        *total = count;
    }
    return stored;
}

int storage_list_session_ids(char ids[][16], int max_ids)
{
    if (!sd_mounted || !ids || max_ids <= 0) {
        return -EINVAL;
    }
    return scan_session_ids(ids, max_ids, NULL, NULL);
}

/* Retain only the newest capacity IDs per pass. For a deep page, move
 * the exclusive cursor past entire windows, or just far enough for a
 * page crossing the boundary. No allocation proportional to card size. */
int storage_list_id_page(char ids[][16], int capacity, int64_t offset,
                         int limit, int *total)
{
    if (!sd_mounted || !ids || !total || offset < 0 || limit <= 0 || limit > capacity) {
        return -EINVAL;
    }
    char before[16] = {0};
    int count;
    while (true) {
        int n = scan_session_ids(ids, capacity, &count, before[0] ? before : NULL);
        if (n < 0) {
            return n;
        }
        if (!before[0]) {
            *total = count;
        }
        if (offset >= count) {
            return 0;
        }
        int take = MIN(limit, count - (int)offset);
        if (offset + take <= n) {
            memmove(ids, ids + offset, take * sizeof(ids[0]));
            return take;
        }
        int skip = MIN(n, (int)offset);
        if (!skip) {
            return -EIO;
        }
        memcpy(before, ids[skip - 1], sizeof(before));
        offset -= skip;
    }
}

int storage_list_sessions_paginated(struct storage_session_info *sessions,
                                    int offset, int limit)
{
    char ids[200][16];
    int total;
    int result = 0;

    if (!sessions) {
        return -EINVAL;
    }
    int n = storage_list_id_page(ids, ARRAY_SIZE(ids), offset, MIN(limit, (int)ARRAY_SIZE(ids)), &total);
    if (n < 0) {
        return n;
    }
    for (int i = 0; i < n; i++) {
        if (storage_get_session_info(ids[i], &sessions[result]) == 0) {
            result++;
        }
    }
    return result;
}

/* The session the microphone is writing right now, or is still starting.
 * Only its session.json may say "recording": true and mean it; any other
 * one that does was cut by a reset, a power loss or an empty start. */
static bool session_is_live(const char *session_id)
{
    /* STOP clears the audio flag before the last metadata write. */
    if (current_session_id[0] && !strcmp(current_session_id, session_id)) {
        return true;
    }
    const char *live = audio_get_session_id();

    return (audio_is_recording() || audio_start_pending()) && live != NULL &&
           strcmp(live, session_id) == 0;
}

/* The writer emits a space after the colon. Accept compact legacy JSON too. */
static bool metadata_recording(const char *json)
{
    const char *p = strstr(json, "\"recording\":");
    if (!p) {
        return false;
    }
    p += sizeof("\"recording\":") - 1;
    return strncmp(p + strspn(p, " \r\n\t"), "true", 4) == 0;
}

/* A LIST after a reset must not stream an entire multi-hour recording.
 * New recordings checkpoint completed segments. Older sessions with no
 * checkpoint are scanned only within the same byte and time budget. */
#define RECOVERY_SCAN_BYTES (2U * 1024U * 1024U)
#define RECOVERY_SCAN_MS 3000U
#define RECOVERY_USE_ESTIMATE 1

static int count_segment_frames(const char *session_id, uint32_t index,
                                uint8_t *buf, size_t capacity, uint32_t started,
                                uint64_t *remaining, uint32_t *frames)
{
    char path[STORAGE_PATH_MAX];
    struct fs_file_t file;
    struct opus_frame_scan scan = {0};
    int rc = storage_build_chunk_path(session_id, index, path, sizeof(path));
    if (rc) {
        return rc;
    }
    fs_file_t_init(&file);
    rc = fs_open(&file, path, FS_O_READ);
    if (rc) {
        return rc;
    }
    for (;;) {
        if (k_uptime_get_32() - started >= RECOVERY_SCAN_MS) {
            rc = RECOVERY_USE_ESTIMATE;
            break;
        }
        ssize_t n = fs_read(&file, buf, capacity);
        if (n < 0) {
            rc = (int)n;
            break;
        }
        if (!n) {
            break;
        }
        if ((uint64_t)n > *remaining) {
            rc = -EIO;
            break;
        }
        *remaining -= n;
        scan_opus_chunk(&scan, buf, n);
        if (scan.invalid) {
            rc = RECOVERY_USE_ESTIMATE;
            break;
        }
    }
    int close_rc = fs_close(&file);
    if (rc || close_rc) {
        return close_rc ? close_rc : rc;
    }
    /* A torn final length or payload contributes no time. */
    *frames += scan.frames;
    return 0;
}

static int recover_duration(struct storage_session_info *info, uint32_t closed,
                            uint64_t closed_bytes, uint8_t *scratch, size_t capacity)
{
    uint64_t remaining = info->total_bytes;
    uint32_t first = 1, base = 0, frames = 0;
    uint32_t started = k_uptime_get_32();

    if (closed && info->duration_sec && closed_bytes &&
        closed <= info->file_count && info->file_count - closed <= 1 &&
        closed_bytes <= remaining &&
        (closed == info->file_count) == (closed_bytes == remaining)) {
        first = closed + 1;
        base = info->duration_sec;
        remaining -= closed_bytes;
    }
    /* Even on a slow or legacy card only estimate the uncounted part.
     * Do not throw away several hours of known audio for one bad tail. */
    uint32_t estimate = base + remaining / (CONFIG_CLIP_ENHANCED_BITRATE / 8);
    if (remaining > RECOVERY_SCAN_BYTES) {
        info->duration_sec = estimate;
        return 0;
    }
    for (uint32_t index = first; index <= info->file_count; index++) {
        int rc = count_segment_frames(info->session_id, index, scratch, capacity,
                                      started, &remaining, &frames);
        if (rc == RECOVERY_USE_ESTIMATE || rc == -ENOENT) {
            info->duration_sec = estimate;
            return 0;
        }
        if (rc) {
            return rc;
        }
    }
    if (remaining) {
        return -EIO;
    }
    info->duration_sec = base + (uint64_t)frames * AUDIO_FRAME_MS / 1000U;
    return 0;
}

static void settle_interrupted_session(struct storage_session_info *info,
                                      uint32_t closed, uint64_t closed_bytes,
                                      uint8_t *scratch, size_t capacity)
{
    int rc = recover_duration(info, closed, closed_bytes, scratch, capacity);
    if (rc) {
        /* Never finalize a partial read. Leave recording:true for retry. */
        storage_note_sd_result(rc);
        return;
    }
    rc = update_session_json(info->session_id, info->duration_sec, info->file_count,
                             info->total_bytes, SESSION_RECOVERED);
    /* Preserve access to the audio even if the card is read-only. */
    storage_note_sd_result(rc);
}

int storage_get_session_info(const char *session_id, struct storage_session_info *info)
{
    char filepath[STORAGE_PATH_MAX];
    struct fs_file_t file;
    char json_buf[512];
    int rc;
    ssize_t bytes_read;
    bool unsettled = false;
    bool live;

    if (!info || validate_session_id(session_id) != 0) {
        return -EINVAL;
    }

    memset(info, 0, sizeof(*info));
    strncpy(info->session_id, session_id, sizeof(info->session_id) - 1);
    info->session_id[sizeof(info->session_id) - 1] = '\0';

    rc = build_session_metadata_path(session_id, filepath, sizeof(filepath));
    if (rc != 0) {
        return rc;
    }

    fs_file_t_init(&file);
    rc = fs_open(&file, filepath, FS_O_READ);
    if (rc == 0)
    {
        bytes_read = fs_read(&file, json_buf, sizeof(json_buf) - 1);
        bool torn = bytes_read >= 0 && !memchr(json_buf, '}', bytes_read);
        if (torn) {
            /* A short read or a larger legacy document is not evidence of
             * a torn write. Only repair a confirmed end of file. */
            char extra;
            ssize_t more = fs_read(&file, &extra, 1);
            if (more < 0) {
                bytes_read = more;
            } else if (more > 0) {
                torn = false;
                if (bytes_read < (ssize_t)sizeof(json_buf) - 1) {
                    bytes_read = -EIO;
                }
            }
        }
        int close_rc = fs_close(&file);
        if (bytes_read < 0 || close_rc) {
            return bytes_read < 0 ? (int)bytes_read : close_rc;
        }

        if (torn) {
            /* Even a plausible files/synced prefix can predate the last
             * segment. Recount from disk without trusting its checkpoint. */
            unsettled = true;
        } else if (bytes_read > 0) {
            json_buf[bytes_read] = '\0';

            /* Simple JSON parsing */
            char *p;

            /* Parse duration */
            p = strstr(json_buf, "\"duration\":");
            if (p)
            {
                info->duration_sec = atoi(p + 11);
            }

            /* Parse files (chunk_count) */
            p = strstr(json_buf, "\"files\":");
            if (p)
            {
                info->file_count = atoi(p + 8);
            }

            /* Parse synced files */
            p = strstr(json_buf, "\"synced\":");
            if (p)
            {
                char *end;
                unsigned long value = strtoul(p + 9, &end, 10);
                info->synced_files = value;
                end += strspn(end, " \t\r\n");
                info->sync_confirmed = value > 0 && value == info->file_count &&
                    (*end == ',' || *end == '}') && !metadata_recording(json_buf) &&
                    strchr(end, '}') != NULL;
            }
            else
            {
                /* For backward compatibility, if no synced field, check recording flag */
                if (metadata_recording(json_buf))
                {
                    info->synced_files = 0; /* Still recording, nothing synced yet */
                }
                else
                {
                    /* Recording completed, all files are synced */
                    info->synced_files = info->file_count;
                }
            }

            /* Parse size (total bytes) */
            p = strstr(json_buf, "\"size\":");
            if (p)
            {
                info->total_bytes = (uint64_t)strtoull(p + 7, NULL, 10);
            }

            /* Parse channels */
            p = strstr(json_buf, "\"channels\":");
            if (p)
            {
                info->channels = atoi(p + 11);
            }

            /* Parse sample_rate and convert to kHz */
            p = strstr(json_buf, "\"sample_rate\":");
            if (p)
            {
                uint32_t sample_rate_hz = atoi(p + 14);
                info->sample_rate_khz = (uint8_t)(sample_rate_hz / 1000);
            }

            /* Parse mode */
            p = strstr(json_buf, "\"mode\": \"");
            if (p)
            {
                char mode_start[16];
                strncpy(mode_start, p + 9, sizeof(mode_start) - 1);
                mode_start[sizeof(mode_start) - 1] = '\0';
                char *end = strchr(mode_start, '"');
                if (end)
                {
                    *end = '\0';
                    strncpy(info->mode, mode_start, sizeof(info->mode) - 1);
                }
            }

            /* session.json still says "recording": true. For the session
             * being recorded that is the truth. For any other one it is a
             * leftover: the device was reset or ran out of power while it
             * recorded, and nothing ever closed the file. */
            unsettled = metadata_recording(json_buf);
            /* Note: synced_files is not overridden when the recording is
             * done. The synced field in session.json is the authoritative
             * value. */
        }
    }

    live = session_is_live(session_id);
    if (live) {
        info->synced_files = 0;    /* still recording: nothing is synced for good */
    }
    unsettled = unsettled && !live;

    /* If session.json had valid file data, trust it and skip the scan.
     * Directory scan is only needed when session.json is missing or stale
     * (e.g., power loss during recording) -- and for an unsettled session,
     * whose count is the segments that were closed: the file that was open
     * when the device died is not among them.
     */
    if (info->file_count > 0 && !unsettled) {
        return 0;
    }

    uint32_t closed = info->file_count;
    uint64_t closed_bytes = info->total_bytes;

    /* Fall back: scan directory for actual file count and total size. */
    {
        char dir_path[STORAGE_PATH_MAX];
        struct fs_dir_t dirp;
        struct fs_dirent entry;

        rc = build_bucket_session_dir(session_id, dir_path, sizeof(dir_path));
        if (rc != 0) {
            return rc;
        }
        fs_dir_t_init(&dirp);
        if (fs_opendir(&dirp, dir_path) != 0) {
            return -ENOENT;
        }

        uint32_t file_count = 0;
        uint64_t actual_bytes = 0;

        while ((rc = fs_readdir(&dirp, &entry)) == 0 && entry.name[0] != '\0')
        {
            if (entry.type == FS_DIR_ENTRY_DIR && entry.name[0] != '.')
            {
                /* Group subdirectory — scan for .opus files */
                char subdir[STORAGE_PATH_MAX];
                struct fs_dir_t sub_dirp;
                struct fs_dirent sub_entry;

                if (storage_path_format(subdir, sizeof(subdir), "%s/%s",
                                        dir_path, entry.name) != 0) {
                    rc = -ENAMETOOLONG;
                    break;
                }
                fs_dir_t_init(&sub_dirp);
                rc = fs_opendir(&sub_dirp, subdir);
                if (rc) {
                    break;
                }
                while ((rc = fs_readdir(&sub_dirp, &sub_entry)) == 0 &&
                       sub_entry.name[0] != '\0') {
                    size_t slen = strlen(sub_entry.name);
                    if (slen == 9 && strcmp(sub_entry.name + 4, ".opus") == 0) {
                        /* A file with no bytes holds no recording. It
                         * counts only for the session being recorded,
                         * whose first file is empty until its first
                         * flush. */
                        if (sub_entry.size == 0 && !live) {
                            continue;
                        }
                        file_count++;
                        actual_bytes += (uint64_t)sub_entry.size;
                    }
                }
                fs_closedir(&sub_dirp);
                if (rc) {
                    break;
                }
            }
        }
        fs_closedir(&dirp);
        if (rc) {
            return rc;
        }

        if (file_count > 0) {
            info->file_count = file_count;
            info->total_bytes = actual_bytes;
        } else if (unsettled) {
            info->file_count = 0;
            info->total_bytes = 0;
        }
    }

    if (unsettled) {
        info->synced_files = 0;
        info->sync_confirmed = false;
        /* Reuse the JSON buffer once parsing is done. */
        storage_card_hold();
        settle_interrupted_session(info, closed, closed_bytes,
                                   (uint8_t *)json_buf, sizeof(json_buf));
        storage_card_release();
    }
    if (info->synced_files > info->file_count) {
        info->synced_files = info->file_count;
    }

    return 0;
}

/* A failed directory read, an unknown file or an unaccounted segment
 * disqualifies the entire tree from automatic reclamation. */
static bool session_reclaimable(const char *session_id, uint32_t synced)
{
    char dir_path[STORAGE_PATH_MAX];
    struct fs_dir_t dirp;
    struct fs_dirent entry;
    bool safe = true;
    uint32_t found = 0;
    int rc;

    if (build_bucket_session_dir(session_id, dir_path, sizeof(dir_path)) != 0) {
        return false;
    }
    fs_dir_t_init(&dirp);
    if (fs_opendir(&dirp, dir_path) != 0) {
        return false;
    }

    while ((rc = fs_readdir(&dirp, &entry)) == 0 && entry.name[0] != '\0') {
        if (!strcmp(entry.name, ".") || !strcmp(entry.name, "..")) {
            continue;
        }
        if (entry.type == FS_DIR_ENTRY_DIR) {
            char group_path[STORAGE_PATH_MAX];
            struct fs_dir_t group_dir;
            struct fs_dirent group_entry;

            if (strspn(entry.name, "0123456789") != strlen(entry.name) ||
                storage_path_format(group_path, sizeof(group_path), "%s/%s",
                                    dir_path, entry.name) != 0) {
                safe = false;
                break;
            }
            fs_dir_t_init(&group_dir);
            if (fs_opendir(&group_dir, group_path) != 0) {
                safe = false;
                break;
            }
            while ((rc = fs_readdir(&group_dir, &group_entry)) == 0 &&
                   group_entry.name[0] != '\0') {
                if (!strcmp(group_entry.name, ".") || !strcmp(group_entry.name, "..")) {
                    continue;
                }
                const char *name = group_entry.name;
                if (group_entry.type != FS_DIR_ENTRY_FILE || strlen(name) != 9 ||
                    strcmp(name + 4, ".opus") || strspn(name, "0123456789") != 4) {
                    safe = false;
                    break;
                }
                if (group_entry.size == 0) {
                    /* An aborted start can leave an empty file. */
                    continue;
                }
                unsigned int index = atoi(name);
                if (!index || index > synced || (index - 1) / CONFIG_CLIP_STORAGE_FILES_PER_GROUP !=
                    strtoul(entry.name, NULL, 10)) {
                    safe = false;
                    break;
                }
                found++;
            }
            fs_closedir(&group_dir);
            if (rc || !safe) {
                break;
            }
            continue;
        }
        if (strcmp(entry.name, "session.json") == 0) {
            continue;
        }
        if (strcmp(entry.name, "marks.bin") == 0) {
            /* A bookmark is a position inside audio; with no audio bytes
             * it points at nothing and never blocks reclamation. */
            continue;
        }
        safe = false;
        break;
    }

    fs_closedir(&dirp);
    return safe && rc == 0 && found == synced;
}

static bool session_is_metadata_only(const char *session_id)
{
    return session_reclaimable(session_id, 0);
}

bool storage_has_unsynced_sessions(void)
{
	bool res;

	/* Recording active: unsynced audio exists by definition — answer
	 * without touching the card. This also keeps the transfer-cleanup
	 * verification scan OFF the SD while a recording is stopping (the
	 * exact contention window that stretched stops to 5-8 s when a
	 * transfer died concurrently). */
	if (audio_is_recording()) {
		return true;
	}

	/* An unmounted card (the idle power-gate) answers nothing: the walk
	 * would find no directory at all and report "nothing unsynced", and
	 * that would be persisted. Keep the flag as it is. */
	if (!storage_is_mounted()) {
		return unsynced_loaded && unsynced_cached;
	}

	/* Fast path: persisted flag false -> no unsynced audio, no card
	 * access at all. Flag true (or first boot, never stored) ->
	 * bounded newest-first verification walk; the result is persisted
	 * so the flag self-heals after the next sync/delete. The common
	 * case (newest session unsynced) resolves in 1-2 session reads. */
	if (unsynced_loaded && !unsynced_cached) {
		return false;
	}
	k_mutex_lock(&session_scan_mutex, K_FOREVER);
	res = scan_unsynced_newest();
	k_mutex_unlock(&session_scan_mutex);
	storage_set_unsynced(res);
	return res;
}

#define UNSYNCED_MAX_LEVEL  16
#define UNSYNCED_MAX_DEPTH  4    /* day / hour / minute / session */
#define UNSYNCED_MAX_CHECKS 512

static char scan_names[UNSYNCED_MAX_DEPTH][UNSYNCED_MAX_LEVEL][12];
static char scan_child[UNSYNCED_MAX_DEPTH][STORAGE_PATH_MAX];
static char scan_json_buf[384];

/* Read one session.json and answer whether the session holds unsynced
 * audio (synced < files, or still recording). */
static bool session_json_unsynced(const char *session_dir)
{
    char path[STORAGE_PATH_MAX];
    struct fs_file_t file;
    char *buf = scan_json_buf;
    uint32_t files = 0, synced = 0;
    ssize_t n;

    if (storage_path_format(path, sizeof(path), "%s/session.json",
                            session_dir) != 0) {
        return false;
    }
    fs_file_t_init(&file);
    if (fs_open(&file, path, FS_O_READ) != 0) {
        return false;
    }
    /* sizeof(scan_json_buf), NOT sizeof(buf): buf is a pointer here —
     * sizeof(buf) read 3 bytes, every json parse came up empty and the
     * scan answered 'all synced' for every session (indicator off after
     * reboot with unsynced audio). */
    n = fs_read(&file, buf, sizeof(scan_json_buf) - 1);
    fs_close(&file);
    if (n < 0) {
        return false;
    }
    buf[n] = 0;
    if (n < (ssize_t)sizeof(scan_json_buf) - 1 && !strchr(buf, '}')) {
        return true;  /* Incomplete metadata needs a session scan. */
    }

    char *p = strstr(buf, "\"files\":");
    if (p) {
        files = (uint32_t)atoi(p + 8);
    }
    p = strstr(buf, "\"synced\":");
    if (p) {
        synced = (uint32_t)atoi(p + 9);
    }
    if (metadata_recording(buf)) {
        /* Never closed by a STOP: the recording that is running (answered
         * before this walk began, unless it is still in its start window),
         * or one that a reset or an empty battery cut. The cut one holds
         * audio that nobody has downloaded, so it counts here. What kept
         * the "not synced" symbol on for good was not this answer but the
         * file: nothing ever rewrote it, so it went on saying so after the
         * audio had been downloaded. storage_get_session_info() settles it
         * the first time the session is listed or downloaded; from then on
         * the line below decides. */
        return true;
    }
    return synced < files;
}

/* Walk the YYYYMMDD/HH/MM/SS tree NEWEST-first, stop at the first
 * unsynced session - the newest sessions are the likely-unsynced ones,
 * so the common case resolves in 1-2 session reads. Bounded: newest 16
 * entries per level, 512 session checks.
 *
 * ALL buffers are static (.bss, guarded by session_scan_mutex): the
 * recursion + json frame as stack locals overflowed first the transfer
 * thread (4 KiB) and then the main thread at boot (6 KiB, silent death
 * right after audio init). Per-level stack cost is now ~100 B. */
static bool scan_level_unsynced(const char *dir_path, int level, int *checks)
{
    char (*names)[12] = scan_names[level];
    size_t wl = (level == 0) ? 8 : 2;
    struct fs_dir_t dp;
    struct fs_dirent ent;
    int cnt = 0;

    fs_dir_t_init(&dp);
    if (fs_opendir(&dp, dir_path) != 0) {
        return false;
    }
    while (fs_readdir(&dp, &ent) == 0 && ent.name[0] != 0) {
        if (ent.type == FS_DIR_ENTRY_DIR && ent.name[0] != '.' &&
            strlen(ent.name) == wl && is_decimal_name(ent.name, wl) &&
            cnt < UNSYNCED_MAX_LEVEL) {
            strncpy(names[cnt], ent.name, 11);
            names[cnt][11] = 0;
            cnt++;
        }
    }
    fs_closedir(&dp);

    /* insertion sort, descending (newest timestamp first) */
    for (int i = 1; i < cnt; i++) {
        char tmp[12];
        int j;

        strcpy(tmp, names[i]);
        for (j = i - 1; j >= 0 && strcmp(names[j], tmp) < 0; j--) {
            strcpy(names[j + 1], names[j]);
        }
        strcpy(names[j + 1], tmp);
    }

    for (int i = 0; i < cnt; i++) {
        char *child = scan_child[level];

        if (storage_path_format(child, STORAGE_PATH_MAX, "%s/%s",
                                dir_path, names[i]) != 0) {
            continue;
        }
        if (level == 3) {
            if (++(*checks) > UNSYNCED_MAX_CHECKS) {
                return false; /* bound reached: assume synced */
            }
            if (session_json_unsynced(child)) {
                return true;
            }
        } else if (scan_level_unsynced(child, level + 1, checks)) {
            return true;
        }
    }
    return false;
}

static bool scan_unsynced_newest(void)
{
    int checks = 0;

    return scan_level_unsynced(STORAGE_BASE_PATH, 0, &checks);
}

/* True if the session directory holds at least one non-empty .opus
 * (group-subdir walk). Used by the transfer completion to remove husk
 * sessions whose every file was a deleted 0-byte artifact. */
int storage_session_has_audio(const char *session_id)
{
    char dir_path[STORAGE_PATH_MAX];
    struct fs_dir_t dp;
    struct fs_dirent ent;
    bool has = false;
    int rc;

    if (!sd_mounted || validate_session_id(session_id) != 0) {
        return 0;
    }
    rc = build_bucket_session_dir(session_id, dir_path, sizeof(dir_path));
    if (rc != 0) {
        return 0;
    }
    fs_dir_t_init(&dp);
    if (fs_opendir(&dp, dir_path) != 0) {
        return 0;
    }
    while (!has && fs_readdir(&dp, &ent) == 0 && ent.name[0] != 0) {
        if (ent.type != FS_DIR_ENTRY_DIR || ent.name[0] == '.') {
            continue;
        }
        char subdir[STORAGE_PATH_MAX];
        struct fs_dir_t sub;
        struct fs_dirent se;

        if (storage_path_format(subdir, sizeof(subdir), "%s/%s",
                                dir_path, ent.name) != 0) {
            continue;
        }
        fs_dir_t_init(&sub);
        if (fs_opendir(&sub, subdir) != 0) {
            continue;
        }
        while (fs_readdir(&sub, &se) == 0 && se.name[0] != 0) {
            size_t slen = strlen(se.name);

            if (slen == 9 && strcmp(se.name + 4, ".opus") == 0 &&
                se.size > 0) {
                has = true;
                break;
            }
        }
        fs_closedir(&sub);
    }
    fs_closedir(&dp);
    return has;
}

int storage_sweep_empty_sessions(void)
{
	int n;
	int removed = 0;
	int synced_reclaimed = 0;

	/* Boot-time GC: delete sessions whose metadata says (or whose
	 * directory scan reveals) zero audio — produced by power cuts in
	 * the first write window, aborted starts, or host-side deletions.
	 * reuses storage_get_session_info (json first, dir-scan fallback)
	 * and storage_delete_session (honest errors + parent prune). */
	k_mutex_lock(&session_scan_mutex, K_FOREVER);
	n = storage_list_session_ids(session_scan_ids,
				      ARRAY_SIZE(session_scan_ids));
	for (int i = 0; i < n; i++) {
		bool reclaim = false;
		struct storage_session_info info;

		if (atomic_get(&session_creating)) {
			break;
		}
		bool empty = session_is_metadata_only(session_scan_ids[i]);
		reclaim = empty ||
			(storage_get_session_info(session_scan_ids[i], &info) == 0 &&
			info.sync_confirmed && info.synced_files == info.file_count &&
			session_reclaimable(session_scan_ids[i], info.file_count));
		if (reclaim && storage_delete_session(session_scan_ids[i]) == 0) {
			if (empty) {
				removed++;
			} else {
				synced_reclaimed++;
			}
		}
		/* Pace the walk: this runs on the system workqueue — without a
		 * yield, a large card's sweep would starve every other work
		 * item (wifi timeout, fg save, SD idle power-off) for seconds.
		 * AT+LIST concurrently blocked on session_scan_mutex is the
		 * accepted, rare trade (boot + 20 s window). */
		k_sleep(K_MSEC(20));
	}
	k_mutex_unlock(&session_scan_mutex);
	if (removed + synced_reclaimed > 0) {
		LOG_DBG("gc: %d empty, %d synced reclaimed", removed, synced_reclaimed);
	}
	gc_removed_empty = removed;
	gc_removed_synced = synced_reclaimed;
	return removed + synced_reclaimed;
}

int storage_list_chunks(const char *session_id, uint32_t *chunks, int max_chunks, int skip)
{
    char dir_path[STORAGE_PATH_MAX];
    struct fs_dir_t dirp;
    struct fs_dirent entry;
    int count = 0;
    int rc;
    int skipped = 0;

    if (!sd_mounted || !chunks || max_chunks <= 0 || skip < 0 ||
        validate_session_id(session_id) != 0)
    {
        return -EINVAL;
    }

    /* Open session directory */
    rc = build_bucket_session_dir(session_id, dir_path, sizeof(dir_path));
    if (rc != 0) {
        return rc;
    }
    LOG_DBG("Listing chunks in: %s (max=%d, skip=%d)", dir_path, max_chunks,
            skip);

    fs_dir_t_init(&dirp);
    rc = fs_opendir(&dirp, dir_path);
    if (rc != 0)
    {
        LOG_ERR("session dir open %s: %d", dir_path, rc);
        return rc;
    }

    /* Read directory entries */
    while (count < max_chunks)
    {
        rc = fs_readdir(&dirp, &entry);
        if (rc != 0 || entry.name[0] == '\0')
        {
            break;
        }

        if (entry.type == FS_DIR_ENTRY_DIR &&
            entry.name[0] != '.')
        {
            /* Scan group subdirectory for .opus files */
            char subdir[STORAGE_PATH_MAX];
            struct fs_dir_t sub_dirp;
            struct fs_dirent sub_entry;

            if (storage_path_format(subdir, sizeof(subdir), "%s/%s", dir_path,
                                    entry.name) != 0) {
                continue;
            }
            fs_dir_t_init(&sub_dirp);
            if (fs_opendir(&sub_dirp, subdir) == 0) {
                while (count < max_chunks &&
                       fs_readdir(&sub_dirp, &sub_entry) == 0 &&
                       sub_entry.name[0] != '\0') {
                    size_t slen = strlen(sub_entry.name);
                    if (slen == 9 && strcmp(sub_entry.name + 4, ".opus") == 0) {
                        if (skipped < skip) {
                            skipped++;
                            continue;
                        }
                        chunks[count] = (uint32_t)atoi(sub_entry.name);
                        count++;
                    }
                }
                fs_closedir(&sub_dirp);
            }
            continue;
        }

    }

    fs_closedir(&dirp);

    LOG_DBG("Listed %d chunks for session %s", count, session_id);
    return count;
}

int storage_delete_session(const char *session_id)
{
    char dir_path[STORAGE_PATH_MAX];
    int rc;

    if (!sd_mounted || validate_session_id(session_id) != 0)
    {
        return -EINVAL;
    }

    /* Never delete while a session is between mkdir and current-ID
     * publication: it has no audio yet but is not an empty leftover. */
    if (atomic_get(&session_creating)) {
        return -EBUSY;
    }

    /* Don't delete current recording session */
    if (strcmp(current_session_id, session_id) == 0)
    {
        return -EBUSY;
    }

    /* Open session directory */
    rc = build_bucket_session_dir(session_id, dir_path, sizeof(dir_path));
    if (rc != 0) {
        return rc;
    }

    {
        /* Missing sessions used to "delete" successfully (contents
         * no-op, dir unlink failed silently, ok returned regardless) —
         * hosts could not trust the result and the AT layer's
         * "Session not found" branch was dead code. */
        struct fs_dirent entry;

        if (fs_stat(dir_path, &entry) != 0 ||
            entry.type != FS_DIR_ENTRY_DIR) {
            LOG_DBG("delete: session %s not found", session_id);
            return -ENOENT;
        }
    }

    /* Recursively delete all contents (files and group subdirectories).
     * Partial failures are no longer swallowed: a leftover file keeps
     * the directory non-empty, its unlink then fails too, and the
     * caller gets -EIO instead of a false success. */
    bool clean = delete_dir_contents(dir_path);

    /* Remove session dir and prune its empty parents atomically w.r.t.
     * session creation: GC must not unlink a minute between mkdir(SS)
     * and the SS mkdir. */
    k_mutex_lock(&recdir_mutex, K_FOREVER);
    rc = fs_unlink(dir_path);
    if (rc == 0) {
        prune_empty_parents(session_id);
    }
    k_mutex_unlock(&recdir_mutex);
    if (!clean || rc != 0)
    {
        LOG_ERR("delete %s incomplete (contents %d, dir %d)",
                session_id, !clean, rc);
        return -EIO;
    }

    return 0;
}

/* Tear down the session that was just created at recording START (first
 * file create failed): remove the tree so no json-only phantom remains.
 * Safe for the current session (clears the current pointer first). */
int storage_abort_session(const char *session_id)
{
    if (!sd_mounted || !session_id || validate_session_id(session_id) != 0) {
        return -EINVAL;
    }
    if (strcmp(current_session_id, session_id) == 0) {
        current_session_id[0] = '\0';
    }
    return storage_delete_session(session_id);
}

/* FatFs needs at least one sector. Keep that fallback available even
 * under heap pressure, and use the usual multi-sector buffer when possible.
 * The lifecycle mutex serializes users of the fallback. */
static int format_fat32(void)
{
    static uint8_t sector[FF_MAX_SS] __aligned(4);
    const size_t bytes = 4096;
    MKFS_PARM opt = {
        .fmt = FM_FAT32,
        .n_fat = 1,
        .align = 0,
        .n_root = 0,
        .au_size = 0};

    uint8_t *work = k_malloc(bytes);
    if (!work) {
        return f_mkfs("SD:", &opt, sector, sizeof(sector));
    }
    int rc = f_mkfs("SD:", &opt, work, bytes);
    k_free(work);
    return rc;
}

int storage_format_card(void)
{
    int rc;

    /* The idle power-gate unmounts the SD after 45 s of inactivity — a
     * format request arriving over BLE while idle must lazily remount
     * first, or it fails -ENODEV and (previously) the AT response still
     * claimed success while every recording survived the "factory reset". */
    rc = storage_ensure_mounted();
    if (rc != 0)
    {
        return rc;
    }

    /* Serialize against the idle power-gate: it takes the same mutex, so
     * it cannot cut LDO2 or unmount the card between our unmount and the
     * remount below. (storage_ensure_mounted() above takes it itself, so
     * it must be called before this lock.) */
    k_mutex_lock(&sd_lifecycle_mutex, K_FOREVER);

    /* 1. Unmount. Check the result: if an open file still holds the volume
     * (FS log backend, transfer handle), f_mkfs() on the still-mounted
     * volume would fail or corrupt it. */
    rc = fs_unmount(&mp);
    if (rc != 0 && rc != -EINVAL)
    {
        LOG_ERR("Unmount before format failed: %d", rc);
        k_mutex_unlock(&sd_lifecycle_mutex);
        return rc;
    }
    sd_mounted = false;

    /* 2. Format while holding sd_lifecycle_mutex. */
    rc = format_fat32();
    if (rc != FR_OK)
    {
        LOG_ERR("f_mkfs failed: %d", rc);
        /* Best effort: put the old volume back so a failed format does not
         * leave the device with an unmounted card. */
        if (fs_mount(&mp) == 0)
        {
            sd_mounted = true;
        }
        k_mutex_unlock(&sd_lifecycle_mutex);
        return -EIO;
    }

    /* f_mkfs() counts as one more mount in the disk layer (disk_initialize
     * takes a disk reference) and nothing gives it back. Release everything
     * here and mount from a clean slate, or the count stays one high for the
     * rest of the boot (sd_power_down() would still recover at the next idle
     * power-off). */
    bool force = true;

    (void)disk_access_ioctl("SD", DISK_IOCTL_CTRL_DEINIT, &force);
    rc = disk_access_init("SD");
    if (rc != 0) {
        LOG_ERR("Disk init failed after format: %d", rc);
        k_mutex_unlock(&sd_lifecycle_mutex);
        return rc;
    }

    /* 3. Remount */
    rc = fs_mount(&mp);
    if (rc != 0)
    {
        LOG_ERR("Remount failed after format: %d", rc);
        k_mutex_unlock(&sd_lifecycle_mutex);
        return rc;
    }

    sd_mounted = true;

    /* 4. Recreate REC directory */
    fs_mkdir(STORAGE_BASE_PATH);

    storage_set_unsynced(false);

    k_mutex_unlock(&sd_lifecycle_mutex);
    return 0;
}

/* Internal functions */

static bool delete_dir_contents(const char *dir_path)
{
    struct fs_dir_t dirp;
    struct fs_dirent entry;
    bool ok = true;

    fs_dir_t_init(&dirp);
    if (fs_opendir(&dirp, dir_path) != 0) {
        return false;
    }

    while (fs_readdir(&dirp, &entry) == 0 && entry.name[0] != '\0') {
        char filepath[STORAGE_PATH_MAX];

        if (storage_path_format(filepath, sizeof(filepath), "%s/%s", dir_path,
                                entry.name) != 0) {
            ok = false;
            continue;
        }

        if (entry.type == FS_DIR_ENTRY_DIR && entry.name[0] != '.') {
            ok &= delete_dir_contents(filepath);
            if (fs_unlink(filepath) != 0) {
                ok = false;
            }
        } else if (fs_unlink(filepath) != 0) {
            ok = false;
        }
    }

    fs_closedir(&dirp);
    return ok;
}

/* Remove the empty YYYYMMDD/HH/MM chain above a deleted session. FAT
 * unlink only succeeds on an empty directory, so the first failure means
 * another session still lives there — stop climbing. STORAGE_BASE_PATH
 * itself is never removed. */
static void prune_empty_parents(const char *session_id)
{
    char day[STORAGE_PATH_MAX];
    char hour[STORAGE_PATH_MAX];
    char minute[STORAGE_PATH_MAX];

    if (storage_path_format(day, sizeof(day), "%s/%.8s", STORAGE_BASE_PATH,
                            session_id) != 0) {
        return;
    }
    if (storage_path_format(hour, sizeof(hour), "%s/%.2s", day,
                            session_id + 8) != 0) {
        return;
    }
    if (storage_path_format(minute, sizeof(minute), "%s/%.2s", hour,
                            session_id + 10) != 0) {
        return;
    }

    if (fs_unlink(minute) != 0) {
        return;
    }
    if (fs_unlink(hour) != 0) {
        return;
    }
    (void)fs_unlink(day);
}

static bool dir_name_is_digits(const char *name, size_t len)
{
    if (!name || strlen(name) != len) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if (name[i] < '0' || name[i] > '9') {
            return false;
        }
    }
    return true;
}

/* Unlink empty REC/YYYYMMDD/HH/MM buckets. The recdir mutex prevents the
 * window where a minute is empty just before mkdir(SS); a non-empty dir
 * also fails fs_unlink, so files/session dirs are never removed. */
static void prune_empty_time_buckets(void)
{
    char date_path[STORAGE_PATH_MAX];
    char hour_path[STORAGE_PATH_MAX];
    char minute_path[STORAGE_PATH_MAX];
    struct fs_dir_t rec_dir, date_dir, hour_dir;
    struct fs_dirent rec_ent, date_ent, hour_ent;

    fs_dir_t_init(&rec_dir);
    if (fs_opendir(&rec_dir, STORAGE_BASE_PATH) != 0) {
        return;
    }
    while (fs_readdir(&rec_dir, &rec_ent) == 0 && rec_ent.name[0] != '\0') {
        if (rec_ent.type != FS_DIR_ENTRY_DIR || !dir_name_is_digits(rec_ent.name, 8)) {
            continue;
        }
        if (storage_path_format(date_path, sizeof(date_path), "%s/%s",
                                STORAGE_BASE_PATH, rec_ent.name) != 0) {
            continue;
        }
        fs_dir_t_init(&date_dir);
        if (fs_opendir(&date_dir, date_path) != 0) {
            continue;
        }
        while (fs_readdir(&date_dir, &date_ent) == 0 && date_ent.name[0] != '\0') {
            if (date_ent.type != FS_DIR_ENTRY_DIR || !dir_name_is_digits(date_ent.name, 2)) {
                continue;
            }
            if (storage_path_format(hour_path, sizeof(hour_path), "%s/%s",
                                    date_path, date_ent.name) != 0) {
                continue;
            }
            fs_dir_t_init(&hour_dir);
            if (fs_opendir(&hour_dir, hour_path) != 0) {
                continue;
            }
            while (fs_readdir(&hour_dir, &hour_ent) == 0 && hour_ent.name[0] != '\0') {
                if (hour_ent.type != FS_DIR_ENTRY_DIR || !dir_name_is_digits(hour_ent.name, 2)) {
                    continue;
                }
                if (storage_path_format(minute_path, sizeof(minute_path), "%s/%s",
                                        hour_path, hour_ent.name) == 0) {
                    k_mutex_lock(&recdir_mutex, K_FOREVER);
                    (void)fs_unlink(minute_path);
                    k_mutex_unlock(&recdir_mutex);
                }
            }
            fs_closedir(&hour_dir);
            k_mutex_lock(&recdir_mutex, K_FOREVER);
            (void)fs_unlink(hour_path);
            k_mutex_unlock(&recdir_mutex);
            /* Same pacing rationale as the sweep: keep the system
             * workqueue responsive while walking a deep tree. */
            k_sleep(K_MSEC(20));
        }
        fs_closedir(&date_dir);
        k_mutex_lock(&recdir_mutex, K_FOREVER);
        (void)fs_unlink(date_path);
        k_mutex_unlock(&recdir_mutex);
    }
    fs_closedir(&rec_dir);
}

static int update_free_space(void)
{
    struct fs_statvfs stat;

    if (!sd_mounted)
    {
        return -ENODEV;
    }

    /* Use the Zephyr FS API so we get both free and total capacity. */
    if (fs_statvfs("/SD:", &stat) != 0)
    {
        /* Keep the last known values rather than zeroing — a transient
         * statvfs failure (e.g. at idle-unmount) must not wipe the cached
         * capacity/free that status queries rely on while unmounted. */
        LOG_WRN("Failed to get free space");
        return -EIO;
    }

    /* f_bfree / f_blocks are in cluster (f_frsize) units, NOT sector (f_bsize)
     * units — the FATFS driver sets f_bfree = free clusters and f_frsize =
     * cluster size. Multiplying by f_bsize (sector) would under-report by the
     * cluster-size/sector-size factor (e.g. 64x too small for 32KB clusters). */
    free_space_mb = (uint32_t)((uint64_t)stat.f_bfree * stat.f_frsize / (1024 * 1024));
    sd_total_mb = (uint32_t)((uint64_t)stat.f_blocks * stat.f_frsize / (1024 * 1024));

    if (sd_total_mb && (uint64_t)free_space_mb * 100 >
        (uint64_t)sd_total_mb * (100 - CONFIG_CLIP_STORAGE_FULL_PERCENT)) {
        sd_full = false;
    }
    return 0;
}

/* FatFs can defer media errors until close. Preserve the write error
 * when both operations fail, but still request recovery on a bad close. */
static int write_metadata_and_close(struct fs_file_t *file, const void *data, size_t len)
{
    ssize_t written = fs_write(file, data, len);
    int rc = written < 0 ? (int)written : ((size_t)written == len ? 0 : -ENOSPC);
    int close_rc = fs_close(file);
    storage_note_sd_result(rc);
    storage_note_sd_result(close_rc);
    return rc ? rc : close_rc;
}

static int create_marks_file(const char *marks_path)
{
    struct fs_file_t file;
    const uint8_t header[6] = {'B', 'M', 'R', 'K', 0, 0};

    fs_file_t_init(&file);
    int rc = fs_open(&file, marks_path, FS_O_CREATE | FS_O_WRITE);
    if (rc) {
        return rc;
    }
    return write_metadata_and_close(&file, header, sizeof(header));
}

static int create_session_json(const char *json_path, const char *session_id,
                               uint8_t channels, uint32_t sample_rate,
                               const char *mode)
{
    struct fs_file_t file;
    char json_buf[512];
    int len;
    int rc;

    fs_file_t_init(&file);
    rc = fs_open(&file, json_path, FS_O_CREATE | FS_O_WRITE);
    if (rc != 0)
    {
        LOG_ERR("create session.json: %d", rc);
        return rc;
    }

    len = snprintf(json_buf, sizeof(json_buf),
                   "{\n"
                   "  \"id\": \"%s\",\n"
                   "  \"duration\": 0,\n"
                   "  \"files\": 0,\n"
                   "  \"synced\": 0,\n"
                   "  \"channels\": %u,\n"
                   "  \"sample_rate\": %u,\n"
                   "  \"mode\": \"%s\",\n"
                   "  \"recording\": true\n"
                   "}\n",
                   session_id, channels, sample_rate, mode ? mode : "normal");

    if (len < 0 || len >= (int)sizeof(json_buf))
    {
        LOG_ERR("Failed to format session.json");
        fs_close(&file);
        return -ENOMEM;
    }

    return write_metadata_and_close(&file, json_buf, len);
}

static int update_session_json(const char *session_id, uint32_t duration_sec,
                               uint32_t chunk_count, uint64_t session_bytes, enum session_write state)
{
    char json_path[STORAGE_PATH_MAX];
    struct fs_file_t file;
    char json_buf[512];
    char channels_str[16] = "2";
    char sample_rate_str[16] = "16000";
    char mode_str[16] = "normal";
    int len;
    int rc;
    ssize_t bytes_read;

    rc = build_session_metadata_path(session_id, json_path, sizeof(json_path));
    if (rc != 0) {
        return rc;
    }

    k_mutex_lock(&session_json_mutex, K_FOREVER);

    /* Read existing JSON to preserve other fields including synced */
    fs_file_t_init(&file);
    char synced_str[16] = "0"; /* Default: no files synced */
    rc = fs_open(&file, json_path, FS_O_READ);
    if (rc && rc != -ENOENT) {
        k_mutex_unlock(&session_json_mutex);
        return rc;
    }
    if (rc == 0)
    {
        bytes_read = fs_read(&file, json_buf, sizeof(json_buf) - 1);
        int close_rc = fs_close(&file);

        if (bytes_read < 0 || close_rc) {
            k_mutex_unlock(&session_json_mutex);
            return bytes_read < 0 ? (int)bytes_read : close_rc;
        }
        if (bytes_read > 0)
        {
            json_buf[bytes_read] = '\0';

            if (state == SESSION_RECOVERED && !strchr(json_buf, '}')) {
                /* The last token might be half a number or string. */
                char *comma = strrchr(json_buf, ',');
                if (comma) {
                    *comma = '\0';
                } else {
                    json_buf[0] = '\0';
                }
            }

            /* Parse and preserve channels, sample_rate, mode, synced */
            char *p;
            p = strstr(json_buf, "\"channels\":");
            if (p)
            {
                unsigned int val = atoi(p + 11);
                snprintf(channels_str, sizeof(channels_str), "%u", val);
            }
            p = strstr(json_buf, "\"sample_rate\":");
            if (p)
            {
                unsigned int val = atoi(p + 14);
                snprintf(sample_rate_str, sizeof(sample_rate_str), "%u", val);
            }
            p = strstr(json_buf, "\"mode\": \"");
            if (p)
            {
                char temp[16];
                strncpy(temp, p + 9, sizeof(temp) - 1);
                temp[sizeof(temp) - 1] = '\0';
                char *end = strchr(temp, '"');
                if (end)
                {
                    *end = '\0';
                    strncpy(mode_str, temp, sizeof(mode_str) - 1);
                }
            }
            /* A rescan after power loss can change the file set. Require
             * a fresh transfer before recovered audio becomes reclaimable. */
            p = strstr(json_buf, "\"synced\":");
            if (p && state != SESSION_RECOVERED)
            {
                unsigned int val = atoi(p + 9);
                snprintf(synced_str, sizeof(synced_str), "%u", val);
            }
        }
    }

    const char *recording_str = state == SESSION_ROLLOVER ? "true" : "false";

    /* Write updated JSON with all fields */
    fs_file_t_init(&file);
    rc = fs_open(&file, json_path, FS_O_CREATE | FS_O_WRITE);
    if (rc != 0)
    {
        LOG_ERR("session.json open(update) %d", rc);
        k_mutex_unlock(&session_json_mutex);
        return rc;
    }

    len = snprintf(json_buf, sizeof(json_buf),
                   "{\n"
                   "  \"id\": \"%s\",\n"
                   "  \"duration\": %u,\n"
                   "  \"files\": %u,\n"
                   "  \"size\": %u,\n"
                   "  \"synced\": %s,\n"
                   "  \"channels\": %s,\n"
                   "  \"sample_rate\": %s,\n"
                   "  \"mode\": \"%s\",\n"
                   "  \"recording\": %s\n"
                   "}\n",
                   session_id, duration_sec, chunk_count,
                   (unsigned int)session_bytes,
                   synced_str, channels_str, sample_rate_str, mode_str,
                   recording_str);

    if (len < 0 || len >= (int)sizeof(json_buf))
    {
        LOG_ERR("Failed to format session.json");
        fs_close(&file);
        k_mutex_unlock(&session_json_mutex);
        return -ENOMEM;
    }

    rc = write_metadata_and_close(&file, json_buf, len);
    k_mutex_unlock(&session_json_mutex);
    return rc;
}

/* Bookmark support */

#define BOOKMARK_MAGIC "BMRK"
/* BMRK + little-endian uint16 count + little-endian uint32 offsets.
 * Only entries covered by BOTH the count and the file length are committed. */
#define BOOKMARK_HEADER_SIZE 6
static K_MUTEX_DEFINE(bookmark_mutex);

static int bookmark_write(struct fs_file_t *file, const void *data, size_t len)
{
    ssize_t n = fs_write(file, data, len);
    if (n < 0) {
        return (int)n;
    }
    return (size_t)n == len ? 0 : -ENOSPC;
}

static int bookmark_set_count(struct fs_file_t *file, uint16_t count)
{
    int rc = fs_seek(file, 4, FS_SEEK_SET);
    return rc ? rc : bookmark_write(file, &count, sizeof(count));
}

static int bookmark_append(struct fs_file_t *file, uint16_t declared,
                           uint16_t count, uint32_t offset)
{
    if (count == UINT16_MAX) {
        return -EOVERFLOW;
    }
    int rc;
    if (declared > count) {
        /* Older firmware advanced the count before writing the offset.
         * Repair that count before extending a truncated file. */
        rc = bookmark_set_count(file, count);
        if (!rc) {
            rc = fs_sync(file);
        }
        if (rc) {
            return rc;
        }
    }
    /* Reuse any uncommitted tail left by a failed append. Never overwrite
     * a committed entry. Publish the new count only after syncing the data. */
    rc = fs_seek(file, BOOKMARK_HEADER_SIZE + count * sizeof(offset), FS_SEEK_SET);
    if (!rc) {
        rc = bookmark_write(file, &offset, sizeof(offset));
    }
    if (!rc) {
        rc = fs_sync(file);
    }
    return rc ? rc : bookmark_set_count(file, count + 1);
}

static int bookmark_access(const char *session_id, const uint32_t *append,
                           int64_t start, struct storage_bookmark *out, int limit,
                           int *total)
{
    char path[STORAGE_PATH_MAX];
    struct fs_dirent entry;
    struct fs_file_t file;
    uint8_t header[BOOKMARK_HEADER_SIZE];

    if (!sd_mounted || !session_id) {
        return -EINVAL;
    }
    int rc = build_marks_path(session_id, path, sizeof(path));
    if (rc) {
        return rc;
    }
    k_mutex_lock(&bookmark_mutex, K_FOREVER);
    rc = fs_stat(path, &entry);
    if (rc == -ENOENT) {
        if (!append) {
            if (total) {
                *total = 0;
            }
            rc = 0;
            goto done;
        }
        rc = create_marks_file(path);
        if (rc) {
            goto done;
        }
        entry.size = sizeof(header);
    } else if (rc) {
        goto done;
    }
    if (entry.size < sizeof(header)) {
        rc = -EBADMSG;
        goto done;
    }

    fs_file_t_init(&file);
    rc = fs_open(&file, path, FS_O_READ | (append ? FS_O_WRITE : 0));
    if (rc) {
        goto done;
    }
    ssize_t n = fs_read(&file, header, sizeof(header));
    if (n != sizeof(header)) {
        rc = n < 0 ? (int)n : -EIO;
        goto close;
    }
    if (memcmp(header, BOOKMARK_MAGIC, 4)) {
        rc = -EBADMSG;
        goto close;
    }
    uint16_t declared;
    memcpy(&declared, header + 4, sizeof(declared));
    size_t complete = (entry.size - sizeof(header)) / sizeof(uint32_t);
    uint16_t count = MIN(declared, complete);
    if (append) {
        rc = bookmark_append(&file, declared, count, *append);
        goto close;
    }
    if (total) {
        *total = count;
    }
    if (start < count && limit > 0) {
        int take = MIN(limit, count - (int)start);
        rc = fs_seek(&file, sizeof(header) + start * sizeof(uint32_t), FS_SEEK_SET);
        if (rc) {
            goto close;
        }
        for (int i = 0; i < take; i++) {
            n = fs_read(&file, &out[i].offset_sec, sizeof(uint32_t));
            if (n != sizeof(uint32_t)) {
                rc = n < 0 ? (int)n : -EIO;
                goto close;
            }
        }
        rc = take;
    }
close:
    {
        int close_rc = fs_close(&file);
        if (close_rc) {
            storage_note_sd_result(close_rc);
            if (rc >= 0) {
                rc = close_rc;
            }
        }
    }
done:
    k_mutex_unlock(&bookmark_mutex);
    storage_note_sd_result(rc);
    return rc;
}

int storage_add_bookmark(const char *session_id, uint32_t offset_sec)
{
    return bookmark_access(session_id, &offset_sec, 0, NULL, 0, NULL);
}

int storage_read_bookmark_page(const char *session_id, int page, int per_page,
                               struct storage_bookmark *bookmarks, int max_count, int *total)
{
    if (!bookmarks || max_count < 1 || page < 1 || per_page < 1) {
        return -EINVAL;
    }
    return bookmark_access(session_id, NULL, (int64_t)(page - 1) * per_page,
                           bookmarks, MIN(per_page, max_count), total);
}

int storage_get_bookmarks(const char *session_id, int page, int per_page,
                          struct storage_bookmark *bookmarks, int max_count)
{
    return storage_read_bookmark_page(session_id, page, per_page, bookmarks, max_count, NULL);
}

int storage_count_bookmarks(const char *session_id)
{
    int count = 0;
    int rc = bookmark_access(session_id, NULL, 0, NULL, 0, &count);
    return rc < 0 ? rc : count;
}

/* File writing state tracking for transfer coordination */

/**
 * @brief Set the current writing file
 *
 * Called by storage_create_file() to mark a file as being written.
 * Transfer thread waits for files to finish writing before transferring.
 *
 * @param session_id Session ID (NULL to clear)
 * @param filename Filename (NULL to clear)
 */
void storage_set_writing_file(const char *session_id, const char *filename)
{
    if (session_id && filename)
    {
        strncpy(writing_session, session_id, sizeof(writing_session) - 1);
        writing_session[sizeof(writing_session) - 1] = '\0';
        strncpy(writing_filename, filename, sizeof(writing_filename) - 1);
        writing_filename[sizeof(writing_filename) - 1] = '\0';
        LOG_DBG("Writing: %s/%s", writing_session, writing_filename);
    }
    else
    {
        /* Clear writing file info */
        writing_session[0] = '\0';
        writing_filename[0] = '\0';
        LOG_DBG("Writing cleared");
    }
}

/**
 * @brief Check if a file is currently being written
 *
 * @param session_id Session ID
 * @param filename Filename
 * @return true if file is being written, false otherwise
 */
bool storage_file_is_writing(const char *session_id, const char *filename)
{
    if (!session_id || !filename)
    {
        return false;
    }

    /* Check if session and filename match current writing file */
    return (strcmp(writing_session, session_id) == 0 &&
            strcmp(writing_filename, filename) == 0);
}

struct k_sem *storage_get_file_closed_sem(void)
{
    return &file_closed_sem;
}

/**
 * @brief Get the current writing file info
 *
 * @param out_session Output buffer for session ID (can be NULL)
 * @param out_filename Output buffer for filename (can be NULL)
 * @param session_size Size of session buffer
 * @param filename_size Size of filename buffer
 * @return true if a file is being written, false otherwise
 */
bool storage_get_writing_file(char *out_session, char *out_filename,
                              size_t session_size, size_t filename_size)
{
    bool is_writing = (writing_session[0] != '\0');

    if (is_writing)
    {
        if (out_session && session_size > 0)
        {
            strncpy(out_session, writing_session, session_size - 1);
            out_session[session_size - 1] = '\0';
        }
        if (out_filename && filename_size > 0)
        {
            strncpy(out_filename, writing_filename, filename_size - 1);
            out_filename[filename_size - 1] = '\0';
        }
    }

    return is_writing;
}

void storage_session_json_lock(void)
{
    k_mutex_lock(&session_json_mutex, K_FOREVER);
}

void storage_session_json_unlock(void)
{
    k_mutex_unlock(&session_json_mutex);
}
