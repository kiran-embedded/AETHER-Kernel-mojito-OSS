// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 * AETHER Thermal Subsystem: Adaptive Predictive Thermal Controller (APTC)
 *
 * Modular, non-blocking, O(1) integer predictive skin/chassis controller.
 *
 * Design principles:
 *   1. Predictive Horizon: Uses an 8-sample sliding TSENS ring to estimate
 *      filtered skin temperature + slope (mC/s) and project 10s ahead.
 *   2. Adaptive Thermal Pressure (0..100): Rises gently when predicted skin
 *      approaches/exceeds target and is climbing; holds flat at equilibrium;
 *      decays smoothly when cooling or when SoC junction has headroom.
 *   3. No Warm-Body CPU Lock: If SoC junction is cool (< 60 C) and skin is
 *      not rising, pressure decays gradually so CPU recovers even while the
 *      chassis is still warm (e.g., 40-43 C after gaming).
 *   4. Workload-Aware Attribution: Avoids over-throttling CPU when GPU is the
 *      dominant heat source (gpu_temp > cpu_temp + 4 C and cpu_temp < 62 C).
 *   5. Zero Extra Wakeups / Allocations: Runs inside the existing adaptive
 *      aether_thermal_work loop, rate-limited to 1 Hz updates.
 */

#include "aether_thermal_internal.h"
#include <linux/kernel.h>

#define APTC_MAX_PRESSURE        100
#define APTC_STEP_INTERVAL_MS   1000  /* 1 Hz pressure adjustment cadence */
#define APTC_PRED_HORIZON_S       10  /* 10s predictive skin horizon */

#define APTC_TARGET_NORMAL_MC  39500  /* 39.5 C normal/moderate body target */
#define APTC_TARGET_HEAVY_MC   42000  /* 42.0 C controlled heavy-load target */
#define APTC_TARGET_COOL_MC    38500  /* 38.5 C cool mode body target */
#define APTC_SAFE_RELEASE_MC   45000  /* 45.0 C upper bound for cool-SoC release */

#define APTC_SOC_SOAK_MC       50000  /* Sustained >= 50.0 C SoC soak trigger */
#define APTC_SOC_SOAK_REL_MC   47000  /* Clear soak hysteresis below 47.0 C */
#define APTC_SOC_SOAK_MS       60000  /* 60s continuous >= 50 C before gentle trim */

#define APTC_SOC_COOL_MC       60000  /* SoC < 60.0 C eligible for warm-body recovery */
#define APTC_SOC_GPU_SAFE_MC   62000  /* SoC < 62.0 C protected from GPU-heat blame */
#define APTC_SLOPE_RISE_MC_S      15  /* +0.015 C/s rising threshold */
#define APTC_SLOPE_FALL_MC_S     -15  /* -0.015 C/s cooling threshold */

struct aether_aptc_state {
	struct aether_tsens_ring skin_ring;
	ktime_t last_step_kt;
	ktime_t soak_start_kt;
	int pressure;		/* 0..100 */
	int pred_skin_mc;
	int target_skin_mc;
	bool soak_hot;
	bool soak_active;
	bool initialized;
};

static struct aether_aptc_state aptc_state = {
	.skin_ring = { .temp_mc = 32000 },
};

void aether_thermal_aptc_reset(void)
{
	memset(&aptc_state.skin_ring, 0, sizeof(aptc_state.skin_ring));
	aptc_state.skin_ring.temp_mc = 32000;
	aptc_state.pressure = 0;
	aptc_state.pred_skin_mc = 32000;
	aptc_state.target_skin_mc = APTC_TARGET_NORMAL_MC;
	aptc_state.soak_hot = false;
	aptc_state.soak_active = false;
	aptc_state.initialized = false;
}

static int aptc_select_skin_target_mc(int mode, int cur_soc_mc, int gpu_mc)
{
	if (mode == AETHER_THERMAL_COOL)
		return APTC_TARGET_COOL_MC;

	/* Heavy sustained CPU/GPU workload may safely cruise up to 43.0 C skin */
	if (gpu_mc >= 66000 || cur_soc_mc >= 68000)
		return APTC_TARGET_HEAVY_MC;

	return APTC_TARGET_NORMAL_MC;
}

static int aptc_pressure_to_gold_opp(int pressure, int skin_filt_mc,
				     bool burst_active, bool soak_active)
{
	int opp = 0;

	if (burst_active && skin_filt_mc < 42000)
		return 0; /* 3s Race-to-Idle burst immunity below 42.0 C skin */

	if (pressure >= 75)
		opp = 4;      /* 1708.8 MHz — equilibrium floor */
	else if (pressure >= 50)
		opp = 3;      /* 1900.8 MHz — voltage-wall knee */
	else if (pressure >= 25)
		opp = 1;      /* 2112.0 MHz */

	if (soak_active && opp < 1)
		opp = 1;      /* Gentle 2112.0 MHz efficiency trim after 60s >= 50 C */

	return opp;
}

