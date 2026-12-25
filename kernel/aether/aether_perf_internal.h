/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 * AETHER Kernel Sandwiched Control Subsystem
 * Internal Header: Performance & Screen-Off Maintenance Interface
 */

#ifndef _AETHER_PERF_INTERNAL_H
#define _AETHER_PERF_INTERNAL_H

#include <linux/types.h>

void aether_perf_maint_init(void);
void aether_perf_maint_set_enabled(bool enabled);
void aether_perf_maint_trigger(void);

#endif /* _AETHER_PERF_INTERNAL_H */
