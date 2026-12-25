// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 * AETHER Thermal Subsystem: Unified Chassis Budget & Race-to-Idle Coordinator
 *
 * Bridges CPU/GPU thermal pacing (aether_thermal.c) with battery/charger
 * multi-sensor telemetry (aether_battery.c + aether_batt_sensor_body.c):
 *   1. Multi-Sensor Body Skin Fusion: exposes peak chassis temperature across
 *      charger-skin-therm, quiet-therm, xo-therm, and sdm-therm.
 *   2. Charging + Heavy-Load Budget Coupling: trims SoC ceiling by 2°C when
 *      fast charging (>= 2A) and chassis skin >= 40.5°C so heat stays balanced.
 *   3. Race-to-Idle Burst Immunity (3000 ms): grants +3°C headroom for short
 *      UI/app-launch bursts so cores finish at 2.2 GHz and drop to deep idle,
 *      while clamping sustained loads cleanly.
 *
 * Footprint: O(1) integer math, zero dynamic allocation.
 */

#include "aether_thermal_internal.h"
#include "aether_battery_internal.h"
#include <linux/kernel.h>

#define BURST_WINDOW_MS         3000  /* 3.0s Race-to-Idle burst allowance */
#define BURST_COOLDOWN_MS       6000  /* 6.0s cool dwell before next burst */
#define BURST_HEADROOM_C           2  /* +2°C burst headroom */
#define BURST_CEILING_CAP_C       77  /* Hard burst cap (75 + 2) */
#define CHARGING_SKIN_COUPLE_MC 40500 /* 40.5°C skin triggers budget sharing */

#define SKIN_COOL_TENTH_C        380  /* <= 38.0°C quiet-therm: 75°C CPU / 74°C GPU */
#define SKIN_HOT_TENTH_C         405  /* >= 40.5°C quiet-therm: 62°C CPU / 64°C GPU */
#define SKIN_HYST_TENTH_C         15  /* 1.5°C recovery hysteresis on skin ceiling */
#define SKIN_CPU_MAX_C            75
#define SKIN_CPU_MIN_C            62
#define SKIN_GPU_MAX_C            70
#define SKIN_GPU_MIN_C            60

struct thermal_budget_state {
	ktime_t burst_start_kt;
	ktime_t burst_last_hot_kt;
	int skin_hyst_tenth_c;
	bool burst_active;
	bool burst_exhausted;
};

static struct thermal_budget_state budget_state;

void aether_thermal_budget_reset(void)
{
	budget_state.burst_active = false;
	budget_state.burst_exhausted = false;
	budget_state.skin_hyst_tenth_c = 0;
}

bool aether_thermal_budget_is_burst_active(void)
{
	return READ_ONCE(budget_state.burst_active);
}

static int skin_lerp_target(int skin_tenth_c, int max_c, int min_c)
{
	if (skin_tenth_c <= 0 || skin_tenth_c <= SKIN_COOL_TENTH_C)
		return max_c;
	if (skin_tenth_c >= SKIN_HOT_TENTH_C)
		return min_c;

	return max_c - ((skin_tenth_c - SKIN_COOL_TENTH_C) * (max_c - min_c)) /
		       (SKIN_HOT_TENTH_C - SKIN_COOL_TENTH_C);
}

void aether_thermal_budget_eval(ktime_t now_kt,
				int mode,
				int batt_tier,
				int cur_soc_temp_mc,
				int *skin_temp_mc_inout,
				int *eff_target_c_inout,
				int *eff_gpu_target_c_inout)
{
	struct aether_batt_body_telemetry body_t;
	int skin_mc = skin_temp_mc_inout ? *skin_temp_mc_inout : 0;
	int quiet_tenth_c;
	int cpu_c = *eff_target_c_inout;
	int gpu_c = *eff_gpu_target_c_inout;
	int warm_thresh_mc;

	/* 1. Multi-sensor chassis skin fusion (prefer quiet-therm for body feel) */
	aether_batt_sensor_body_read(&body_t);
	quiet_tenth_c = (body_t.quiet_therm_tenth_c > 0) ?
			body_t.quiet_therm_tenth_c : body_t.skin_temp_tenth_c;
	if (quiet_tenth_c > 0) {
		if (quiet_tenth_c >= budget_state.skin_hyst_tenth_c)
			budget_state.skin_hyst_tenth_c = quiet_tenth_c;
		else if (quiet_tenth_c <= budget_state.skin_hyst_tenth_c - SKIN_HYST_TENTH_C)
			budget_state.skin_hyst_tenth_c = quiet_tenth_c + SKIN_HYST_TENTH_C;
		else if (budget_state.skin_hyst_tenth_c <= 0)
			budget_state.skin_hyst_tenth_c = quiet_tenth_c;

		skin_mc = quiet_tenth_c * 100;
	}
	if (skin_temp_mc_inout)
		*skin_temp_mc_inout = skin_mc;

	/*
	 * 2. Skin-Anchored Dynamic Ceiling (with 1.5°C Schmitt-trigger hysteresis):
	 * When body is cool (<=38.0°C), allow 75°C CPU / 74°C GPU for high FPS.
	 * Smoothly LERP down 75°C -> 70°C -> 66°C -> 62°C across 38.0°C -> 40.5°C.
	 */
	if (mode != AETHER_THERMAL_COOL) {
		int eff_skin_c = (budget_state.skin_hyst_tenth_c > 0) ?
				 budget_state.skin_hyst_tenth_c : quiet_tenth_c;
		int skin_cpu_c = skin_lerp_target(eff_skin_c, SKIN_CPU_MAX_C, SKIN_CPU_MIN_C);
		int skin_gpu_c = skin_lerp_target(eff_skin_c, SKIN_GPU_MAX_C, SKIN_GPU_MIN_C);

		cpu_c = min(cpu_c, skin_cpu_c);
		gpu_c = min(gpu_c, skin_gpu_c);
	}

	/* 3. Charging + Heavy-Load Thermal Budget Coupling */
	if (aether_battery_is_fast_charging() && skin_mc >= CHARGING_SKIN_COUPLE_MC) {
		if (cpu_c > 60)
			cpu_c = max(60, cpu_c - 2);
		if (gpu_c > 62)
			gpu_c = max(62, gpu_c - 2);
	}

	/* 4. Race-to-Idle Burst Immunity (short bursts stay snappy, sustained clamped) */
	warm_thresh_mc = (cpu_c - 2) * 1000;
	if (cur_soc_temp_mc >= warm_thresh_mc) {
		budget_state.burst_last_hot_kt = now_kt;

		if (!budget_state.burst_active && !budget_state.burst_exhausted) {
			budget_state.burst_active = true;
			budget_state.burst_start_kt = now_kt;
		} else if (budget_state.burst_active &&
			   ktime_ms_delta(now_kt, budget_state.burst_start_kt) >= BURST_WINDOW_MS) {
			budget_state.burst_active = false;
			budget_state.burst_exhausted = true;
		}
	} else {
		budget_state.burst_active = false;
		if (budget_state.burst_exhausted &&
		    ktime_ms_delta(now_kt, budget_state.burst_last_hot_kt) >= BURST_COOLDOWN_MS)
			budget_state.burst_exhausted = false;
	}

	if (budget_state.burst_active && skin_mc < 42000)
		cpu_c = min(BURST_CEILING_CAP_C, cpu_c + BURST_HEADROOM_C);

	*eff_target_c_inout = cpu_c;
	*eff_gpu_target_c_inout = gpu_c;
}
