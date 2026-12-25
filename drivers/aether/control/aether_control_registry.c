// SPDX-License-Identifier: GPL-2.0
/*
 * AETHER Kernel Modular Control Framework — Central Settings Registry
 * Target: Xiaomi Redmi Note 10 (mojito / sunny) | Qualcomm SM6150 (Snapdragon 678)
 *
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 *
 * Provides a single authoritative catalog of all supported kernel controls,
 * with metadata, data types, permitted operating bounds, and duplicate checks.
 */

#define pr_fmt(fmt) "aether_control: " fmt

#include "aether_control_internal.h"
#include <linux/ctype.h>

/* Forward declarations for dispatch handlers in aether_control_dispatch.c */
int aether_get_vm_swappiness(struct aether_setting_req *req);
int aether_set_vm_swappiness(const struct aether_setting_req *req);
int aether_get_direct_vm_swappiness(struct aether_setting_req *req);
int aether_set_direct_vm_swappiness(const struct aether_setting_req *req);
int aether_get_vfs_cache_pressure(struct aether_setting_req *req);
int aether_set_vfs_cache_pressure(const struct aether_setting_req *req);
int aether_get_watermark_scale(struct aether_setting_req *req);
int aether_set_watermark_scale(const struct aether_setting_req *req);
int aether_get_mglru_min_ttl(struct aether_setting_req *req);
int aether_set_mglru_min_ttl(const struct aether_setting_req *req);
int aether_get_dirty_ratio(struct aether_setting_req *req);
int aether_set_dirty_ratio(const struct aether_setting_req *req);
int aether_get_dirty_bg_ratio(struct aether_setting_req *req);
int aether_set_dirty_bg_ratio(const struct aether_setting_req *req);
int aether_get_page_cluster(struct aether_setting_req *req);
int aether_set_page_cluster(const struct aether_setting_req *req);
int aether_get_max_cached_processes(struct aether_setting_req *req);
int aether_set_max_cached_processes(const struct aether_setting_req *req);
int aether_get_compaction_proactiveness(struct aether_setting_req *req);
int aether_set_compaction_proactiveness(const struct aether_setting_req *req);

int aether_get_zram_size(struct aether_setting_req *req);
int aether_set_zram_size(const struct aether_setting_req *req);
int aether_get_zram_algo(struct aether_setting_req *req);
int aether_set_zram_algo(const struct aether_setting_req *req);

int aether_get_cpu_gov_little(struct aether_setting_req *req);
int aether_set_cpu_gov_little(const struct aether_setting_req *req);
int aether_get_cpu_max_freq_little(struct aether_setting_req *req);
int aether_set_cpu_max_freq_little(const struct aether_setting_req *req);
int aether_get_cpu_gov_big(struct aether_setting_req *req);
int aether_set_cpu_gov_big(const struct aether_setting_req *req);
int aether_get_cpu_max_freq_big(struct aether_setting_req *req);
int aether_set_cpu_max_freq_big(const struct aether_setting_req *req);
int aether_get_schedutil_up_rate(struct aether_setting_req *req);
int aether_set_schedutil_up_rate(const struct aether_setting_req *req);
int aether_get_cpu_boost_dur(struct aether_setting_req *req);
int aether_set_cpu_boost_dur(const struct aether_setting_req *req);
int aether_get_cpu_boost_dur_big(struct aether_setting_req *req);
int aether_set_cpu_boost_dur_big(const struct aether_setting_req *req);
int aether_get_cpu_boost_freq_lp(struct aether_setting_req *req);
int aether_set_cpu_boost_freq_lp(const struct aether_setting_req *req);
int aether_get_cpu_boost_freq_hp(struct aether_setting_req *req);
int aether_set_cpu_boost_freq_hp(const struct aether_setting_req *req);
int aether_get_devfreq_touch_boost(struct aether_setting_req *req);
int aether_set_devfreq_touch_boost(const struct aether_setting_req *req);
int aether_get_sched_bore(struct aether_setting_req *req);
int aether_set_sched_bore(const struct aether_setting_req *req);
int aether_get_sched_bore_scale(struct aether_setting_req *req);
int aether_set_sched_bore_scale(const struct aether_setting_req *req);
int aether_get_schedtune_prefer_idle(struct aether_setting_req *req);
int aether_set_schedtune_prefer_idle(const struct aether_setting_req *req);
int aether_get_sched_idle_search(struct aether_setting_req *req);
int aether_set_sched_idle_search(const struct aether_setting_req *req);

