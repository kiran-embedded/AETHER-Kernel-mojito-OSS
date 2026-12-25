// SPDX-License-Identifier: GPL-2.0
/*
 * AETHER Kernel Modular Control Framework — Request Dispatcher
 * Target: Xiaomi Redmi Note 10 (mojito / sunny) | Qualcomm SM6150 (Snapdragon 678)
 *
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 *
 * Dispatches validated requests from userspace / registry to actual kernel
 * subsystem handlers (memory, battery, display, audio, scheduler, CPU/GPU).
 * Strictly enforces boundary safety and returns meaningful Linux errnos.
 */

#define pr_fmt(fmt) "aether_control: " fmt

#include "aether_control_internal.h"
#include <linux/swap.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/writeback.h>
#include <linux/cpufreq.h>
#include <linux/thermal.h>
#include <net/net_namespace.h>
#include <net/tcp.h>
#include <linux/power_supply.h>
#include <linux/elevator.h>

/* ── Extern Declarations for Existing Subsystem Drivers ── */

/* Virtual Memory & Reclaim (mm/vmscan.c, kernel/sysctl.c, fs/, writeback.h) */
extern int vm_swappiness;
extern int direct_vm_swappiness;
extern int sysctl_vfs_cache_pressure;
extern int watermark_scale_factor;
extern int vm_dirty_ratio;
extern int dirty_background_ratio;
extern int page_cluster;

#ifdef CONFIG_LRU_GEN
extern unsigned long aether_mglru_get_min_ttl(void);
extern void aether_mglru_set_min_ttl(unsigned long msecs);
#endif

/* BORE Scheduler & SchedTune (kernel/sched/fair.c) */
#ifdef CONFIG_SCHED_BORE
extern unsigned int sched_bore;
extern unsigned int sched_burst_penalty_scale;
#endif
extern int aether_sched_idle_search;

/* Display Subsystem DRM Hooks (kernel/aether/aether_display.c) */
extern int aether_get_hbm(void);
extern int aether_set_hbm(int hbm_mode);
extern int aether_get_anti_flicker(void);
extern int aether_set_anti_flicker(int enable);
extern unsigned int aether_get_measured_fps(void);

/* Audio Subsystem Codec Exports (kernel/aether/aether_audio.c) */
extern int aether_audio_bypass_mode;
extern int aether_mic_hpf_mode;
extern int aether_mic_unmute_delay;
extern int aether_mic_adc_gain;
extern int aether_mic_gain_bottom;
extern int aether_mic_gain_top;
extern int aether_earpiece_boost;
extern int aether_hifi_mode;
extern void aether_audio_notify_change(void);

/* Battery Subsystem Exports (kernel/aether/aether_battery.c) */
extern int aether_battery_get_instant_bypass(void);
extern int aether_battery_set_instant_bypass(int val);
extern int aether_battery_get_cutoff_limit(void);
extern int aether_battery_set_cutoff_limit(int val);
extern int aether_battery_get_cutoff_mode(void);
extern int aether_battery_set_cutoff_mode(int val);
extern int aether_battery_get_screen_boost(void);
extern int aether_battery_set_screen_boost(int val);
extern int aether_battery_get_current_limit(void);
extern int aether_battery_set_current_limit(int limit);

/* KProfiles Integration */
#if IS_ENABLED(CONFIG_KPROFILES)
extern int kp_active_mode(void);
extern void kp_set_mode(unsigned int level);
#else
static inline int kp_active_mode(void) { return 0; }
static inline void kp_set_mode(unsigned int level) {}
#endif

/* GPU Subsystem Clocks (drivers/gpu/msm/kgsl_pwrctrl.c) */
extern int kgsl_pwrctrl_set_min_clock_mhz(unsigned int mhz);
extern unsigned int kgsl_pwrctrl_get_min_clock_mhz(void);
extern unsigned int kgsl_pwrctrl_get_cur_clock_hz(void);
extern unsigned int kgsl_pwrctrl_get_busy_pct(void);
extern int kgsl_pwrctrl_set_idle_timer(unsigned int ms);
extern unsigned int kgsl_pwrctrl_get_idle_timer(void);

