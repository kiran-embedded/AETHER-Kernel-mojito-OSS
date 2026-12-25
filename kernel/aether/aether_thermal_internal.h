/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 * Project AETHER — Xiaomi Redmi Note 10 (mojito / sunny)
 */
#ifndef _AETHER_THERMAL_INTERNAL_H
#define _AETHER_THERMAL_INTERNAL_H

#include "aether.h"
#include <linux/thermal.h>
#include <linux/ktime.h>
#include <linux/math64.h>

/* Control Loop Cadence & Slew-Rate Parameters (milliseconds) */
#define AETHER_THERMAL_SAMPLE_MS        250   /* Active fast-loop cadence (4 Hz, low-CPU) */
#define AETHER_THERMAL_WARM_IDLE_MS     500   /* Warm calm-slope cadence (2 Hz) */
#define AETHER_THERMAL_COOL_IDLE_MS     1000  /* Cool quiescent cadence (1 Hz) */
#define AETHER_THERMAL_BYPASS_IDLE_MS   1000  /* Disabled pass-through idle poll (1 Hz) */
#define AETHER_THERMAL_SCREEN_OFF_MS    5000  /* Screen-off cool/idle cadence (0.2 Hz) */
#define AETHER_MIN_SLOPE_DT_MS          50    /* Ignore sub-50 ms delta spikes */
#define AETHER_RESUME_GAP_MS            5000  /* Re-seed rings after suspend gap */
#define AETHER_ZONE_PROBE_RETRY_MS      5000  /* Backoff for optional sensor probing */

#define AETHER_BATT_SAMPLE_MS           1000  /* Warm battery NTC cadence (1 Hz) */
#define AETHER_BATT_IDLE_SAMPLE_MS      2000  /* Cool battery NTC (< 37.0 C) cadence */
#define AETHER_SOC_RING_SIZE            8     /* ~0.8 s SoC sliding window */
#define AETHER_BATT_RING_SIZE           16    /* 15-second battery sliding window */
#define AETHER_BATT_SLOPE_MIN_SPAN_MS   8000  /* Min window before battery dT/dt */

#define AETHER_DOWN_SLEW_MS             500   /* Minimum dwell per CPU step down */
#define AETHER_UP_RECOVERY_MS           800   /* Minimum dwell per CPU step up */
#define AETHER_GPU_DOWN_SLEW_MS         2000  /* Minimum dwell per GPU tier down */
#define AETHER_GPU_UP_RECOVERY_MS       3000  /* Minimum dwell per GPU tier up */
#define AETHER_LIMIT_REFRESH_MS         10000 /* Periodic cap re-assertion interval */
#define AETHER_LOCK2208_DEBOUNCE_MS     2000  /* Persist threshold for 2208 lock bypass */
#define AETHER_ZONE_PROBE_MAX_ATTEMPTS  12    /* Stop probing missing optional zones after 60 s */

/* Thermal Setpoints & Safety Boundaries (Celsius / Millidegrees Celsius) */
#define AETHER_DEFAULT_TARGET_TEMP_C    60    /* Default Gold junction ceiling [C] */
#define AETHER_DEFAULT_GPU_TARGET_C     62    /* Default GPU junction ceiling [C] */
#define AETHER_TARGET_MIN_TEMP_C        35    /* Minimum user-selectable target [C] */
#define AETHER_TARGET_MAX_TEMP_C        80    /* Maximum user-selectable target [C] */
#define AETHER_DEADBAND_MC              1500  /* SoC upward recovery deadband [mC] */
#define AETHER_SLOPE_TRIGGER_MC_S       1500  /* Anticipation dT/dt threshold [mC/s] */
#define AETHER_GPU_TARGET_OFFSET_MC     2000  /* GPU PD ceiling offset above CPU target [mC] */
#define AETHER_DANGEROUS_TEMP_MC        82000 /* High-junction override threshold [mC] */
#define AETHER_EMERGENCY_TEMP_MC        85000 /* Critical junction clamp threshold [mC] */
#define AETHER_HBM_OFF_BATT_MC          46000 /* Step HBM off above 46.0 C battery [mC] */
#define AETHER_HBM_RECOVER_BATT_MC      44000 /* Clear HBM guard below 44.0 C battery [mC] */
#define AETHER_HBM_OFF_SKIN_MC          50000 /* Step HBM off above 50.0 C PCB skin [mC] */
#define AETHER_HBM_RECOVER_SKIN_MC      48000 /* Clear HBM guard below 48.0 C PCB skin [mC] */
#define AETHER_GOLD_LOCK_MIN_KHZ        2208000
#define AETHER_SILVER_FMAX_KHZ          1708800
#define AETHER_SILVER_SAFE_FLOOR_KHZ    1209600