int aether_get_gpu_governor(struct aether_setting_req *req);
int aether_set_gpu_governor(const struct aether_setting_req *req);
int aether_get_gpu_min_mhz(struct aether_setting_req *req);
int aether_set_gpu_min_mhz(const struct aether_setting_req *req);
int aether_get_gpu_idle_timer(struct aether_setting_req *req);
int aether_set_gpu_idle_timer(const struct aether_setting_req *req);

int aether_get_instant_bypass(struct aether_setting_req *req);
int aether_set_instant_bypass(const struct aether_setting_req *req);
int aether_get_charge_cutoff_limit(struct aether_setting_req *req);
int aether_set_charge_cutoff_limit(const struct aether_setting_req *req);
int aether_get_charge_cutoff_mode(struct aether_setting_req *req);
int aether_set_charge_cutoff_mode(const struct aether_setting_req *req);
int aether_get_charge_current_limit(struct aether_setting_req *req);
int aether_set_charge_current_limit(const struct aether_setting_req *req);
int aether_get_screen_boost(struct aether_setting_req *req);
int aether_set_screen_boost(const struct aether_setting_req *req);

int aether_get_dc_dimming(struct aether_setting_req *req);
int aether_set_dc_dimming(const struct aether_setting_req *req);
int aether_get_sunlight_hbm(struct aether_setting_req *req);
int aether_set_sunlight_hbm(const struct aether_setting_req *req);

int aether_get_audio_bypass(struct aether_setting_req *req);
int aether_set_audio_bypass(const struct aether_setting_req *req);
int aether_get_mic_hpf_mode(struct aether_setting_req *req);
int aether_set_mic_hpf_mode(const struct aether_setting_req *req);
int aether_get_mic_unmute_delay(struct aether_setting_req *req);
int aether_set_mic_unmute_delay(const struct aether_setting_req *req);
int aether_get_mic_adc_gain(struct aether_setting_req *req);
int aether_set_mic_adc_gain(const struct aether_setting_req *req);
int aether_get_mic_gain_bottom(struct aether_setting_req *req);
int aether_set_mic_gain_bottom(const struct aether_setting_req *req);
int aether_get_mic_gain_top(struct aether_setting_req *req);
int aether_set_mic_gain_top(const struct aether_setting_req *req);
int aether_get_earpiece_boost(struct aether_setting_req *req);
int aether_set_earpiece_boost(const struct aether_setting_req *req);
int aether_get_hifi_mode(struct aether_setting_req *req);
int aether_set_hifi_mode(const struct aether_setting_req *req);

int aether_get_kprofiles_mode(struct aether_setting_req *req);
int aether_set_kprofiles_mode(const struct aether_setting_req *req);
int aether_get_kprofiles_auto(struct aether_setting_req *req);
int aether_set_kprofiles_auto(const struct aether_setting_req *req);

int aether_get_tcp_lowat_pacing(struct aether_setting_req *req);
int aether_set_tcp_lowat_pacing(const struct aether_setting_req *req);
int aether_get_tcp_fastopen(struct aether_setting_req *req);
int aether_set_tcp_fastopen(const struct aether_setting_req *req);
int aether_get_ufs_read_ahead(struct aether_setting_req *req);
int aether_set_ufs_read_ahead(const struct aether_setting_req *req);
int aether_get_cpu_undervolt_mv(struct aether_setting_req *req);
int aether_set_cpu_undervolt_mv(const struct aether_setting_req *req);
int aether_get_iosched(struct aether_setting_req *req);
int aether_set_iosched(const struct aether_setting_req *req);

/*
 * Static Master Registry Table
 * Encapsulates validation constraints and links to subsystem adapters.
 */
