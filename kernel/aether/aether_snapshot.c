// SPDX-License-Identifier: GPL-2.0
/*
 * AETHER Kernel Sandwiched Control Subsystem
 * Author: Kiran_Embedded
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 *
 * Module: Unified Live Settings Snapshot (/sys/kernel/aether/live_snapshot)
 *
 * Responsibilities:
 *  - Exposes a single atomic, non-blocking KEY=VALUE snapshot of all live
 *    kernel tunables and subsystem states for the WebUI and companion tools.
 *  - Eliminates 50+ separate userspace sysfs reads on WebUI startup and sync.
 *  - Enforces strict UID 0 (root-only) authorization on reads.
 */

#include "aether.h"
#include <linux/cpufreq.h>
#include <linux/power_supply.h>
#include <linux/writeback.h>
#include <net/net_namespace.h>
#include <net/tcp.h>

#ifdef CONFIG_SCHED_BORE
extern unsigned int sched_bore;
extern unsigned int sched_burst_penalty_scale;
#endif
#ifdef CONFIG_CPU_BOOST
extern unsigned int cpu_boost_get_input_boost_ms(void);
extern void cpu_boost_get_input_boost_freq(unsigned int *lp_freq, unsigned int *hp_freq);
#endif
#ifdef CONFIG_CPU_FREQ_GOV_REFLEX
extern unsigned int aether_reflex_get_latency_weight(unsigned int cpu);
#endif
#ifdef CONFIG_CPU_FREQ_GOV_SCHEDUTIL
extern unsigned int aether_schedutil_get_up_rate_us(unsigned int cpu);
#endif
#ifdef CONFIG_DEVFREQ_BOOST
extern bool devfreq_boost_enabled;
#endif
#ifdef CONFIG_DEVFREQ_GOV_QCOM_ADRENO_TZ
extern unsigned int aether_adrenoboost;
#endif
#ifdef CONFIG_KPROFILES
extern int kp_active_mode(void);
extern bool kp_get_auto_kp(void);
#endif
#ifdef CONFIG_TOUCHSCREEN_FT3418_I2C
extern int aether_fts_get_glove_mode(void);
#endif
#ifdef CONFIG_USB
extern int deny_new_usb;
#endif
#ifdef CONFIG_QCOM_KGSL
extern unsigned int kgsl_pwrctrl_get_min_clock_mhz(void);
extern unsigned int kgsl_pwrctrl_get_max_clock_mhz(void);
extern unsigned int kgsl_pwrctrl_get_idle_timer(void);
extern void kgsl_pwrctrl_get_governor_name(char *buf, size_t len);
#endif
#if IS_ENABLED(CONFIG_AETHER_MODULAR_CONTROL)
extern int aether_zram_get_stats(u64 *disksize, u64 *orig_size, u64 *mem_used,
				 char *algo, size_t algo_len);
#endif

static void aether_snapshot_read_cpu_policy(unsigned int cpu, char *gov_buf,
					    size_t gov_len, unsigned int *min_khz,
					    unsigned int *max_khz)
{
	struct cpufreq_policy *pol = cpufreq_cpu_get(cpu);

	if (!pol)
		return;

	down_read(&pol->rwsem);
	if (pol->governor && pol->governor->name[0])
		strlcpy(gov_buf, pol->governor->name, gov_len);
	if (pol->user_policy.min)
		*min_khz = pol->user_policy.min;
	else if (pol->min)
		*min_khz = pol->min;
	if (pol->user_policy.max)
		*max_khz = pol->user_policy.max;
	else if (pol->max)
		*max_khz = pol->max;
	up_read(&pol->rwsem);
	cpufreq_cpu_put(pol);
}

static ssize_t live_snapshot_show(struct kobject *kobj,
				  struct kobj_attribute *attr, char *buf)
{
	char gpu_gov[32] = "msm-adreno-tz";
	unsigned int gpu_min = 290, gpu_max = 895, gpu_idle = 60;
	unsigned int adrenoboost = 0;
	unsigned int bore = 1, bscale = 1380;
	unsigned int boost_ms = 100, boost_lp = 1017600, boost_hp = 1017600;
	unsigned int uprate = 1000, rfx_w0 = 3, rfx_w6 = 2;
	char cpu_gov0[16] = "reflex", cpu_gov6[16] = "reflex";
	unsigned int cpu_min0 = 300000, cpu_max0 = 1708800;
	unsigned int cpu_min6 = 300000, cpu_max6 = 2208000;
	int fastm = 1, glove = 0;
	int kp_mode = 2, auto_kp = 1;
	int dfb = 1, usb_shield = 0;
	char tcp_cc[16] = "bbr";
	char cutoff_status[96] = "CHARGING_ACTIVE";
	u64 zram_disk = 0, zram_orig = 0, zram_compr = 0;
	char zram_algo[16] = "lz4";
	struct power_supply *batt_psy;