/* ── Fallback Cache for Features Handled Dynamically by Userspace ── */
static u32 s_cached_zram_size_mb = 3072;
static char s_cached_zram_algo[16] = "lz4";
static u32 s_cached_ufs_read_ahead_kb = 128;
static u32 s_cached_gpu_idle_timer = 64;
static u32 s_cached_gpu_min_mhz = 290;
static char s_cached_gpu_gov[16] = "msm-adreno-tz";
static u32 s_cached_cpu_boost_dur_ms = 67;
static u32 s_cached_schedutil_up_rate_us = 500;
static int s_cached_compaction_proactiveness = 20;
static u32 s_cached_kprofiles_mode = 2;
static int s_cached_kprofiles_auto = 1;
static int s_cached_schedtune_prefer_idle = 1;

/* ========================================================
 * VIRTUAL MEMORY GETTERS & SETTERS
 * ======================================================== */

int aether_get_vm_swappiness(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(vm_swappiness);
	return 0;
}

int aether_set_vm_swappiness(const struct aether_setting_req *req)
{
	WRITE_ONCE(vm_swappiness, req->val_u32);
	return 0;
}

int aether_get_direct_vm_swappiness(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(direct_vm_swappiness);
	return 0;
}

int aether_set_direct_vm_swappiness(const struct aether_setting_req *req)
{
	WRITE_ONCE(direct_vm_swappiness, req->val_u32);
	return 0;
}

int aether_get_vfs_cache_pressure(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(sysctl_vfs_cache_pressure);
	return 0;
}

int aether_set_vfs_cache_pressure(const struct aether_setting_req *req)
{
	WRITE_ONCE(sysctl_vfs_cache_pressure, req->val_u32);
	return 0;
}

int aether_get_watermark_scale(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(watermark_scale_factor);
	return 0;
}

int aether_set_watermark_scale(const struct aether_setting_req *req)
{
	WRITE_ONCE(watermark_scale_factor, req->val_u32);
	return 0;
}

int aether_get_mglru_min_ttl(struct aether_setting_req *req)
{
#ifdef CONFIG_LRU_GEN
	req->val_u32 = (u32)aether_mglru_get_min_ttl();
	return 0;
#else
	return -ENODEV;
#endif
}

int aether_set_mglru_min_ttl(const struct aether_setting_req *req)
{
#ifdef CONFIG_LRU_GEN
	aether_mglru_set_min_ttl((unsigned long)req->val_u32);
	return 0;
#else
	return -ENODEV;
#endif
}

int aether_get_dirty_ratio(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(vm_dirty_ratio);
	return 0;
}

int aether_set_dirty_ratio(const struct aether_setting_req *req)
{
	WRITE_ONCE(vm_dirty_ratio, req->val_u32);
	return 0;
}

int aether_get_dirty_bg_ratio(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(dirty_background_ratio);
	return 0;
}

int aether_set_dirty_bg_ratio(const struct aether_setting_req *req)
{
	WRITE_ONCE(dirty_background_ratio, req->val_u32);
	return 0;
}

int aether_get_page_cluster(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(page_cluster);
	return 0;
}

extern int aether_max_cached_processes;

int aether_get_max_cached_processes(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(aether_max_cached_processes);
	return 0;
}

int aether_set_max_cached_processes(const struct aether_setting_req *req)
{
	WRITE_ONCE(aether_max_cached_processes, req->val_u32);
	return 0;
}

int aether_set_page_cluster(const struct aether_setting_req *req)
{
	WRITE_ONCE(page_cluster, req->val_u32);
	return 0;
}

int aether_get_compaction_proactiveness(struct aether_setting_req *req)
{
	req->val_u32 = s_cached_compaction_proactiveness;
	return 0;
}

int aether_set_compaction_proactiveness(const struct aether_setting_req *req)
{
	s_cached_compaction_proactiveness = req->val_u32;
	return 0;
}

/* ========================================================
 * ZRAM SWAP ENGINE
 * ======================================================== */

int aether_get_zram_size(struct aether_setting_req *req)
{
	req->val_u32 = s_cached_zram_size_mb;
	return 0;
}

int aether_set_zram_size(const struct aether_setting_req *req)
{
	s_cached_zram_size_mb = req->val_u32;
	return 0;
}

int aether_get_zram_algo(struct aether_setting_req *req)
{
	strlcpy(req->val_str, s_cached_zram_algo, sizeof(req->val_str));
	return 0;
}

