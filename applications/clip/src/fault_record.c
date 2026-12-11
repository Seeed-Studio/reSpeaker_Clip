/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Fatal-error handling and reset forensics.
 *
 * - k_sys_fatal_error_handler: reboot instead of halting (a halted unit
 *   stays dead until power-cycled) and leave the cause where the next boot
 *   can read it over AT (no console in the field). The cause is a code in
 *   the retention register GPREGRET[1], one byte that every reset keeps:
 *   .noinit RAM does not survive a reset on this board (a word written
 *   there is gone before the first init hook of the next boot runs). The
 *   byte is written FIRST: the
 *   log panic that follows can deadlock in a fault context (the faulting
 *   thread may hold the log lock). The thread and the PC are logged, not
 *   kept.
 * - The hardware watchdog (main.c) leaves its own code there when it stops
 *   feeding on purpose, i.e. when the main thread made no progress.
 * - RESETREAS is captured once per boot, then cleared (its bits add up
 *   until they are), so AT+WSTA=diag can say why the previous run ended: 1 pin
 *   reset, 2 watchdog, 4 debugger, 8 software request (AT+REBOOT, a recorded
 *   fault), 16 lock-up, 32 woken from off. A power cycle sets no bit.
 *   Both are lost on a power cycle, which is intended: they describe the
 *   previous run of this power cycle only. Zephyr logs the full fault
 *   (reason, thread, registers) before this handler runs. */

#include <stdio.h>
#include <string.h>

#include <zephyr/arch/cpu.h>
#include <zephyr/fatal.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <nrfx.h>

/* Provided by the architecture (same declaration NCS's fatal_error.c uses). */
extern void sys_arch_reboot(int type);

LOG_MODULE_REGISTER(fault_rec, LOG_LEVEL_ERR);

/* The code in NRF_POWER->GPREGRET[1] (DTS node gpregret2): bits 7..6 say
 * what it is, bits 5..0 the detail. GPREGRET[0] is MCUboot's boot mode
 * (boot_mode0, written by the USB DFU trigger), not ours to use.
 * 0x40 | reason: a fatal error, the reason as Zephyr numbers it
 * (0 cpu exception, 1 spurious irq, 2 stack check, 3 kernel oops, 4 kernel
 * panic, 16+ the ARM fault types, see arch/arm/arch.h). */
#define FAULT_CODE_FATAL 0x40
#define FAULT_CODE_WDT_STALL 0x81

static char fault_rec[28];
static uint32_t resetreas_at_boot;
static bool resetreas_captured;

void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
	const struct k_thread *thread = k_current_get();
	const char *name = thread ? k_thread_name_get((struct k_thread *)thread) : NULL;

	/* Record first, with what fits the byte; the rest goes to the log. */
	NRF_POWER->GPREGRET[1] = FAULT_CODE_FATAL | (reason & 0x3f);
	LOG_PANIC();
	LOG_ERR("fatal error %u in thread %s pc %08lx, rebooting", reason, name ? name : "?",
		esf ? (unsigned long)esf->basic.pc : 0);
	sys_arch_reboot(0);
	CODE_UNREACHABLE;
}

/* RESETPIN, DOG0, CTRLAP, SREQ, LOCKUP, OFF, LPCOMP, DIF (bits 0-7) and NFC,
 * DOG1, VBUS (bits 24-26). */
#define RESETREAS_KNOWN_BITS 0x07ff00ffU

void fault_record_boot(void)
{
	unsigned int code;

	if (resetreas_captured) {
		return;
	}
	resetreas_captured = true;
	resetreas_at_boot = NRF_RESET->RESETREAS;
	/* The bits add up until they are cleared: without this a watchdog
	 * reset after an ordinary reboot reads 10, not 2. */
	NRF_RESET->RESETREAS = resetreas_at_boot & RESETREAS_KNOWN_BITS;

	code = NRF_POWER->GPREGRET[1] & 0xff;
	NRF_POWER->GPREGRET[1] = 0;   /* read once: the next reset starts empty */
	if (code == FAULT_CODE_WDT_STALL) {
		strcpy(fault_rec, "wdt: main loop stalled");
	} else if ((code & 0xc0) == FAULT_CODE_FATAL) {
		snprintf(fault_rec, sizeof(fault_rec), "fatal %u", code & 0x3f);
	}
}

/* Runs in the watchdog feeder, i.e. in a timer interrupt: a register write. */
void fault_record_wdt_stall(void)
{
	NRF_POWER->GPREGRET[1] = FAULT_CODE_WDT_STALL;
}

const char *fault_record_get(void)
{
	return fault_rec;
}

uint32_t fault_record_resetreas(void)
{
	fault_record_boot();
	return resetreas_at_boot;
}