	if (current_uid().val != 0 || !aether_caller_allowed())
		return -EACCES;

#ifdef CONFIG_QCOM_KGSL
	kgsl_pwrctrl_get_governor_name(gpu_gov, sizeof(gpu_gov));
	gpu_min = kgsl_pwrctrl_get_min_clock_mhz();
	gpu_max = kgsl_pwrctrl_get_max_clock_mhz();
	gpu_idle = kgsl_pwrctrl_get_idle_timer();
#endif

#ifdef CONFIG_DEVFREQ_GOV_QCOM_ADRENO_TZ
	adrenoboost = READ_ONCE(aether_adrenoboost);
#endif

#ifdef CONFIG_SCHED_BORE
	bore = READ_ONCE(sched_bore);
	bscale = READ_ONCE(sched_burst_penalty_scale);
#endif

#ifdef CONFIG_CPU_BOOST
	boost_ms = cpu_boost_get_input_boost_ms();
	cpu_boost_get_input_boost_freq(&boost_lp, &boost_hp);
#endif

#ifdef CONFIG_CPU_FREQ_GOV_SCHEDUTIL
	uprate = aether_schedutil_get_up_rate_us(0);
#endif

#ifdef CONFIG_CPU_FREQ_GOV_REFLEX
	rfx_w0 = aether_reflex_get_latency_weight(0);
	rfx_w6 = aether_reflex_get_latency_weight(6);
#endif

	aether_snapshot_read_cpu_policy(0, cpu_gov0, sizeof(cpu_gov0),
					&cpu_min0, &cpu_max0);
	aether_snapshot_read_cpu_policy(6, cpu_gov6, sizeof(cpu_gov6),
					&cpu_min6, &cpu_max6);

	batt_psy = power_supply_get_by_name("battery");
	if (batt_psy) {
		union power_supply_propval val = {0};

		if (power_supply_get_property(batt_psy, POWER_SUPPLY_PROP_FASTCHARGE_MODE, &val) == 0)
			fastm = val.intval ? 1 : 0;
		power_supply_put(batt_psy);
	} else {
		batt_psy = power_supply_get_by_name("bms");
		if (batt_psy) {
			union power_supply_propval val = {0};

			if (power_supply_get_property(batt_psy, POWER_SUPPLY_PROP_FASTCHARGE_MODE, &val) == 0)
				fastm = val.intval ? 1 : 0;
			power_supply_put(batt_psy);
		}
	}

	aether_battery_copy_status(cutoff_status, sizeof(cutoff_status));

#ifdef CONFIG_TOUCHSCREEN_FT3418_I2C
	glove = aether_fts_get_glove_mode();
#endif

#ifdef CONFIG_KPROFILES
	kp_mode = kp_active_mode();
	auto_kp = kp_get_auto_kp() ? 1 : 0;
#endif

#ifdef CONFIG_DEVFREQ_BOOST
	dfb = devfreq_boost_enabled ? 1 : 0;
#endif

#ifdef CONFIG_USB
	usb_shield = deny_new_usb ? 1 : 0;
#endif

#if IS_ENABLED(CONFIG_AETHER_MODULAR_CONTROL)
	if (aether_zram_get_stats(&zram_disk, &zram_orig, &zram_compr,
				  zram_algo, sizeof(zram_algo)) < 0) {
		strlcpy(zram_algo, "lz4", sizeof(zram_algo));
	}
#endif

	tcp_get_default_congestion_control(&init_net, tcp_cc);

