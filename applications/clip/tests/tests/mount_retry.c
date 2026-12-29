/* Model rail state and time so a retry with power still on fails the test. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define SD_USE_LEASE_MS 3000
#define k_mutex_lock(m, t) ((void)0)
#define k_mutex_unlock(m) ((void)0)
#define k_uptime_get_32() now
#define k_uptime_get() now
#define k_msleep(ms) (now += (ms))
#define atomic_get(x) (*(x))
#define atomic_cas(x,a,b) ((*(x) == (a)) ? (*(x) = (b), true) : false)
#define LOG_WRN(...)
#define STORAGE_SESSION_ID_LEN 16
#define STORAGE_FILENAME_MAX_LEN 32
#define storage_get_writing_file(a,b,c,d) ((void)(a), (void)(b), writing)
static int sd_fault, sd_holds, notifications;
static bool card_walk_active, writing, busy;
static void notify(void) { notifications++; }
static bool is_busy(void) { return busy; }
static bool (*sd_busy_cb)(void) = is_busy;
static void (*sd_activity_cb)(void) = notify;
static uint32_t now, sd_lease_until_ms;
static bool sd_mounted, sd_powered;
static int failures, off_error, queries, tries, waits[4];
static int update_free_space(void) { queries++; return 0; }
static int sd_power_down(void)
{
    assert(sd_powered);
    if (off_error)
        return off_error;
    sd_fault = 0;
    sd_mounted = sd_powered = false;
    return 0;
}
static int mount_attempt(uint16_t settle_ms, int attempt)
{
    assert(!sd_powered && !sd_mounted && attempt == tries + 1 && tries < 4);
    sd_powered = true;
    waits[tries++] = settle_ms;
    now += settle_ms;
    if (attempt <= failures)
        return -EIO;
    sd_mounted = true;
    return update_free_space();
}
#include "mount.inc"

int main(void)
{
    failures = 2;
    assert(mount_card(false, true) == 0);
    assert(tries == 3 && waits[0] == 100 && waits[1] == 250 && waits[2] == 500);
    assert(last_mount_attempts == 3 && last_mount_error == -EIO && last_mount_ms == 1050);
    assert(queries == 1 && sd_lease_until_ms == 4050);
    assert(mount_card(false, true) == 0 && queries == 2 && tries == 3);
    assert(mount_card(false, false) == 0 && queries == 2 && last_mount_ms == 1050);
    storage_note_sd_result(-ENOSPC);
    assert(!storage_recovery_pending());
    storage_note_sd_result(-EIO);
    storage_note_sd_result(0);
    storage_note_sd_result(-ETIMEDOUT);
    assert(notifications == 1 && storage_recovery_pending());
    assert(mount_card(false, true) == -EIO && queries == 2);
    assert(storage_idle_poweroff() == -EBUSY);
    now = sd_lease_until_ms;
    busy = true;
    assert(storage_idle_poweroff() == -EBUSY);
    busy = false;
    sd_holds = 1;
    assert(storage_idle_poweroff() == -EBUSY);
    sd_holds = 0;
    writing = true;
    assert(storage_idle_poweroff() == -EBUSY);
    writing = false;
    off_error = -EIO;
    assert(storage_idle_poweroff() == -EIO && sd_powered && storage_recovery_pending());
    off_error = 0;
    assert(!storage_idle_poweroff() && !storage_recovery_pending() && queries == 2);
    tries = 0;
    failures = 4;
    assert(mount_card(true, false) == -EIO && !sd_powered);
    assert(tries == 4 && waits[0] == 20 && waits[3] == 500);
    tries = 0;
    off_error = -EBUSY;
    assert(mount_card(false, false) == -EBUSY && sd_powered && tries == 1);
    assert(last_mount_error == -EBUSY);
    off_error = failures = tries = 0;
    assert(!mount_card(false, false) && last_mount_attempts == 1 && !last_mount_error);
    return 0;
}