static const struct aether_setting_entry aether_settings_table[] = {
	/* ── Virtual Memory ── */
	{
		.id        = AETHER_SET_SWAPPINESS,
		.name      = "swappiness",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 200,
		.get       = aether_get_vm_swappiness,
		.set       = aether_set_vm_swappiness,
	},
	{
		.id        = AETHER_SET_DIRECT_VM_SWAPPINESS,
		.name      = "direct_vm_swappiness",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 200,
		.get       = aether_get_direct_vm_swappiness,
		.set       = aether_set_direct_vm_swappiness,
	},
	{
		.id        = AETHER_SET_VFS_CACHE_PRESSURE,
		.name      = "vfs_cache_pressure",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 200,
		.get       = aether_get_vfs_cache_pressure,
		.set       = aether_set_vfs_cache_pressure,
	},
	{
		.id        = AETHER_SET_WATERMARK_SCALE,
		.name      = "watermark_scale_factor",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 1,
		.max_val   = 100,
		.get       = aether_get_watermark_scale,
		.set       = aether_set_watermark_scale,
	},
	{
		.id        = AETHER_SET_MGLRU_MIN_TTL_MS,
		.name      = "mglru_min_ttl_ms",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 5000,
		.get       = aether_get_mglru_min_ttl,
		.set       = aether_set_mglru_min_ttl,
	},
	{
		.id        = AETHER_SET_DIRTY_RATIO,
		.name      = "dirty_ratio",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 1,
		.max_val   = 50,
		.get       = aether_get_dirty_ratio,
		.set       = aether_set_dirty_ratio,
	},
	{
		.id        = AETHER_SET_DIRTY_BG_RATIO,
		.name      = "dirty_background_ratio",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 1,
		.max_val   = 30,
		.get       = aether_get_dirty_bg_ratio,
		.set       = aether_set_dirty_bg_ratio,
	},
	{
		.id        = AETHER_SET_PAGE_CLUSTER,
		.name      = "page_cluster",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 3,
		.get       = aether_get_page_cluster,
		.set       = aether_set_page_cluster,
	},
	{
		.id        = AETHER_SET_MAX_CACHED_PROCESSES,
		.name      = "max_cached_processes",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 8,
		.max_val   = 128,
		.get       = aether_get_max_cached_processes,
		.set       = aether_set_max_cached_processes,
	},
	{
		.id        = AETHER_SET_COMPACTION_PROACTIVENESS,
		.name      = "compaction_proactiveness",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 100,
		.get       = aether_get_compaction_proactiveness,
		.set       = aether_set_compaction_proactiveness,
	},

	/* ── ZRAM Swap Engine ── */
	{
		.id        = AETHER_SET_ZRAM_SIZE_MB,
		.name      = "zram_size_mb",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 1024,
		.max_val   = 6144,
		.get       = aether_get_zram_size,
		.set       = aether_set_zram_size,
	},
	{
		.id        = AETHER_SET_ZRAM_COMP_ALGO,
		.name      = "zram_comp_algo",
		.data_type = AETHER_TYPE_STRING,
		.min_val   = 0,
		.max_val   = 0,
		.get       = aether_get_zram_algo,
		.set       = aether_set_zram_algo,
	},

	/* ── CPU Clocks & EAS Scheduler ── */
	{
		.id        = AETHER_SET_CPU_GOV_LITTLE,
		.name      = "cpu_gov_little",
		.data_type = AETHER_TYPE_STRING,
		.min_val   = 0,
		.max_val   = 0,
		.get       = aether_get_cpu_gov_little,
		.set       = aether_set_cpu_gov_little,
	},
	{
		.id        = AETHER_SET_CPU_MAX_FREQ_LITTLE,
		.name      = "cpu_max_freq_little",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 300000,
		.max_val   = 1804800,
		.get       = aether_get_cpu_max_freq_little,
		.set       = aether_set_cpu_max_freq_little,
	},
	{
		.id        = AETHER_SET_CPU_GOV_BIG,
		.name      = "cpu_gov_big",
		.data_type = AETHER_TYPE_STRING,
		.min_val   = 0,
		.max_val   = 0,
		.get       = aether_get_cpu_gov_big,
		.set       = aether_set_cpu_gov_big,
	},
	{
		.id        = AETHER_SET_CPU_MAX_FREQ_BIG,
		.name      = "cpu_max_freq_big",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 300000,
		.max_val   = 2208000,
		.get       = aether_get_cpu_max_freq_big,
		.set       = aether_set_cpu_max_freq_big,
	},
	{
		.id        = AETHER_SET_SCHEDUTIL_UP_RATE,
		.name      = "schedutil_up_rate_us",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 2000,
		.get       = aether_get_schedutil_up_rate,
		.set       = aether_set_schedutil_up_rate,
	},
	{
		.id        = AETHER_SET_CPU_BOOST_DUR_MS,
		.name      = "cpu_boost_dur_ms",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 200,
		.get       = aether_get_cpu_boost_dur,
		.set       = aether_set_cpu_boost_dur,
	},
	{
		.id        = AETHER_SET_CPU_BOOST_DUR_MS_BIG,
		.name      = "cpu_boost_dur_ms_big",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 200,
		.get       = aether_get_cpu_boost_dur_big,
		.set       = aether_set_cpu_boost_dur_big,
	},
	{
		.id        = AETHER_SET_SCHED_BORE,
		.name      = "sched_bore",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_sched_bore,
		.set       = aether_set_sched_bore,
	},
	{
		.id        = AETHER_SET_SCHED_BORE_SCALE,
		.name      = "sched_bore_scale",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 1000,
		.max_val   = 2000,
		.get       = aether_get_sched_bore_scale,
		.set       = aether_set_sched_bore_scale,
	},
	{
		.id        = AETHER_SET_SCHEDTUNE_PREFER_IDLE,
		.name      = "schedtune_prefer_idle",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_schedtune_prefer_idle,
		.set       = aether_set_schedtune_prefer_idle,
	},
	{
		.id        = AETHER_SET_SCHED_IDLE_SEARCH,
		.name      = "sched_idle_search",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_sched_idle_search,
		.set       = aether_set_sched_idle_search,
	},

	/* ── GPU / Devfreq (Adreno 612) ── */
	{
		.id        = AETHER_SET_GPU_GOVERNOR,
		.name      = "gpu_governor",
		.data_type = AETHER_TYPE_STRING,
		.min_val   = 0,
		.max_val   = 0,
		.get       = aether_get_gpu_governor,
		.set       = aether_set_gpu_governor,
	},
	{
		.id        = AETHER_SET_GPU_MIN_MHZ,
		.name      = "gpu_min_mhz",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 290,
		.max_val   = 845,
		.get       = aether_get_gpu_min_mhz,
		.set       = aether_set_gpu_min_mhz,
	},
	{
		.id        = AETHER_SET_GPU_IDLE_TIMER,
		.name      = "gpu_idle_timer_ms",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 16,
		.max_val   = 200,
		.get       = aether_get_gpu_idle_timer,
		.set       = aether_set_gpu_idle_timer,
	},

	/* ── Battery & Hardware Bypass Charging ── */
	{
		.id        = AETHER_SET_INSTANT_BYPASS,
		.name      = "instant_bypass",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_instant_bypass,
		.set       = aether_set_instant_bypass,
	},
	{
		.id        = AETHER_SET_CHARGE_CUTOFF_LIMIT,
		.name      = "charge_cutoff_limit",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 100,
		.get       = aether_get_charge_cutoff_limit,
		.set       = aether_set_charge_cutoff_limit,
	},
	{
		.id        = AETHER_SET_CHARGE_CUTOFF_MODE,
		.name      = "charge_cutoff_mode",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_charge_cutoff_mode,
		.set       = aether_set_charge_cutoff_mode,
	},
	{
		.id        = AETHER_SET_CHARGE_CURRENT_LIMIT,
		.name      = "charge_current_limit",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 6000000,
		.get       = aether_get_charge_current_limit,
		.set       = aether_set_charge_current_limit,
	},
	{
		.id        = AETHER_SET_SCREEN_BOOST,
		.name      = "screen_boost",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_screen_boost,
		.set       = aether_set_screen_boost,
	},

	/* ── Display Hardware ── */
	{
		.id        = AETHER_SET_DC_DIMMING,
		.name      = "dc_dimming",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_dc_dimming,
		.set       = aether_set_dc_dimming,
	},
	{
		.id        = AETHER_SET_SUNLIGHT_HBM,
		.name      = "sunlight_hbm",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_sunlight_hbm,
		.set       = aether_set_sunlight_hbm,
	},

	/* ── Pro Audio Engine ── */
	{
		.id        = AETHER_SET_AUDIO_BYPASS,
		.name      = "audio_bypass",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_audio_bypass,
		.set       = aether_set_audio_bypass,
	},
	{
		.id        = AETHER_SET_MIC_HPF_MODE,
		.name      = "mic_hpf_mode",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 2,
		.get       = aether_get_mic_hpf_mode,
		.set       = aether_set_mic_hpf_mode,
	},
	{
		.id        = AETHER_SET_MIC_UNMUTE_DELAY,
		.name      = "mic_unmute_delay_ms",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 5,
		.max_val   = 200,
		.get       = aether_get_mic_unmute_delay,
		.set       = aether_set_mic_unmute_delay,
	},
	{
		.id        = AETHER_SET_MIC_ADC_GAIN,
		.name      = "mic_adc_gain",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 8,
		.max_val   = 15,
		.get       = aether_get_mic_adc_gain,
		.set       = aether_set_mic_adc_gain,
	},
	{
		.id        = AETHER_SET_MIC_GAIN_BOTTOM,
		.name      = "mic_gain_bottom_db",
		.data_type = AETHER_TYPE_INT32,
		.min_val   = -12,
		.max_val   = 12,
		.get       = aether_get_mic_gain_bottom,
		.set       = aether_set_mic_gain_bottom,
	},
	{
		.id        = AETHER_SET_MIC_GAIN_TOP,
		.name      = "mic_gain_top_db",
		.data_type = AETHER_TYPE_INT32,
		.min_val   = -12,
		.max_val   = 12,
		.get       = aether_get_mic_gain_top,
		.set       = aether_set_mic_gain_top,
	},
	{
		.id        = AETHER_SET_EARPIECE_BOOST,
		.name      = "earpiece_boost_db",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 6,
		.get       = aether_get_earpiece_boost,
		.set       = aether_set_earpiece_boost,
	},
	{
		.id        = AETHER_SET_HIFI_MODE,
		.name      = "hifi_mode",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_hifi_mode,
		.set       = aether_set_hifi_mode,
	},

	/* ── KProfiles & Networking ── */
	{
		.id        = AETHER_SET_KPROFILES_MODE,
		.name      = "kprofiles_mode",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 3,
		.get       = aether_get_kprofiles_mode,
		.set       = aether_set_kprofiles_mode,
	},
	{
		.id        = AETHER_SET_KPROFILES_AUTO,
		.name      = "kprofiles_auto",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_kprofiles_auto,
		.set       = aether_set_kprofiles_auto,
	},
	{
		.id        = AETHER_SET_TCP_LOWAT_PACING,
		.name      = "tcp_lowat_pacing",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_tcp_lowat_pacing,
		.set       = aether_set_tcp_lowat_pacing,
	},
	{
		.id        = AETHER_SET_TCP_FASTOPEN,
		.name      = "tcp_fastopen",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 3,
		.get       = aether_get_tcp_fastopen,
		.set       = aether_set_tcp_fastopen,
	},
	{
		.id        = AETHER_SET_UFS_READ_AHEAD_KB,
		.name      = "ufs_read_ahead_kb",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 64,
		.max_val   = 2048,
		.get       = aether_get_ufs_read_ahead,
		.set       = aether_set_ufs_read_ahead,
	},
	{
		.id        = AETHER_SET_CPU_BOOST_FREQ_LP,
		.name      = "cpu_boost_freq_lp",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 1804800,
		.get       = aether_get_cpu_boost_freq_lp,
		.set       = aether_set_cpu_boost_freq_lp,
	},
	{
		.id        = AETHER_SET_CPU_BOOST_FREQ_HP,
		.name      = "cpu_boost_freq_hp",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 2208000,
		.get       = aether_get_cpu_boost_freq_hp,
		.set       = aether_set_cpu_boost_freq_hp,
	},
	{
		.id        = AETHER_SET_DEVFREQ_RAM_BOOST,
		.name      = "devfreq_touch_boost",
		.data_type = AETHER_TYPE_BOOL,
		.min_val   = 0,
		.max_val   = 1,
		.get       = aether_get_devfreq_touch_boost,
		.set       = aether_set_devfreq_touch_boost,
	},
	{
		.id        = AETHER_SET_CPU_UNDERVOLT_MV,
		.name      = "cpu_undervolt_mv",
		.data_type = AETHER_TYPE_UINT32,
		.min_val   = 0,
		.max_val   = 40,
		.get       = aether_get_cpu_undervolt_mv,
		.set       = aether_set_cpu_undervolt_mv,
	},
	{
		.id        = AETHER_SET_IOSCHED,
		.name      = "iosched",
		.data_type = AETHER_TYPE_STRING,
		.min_val   = 0,
		.max_val   = 0,
		.get       = aether_get_iosched,
		.set       = aether_set_iosched,
	},
};