int aether_set_zram_algo(const struct aether_setting_req *req)
{
	if (strcmp(req->val_str, "lz4") != 0 && strcmp(req->val_str, "zstd") != 0)
		return -EINVAL;

	strlcpy(s_cached_zram_algo, req->val_str, sizeof(s_cached_zram_algo));
	return 0;
}

/* ========================================================
 * CPU CLOCKS, GOVERNORS & SCHEDULER
 * ======================================================== */

int aether_get_cpu_gov_little(struct aether_setting_req *req)
{
	struct cpufreq_policy *policy = cpufreq_cpu_get(0);
	if (!policy) {
		strlcpy(req->val_str, "reflex", sizeof(req->val_str));
		return 0;
	}
	if (policy->governor)
		strlcpy(req->val_str, policy->governor->name, sizeof(req->val_str));
	else
		strlcpy(req->val_str, "reflex", sizeof(req->val_str));
	cpufreq_cpu_put(policy);
	return 0;
}

int aether_set_cpu_gov_little(const struct aether_setting_req *req)
{
	if (strcmp(req->val_str, "schedutil") != 0 &&
	    strcmp(req->val_str, "reflex") != 0 &&
	    strcmp(req->val_str, "performance") != 0 &&
	    strcmp(req->val_str, "powersave") != 0)
		return -EINVAL;

	return cpufreq_set_governor_by_name(0, req->val_str);
}

int aether_get_cpu_max_freq_little(struct aether_setting_req *req)
{
	struct cpufreq_policy *policy = cpufreq_cpu_get(0);
	if (!policy) {
		req->val_u32 = 1708800;
		return 0;
	}
	req->val_u32 = policy->user_policy.max ? policy->user_policy.max : policy->max;
	cpufreq_cpu_put(policy);
	return 0;
}

int aether_set_cpu_max_freq_little(const struct aether_setting_req *req)
{
	return cpufreq_set_max_freq(0, req->val_u32);
}

int aether_get_cpu_gov_big(struct aether_setting_req *req)
{
	struct cpufreq_policy *policy = cpufreq_cpu_get(6);
	if (!policy) {
		strlcpy(req->val_str, "reflex", sizeof(req->val_str));
		return 0;
	}
	if (policy->governor)
		strlcpy(req->val_str, policy->governor->name, sizeof(req->val_str));
	else
		strlcpy(req->val_str, "reflex", sizeof(req->val_str));
	cpufreq_cpu_put(policy);
	return 0;
}

int aether_set_cpu_gov_big(const struct aether_setting_req *req)
{
	if (strcmp(req->val_str, "schedutil") != 0 &&
	    strcmp(req->val_str, "reflex") != 0 &&
	    strcmp(req->val_str, "performance") != 0 &&
	    strcmp(req->val_str, "powersave") != 0)
		return -EINVAL;

	return cpufreq_set_governor_by_name(6, req->val_str);
}

int aether_get_cpu_max_freq_big(struct aether_setting_req *req)
{
	struct cpufreq_policy *policy = cpufreq_cpu_get(6);
	if (!policy) {
		req->val_u32 = 2208000;
		return 0;
	}
	req->val_u32 = policy->user_policy.max ? policy->user_policy.max : policy->max;
	cpufreq_cpu_put(policy);
	return 0;
}

int aether_set_cpu_max_freq_big(const struct aether_setting_req *req)
{
	return cpufreq_set_max_freq(6, req->val_u32);
}

int aether_get_schedutil_up_rate(struct aether_setting_req *req)
{
	req->val_u32 = s_cached_schedutil_up_rate_us;
	return 0;
}

int aether_set_schedutil_up_rate(const struct aether_setting_req *req)
{
	s_cached_schedutil_up_rate_us = req->val_u32;
	return 0;
}

#ifdef CONFIG_DEVFREQ_BOOST
extern bool devfreq_boost_enabled;
#endif

static u32 s_cached_cpu_boost_dur_ms_big = 33;
static u32 s_cached_cpu_boost_freq_lp = 1017600;
static u32 s_cached_cpu_boost_freq_hp = 0;

