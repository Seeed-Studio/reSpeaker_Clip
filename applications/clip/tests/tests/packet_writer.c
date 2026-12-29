/* Run the actual producer and writer with a small, wrapping host FIFO. */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define K_SEM_DEFINE(name, init, limit) sem_t name
#define K_THREAD_DEFINE(...)
#define LOG_WRN(...)
#define k_sem_take(s, timeout) sem_wait(s)
#define k_sem_give sem_post
typedef atomic_int atomic_t;
#define atomic_set atomic_exchange
#define atomic_get atomic_load
static bool fail_alloc;
#define k_malloc(n) (fail_alloc ? NULL : malloc(n))
static uint8_t opus_packet[1275];

struct ring_buf {
    uint8_t *data;
    size_t capacity;
    atomic_uint head, tail;
};

static void ring_buf_init(struct ring_buf *r, size_t size, uint8_t *data)
{
    r->data = data;
    r->capacity = size;
    r->head = r->tail = 0;
}

static unsigned ring_buf_space_get(struct ring_buf *r)
{
    return r->capacity - (r->head - r->tail);
}

static void ring_buf_put(struct ring_buf *r, const uint8_t *p, size_t n)
{
    assert(n <= ring_buf_space_get(r));
    for (size_t i = 0; i < n; i++)
        r->data[(r->head + i) % r->capacity] = p[i];
    r->head += n;
}

static void ring_buf_get(struct ring_buf *r, uint8_t *p, size_t n)
{
    assert(n <= r->head - r->tail);
    for (size_t i = 0; i < n; i++)
        p[i] = r->data[(r->tail + i) % r->capacity];
    r->tail += n;
}

static unsigned next, fail_at;
static int persist_packet(const uint8_t *packet, size_t len, bool transferring)
{
    unsigned seq;
    memcpy(&seq, packet, sizeof(seq));
    assert(seq == next && transferring == (seq % 2));
    assert(len == 4 + seq % 1272);
    for (unsigned i = 4; i < len; i++)
        assert(packet[i] == (uint8_t)seq);
    if (seq == fail_at)
        return -ENOSPC;
    if (!(seq % 100))
        usleep(1000);
    next++;
    return 0;
}

#include "writer.inc"

static void *worker(void *arg)
{
    sd_writer(NULL, NULL, NULL);
    return NULL;
}

static int send_frame(unsigned seq)
{
    memset(opus_packet, seq, sizeof(opus_packet));
    memcpy(opus_packet, &seq, sizeof(seq));
    return queue_packet(opus_packet, 4 + seq % 1272, seq % 2);
}

int main(void)
{
    pthread_t thread;
    sem_init(&sd_ready, 0, 0);
    sem_init(&sd_idle, 0, 0);
    sem_init(&sd_space, 0, 0);
    assert(!pthread_create(&thread, NULL, worker, NULL));
    fail_alloc = true;
    fail_at = 3000;
    start_writer();
    assert(!send_frame(0) && next == 1 && !drain_packets());
    fail_alloc = false;
    start_writer();
    assert(sd_buffer);
    for (unsigned i = 1; i < 3000; i++) {
        assert(!send_frame(i));
        if (!(i % 199))
            assert(!drain_packets() && next == i + 1);
    }
    assert(!send_frame(3000));
    assert(drain_packets() == -ENOSPC && next == 3000);
    fail_at = 0;
    assert(!send_frame(3000));
    assert(!drain_packets() && next == 3001);
    assert(!drain_packets());
    free(sd_buffer);
    return 0;
}
