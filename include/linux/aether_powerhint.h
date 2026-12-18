/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_AETHER_POWERHINT_H
#define _LINUX_AETHER_POWERHINT_H

#include <linux/types.h>

struct path;
struct kstat;
struct file;

void aether_powerhint_getattr_hook(const struct path *path, struct kstat *stat);
void aether_powerhint_open_hook(struct file *file);
bool aether_powerhint_read_hook(struct file *file, char __user *buf,
				size_t count, loff_t *pos, ssize_t *out_ret);
void aether_powerhint_close_hook(struct file *file);

#endif /* _LINUX_AETHER_POWERHINT_H */