#define AETHER_SETTINGS_COUNT ARRAY_SIZE(aether_settings_table)

/*
 * Case-insensitive helper for sysfs/CLI string matching
 */
static bool aether_str_case_eq(const char *a, const char *b)
{
	while (*a && *b) {
		if (tolower(*a) != tolower(*b))
			return false;
		a++;
		b++;
	}
	return *a == *b;
}

const struct aether_setting_entry *aether_registry_find(u32 id)
{
	size_t i;
	for (i = 0; i < AETHER_SETTINGS_COUNT; i++) {
		if (aether_settings_table[i].id == id)
			return &aether_settings_table[i];
	}
	return NULL;
}

struct aether_setting_alias {
	const char *alias;
	u32 target_id;
};

static const struct aether_setting_alias aether_setting_aliases[] = {
	{ "gpu_gov",              AETHER_SET_GPU_GOVERNOR },
	{ "gpu_idle_timer",        AETHER_SET_GPU_IDLE_TIMER },
	{ "gpu_idle_ms",           AETHER_SET_GPU_IDLE_TIMER },
	{ "cpu_boost_dur",         AETHER_SET_CPU_BOOST_DUR_MS },
	{ "cpu_boost_duration",    AETHER_SET_CPU_BOOST_DUR_MS },
	{ "cpu_boost_ms",          AETHER_SET_CPU_BOOST_DUR_MS },
	{ "cpu_boost_dur_big",     AETHER_SET_CPU_BOOST_DUR_MS_BIG },
	{ "cpu_boost_ms_big",      AETHER_SET_CPU_BOOST_DUR_MS_BIG },
	{ "earpiece_boost",        AETHER_SET_EARPIECE_BOOST },
	{ "mic_unmute_delay",      AETHER_SET_MIC_UNMUTE_DELAY },
	{ "mic_gain_bottom",       AETHER_SET_MIC_GAIN_BOTTOM },
	{ "mic_gain_top",          AETHER_SET_MIC_GAIN_TOP },
	{ "audio_bypass_mode",     AETHER_SET_AUDIO_BYPASS },
	{ "kprofiles",             AETHER_SET_KPROFILES_MODE },
	{ "devfreq_boost",         AETHER_SET_DEVFREQ_RAM_BOOST },
	{ "cpu_undervolt",         AETHER_SET_CPU_UNDERVOLT_MV },
};