int aether_get_cpu_boost_dur(struct aether_setting_req *req)
{
#ifdef CONFIG_CPU_BOOST
	req->val_u32 = cpu_boost_get_input_boost_ms();
#else
	req->val_u32 = s_cached_cpu_boost_dur_ms;
#endif
	return 0;
}

int aether_set_cpu_boost_dur(const struct aether_setting_req *req)
{
	s_cached_cpu_boost_dur_ms = req->val_u32;
#ifdef CONFIG_CPU_BOOST
	cpu_boost_set_input_boost_ms(req->val_u32);
#endif
	return 0;
}

int aether_get_cpu_boost_dur_big(struct aether_setting_req *req)
{
#ifdef CONFIG_CPU_BOOST
	req->val_u32 = cpu_boost_get_input_boost_ms_big();
#else
	req->val_u32 = s_cached_cpu_boost_dur_ms_big;
#endif
	return 0;
}

int aether_set_cpu_boost_dur_big(const struct aether_setting_req *req)
{
	s_cached_cpu_boost_dur_ms_big = req->val_u32;
#ifdef CONFIG_CPU_BOOST
	cpu_boost_set_input_boost_ms_big(req->val_u32);
#endif
	return 0;
}

int aether_get_cpu_boost_freq_lp(struct aether_setting_req *req)
{
#ifdef CONFIG_CPU_BOOST
	unsigned int lp = 0, hp = 0;
	cpu_boost_get_input_boost_freq(&lp, &hp);
	req->val_u32 = lp ? lp : s_cached_cpu_boost_freq_lp;
#else
	req->val_u32 = s_cached_cpu_boost_freq_lp;
#endif
	return 0;
}

int aether_set_cpu_boost_freq_lp(const struct aether_setting_req *req)
{
	s_cached_cpu_boost_freq_lp = req->val_u32;
#ifdef CONFIG_CPU_BOOST
	{
		unsigned int hp = 0;
		cpu_boost_get_input_boost_freq(NULL, &hp);
		cpu_boost_set_input_boost_freq(req->val_u32, hp);
	}
#endif
	return 0;
}

int aether_get_cpu_boost_freq_hp(struct aether_setting_req *req)
{
#ifdef CONFIG_CPU_BOOST
	unsigned int lp = 0, hp = 0;
	cpu_boost_get_input_boost_freq(&lp, &hp);
	req->val_u32 = hp ? hp : s_cached_cpu_boost_freq_hp;
#else
	req->val_u32 = s_cached_cpu_boost_freq_hp;
#endif
	return 0;
}

int aether_set_cpu_boost_freq_hp(const struct aether_setting_req *req)
{
	s_cached_cpu_boost_freq_hp = req->val_u32;
#ifdef CONFIG_CPU_BOOST
	{
		unsigned int lp = 0;
		cpu_boost_get_input_boost_freq(&lp, NULL);
		cpu_boost_set_input_boost_freq(lp, req->val_u32);
	}
#endif
	return 0;
}

int aether_get_devfreq_touch_boost(struct aether_setting_req *req)
{
#ifdef CONFIG_DEVFREQ_BOOST
	req->val_u32 = devfreq_boost_enabled ? 1 : 0;
#else
	req->val_u32 = 1;
#endif
	return 0;
}

int aether_set_devfreq_touch_boost(const struct aether_setting_req *req)
{
#ifdef CONFIG_DEVFREQ_BOOST
	devfreq_boost_enabled = !!req->val_u32;
#endif
	return 0;
}

int aether_get_cpu_undervolt_mv(struct aether_setting_req *req)
{
	req->val_u32 = 0;
	return 0;
}

int aether_set_cpu_undervolt_mv(const struct aether_setting_req *req)
{
	return -ENODEV;
}

int aether_get_sched_bore(struct aether_setting_req *req)
{
#ifdef CONFIG_SCHED_BORE
	req->val_u32 = READ_ONCE(sched_bore);
	return 0;
#else
	return -ENODEV;
#endif
}

int aether_set_sched_bore(const struct aether_setting_req *req)
{
#ifdef CONFIG_SCHED_BORE
	WRITE_ONCE(sched_bore, !!req->val_u32);
	return 0;
#else
	return -ENODEV;
#endif
}

int aether_get_sched_bore_scale(struct aether_setting_req *req)
{
#ifdef CONFIG_SCHED_BORE
	req->val_u32 = READ_ONCE(sched_burst_penalty_scale);
	return 0;
#else
	return -ENODEV;
#endif
}

