/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Flash-budget shims for library functions the image only needs in a
 * degraded form. See linker/sn_reserve.ld for the hard size budget. */

#include <stdio.h>
#include <string.h>

/* The only caller of strerror() in the image is wpa_supplicant's eloop.c
 * (one ERR-level log line). newlib's strerror drags in a 2.7 KB message
 * table; the error number is just as useful in that log. Defining the
 * symbol here keeps lib_a-strerror.o out of the link. */
char *strerror(int err)
{
    static char buf[16];

    snprintf(buf, sizeof(buf), "err %d", err);
    return buf;
}
