/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_AETHER_GATE_H
#define _LINUX_AETHER_GATE_H

#include <linux/types.h>

bool aether_sysfs_write_allowed(void);
void aether_set_boot_helper_active(bool active);

#endif /* _LINUX_AETHER_GATE_H */