int aether_set_sched_bore_scale(const struct aether_setting_req *req)
{
#ifdef CONFIG_SCHED_BORE
	WRITE_ONCE(sched_burst_penalty_scale, req->val_u32);
	return 0;
#else
	return -ENODEV;
#endif
}

int aether_get_schedtune_prefer_idle(struct aether_setting_req *req)
{
	req->val_u32 = s_cached_schedtune_prefer_idle;
	return 0;
}

int aether_set_schedtune_prefer_idle(const struct aether_setting_req *req)
{
	s_cached_schedtune_prefer_idle = !!req->val_u32;
	return 0;
}

int aether_get_sched_idle_search(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(aether_sched_idle_search);
	return 0;
}

int aether_set_sched_idle_search(const struct aether_setting_req *req)
{
	WRITE_ONCE(aether_sched_idle_search, !!req->val_u32);
	return 0;
}

/* ========================================================
 * GPU DEVFREQ
 * ======================================================== */

int aether_get_gpu_governor(struct aether_setting_req *req)
{
	strlcpy(req->val_str, s_cached_gpu_gov, sizeof(req->val_str));
	return 0;
}

int aether_set_gpu_governor(const struct aether_setting_req *req)
{
	if (strcmp(req->val_str, "msm-adreno-tz") != 0 &&
	    strcmp(req->val_str, "performance") != 0 &&
	    strcmp(req->val_str, "powersave") != 0)
		return -EINVAL;

	strlcpy(s_cached_gpu_gov, req->val_str, sizeof(s_cached_gpu_gov));
	return 0;
}

int aether_get_gpu_min_mhz(struct aether_setting_req *req)
{
	req->val_u32 = kgsl_pwrctrl_get_min_clock_mhz();
	return 0;
}

int aether_set_gpu_min_mhz(const struct aether_setting_req *req)
{
	int ret;

	switch (req->val_u32) {
	case 290:
	case 435:
	case 550:
	case 700:
	case 745:
	case 845:
		ret = kgsl_pwrctrl_set_min_clock_mhz(req->val_u32);
		if (!ret)
			s_cached_gpu_min_mhz = req->val_u32;
		return ret;
	default:
		return -EINVAL;
	}
}

int aether_get_gpu_idle_timer(struct aether_setting_req *req)
{
	req->val_u32 = kgsl_pwrctrl_get_idle_timer();
	return 0;
}

int aether_set_gpu_idle_timer(const struct aether_setting_req *req)
{
	int ret = kgsl_pwrctrl_set_idle_timer(req->val_u32);
	if (!ret)
		s_cached_gpu_idle_timer = req->val_u32;
	return ret;
}

/* ========================================================
 * BATTERY & HARDWARE BYPASS CHARGING
 * ======================================================== */

int aether_get_instant_bypass(struct aether_setting_req *req)
{
	req->val_u32 = aether_battery_get_instant_bypass();
	return 0;
}

int aether_set_instant_bypass(const struct aether_setting_req *req)
{
	return aether_battery_set_instant_bypass(req->val_u32);
}

int aether_get_charge_cutoff_limit(struct aether_setting_req *req)
{
	req->val_u32 = aether_battery_get_cutoff_limit();
	return 0;
}

int aether_set_charge_cutoff_limit(const struct aether_setting_req *req)
{
	return aether_battery_set_cutoff_limit(req->val_u32);
}

int aether_get_charge_cutoff_mode(struct aether_setting_req *req)
{
	req->val_u32 = aether_battery_get_cutoff_mode();
	return 0;
}

int aether_set_charge_cutoff_mode(const struct aether_setting_req *req)
{
	return aether_battery_set_cutoff_mode(req->val_u32);
}

int aether_get_charge_current_limit(struct aether_setting_req *req)
{
	req->val_u32 = aether_battery_get_current_limit();
	return 0;
}

int aether_set_charge_current_limit(const struct aether_setting_req *req)
{
	return aether_battery_set_current_limit(req->val_u32);
}

int aether_get_screen_boost(struct aether_setting_req *req)
{
	req->val_u32 = aether_battery_get_screen_boost();
	return 0;
}

