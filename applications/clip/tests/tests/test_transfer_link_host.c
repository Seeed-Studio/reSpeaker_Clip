#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>

#define LOG_DBG(...)
#define TRANSFER_STATE_TRANSMITTING 1
typedef int atomic_val_t;
#define atomic_get(p) (*(p))
struct ops { bool (*is_connected)(void); };
struct transport { int type, generation; bool ready; struct ops *ops; };
static struct transport *current_transport;
static struct { int state; char session_id[16]; } current_transfer;
static bool transfer_is_active(void) { return current_transfer.state == 1; }
static struct { unsigned offset; } resume_prefix;
static int wakes;
typedef int atomic_t;
#define atomic_set(p,v) (*(p) = (v))
#define atomic_clear(p) (*(p) = 0)
static int transfer_idle_sem, transfer_trigger_sem;
static bool transfer_thread_running = true;
#define K_SECONDS(s) (s)
static int k_sem_take(int *p, int seconds)
{
    assert(p == &transfer_idle_sem && seconds == 5);
    if (!*p) return -EAGAIN;
    --*p;
    return 0;
}
static void k_sem_give(int *p)
{
    if (p == &transfer_trigger_sem) wakes++;
    else (*p)++;
}
#define display_set_transferring(x) ((void)0)
static bool connected(void) { return true; }
#include "link.inc"

int main(void)
{
    struct ops ops = {connected};
    struct transport ble = {0, 0, true, &ops}, udp = {1, 0, true, &ops};
    strcpy(current_transfer.session_id, "a");
    assert(transfer_busy_check("a", &ble) == -EALREADY);
    assert(!begin_transfer(&ble, 0));
    assert(!transfer_busy_check("a", &ble));
    assert(transfer_busy_check("a", &udp) == -EBUSY);
    assert(transfer_busy_check("b", &ble) == -EBUSY);
    udp.generation++;
    assert(transfer_link_ready() && current_transport == &ble);
    /* Rapid reconnect before the worker observes the disconnected state. */
    ble.generation++;
    assert(!transfer_link_ready());
    assert(transfer_busy_check("a", &ble) == -EALREADY);
    current_transfer.state = 0;
    assert(begin_transfer(&ble, 0) == -ENOTCONN);
    assert(!transfer_is_active() && wakes == 1);
    assert(!begin_transfer(&udp, 1));
    ble.generation++;
    assert(transfer_link_ready() && current_transport == &udp && wakes == 2);
    transfer_prepare_poweroff();
    assert(!transfer_link_ready());
    assert(begin_transfer(&ble, 1) == -ESHUTDOWN && wakes == 2);
    current_transfer.state = 0;
    assert(transfer_wait_poweroff() == -ETIMEDOUT);
    transfer_idle_sem = 1;
    assert(!transfer_wait_poweroff() && transfer_idle_sem == 1);
    transfer_cancel_poweroff();
    assert(!begin_transfer(&udp, 1) && wakes == 3);
    udp.ready = false;
    assert(!transfer_link_ready());
}
