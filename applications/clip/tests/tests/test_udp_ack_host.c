#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define ARG_UNUSED(x) ((void)(x))
#define LOG_DBG(...)
#define LOG_ERR(...)
#define CONFIG_CLIP_UDP_FILE_END_DELAY_US 0
#define FILE_ACK_TIMEOUT 2000
#define FILE_END_RETRIES 3
#define NACK_BITMAP_MAX_BYTES 512
#define K_MSEC(x) (x)
#define k_mutex_lock(m,t) ((void)0)
#define k_mutex_unlock(m) ((void)0)
#define k_sem_reset(s) (*(s) = 0)
#define k_sem_give(s) (*(s) = 1)
#define k_sem_take(s,t) (*(s) ? (*(s) = 0) : -EAGAIN)
#define k_msleep(x) ((void)0)
#define k_usleep(x) ((void)0)
#define update_activity() ((void)0)
static int file_ack_sem, file_ack_result;
static bool file_ack_pending, udp_ready = true;
static bool original_link;
static bool transfer_link_ready(void) { return udp_ready && original_link; }
static uint32_t current_file_crc;
static uint8_t nack_bitmap[NACK_BITMAP_MAX_BYTES];
static uint16_t nack_bitmap_len, nack_total_seqs;
static int build_file_end_frame(uint8_t *buf, uint32_t crc) { return 5; }
static int raw_sendto(const void *buf, size_t len);
#include "ack.inc"

enum scenario { FAST, RETRY, LOST, NACK, DISCONNECT, RECONNECT_ACK, RECONNECT_RETRY, SEND_ERROR };
static enum scenario mode;
static int calls;
static int raw_sendto(const void *buf, size_t len)
{
    calls++;
    assert(file_ack_pending);
    if (mode == FAST || (mode == RETRY && calls == 2)) {
        transport_udp_notify_file_ack(0, NULL, 0, 0);
        transport_udp_notify_file_ack(1, NULL, 0, 0);
    } else if (mode == NACK) {
        uint8_t missing = 4;
        transport_udp_notify_file_ack(1, &missing, 1, 4);
        transport_udp_notify_file_ack(0, NULL, 0, 0);
    } else if (mode == DISCONNECT) {
        udp_ready = false;
        k_sem_give(&file_ack_sem);
    } else if (mode == RECONNECT_ACK || mode == RECONNECT_RETRY) {
        original_link = false;
        if (mode == RECONNECT_RETRY) {
            return -EIO;
        }
        transport_udp_notify_file_ack(0, NULL, 0, 0);
    } else if (mode == SEND_ERROR) {
        return -EIO;
    }
    return len;
}
static void check(enum scenario test, int expected, int attempts)
{
    original_link = true;
    mode = test;
    calls = 0;
    udp_ready = true;
    assert(udp_send_file_end_impl("0001.opus") == expected);
    assert(!file_ack_pending && calls == attempts);
    transport_udp_notify_file_ack(0, NULL, 0, 0);
    assert(!file_ack_sem);
}
int main(void)
{
    check(FAST, 0, 1);
    check(NACK, -EAGAIN, 1);
    assert(nack_bitmap_len == 1 && nack_bitmap[0] == 4 && nack_total_seqs == 4);
    check(RETRY, 0, 2);
    check(LOST, -ETIMEDOUT, 3);
    check(DISCONNECT, -ENOTCONN, 1);
    check(RECONNECT_ACK, -ENOTCONN, 1);
    check(RECONNECT_RETRY, -ENOTCONN, 1);
    check(SEND_ERROR, -ETIMEDOUT, 3);
}