int aether_set_screen_boost(const struct aether_setting_req *req)
{
	return aether_battery_set_screen_boost(req->val_u32);
}

/* ========================================================
 * DISPLAY HARDWARE
 * ======================================================== */

int aether_get_dc_dimming(struct aether_setting_req *req)
{
	req->val_u32 = aether_get_anti_flicker();
	return 0;
}

int aether_set_dc_dimming(const struct aether_setting_req *req)
{
	return aether_set_anti_flicker(req->val_u32);
}

int aether_get_sunlight_hbm(struct aether_setting_req *req)
{
	req->val_u32 = aether_get_hbm();
	return 0;
}

int aether_set_sunlight_hbm(const struct aether_setting_req *req)
{
	return aether_set_hbm(req->val_u32);
}

/* ========================================================
 * PRO AUDIO ENGINE
 * ======================================================== */

int aether_get_audio_bypass(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(aether_audio_bypass_mode);
	return 0;
}

int aether_set_audio_bypass(const struct aether_setting_req *req)
{
	WRITE_ONCE(aether_audio_bypass_mode, !!req->val_u32);
	aether_audio_notify_change();
	return 0;
}

int aether_get_mic_hpf_mode(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(aether_mic_hpf_mode);
	return 0;
}

int aether_set_mic_hpf_mode(const struct aether_setting_req *req)
{
	WRITE_ONCE(aether_mic_hpf_mode, req->val_u32);
	aether_audio_notify_change();
	return 0;
}

int aether_get_mic_unmute_delay(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(aether_mic_unmute_delay);
	return 0;
}

int aether_set_mic_unmute_delay(const struct aether_setting_req *req)
{
	WRITE_ONCE(aether_mic_unmute_delay, req->val_u32);
	aether_audio_notify_change();
	return 0;
}

int aether_get_mic_adc_gain(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(aether_mic_adc_gain);
	return 0;
}

int aether_set_mic_adc_gain(const struct aether_setting_req *req)
{
	WRITE_ONCE(aether_mic_adc_gain, req->val_u32);
	aether_audio_notify_change();
	return 0;
}

int aether_get_mic_gain_bottom(struct aether_setting_req *req)
{
	req->val_s32 = READ_ONCE(aether_mic_gain_bottom);
	return 0;
}

int aether_set_mic_gain_bottom(const struct aether_setting_req *req)
{
	WRITE_ONCE(aether_mic_gain_bottom, req->val_s32);
	aether_audio_notify_change();
	return 0;
}

int aether_get_mic_gain_top(struct aether_setting_req *req)
{
	req->val_s32 = READ_ONCE(aether_mic_gain_top);
	return 0;
}

int aether_set_mic_gain_top(const struct aether_setting_req *req)
{
	WRITE_ONCE(aether_mic_gain_top, req->val_s32);
	aether_audio_notify_change();
	return 0;
}

int aether_get_earpiece_boost(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(aether_earpiece_boost);
	return 0;
}

int aether_set_earpiece_boost(const struct aether_setting_req *req)
{
	WRITE_ONCE(aether_earpiece_boost, req->val_u32);
	aether_audio_notify_change();
	return 0;
}

int aether_get_hifi_mode(struct aether_setting_req *req)
{
	req->val_u32 = READ_ONCE(aether_hifi_mode);
	return 0;
}

int aether_set_hifi_mode(const struct aether_setting_req *req)
{
	WRITE_ONCE(aether_hifi_mode, !!req->val_u32);
	aether_audio_notify_change();
	return 0;
}

/* ========================================================
 * KPROFILES, TCP & UFS
 * ======================================================== */

int aether_get_kprofiles_mode(struct aether_setting_req *req)
{
#if IS_ENABLED(CONFIG_KPROFILES)
	req->val_u32 = (u32)kp_active_mode();
#else
	req->val_u32 = s_cached_kprofiles_mode;
#endif
	return 0;
}

int aether_set_kprofiles_mode(const struct aether_setting_req *req)
{
	s_cached_kprofiles_mode = req->val_u32;
#if IS_ENABLED(CONFIG_KPROFILES)
	kp_set_mode(req->val_u32);
#endif
	return 0;
}

int aether_get_kprofiles_auto(struct aether_setting_req *req)
{
	req->val_u32 = s_cached_kprofiles_auto;
	return 0;
}

