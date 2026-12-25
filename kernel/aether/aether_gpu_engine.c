// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 * AETHER GPU Thermal Engine (Adreno 612 / KGSL)
 *
 * Handles GPU TSENS telemetry, predictive PD control, asymmetric deadband
 * slew-rate limiting, and KGSL thermal limit voting (leaving userspace
 * min_clock_mhz / max_clock_mhz intact).
 */

#include "aether_thermal_internal.h"
#include <uapi/linux/msm_kgsl.h>

#ifdef CONFIG_QCOM_KGSL
extern void *kgsl_pwr_limits_add(enum kgsl_deviceid id);
extern int kgsl_pwrctrl_aether_set_thermal_cap_mhz(void *limit_ptr,
						   unsigned int max_mhz,
						   unsigned int *applied_mhz);
extern unsigned int kgsl_pwrctrl_aether_get_max_hw_mhz(void);
#else
static inline void *kgsl_pwr_limits_add(enum kgsl_deviceid id) { return NULL; }
static inline int kgsl_pwrctrl_aether_set_thermal_cap_mhz(void *limit_ptr,
							  unsigned int max_mhz,
							  unsigned int *applied_mhz)
{
	if (applied_mhz)
		*applied_mhz = 0;
	return 0;
}
static inline unsigned int kgsl_pwrctrl_aether_get_max_hw_mhz(void) { return 895; }
#endif

/* Adreno 612 GPU Thermal Ceiling Tiers [MHz] (0 = uncapped) */
static const unsigned int aether_gpu_tiers_mhz[] = {
	0,   /* Tier 0: Uncapped (inherits userspace/driver max clock) */
	845, /* Tier 1: Smooth step-down bridge below 895 MHz */
	745, /* Tier 2: NOM L1 — Sustained frame-rate cruise */
	700, /* Tier 3: NOM    — Pre-45.0 C balanced thermal guard */
	550, /* Tier 4: SVS L1 — >= 45.0 C battery thermal protection */
	435, /* Tier 5: SVS    — >= 46.5 C heavy battery containment */
};
#define AETHER_GPU_TIER_COUNT ARRAY_SIZE(aether_gpu_tiers_mhz)

static struct aether_tsens_ring gpu_tsens_ring = { .temp_mc = 50000 };
static struct thermal_zone_device *tz_gpu = NULL;

static void *aether_gpu_limit = NULL;
static int gpu_temp_mc = 50000;
static int gpu_slope_mc_s = 0;
static int gpu_cur_tier = 0;
static unsigned int gpu_cur_cap_mhz = 0;

static ktime_t gpu_last_down_kt;
static ktime_t gpu_last_up_kt;

#define GPU_SKIN_GUARD_MC    45000 /* 45.0 C sustained skin trigger */
#define GPU_SKIN_RECOVER_MC  43500 /* 43.5 C (1.5 C hysteresis) recovery */
#define GPU_SKIN_DWELL_MS     4000 /* 4.0s dwell to ignore transient spikes */

static bool gpu_skin_hot_seen = false;
static ktime_t gpu_skin_hot_since_kt;
static bool gpu_skin_guard_active = false;

void aether_gpu_engine_init(ktime_t now_kt)
{
	gpu_last_down_kt = ktime_sub_ms(now_kt, AETHER_GPU_DOWN_SLEW_MS);
	gpu_last_up_kt = ktime_sub_ms(now_kt, AETHER_GPU_UP_RECOVERY_MS);
	gpu_skin_hot_seen = false;
	gpu_skin_guard_active = false;
}

void aether_gpu_engine_probe_zones(void)
{
	if (!tz_gpu) {
		tz_gpu = aether_thermal_get_tz("gpu-usr");
		if (!tz_gpu)
			tz_gpu = aether_thermal_get_tz("gpuss-0-usr");
		if (!tz_gpu)
			tz_gpu = aether_thermal_get_tz("gpu-step");
	}
}

void aether_gpu_engine_update_telemetry(ktime_t now_kt, int fallback_temp_mc,
					int fallback_slope_mc_s)
{
	int temp = 0;

	if (tz_gpu && thermal_zone_get_temp(tz_gpu, &temp) == 0 &&
	    temp >= 10000 && temp <= 125000) {
		aether_tsens_ring_push(&gpu_tsens_ring, temp, now_kt);
		gpu_temp_mc = gpu_tsens_ring.temp_mc;
		gpu_slope_mc_s = gpu_tsens_ring.slope_mc_s;
	} else {
		gpu_temp_mc = fallback_temp_mc;
		gpu_slope_mc_s = fallback_slope_mc_s;
	}
}

