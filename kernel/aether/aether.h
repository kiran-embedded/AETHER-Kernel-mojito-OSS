/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 * AETHER Kernel Hardware Control Subsystem
 * Target: Xiaomi Redmi Note 10 (mojito / sunny) | Qualcomm SM6150
 *
 * Master Header: Subsystem Declarations & Core Interfaces
 *
 * Exported state hooks and sysfs interfaces across subsystem modules:
 *   - aether_core.c:    Root kobject /sys/kernel/aether, version & telemetry
 *   - aether_battery.c: Predictive thermal pacing, bypass hold, PMIC control
 *   - aether_audio.c:   Mic filters (HPF), ADC pre-amp & HD2 Hi-Fi
 *   - aether_display.c: Sunlight High-Brightness-Mode (HBM) & DC Dimming
 *   - aether_perf.c:    TCP lowat pacing, dirty page pacing & sched idle
 */

#ifndef _AETHER_H_
#define _AETHER_H_

#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/sched.h>
#include <linux/cred.h>

/* Registered companion app UID check & HMAC session check (implemented in aether_core.c) */
bool aether_uid_is_allowed(uid_t uid);
bool aether_session_is_authorized(void);
void aether_invalidate_sessions(void);
void aether_sha256_digest(const u8 *data, size_t len, u8 out[32]);
bool aether_ct_memeq(const u8 *a, const u8 *b, size_t n);

/*
 * Kernel caller authorization (Strict Control-APK-Only Protocol):
 *  - Only root shell sessions authenticated via /sys/kernel/aether/auth_challenge
 *    and /sys/kernel/aether/auth_session (HMAC-SHA256 with embedded secret)
 *    are permitted to read or write /sys/kernel/aether/ nodes.
 *  - Blanket UID 0 (old WebUI modules, ad-hoc su, other modules) and UID 1000
 *    are rejected with -EACCES.
 */
static inline bool aether_caller_allowed(void)
{
	return aether_session_is_authorized();
}

/* --- Sysfs Node Permissions Helper --- */
/*
 * Automatically grants read-write (0664) permissions to writable nodes
 * and read-only (0444) to status nodes so the WebUI service and companion
 * Quick Settings tiles can interact seamlessly without root latency overhead.
 * In-kernel EL1 verification enforces access authorization.
 */
umode_t aether_attr_is_visible(struct kobject *kobj, struct attribute *attr, int n);

/* --- Audio Subsystem States & Exports --- */
extern int aether_audio_bypass_mode;
extern int aether_mic_hpf_mode;
extern int aether_mic_unmute_delay;
extern int aether_mic_adc_gain;
extern int aether_mic_gain_bottom;
extern int aether_mic_gain_top;
extern int aether_earpiece_boost;
extern int aether_hifi_mode;

void aether_audio_register_sync_cb(void (*cb)(void));
void aether_audio_unregister_sync_cb(void (*cb)(void));
void aether_audio_notify_change(void);

/* --- Battery & Power Subsystem States & Exports --- */
extern int aether_charge_current_limit;
bool aether_is_bypass_active(void);
void aether_notify_usb_change(void);
void aether_update_usb_shield(int deny);
int aether_battery_get_instant_bypass(void);
int aether_battery_set_instant_bypass(int val);
int aether_battery_get_cutoff_limit(void);
int aether_battery_set_cutoff_limit(int val);
int aether_battery_get_cutoff_mode(void);
int aether_battery_set_cutoff_mode(int val);
int aether_battery_get_screen_boost(void);
int aether_battery_set_screen_boost(int val);
int aether_battery_get_current_limit(void);
int aether_battery_set_current_limit(int limit);
const char *aether_battery_get_status_buf(void);
void aether_battery_copy_status(char *dst, size_t len);

/* --- Core Kobject Accessor --- */
struct kobject *aether_get_root_kobj(void);

/* --- Display Subsystem DRM Hooks --- */
extern int aether_get_hbm(void);
extern int aether_set_hbm(int hbm_mode);
extern int aether_get_anti_flicker(void);
extern int aether_set_anti_flicker(int enable);
extern int aether_get_night_light(void);
extern int aether_set_night_light(int enable);
extern unsigned int aether_get_measured_fps(void);

/* --- Performance Subsystem States & Exports --- */
extern int aether_sched_idle_search;
extern int aether_screen_off_compaction;
extern int aether_max_cached_processes;

/* --- Thermal Subsystem States & Exports --- */
const char *aether_thermal_get_mode_str(void);
int aether_thermal_get_target_c(void);
int aether_thermal_get_gpu_target_c(void);

/* --- Subsystem Initialization Prototypes --- */
int aether_battery_init(struct kobject *parent);
int aether_audio_init(struct kobject *parent);
int aether_display_init(struct kobject *parent);
int aether_perf_init(struct kobject *parent);
int aether_thermal_init(struct kobject *parent);
int aether_snapshot_init(struct kobject *parent);

#endif /* _AETHER_H_ */