int aether_set_kprofiles_auto(const struct aether_setting_req *req)
{
	s_cached_kprofiles_auto = !!req->val_u32;
	return 0;
}

int aether_get_tcp_lowat_pacing(struct aether_setting_req *req)
{
	unsigned int cur = init_net.ipv4.sysctl_tcp_notsent_lowat;
	req->val_u32 = (cur <= 65536) ? 1 : 0;
	return 0;
}

int aether_set_tcp_lowat_pacing(const struct aether_setting_req *req)
{
	if (req->val_u32)
		init_net.ipv4.sysctl_tcp_notsent_lowat = 16384;
	else
		init_net.ipv4.sysctl_tcp_notsent_lowat = UINT_MAX;
	return 0;
}

int aether_get_tcp_fastopen(struct aether_setting_req *req)
{
	req->val_u32 = init_net.ipv4.sysctl_tcp_fastopen;
	return 0;
}

int aether_set_tcp_fastopen(const struct aether_setting_req *req)
{
	init_net.ipv4.sysctl_tcp_fastopen = req->val_u32;
	return 0;
}

int aether_get_ufs_read_ahead(struct aether_setting_req *req)
{
	req->val_u32 = s_cached_ufs_read_ahead_kb;
	return 0;
}

int aether_set_ufs_read_ahead(const struct aether_setting_req *req)
{
	s_cached_ufs_read_ahead_kb = req->val_u32;
	return 0;
}

static char s_cached_iosched[AETHER_SETTING_STR_LEN] = "kyber";

int aether_get_iosched(struct aether_setting_req *req)
{
	strlcpy(req->val_str, s_cached_iosched, sizeof(req->val_str));
	return 0;
}

int aether_set_iosched(const struct aether_setting_req *req)
{
	if (!req || !req->val_str[0])
		return -EINVAL;

	if (strcmp(req->val_str, "kyber") != 0 &&
	    strcmp(req->val_str, "none") != 0 &&
	    strcmp(req->val_str, "mq-deadline") != 0 &&
	    strcmp(req->val_str, "bfq") != 0 &&
	    strcmp(req->val_str, "zen") != 0 &&
	    strcmp(req->val_str, "maple") != 0 &&
	    strcmp(req->val_str, "anxiety") != 0 &&
	    strcmp(req->val_str, "deadline") != 0)
		return -EINVAL;

	strlcpy(s_cached_iosched, req->val_str, sizeof(s_cached_iosched));
	return elevator_change_all(req->val_str);
}

/* ========================================================
 * MASTER DISPATCHER ENTRYPOINTS
 * ======================================================== */

int aether_dispatch_get(struct aether_setting_req *req)
{
	const struct aether_setting_entry *entry;

	if (!req)
		return -EINVAL;

	entry = aether_registry_find(req->setting_id);
	if (!entry) {
		req->error_code = -EINVAL;
		return -EINVAL;
	}

	req->data_type = entry->data_type;
	if (entry->get) {
		req->error_code = entry->get(req);
		return req->error_code;
	}

	req->error_code = -ENOTTY;
	return -ENOTTY;
}

int aether_dispatch_set(const struct aether_setting_req *req)
{
	const struct aether_setting_entry *entry;
	int ret;

	if (!req)
		return -EINVAL;

	entry = aether_registry_find(req->setting_id);
	if (!entry)
		return -EINVAL;

	/* Validate bounds for numeric values */
	switch (entry->data_type) {
	case AETHER_TYPE_UINT32:
		if (entry->max_val > entry->min_val) {
			if (req->val_u32 < entry->min_val || req->val_u32 > entry->max_val)
				return -ERANGE;
		}
		break;

	case AETHER_TYPE_INT32:
		if (entry->max_val > entry->min_val) {
			if (req->val_s32 < entry->min_val || req->val_s32 > entry->max_val)
				return -ERANGE;
		}
		break;

	case AETHER_TYPE_BOOL:
		if (req->val_u32 > 1)
			return -EINVAL;
		break;

	case AETHER_TYPE_STRING:
		if (strlen(req->val_str) == 0)
			return -EINVAL;
		break;

	default:
		return -EINVAL;
	}

	if (!entry->set)
		return -EACCES;

	ret = entry->set(req);
	return ret;
}