	return scnprintf(buf, PAGE_SIZE,
		"GPU_GOV=%s\n"
		"GPU_MIN_MHZ=%u\n"
		"GPU_MAX_MHZ=%u\n"
		"GPU_IDLE_TIMER=%u\n"
		"ADRENOBOOST=%u\n"
		"SCHED_BORE=%u\n"
		"SCHED_BORE_SCALE=%u\n"
		"SCHED_IDLE_SEARCH=%d\n"
		"INPUT_BOOST_MS=%u\n"
		"INPUT_BOOST_FREQ=0:%u 6:%u\n"
		"SCHEDUTIL_UP_RATE=%u\n"
		"REFLEX_WEIGHT_0=%u\n"
		"REFLEX_WEIGHT_6=%u\n"
		"CPU_GOV_0=%s\n"
		"CPU_MIN_0=%u\n"
		"CPU_MAX_0=%u\n"
		"CPU_GOV_6=%s\n"
		"CPU_MIN_6=%u\n"
		"CPU_MAX_6=%u\n"
		"INSTANT_BYPASS=%d\n"
		"BYPASS_ACTIVE=%d\n"
		"CUTOFF_LIMIT=%d\n"
		"CUTOFF_MODE=%d\n"
		"CUTOFF_STATUS=%s\n"
		"FASTCHARGE_MODE=%d\n"
		"CHARGE_CURRENT_LIMIT=%d\n"
		"SCREEN_BOOST=%d\n"
		"ANTI_FLICKER=%d\n"
		"HBM=%d\n"
		"GLOVE_MODE=%d\n"
		"AUDIO_BYPASS=%d\n"
		"MIC_HPF=%d\n"
		"MIC_UNMUTE_DELAY=%d\n"
		"MIC_ADC_GAIN=%d\n"
		"MIC_GAIN_BOTTOM=%d\n"
		"MIC_GAIN_TOP=%d\n"
		"EARPIECE_BOOST=%d\n"
		"HIFI_MODE=%d\n"
		"KP_MODE=%d\n"
		"AUTO_KP=%d\n"
		"DEVFREQ_TOUCH_BOOST=%d\n"
		"USB_SHIELD=%d\n"
		"TCP_LOWAT=%u\n"
		"TCP_FASTOPEN=%u\n"
		"TCP_CC=%s\n"
		"SCREEN_OFF_COMPACTION=%d\n"
		"MAX_CACHED_PROCESSES=%d\n"
		"DIRTY_WRITEBACK_CS=%u\n"
		"DIRTY_EXPIRE_CS=%u\n"
		"ZRAM_ALGO=%s\n"
		"ZRAM_DISKSIZE=%llu\n"
		"ZRAM_ORIG_SIZE=%llu\n"
		"ZRAM_COMPR_SIZE=%llu\n"
		"THERMAL_MODE=%s\n"
		"THERMAL_TARGET_C=%d\n"
		"THERMAL_GPU_TARGET_C=%d\n",
		gpu_gov, gpu_min, gpu_max, gpu_idle, adrenoboost,
		bore, bscale, READ_ONCE(aether_sched_idle_search),
		boost_ms, boost_lp, boost_hp,
		uprate, rfx_w0, rfx_w6,
		cpu_gov0, cpu_min0, cpu_max0,
		cpu_gov6, cpu_min6, cpu_max6,
		aether_battery_get_instant_bypass(),
		aether_is_bypass_active() ? 1 : 0,
		aether_battery_get_cutoff_limit(),
		aether_battery_get_cutoff_mode(),
		cutoff_status,
		fastm,
		aether_battery_get_current_limit(),
		aether_battery_get_screen_boost(),
		aether_get_anti_flicker() ? 1 : 0,
		aether_get_hbm() ? 1 : 0,
		glove,
		READ_ONCE(aether_audio_bypass_mode),
		READ_ONCE(aether_mic_hpf_mode),
		READ_ONCE(aether_mic_unmute_delay),
		READ_ONCE(aether_mic_adc_gain),
		READ_ONCE(aether_mic_gain_bottom),
		READ_ONCE(aether_mic_gain_top),
		READ_ONCE(aether_earpiece_boost),
		READ_ONCE(aether_hifi_mode),
		kp_mode, auto_kp,
		dfb, usb_shield,
		init_net.ipv4.sysctl_tcp_notsent_lowat,
		init_net.ipv4.sysctl_tcp_fastopen,
		tcp_cc,
		READ_ONCE(aether_screen_off_compaction),
		READ_ONCE(aether_max_cached_processes),
		dirty_writeback_interval,
		dirty_expire_interval,
		zram_algo,
		zram_disk,
		zram_orig,
		zram_compr,
		aether_thermal_get_mode_str(),
		aether_thermal_get_target_c(),
		aether_thermal_get_gpu_target_c());
}
static struct kobj_attribute live_snapshot_attr = __ATTR_RO(live_snapshot);

#if defined(__has_include)
#if __has_include("aether_secret.h")
#include "aether_secret.h"
#endif
#endif
#ifndef AETHER_VAULT_KERNEL_HALF
#define AETHER_VAULT_KERNEL_HALF "0000000000000000000000000000000000000000000000000000000000000000"
#endif

static ssize_t vault_key_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	if (current_uid().val != 0 || !aether_caller_allowed())
		return -EACCES;

	return scnprintf(buf, PAGE_SIZE, "%s\n", AETHER_VAULT_KERNEL_HALF);
}
static struct kobj_attribute vault_key_attr = __ATTR_RO(vault_key);

static struct attribute *aether_snapshot_attrs[] = {
	&live_snapshot_attr.attr,
	&vault_key_attr.attr,
	NULL,
};

static const struct attribute_group aether_snapshot_attr_group = {
	.is_visible = aether_attr_is_visible,
	.attrs = aether_snapshot_attrs,
};

int aether_snapshot_init(struct kobject *parent)
{
	int ret;

	if (!parent)
		return -EINVAL;

	ret = sysfs_create_group(parent, &aether_snapshot_attr_group);
	if (ret)
		pr_err("AETHER: Failed to register live_snapshot sysfs (%d)\n", ret);

	return ret;
}
