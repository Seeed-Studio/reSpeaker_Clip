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
static int wakes;
#define k_sem_give(p) (++wakes)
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
    udp.ready = false;
    assert(!transfer_link_ready());
}