static void aether_apply_gpu_tier(int tier, bool force_sync)
{
	unsigned int req_mhz;
	unsigned int applied = 0;

	if (tier < 0)
		tier = 0;
	if (tier >= AETHER_GPU_TIER_COUNT)
		tier = AETHER_GPU_TIER_COUNT - 1;

	if (!aether_gpu_limit) {
		if (tier == 0 && !force_sync)
			return;
		aether_gpu_limit = kgsl_pwr_limits_add(KGSL_DEVICE_3D0);
		if (IS_ERR(aether_gpu_limit))
			aether_gpu_limit = NULL;
		if (!aether_gpu_limit)
			return;
	}

	if (!force_sync && tier == gpu_cur_tier)
		return;

	req_mhz = aether_gpu_tiers_mhz[tier];
	if (kgsl_pwrctrl_aether_set_thermal_cap_mhz(aether_gpu_limit, req_mhz, &applied) == 0) {
		gpu_cur_tier = tier;
		gpu_cur_cap_mhz = applied;
	}
}

void aether_gpu_engine_bypass(void)
{
	gpu_skin_hot_seen = false;
	gpu_skin_guard_active = false;
	if (gpu_cur_tier != 0)
		aether_apply_gpu_tier(0, true);
}

void aether_gpu_engine_force_uncap(void)
{
	gpu_skin_hot_seen = false;
	gpu_skin_guard_active = false;
	aether_apply_gpu_tier(0, true);
}

/*
 * Asymmetric slew-rate limiter for Adreno 612 GPU frequency ceiling (2.0 s down / 3.0 s up):
 * steps down using target_gpu_tier and recovers up only when hyst_gpu_tier
 * (computed with deadband) also clears the current tier.
 * Automatically skips the redundant 845 MHz bridge tier on 845 MHz speed bins.
 */
static void aether_gpu_slew_step(int target_gpu_tier, int hyst_gpu_tier,
				 bool force_refresh, ktime_t now_kt)
{
	unsigned int max_hw_mhz;

	if (target_gpu_tier < 0)
		target_gpu_tier = 0;
	if (target_gpu_tier >= AETHER_GPU_TIER_COUNT)
		target_gpu_tier = AETHER_GPU_TIER_COUNT - 1;
	if (hyst_gpu_tier < 0)
		hyst_gpu_tier = 0;
	if (hyst_gpu_tier >= AETHER_GPU_TIER_COUNT)
		hyst_gpu_tier = AETHER_GPU_TIER_COUNT - 1;

	max_hw_mhz = kgsl_pwrctrl_aether_get_max_hw_mhz();

	if (target_gpu_tier > gpu_cur_tier) {
		if (ktime_ms_delta(now_kt, gpu_last_down_kt) >= AETHER_GPU_DOWN_SLEW_MS) {
			int next_tier = min(gpu_cur_tier + 1, target_gpu_tier);
			unsigned int prev_mhz = gpu_cur_cap_mhz;

			aether_apply_gpu_tier(next_tier, false);
			if (next_tier == 1 && prev_mhz == 0 &&
			    gpu_cur_cap_mhz >= max_hw_mhz &&
			    target_gpu_tier >= 2) {
				aether_apply_gpu_tier(2, false);
			}
			gpu_last_down_kt = now_kt;
			gpu_last_up_kt = now_kt;
		} else if (force_refresh && gpu_cur_tier > 0) {
			aether_apply_gpu_tier(gpu_cur_tier, true);
		}
	} else if (hyst_gpu_tier < gpu_cur_tier) {
		if (ktime_ms_delta(now_kt, gpu_last_up_kt) >= AETHER_GPU_UP_RECOVERY_MS) {
			int next_tier = max(gpu_cur_tier - 1, hyst_gpu_tier);

			if (next_tier == 1 && hyst_gpu_tier == 0 &&
			    max_hw_mhz <= aether_gpu_tiers_mhz[1]) {
				next_tier = 0;
			}
			aether_apply_gpu_tier(next_tier, false);
			gpu_last_up_kt = now_kt;
			gpu_last_down_kt = now_kt;
		} else if (force_refresh && gpu_cur_tier > 0) {
			aether_apply_gpu_tier(gpu_cur_tier, true);
		}
	} else if (force_refresh && gpu_cur_tier > 0) {
		aether_apply_gpu_tier(gpu_cur_tier, true);
	}
}