/* Controller Operating Modes */
enum aether_thermal_mode {
	AETHER_THERMAL_DISABLED       = 0,
	AETHER_THERMAL_PREDICTIVE_PD  = 1, /* Dual-loop SoC PD + Battery cruise */
	AETHER_THERMAL_ESPORTS        = 2, /* Uncapped performance bypass */
	AETHER_THERMAL_COOL           = 3, /* Conservative 65 C & early battery cruise */
};

/* Shared 8-sample TSENS sliding derivative ring */
struct aether_tsens_ring {
	int temp_mc;
	int slope_mc_s;
	bool seeded;
	int mc[AETHER_SOC_RING_SIZE];
	ktime_t kt[AETHER_SOC_RING_SIZE];
	int head;
	int count;
};

/* Rounded fixed-point exponential moving average */
static inline int aether_ema_rounded(int prev, int sample, int prev_weight)
{
	int den = prev_weight + 1;
	long long acc = (long long)prev * prev_weight + sample;

	return (int)div64_s64(acc >= 0 ? acc + den / 2 : acc - den / 2, den);
}

/* Shared TSENS ring helper (defined in aether_thermal.c) */
void aether_tsens_ring_push(struct aether_tsens_ring *r, int cur_temp_mc,
			    ktime_t now_kt);
struct thermal_zone_device *aether_thermal_get_tz(const char *name);

/* CPU Thermal Engine (aether_cpu_engine.c) */
extern const unsigned int aether_gold_opps[];
extern const int aether_gold_opp_count;

void aether_cpu_engine_init(ktime_t now_kt);
void aether_cpu_engine_probe_zones(void);
void aether_cpu_engine_update_telemetry(ktime_t now_kt);
bool aether_cpu_engine_is_locked_2208_debounced(ktime_t now_kt);
void aether_cpu_engine_apply_caps(unsigned int gold_khz, unsigned int silver_khz,
				  bool force_sync);
void aether_cpu_engine_bypass(void);
void aether_cpu_engine_reset_for_mode(void);
void aether_cpu_engine_emergency(int peak_mc, bool force_refresh, ktime_t now_kt);
void aether_cpu_engine_step(int cur_temp_mc, int eff_target_mc, int slope_mc_s,
			    int aptc_gold_opp, int batt_tier, int batt_cpu_opp,
			    unsigned int batt_silver_khz,
			    bool force_refresh, ktime_t now_kt,
			    int *soc_opp_out, int *batt_opp_out);
int aether_cpu_engine_get_live_temp_mc(void);
int aether_cpu_engine_get_live_slope_mc_s(void);
int aether_cpu_engine_get_cur_opp(void);
unsigned int aether_cpu_engine_get_applied_gold_khz(void);
unsigned int aether_cpu_engine_get_applied_silver_khz(void);
int aether_cpu_engine_get_pressure(void);
bool aether_cpu_engine_caps_owned(void);

/* GPU Thermal Engine (aether_gpu_engine.c) */
void aether_gpu_engine_init(ktime_t now_kt);
void aether_gpu_engine_probe_zones(void);
void aether_gpu_engine_update_telemetry(ktime_t now_kt, int fallback_temp_mc,
					int fallback_slope_mc_s);
void aether_gpu_engine_bypass(void);
void aether_gpu_engine_force_uncap(void);
void aether_gpu_engine_emergency(int batt_gpu_idx, bool force_refresh,
				 ktime_t now_kt);
void aether_gpu_engine_step(int mode, int eff_gpu_target_mc, int skin_mc,
			    int batt_gpu_idx, bool force_refresh, ktime_t now_kt,
			    int *soc_gpu_tier_out);
int aether_gpu_engine_get_temp_mc(void);
int aether_gpu_engine_get_slope_mc_s(void);
int aether_gpu_engine_get_cur_tier(void);
unsigned int aether_gpu_engine_get_cap_mhz(void);

/* Unified Chassis Thermal Budget (aether_thermal_budget.c) */
void aether_thermal_budget_reset(void);
bool aether_thermal_budget_is_burst_active(void);
void aether_thermal_budget_eval(ktime_t now_kt,
				int mode,
				int batt_tier,
				int cur_soc_temp_mc,
				int *skin_temp_mc_inout,
				int *eff_target_c_inout,
				int *eff_gpu_target_c_inout);

/* Adaptive Predictive Thermal Controller (aether_thermal_aptc.c) */
struct aether_aptc_output {
	int gold_opp_floor;
	int pressure;
	int pred_skin_mc;
	int skin_slope_mc_s;
};

void aether_thermal_aptc_reset(void);
void aether_thermal_aptc_step(ktime_t now_kt,
			      int mode,
			      int skin_mc,
			      int cur_soc_mc,
			      int gpu_mc,
			      bool burst_active,
			      struct aether_aptc_output *out);
int aether_thermal_aptc_get_pressure(void);
int aether_thermal_aptc_get_pred_skin_mc(void);
int aether_thermal_aptc_get_skin_slope_mc_s(void);

#endif /* _AETHER_THERMAL_INTERNAL_H */