void aether_thermal_aptc_step(ktime_t now_kt,
			      int mode,
			      int skin_mc,
			      int cur_soc_mc,
			      int gpu_mc,
			      bool burst_active,
			      struct aether_aptc_output *out)
{
	int skin_filt_mc, skin_slope_mc_s, pred_skin_mc, target_mc;
	bool gpu_dominant;

	if (skin_mc <= 0) {
		if (out) {
			out->gold_opp_floor = 0;
			out->pressure = aptc_state.pressure;
			out->pred_skin_mc = aptc_state.pred_skin_mc;
			out->skin_slope_mc_s = 0;
		}
		return;
	}

	aether_tsens_ring_push(&aptc_state.skin_ring, skin_mc, now_kt);
	skin_filt_mc = aptc_state.skin_ring.temp_mc;
	skin_slope_mc_s = aptc_state.skin_ring.slope_mc_s;

	pred_skin_mc = skin_filt_mc + (skin_slope_mc_s * APTC_PRED_HORIZON_S);
	pred_skin_mc = clamp(pred_skin_mc, 15000, 65000);
	target_mc = aptc_select_skin_target_mc(mode, cur_soc_mc, gpu_mc);

	aptc_state.pred_skin_mc = pred_skin_mc;
	aptc_state.target_skin_mc = target_mc;

	if (!aptc_state.initialized) {
		aptc_state.last_step_kt = now_kt;
		aptc_state.initialized = true;
	} else if (ktime_ms_delta(now_kt, aptc_state.last_step_kt) >= APTC_STEP_INTERVAL_MS) {
		aptc_state.last_step_kt = now_kt;
		gpu_dominant = (gpu_mc > cur_soc_mc + 4000) &&
			       (cur_soc_mc < APTC_SOC_GPU_SAFE_MC);

		/*
		 * 1. Warm-Body, Cool-SoC Recovery:
		 *    Release CPU gradually if SoC is cool (< 60 C) and skin is
		 *    stable/falling, even when chassis is still warm (40-44 C).
		 */
		if (cur_soc_mc < APTC_SOC_COOL_MC &&
		    skin_slope_mc_s <= APTC_SLOPE_RISE_MC_S &&
		    skin_filt_mc < APTC_SAFE_RELEASE_MC) {
			aptc_state.pressure = max(0, aptc_state.pressure - 4);
		} else if (gpu_dominant) {
			/* Do not increase CPU pressure when GPU is dominant heat source */
		} else if (pred_skin_mc > target_mc &&
			   skin_slope_mc_s > APTC_SLOPE_RISE_MC_S) {
			int step = (pred_skin_mc - target_mc >= 1500) ? 3 : 2;

			aptc_state.pressure = min(APTC_MAX_PRESSURE,
						  aptc_state.pressure + step);
		} else if (skin_slope_mc_s < APTC_SLOPE_FALL_MC_S ||
			   pred_skin_mc < (target_mc - 1000)) {
			aptc_state.pressure = max(0, aptc_state.pressure - 2);
		}
		/* Else: temperature is flat near target -> hold pressure steady */
	}

	/* 60s sustained >= 50 C SoC soak with 3 C hysteresis (no burst lag) */
	if (cur_soc_mc >= APTC_SOC_SOAK_MC) {
		if (!aptc_state.soak_hot) {
			aptc_state.soak_hot = true;
			aptc_state.soak_start_kt = now_kt;
		} else if (!aptc_state.soak_active &&
			   ktime_ms_delta(now_kt, aptc_state.soak_start_kt) >= APTC_SOC_SOAK_MS) {
			aptc_state.soak_active = true;
		}
	} else if (cur_soc_mc < APTC_SOC_SOAK_REL_MC) {
		aptc_state.soak_hot = false;
		aptc_state.soak_active = false;
	}

	if (out) {
		out->gold_opp_floor = aptc_pressure_to_gold_opp(aptc_state.pressure,
								skin_filt_mc,
								burst_active,
								aptc_state.soak_active);
		out->pressure = aptc_state.pressure;
		out->pred_skin_mc = aptc_state.pred_skin_mc;
		out->skin_slope_mc_s = skin_slope_mc_s;
	}
}

int aether_thermal_aptc_get_pressure(void)
{
	return READ_ONCE(aptc_state.pressure);
}

int aether_thermal_aptc_get_pred_skin_mc(void)
{
	return READ_ONCE(aptc_state.pred_skin_mc);
}

int aether_thermal_aptc_get_skin_slope_mc_s(void)
{
	return READ_ONCE(aptc_state.skin_ring.slope_mc_s);
}