/* Predictive PD controller for GPU junction thermal ceiling (tiers 0..5) */
static int aether_compute_gpu_soc_tier(int cur_gpu_temp_mc, int eff_gpu_target_mc,
				       int cur_gpu_slope_mc_s)
{
	int err_mc, u_g;

	if (cur_gpu_temp_mc < (eff_gpu_target_mc - 3000))
		return 0;

	if (cur_gpu_temp_mc < eff_gpu_target_mc) {
		if (cur_gpu_slope_mc_s >= AETHER_SLOPE_TRIGGER_MC_S)
			return 1; /* Anticipatory step-down to 845 MHz */
		return 0;
	}

	err_mc = cur_gpu_temp_mc - eff_gpu_target_mc;
	u_g = err_mc + ((cur_gpu_slope_mc_s > 0) ? ((cur_gpu_slope_mc_s * 400) / 1000) : 0);

	if (u_g < 2500)
		return 1; /* 845 MHz */
	if (u_g < 5000)
		return 2; /* 745 MHz */
	if (u_g < 8000)
		return 3; /* 700 MHz */
	if (u_g < 11500)
		return 4; /* 550 MHz */
	return 5;         /* 435 MHz */
}

void aether_gpu_engine_emergency(int batt_gpu_idx, bool force_refresh,
				 ktime_t now_kt)
{
	int target_tier = max(batt_gpu_idx, 4);

	aether_gpu_slew_step(target_tier, target_tier, force_refresh, now_kt);
}

static int aether_compute_gpu_skin_tier(int skin_mc, int cur_gpu_slope_mc_s,
					ktime_t now_kt)
{
	if (skin_mc <= 0) {
		gpu_skin_hot_seen = false;
		gpu_skin_guard_active = false;
		return 0;
	}

	if (gpu_skin_guard_active) {
		if (skin_mc <= GPU_SKIN_RECOVER_MC) {
			gpu_skin_guard_active = false;
			gpu_skin_hot_seen = false;
			return 0;
		}
		return 1; /* Hold 845 MHz until body cools <= 43.5 C */
	}

	if (skin_mc >= GPU_SKIN_GUARD_MC) {
		if (!gpu_skin_hot_seen) {
			gpu_skin_hot_seen = true;
			gpu_skin_hot_since_kt = now_kt;
			return 0;
		}
		if (ktime_ms_delta(now_kt, gpu_skin_hot_since_kt) >= GPU_SKIN_DWELL_MS &&
		    cur_gpu_slope_mc_s > 0) {
			gpu_skin_guard_active = true;
			return 1; /* 845 MHz gentle step-down */
		}
		return 0;
	}

	gpu_skin_hot_seen = false;
	return 0;
}

void aether_gpu_engine_step(int mode, int eff_gpu_target_mc, int skin_mc,
			    int batt_gpu_idx, bool force_refresh, ktime_t now_kt,
			    int *soc_gpu_tier_out)
{
	int soc_gpu_tier = aether_compute_gpu_soc_tier(gpu_temp_mc,
						       eff_gpu_target_mc,
						       gpu_slope_mc_s);
	int hyst_soc_gpu_tier = aether_compute_gpu_soc_tier(gpu_temp_mc + AETHER_DEADBAND_MC,
							    eff_gpu_target_mc,
							    gpu_slope_mc_s);
	int skin_gpu_tier = aether_compute_gpu_skin_tier(skin_mc, gpu_slope_mc_s, now_kt);
	int target_gpu_tier = max3(batt_gpu_idx, soc_gpu_tier, skin_gpu_tier);
	int hyst_gpu_tier = max3(batt_gpu_idx, hyst_soc_gpu_tier, skin_gpu_tier);

	(void)mode;
	aether_gpu_slew_step(target_gpu_tier, hyst_gpu_tier, force_refresh, now_kt);

	if (soc_gpu_tier_out)
		*soc_gpu_tier_out = soc_gpu_tier;
}

int aether_gpu_engine_get_temp_mc(void) { return READ_ONCE(gpu_temp_mc); }
int aether_gpu_engine_get_slope_mc_s(void) { return READ_ONCE(gpu_slope_mc_s); }
int aether_gpu_engine_get_cur_tier(void) { return READ_ONCE(gpu_cur_tier); }
unsigned int aether_gpu_engine_get_cap_mhz(void) { return READ_ONCE(gpu_cur_cap_mhz); }