const struct aether_setting_entry *aether_registry_find_by_name(const char *name)
{
	size_t i;
	if (!name)
		return NULL;

	for (i = 0; i < AETHER_SETTINGS_COUNT; i++) {
		if (aether_str_case_eq(aether_settings_table[i].name, name))
			return &aether_settings_table[i];
	}

	for (i = 0; i < ARRAY_SIZE(aether_setting_aliases); i++) {
		if (aether_str_case_eq(aether_setting_aliases[i].alias, name))
			return aether_registry_find(aether_setting_aliases[i].target_id);
	}

	return NULL;
}

u32 aether_registry_count(void)
{
	return (u32)AETHER_SETTINGS_COUNT;
}

/*
 * aether_registry_init:
 * Verifies that the registry has no conflicting duplicate IDs or names.
 */
int aether_registry_init(void)
{
	size_t i, j;

	for (i = 0; i < AETHER_SETTINGS_COUNT; i++) {
		for (j = i + 1; j < AETHER_SETTINGS_COUNT; j++) {
			if (aether_settings_table[i].id == aether_settings_table[j].id) {
				pr_err("Duplicate setting ID detected: %u (%s vs %s)\n",
					aether_settings_table[i].id,
					aether_settings_table[i].name,
					aether_settings_table[j].name);
				return -EINVAL;
			}
			if (strcmp(aether_settings_table[i].name,
				   aether_settings_table[j].name) == 0) {
				pr_err("Duplicate setting name detected: %s\n",
					aether_settings_table[i].name);
				return -EINVAL;
			}
		}
	}

	pr_info("Registry validated: %lu hardware controls registered.\n",
		AETHER_SETTINGS_COUNT);
	return 0;
}
