/*
 * Copyright (c) 2026 Seeed Technology Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Fatal-error handling and reset forensics.
 *
 * - k_sys_fatal_error_handler: reboot instead of halting (a halted unit
 *   stays dead until power-cycled; there is no hardware watchdog in this
 *   build) and leave a one-line record in .noinit so the cause survives
 *   the warm reset and can be read over AT (no console in the field). The
 *   record is written FIRST: the log panic that follows can deadlock in a
 *   fault context (the faulting thread may hold the log lock), and a
 *   lock-up reset would otherwise leave nothing behind.
 * - RESETREAS is captured once per boot so AT+WSTA=diag can say why the
 *   previous run ended (lock-up, brown-out, pin, software request, ...).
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

#define FAULT_REC_MAGIC "F1:"

static char fault_rec[48] __attribute__((section(".noinit")));
static uint32_t resetreas_at_boot;
static bool resetreas_captured;

void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
	const struct k_thread *thread = k_current_get();
	const char *name = thread ? k_thread_name_get((struct k_thread *)thread) : NULL;
	size_t len;

	/* Record first — see the file comment. */
	(void)snprintf(fault_rec, sizeof(fault_rec), FAULT_REC_MAGIC "fault %u thr %s",
		       reason, name ? name : "?");
	if (esf != NULL) {
		len = strlen(fault_rec);
		(void)snprintf(fault_rec + len, sizeof(fault_rec) - len, " pc %08lx",
			       (unsigned long)esf->basic.pc);
	}
	LOG_PANIC();
	LOG_ERR("fatal error %u in thread %s, rebooting", reason, name ? name : "?");
	sys_arch_reboot(0);
	CODE_UNREACHABLE;
}

void fault_record_boot(void)
{
	if (!resetreas_captured) {
		resetreas_captured = true;
		resetreas_at_boot = NRF_RESET->RESETREAS;
	}
}

const char *fault_record_get(void)
{
	if (strncmp(fault_rec, FAULT_REC_MAGIC, strlen(FAULT_REC_MAGIC)) != 0) {
		return "";
	}
	return fault_rec + strlen(FAULT_REC_MAGIC);
}

uint32_t fault_record_resetreas(void)
{
	fault_record_boot();
	return resetreas_at_boot;
}
