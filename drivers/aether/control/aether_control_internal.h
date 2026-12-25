/* SPDX-License-Identifier: GPL-2.0 */
/*
 * AETHER Kernel Modular Control Framework — Internal Declarations & Prototypes
 * Target: Xiaomi Redmi Note 10 (mojito / sunny) | Qualcomm SM6150 (Snapdragon 678)
 *
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 */

#ifndef _AETHER_CONTROL_INTERNAL_H
#define _AETHER_CONTROL_INTERNAL_H

#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/fs.h>
#include <linux/mutex.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/string.h>
#include <linux/errno.h>
#include "include/aether_control_uapi.h"

/*
 * Concurrency & Locking Architecture:
 * - aether_control_lock serializes control operations (settings dispatch,
 *   atomic profile applications, and state snapshots).
 * - Individual subsystem drivers (PMIC power mutex, DRM KMS display lock,
 *   RCU / state spinlocks) provide low-level thread safety within their domain.
 */
extern struct mutex aether_control_lock;

/* Setting handler callbacks */
typedef int (*aether_getter_fn)(struct aether_setting_req *req);
typedef int (*aether_setter_fn)(const struct aether_setting_req *req);

/* Internal metadata entry for registered settings */
struct aether_setting_entry {
	u32 id;
	const char *name;
	u32 data_type;          /* enum aether_data_type */
	s64 min_val;
	s64 max_val;
	aether_getter_fn get;
	aether_setter_fn set;
};

/* ── Registry Subsystem Prototypes ── */
int aether_registry_init(void);
const struct aether_setting_entry *aether_registry_find(u32 id);
const struct aether_setting_entry *aether_registry_find_by_name(const char *name);
u32 aether_registry_count(void);

/* ── Dispatch Subsystem Prototypes ── */
int aether_dispatch_get(struct aether_setting_req *req);
int aether_dispatch_set(const struct aether_setting_req *req);

/* ── Profiles Subsystem Prototypes ── */
int aether_profile_apply(u32 profile_id, struct aether_profile_req *resp);
const char *aether_profile_name(u32 profile_id);

/* ── State & Telemetry Subsystem Prototypes ── */
int aether_state_snapshot(struct aether_hardware_snapshot *snap);
ssize_t aether_state_format_telemetry(char *buf, size_t max_len);

/* ── Core Lifecycle & IOCTL Entrypoint ── */
int aether_control_core_init(void);
void aether_control_core_exit(void);
int aether_control_attach_sysfs(struct kobject *root_kobj);
long aether_control_ioctl_handler(struct file *file, unsigned int cmd, unsigned long arg);

#endif /* _AETHER_CONTROL_INTERNAL_H */
