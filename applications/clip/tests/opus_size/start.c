/* SPDX-License-Identifier: Apache-2.0 */
#include <stddef.h>
#include <stdint.h>
int main(void);
static int host(int op, void *args) {
    register int r0 __asm("r0") = op;
    register void *r1 __asm("r1") = args;
    __asm volatile("bkpt 0xab" : "+r"(r0) : "r"(r1) : "memory");
    return r0;
}
static char hex[10560];
static int n;
void emit(unsigned char *data, int len) {
    const char *digits = "0123456789abcdef";
    for (int i = 0; i < len; i++) {
        hex[n++] = digits[data[i] >> 4];
        hex[n++] = digits[data[i] & 15];
    }
    if (n >= 8000) {
        hex[n] = 0;
        host(4, hex);
        n = 0;
    }
}
void reset(void) {
    *(volatile uint32_t *)0xe000ed88 |= 0xf << 20;
    __asm volatile("dsb\nisb");
    int err = main();
    hex[n] = 0;
    host(4, hex);
    host(4, err ? "FAIL" : "DONE");
    host(0x18, (void *)0x20026);
    for (;;) {
    }
}
__attribute__((section(".vectors"), used)) void *const vec[] = {(void *)0x38080000, reset};
