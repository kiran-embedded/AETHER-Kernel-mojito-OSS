// SPDX-License-Identifier: GPL-2.0
/*
 * AETHER Kernel Hardware Control Subsystem v2.1
 * Author: Kiran_Embedded (ProjectAether)
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 *
 * Module: Dual-Loop In-Kernel (EL1) Predictive Thermal Controller
 * Target: Qualcomm SM6150 (Snapdragon 678) — Kryo 460 + Adreno 612
 *
 * Control Architecture:
 *  1. Fast Loop (100 ms active / 250-500 ms calm) — SoC TSENS Predictive PD:
 *     - Reads Kryo 460 Gold TSENS thermal zones and tracks filtered junction
 *       temperature T_soc [millidegrees C, mC] plus an 8-sample (~0.8 s) sliding
 *       window derivative dT_soc/dt [mC/s] to reject single-LSB ADC chatter.
 *     - Anticipation window (Target - 3.0 C to Target): trims 1 OPP step
 *       (2208 -> 2112 MHz) when dT_soc/dt >= +1.5 C/s to arrest thermal
 *       overshoot prior to crossing the thermal ceiling.
 *     - Active PD zone (T_soc >= Target): fixed-point integer control law
 *       U(t) = Kp * error + Kd * max(0, dT_soc/dt) mapped directly to native
 *       SM6150 CPU OPP levels with zero FPU/NEON usage.
 *
 *  2. Slow Loop (1000 ms warm / 2000 ms cool) — Battery NTC & Skin Equilibrium:
 *     - Acquires PM6150 fuel-gauge NTC temperature ("bms" / "battery") in
 *       0.1 C increments, filtered in mC with an unbiased rounded EMA and a
 *       15-second continuous sliding window for dT_batt/dt [mC/min], cross-
 *       checked against secondary PCB thermistor ("charger-skin-therm" /
 *       "quiet-therm").
 *     - Projects T_batt_pred = T_filt + lead_horizon to settle CPU and Adreno
 *       612 GPU into balanced thermal equilibrium early (including smooth GPU
 *       pacing down to 550 MHz at >= 45.0 C) without abrupt frame-time dips.
 *
 *  3. Slew-Rate Limiting, Asymmetric Hysteresis & Deterministic Bypass:
 *     - CPU slew: max 1 OPP down per 500 ms; 1.5 C per-OPP hysteresis & 800 ms
 *       recovery with dwell reset on transitions to prevent ping-ponging.
 *     - GPU slew: max 1 tier down per 2000 ms; 3000 ms recovery via dedicated
 *       KGSL thermal limit client (preserves userspace max_clock_mhz policy).
 *     - Full bypass: disengages AETHER-owned limits in esports_uncapped,
 *       disabled pass-through, or when policy6 user_policy.min >= 2208 MHz
 *       sustained continuously for >= 2000 ms.
 */

#include "aether_thermal_internal.h"
#include "aether_battery_internal.h"
#include <linux/power_supply.h>
#include <linux/workqueue.h>
#include <linux/jiffies.h>
#include <linux/timekeeping.h>
#include <linux/mutex.h>
#include <linux/string.h>
#include <linux/kernfs.h>
#include <linux/atomic.h>
#include <linux/msm_drm_notify.h>

/* Coordinated Battery Cruise Policy Tables (indexed by aether_batt_tier 0..5) */
static const int batt_tier_cpu_opp[]   = { 0, 2, 3, 4, 5, 6 };
static const int batt_tier_soc_cap_c[] = { 70, 66, 64, 62, 61, 60 };
static const int batt_tier_gpu_idx[]   = { 0, 0, 1, 2, 3, 4 };
static const unsigned int batt_tier_silver_khz[] = {
	AETHER_SILVER_FMAX_KHZ, AETHER_SILVER_FMAX_KHZ, AETHER_SILVER_FMAX_KHZ,
	1593600, 1516800, 1363200
};

/* Shared Controller State (serialized under aether_thermal_lock) */
static DEFINE_MUTEX(aether_thermal_lock);

static int aether_thermal_mode = AETHER_THERMAL_PREDICTIVE_PD;
static bool aether_mode_transition;
static int aether_target_temp_c = AETHER_DEFAULT_TARGET_TEMP_C;
static int aether_eff_target_c = AETHER_DEFAULT_TARGET_TEMP_C;
static int aether_gpu_target_temp_c = AETHER_DEFAULT_GPU_TARGET_C;
static int aether_eff_gpu_target_c = AETHER_DEFAULT_GPU_TARGET_C;

/* Battery NTC & PCB Skin Telemetry State */
static int aether_batt_raw_mc = 32000;
static int aether_batt_filt_mc = 32000;
static int aether_batt_pred_mc = 32000;
static int aether_batt_slope_mc_min = 0;    /* 15 s continuous sliding slope [mC/min] */
static int aether_skin_temp_mc = 32000;
static int aether_batt_tier = 0;
static bool aether_batt_seeded = false;
static int aether_batt_ring_mc[AETHER_BATT_RING_SIZE];
static ktime_t aether_batt_ring_kt[AETHER_BATT_RING_SIZE];
static int aether_batt_ring_head = 0;
static int aether_batt_ring_count = 0;

/* Bypass Flag & Active Arbitration Reason */
static bool aether_bypass_active = false;
static bool aether_hbm_throttled = false;
static char aether_throttle_reason[32] = "NONE";
static atomic_t aether_thermal_display_on = ATOMIC_INIT(1);

/* Boottime timestamps (continue advancing across suspend-to-RAM) */
static ktime_t aether_last_batt_kt;
static ktime_t aether_last_limit_refresh_kt;
static ktime_t aether_last_zone_probe_kt;
static int aether_zone_probe_attempts = 0;

static struct delayed_work aether_thermal_work;
static struct thermal_zone_device *tz_skin_pcb = NULL;

static void aether_hbm_off_work_fn(struct work_struct *work)
{
	if (aether_set_hbm(0) == 0)
		pr_info("AETHER: Display HBM stepped off by thermal guard\n");
}
static DECLARE_WORK(aether_hbm_off_work, aether_hbm_off_work_fn);

struct thermal_zone_device *aether_thermal_get_tz(const char *name)
{
	struct thermal_zone_device *tz = thermal_zone_get_zone_by_name(name);

	if (IS_ERR_OR_NULL(tz))
		return NULL;
	return tz;
}

static void aether_probe_thermal_zones(ktime_t now_kt)
{
	if (aether_zone_probe_attempts >= AETHER_ZONE_PROBE_MAX_ATTEMPTS)
		return;
	if (aether_zone_probe_attempts > 0 &&
	    ktime_ms_delta(now_kt, aether_last_zone_probe_kt) < AETHER_ZONE_PROBE_RETRY_MS)
		return;

	aether_last_zone_probe_kt = now_kt;
	aether_zone_probe_attempts++;

	aether_cpu_engine_probe_zones();
	aether_gpu_engine_probe_zones();

	if (!tz_skin_pcb) {
		tz_skin_pcb = aether_thermal_get_tz("charger-skin-therm");
		if (!tz_skin_pcb)
			tz_skin_pcb = aether_thermal_get_tz("quiet-therm");
	}
}

static void aether_tsens_ring_reset(struct aether_tsens_ring *r, int seed_mc,
				    ktime_t now_kt)
{
	r->mc[0] = seed_mc;
	r->kt[0] = now_kt;
	r->head = 1;
	r->count = 1;
	r->slope_mc_s = 0;
	r->seeded = true;
}

/*
 * Push a TSENS sample into an 8-sample sliding window (~0.8 s at 10 Hz)
 * and compute a 1/2 EMA derivative so single-LSB quantization steps cannot
 * trigger false anticipation.
 */
void aether_tsens_ring_push(struct aether_tsens_ring *r, int cur_temp_mc,
			    ktime_t now_kt)
{
	int newest_idx;
	s64 elapsed_ms;

	r->temp_mc = cur_temp_mc;

	if (!r->seeded) {
		aether_tsens_ring_reset(r, cur_temp_mc, now_kt);
		return;
	}

	newest_idx = (r->head + AETHER_SOC_RING_SIZE - 1) % AETHER_SOC_RING_SIZE;
	elapsed_ms = ktime_ms_delta(now_kt, r->kt[newest_idx]);

	/* Re-seed sliding window after system suspend gap */
	if (elapsed_ms < 0 || elapsed_ms > AETHER_RESUME_GAP_MS) {
		aether_tsens_ring_reset(r, cur_temp_mc, now_kt);
		return;
	}

	/* Skip window insertion on immediate sysfs wakeups without starving cadence */
	if (elapsed_ms < AETHER_MIN_SLOPE_DT_MS)
		return;

	r->mc[r->head] = cur_temp_mc;
	r->kt[r->head] = now_kt;
	r->head = (r->head + 1) % AETHER_SOC_RING_SIZE;
	if (r->count < AETHER_SOC_RING_SIZE)
		r->count++;

	if (r->count >= 4) {
		int oldest_idx = (r->count < AETHER_SOC_RING_SIZE) ? 0 : r->head;
		s64 dt_ms = ktime_ms_delta(now_kt, r->kt[oldest_idx]);
		int delta_mc = cur_temp_mc - r->mc[oldest_idx];
		int raw_slope;

		if (dt_ms < AETHER_MIN_SLOPE_DT_MS)
			dt_ms = AETHER_MIN_SLOPE_DT_MS;

		raw_slope = (int)div64_s64((s64)delta_mc * 1000LL, dt_ms);
		r->slope_mc_s = aether_ema_rounded(r->slope_mc_s, raw_slope, 1);
	}
}

/**
 * aether_update_battery_telemetry() - Sample battery NTC & compute predictive T
 * @now_kt: Current boottime kernel timestamp (advances across deep suspend)
 *
 * Reads PM6150 fuel-gauge thermistor ("bms" / "battery") in decidegrees C and
 * cross-checks secondary PCB thermistor ("charger-skin-therm" / "quiet-therm").
 * Applies an unbiased rounded 1/8 EMA in millidegrees and computes a sliding
 * derivative dT_batt/dt [mC/min] once >= 8 s of history is available.
 */
static void aether_update_battery_telemetry(ktime_t now_kt)
{
	struct power_supply *psy;
	union power_supply_propval pval;
	int raw_mc = 0;
	int skin_mc = 0;
	int lead_mc = 0;
	int pcb_lead = 0;
	int interval_ms;
	int newest_idx;
	s64 since_ring_ms;

	interval_ms = (aether_batt_filt_mc < 37000 && aether_batt_seeded) ?
		      AETHER_BATT_IDLE_SAMPLE_MS : AETHER_BATT_SAMPLE_MS;
	if (aether_batt_seeded &&
	    ktime_ms_delta(now_kt, aether_last_batt_kt) < interval_ms)
		return;

	aether_last_batt_kt = now_kt;

	psy = power_supply_get_by_name("bms");
	if (!psy)
		psy = power_supply_get_by_name("battery");
	if (psy) {
		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_TEMP, &pval) == 0) {
			int mc = pval.intval * 100;

			if (mc >= 5000 && mc <= 75000)
				raw_mc = mc;
		}
		power_supply_put(psy);
	}

	if (tz_skin_pcb && thermal_zone_get_temp(tz_skin_pcb, &skin_mc) == 0) {
		if (skin_mc >= 5000 && skin_mc <= 95000)
			aether_skin_temp_mc = skin_mc;
	}

	/* Guard against fake/broken local-battery NTC using aether_battery's safe temp */
	{
		int safe_mc = aether_battery_get_safe_temp_mc();

		if (safe_mc > 0 && (raw_mc <= 0 || (safe_mc - raw_mc) >= 3500))
			raw_mc = safe_mc;
	}

	if (raw_mc <= 0)
		return;

	aether_batt_raw_mc = raw_mc;
	newest_idx = (aether_batt_ring_head + AETHER_BATT_RING_SIZE - 1) %
		     AETHER_BATT_RING_SIZE;
	since_ring_ms = aether_batt_seeded ?
			ktime_ms_delta(now_kt, aether_batt_ring_kt[newest_idx]) : 0;

	if (!aether_batt_seeded || since_ring_ms < 0 ||
	    since_ring_ms > (AETHER_RESUME_GAP_MS * 6)) {
		aether_batt_filt_mc = raw_mc;
		aether_batt_pred_mc = raw_mc;
		aether_batt_slope_mc_min = 0;
		aether_batt_ring_mc[0] = raw_mc;
		aether_batt_ring_kt[0] = now_kt;
		aether_batt_ring_head = 1;
		aether_batt_ring_count = 1;
		aether_batt_seeded = true;
		return;
	}

	/* Unbiased rounded 1/8 EMA in millidegrees filters 0.1 C ADC chatter */
	aether_batt_filt_mc = aether_ema_rounded(aether_batt_filt_mc, raw_mc, 7);

	aether_batt_ring_mc[aether_batt_ring_head] = aether_batt_filt_mc;
	aether_batt_ring_kt[aether_batt_ring_head] = now_kt;
	aether_batt_ring_head = (aether_batt_ring_head + 1) % AETHER_BATT_RING_SIZE;
	if (aether_batt_ring_count < AETHER_BATT_RING_SIZE)
		aether_batt_ring_count++;

	if (aether_batt_ring_count >= 5) {
		int oldest_idx = (aether_batt_ring_count < AETHER_BATT_RING_SIZE) ?
				 0 : aether_batt_ring_head;
		s64 dt_ms = ktime_ms_delta(now_kt, aether_batt_ring_kt[oldest_idx]);

		if (dt_ms >= AETHER_BATT_SLOPE_MIN_SPAN_MS) {
			int delta_mc = aether_batt_filt_mc - aether_batt_ring_mc[oldest_idx];
			int raw_slope = (int)div64_s64((s64)delta_mc * 60000LL, dt_ms);

			aether_batt_slope_mc_min = aether_ema_rounded(aether_batt_slope_mc_min,
								      raw_slope, 3);
		}
	}

	if (aether_batt_slope_mc_min > 80 && aether_batt_filt_mc >= 35000) {
		lead_mc = (aether_batt_slope_mc_min * 3) / 2; /* 90 s forward horizon */
		if (lead_mc > 2000)
			lead_mc = 2000;
	}

	if (aether_skin_temp_mc >= 40500) {
		pcb_lead = (aether_skin_temp_mc - 40500) / 3;
		if (pcb_lead > 2000)
			pcb_lead = 2000;
		if (pcb_lead > lead_mc)
			lead_mc = pcb_lead;
	}

	aether_batt_pred_mc = aether_batt_filt_mc + lead_mc;
}

/*
 * Updates the asymmetric-hysteresis battery thermal tier (0..5).
 * Escalates immediately on threshold breach; relaxes at most one tier per check
 * once filtered and predictive temperatures clear the recovery deadband.
 */
static void aether_update_batt_tier(int mode)
{
	int shift = (mode == AETHER_THERMAL_COOL) ? 1500 : 0;
	int filt_eff = aether_batt_filt_mc + shift;
	int pred_eff = aether_batt_pred_mc + shift;
	int desired_up = 0;

	if (!aether_batt_seeded) {
		aether_batt_tier = 0;
		return;
	}

	if (filt_eff >= 46500)
		desired_up = 5;
	else if (filt_eff >= 45000)
		desired_up = 4;
	else if (filt_eff >= 44000 || pred_eff >= 44300)
		desired_up = 3;
	else if (filt_eff >= 42800 || pred_eff >= 43000)
		desired_up = 2;
	else if (filt_eff >= 41300 || pred_eff >= 41500)
		desired_up = 1;

	if (desired_up > aether_batt_tier) {
		aether_batt_tier = desired_up;
		return;
	}

	switch (aether_batt_tier) {
	case 5:
		if (filt_eff <= 44800)
			aether_batt_tier = 4;
		break;
	case 4:
		if (filt_eff <= 43600)
			aether_batt_tier = 3;
		break;
	case 3:
		if (filt_eff <= 42600 && pred_eff <= 42800)
			aether_batt_tier = 2;
		break;
	case 2:
		if (filt_eff <= 41500 && pred_eff <= 41800)
			aether_batt_tier = 1;
		break;
	case 1:
		if (filt_eff <= 40000 && pred_eff <= 40300)
			aether_batt_tier = 0;
		break;
	default:
		break;
	}
}

static void aether_thermal_work_fn(struct work_struct *work)
{
	ktime_t now_kt = ktime_get_boottime();
	int mode, user_target_c, eff_target_c, eff_target_mc;
	int user_gpu_target_c, eff_gpu_target_c, eff_gpu_target_mc;
	int cur_temp_mc, slope_mc_s, gpu_temp_mc, gpu_slope_mc_s;
	int soc_opp = 0, batt_opp = 0, soc_gpu_tier = 0;
	bool locked_2208, force_refresh = false, need_hbm_off = false;
	bool screen_off_stop = false, mode_changed = false;
	int hbm_batt_mc = 0;
	int next_delay_ms;

	mutex_lock(&aether_thermal_lock);

	mode = aether_thermal_mode;
	user_target_c = aether_target_temp_c;
	user_gpu_target_c = aether_gpu_target_temp_c;
	if (aether_mode_transition) {
		aether_mode_transition = false;
		force_refresh = true;
		mode_changed = true;
	}
	/*
	 * Mode-change cap resync runs here in the workqueue instead of the
	 * sysfs store path, keeping mode_store() free of sleeping cooling/KGSL
	 * calls. force_refresh makes the normal step below rewrite the cooling
	 * device state even when cached values already match.
	 */
	if (mode_changed) {
		if (mode == AETHER_THERMAL_ESPORTS ||
		    mode == AETHER_THERMAL_DISABLED) {
			aether_cpu_engine_bypass();
			aether_cpu_engine_apply_caps(aether_gold_opps[0],
						     AETHER_SILVER_FMAX_KHZ, true);
		}
		aether_gpu_engine_force_uncap();
		aether_thermal_aptc_reset();
	}

	/* 1. Probe sensors & acquire SoC, GPU, and Battery NTC telemetry */
	aether_probe_thermal_zones(now_kt);
	aether_cpu_engine_update_telemetry(now_kt);
	cur_temp_mc = aether_cpu_engine_get_live_temp_mc();
	slope_mc_s = aether_cpu_engine_get_live_slope_mc_s();

	aether_gpu_engine_update_telemetry(now_kt, cur_temp_mc, slope_mc_s);
	gpu_temp_mc = aether_gpu_engine_get_temp_mc();
	gpu_slope_mc_s = aether_gpu_engine_get_slope_mc_s();

	aether_update_battery_telemetry(now_kt);

	/* Display HBM Thermal Guard: protect AMOLED/front-glass above 46.0 C batt or 50.0 C skin */
	if (mode != AETHER_THERMAL_DISABLED && aether_batt_seeded) {
		if (aether_batt_filt_mc >= AETHER_HBM_OFF_BATT_MC ||
		    aether_skin_temp_mc >= AETHER_HBM_OFF_SKIN_MC) {
			aether_hbm_throttled = true;
			if (aether_get_hbm() > 0) {
				need_hbm_off = true;
				hbm_batt_mc = aether_batt_filt_mc;
			}
		} else if (aether_hbm_throttled &&
			   aether_batt_filt_mc <= AETHER_HBM_RECOVER_BATT_MC &&
			   aether_skin_temp_mc <= AETHER_HBM_RECOVER_SKIN_MC) {
			aether_hbm_throttled = false;
		}
	} else {
		aether_hbm_throttled = false;
	}

	/* 2. Bypass Check: Esports, Pass-Through, or Debounced 2208 MHz Lock */
	locked_2208 = aether_cpu_engine_is_locked_2208_debounced(now_kt);
	if (mode == AETHER_THERMAL_ESPORTS || mode == AETHER_THERMAL_DISABLED ||
	    locked_2208) {
		aether_bypass_active = true;
		aether_batt_tier = 0;
		aether_eff_target_c = user_target_c;
		aether_eff_gpu_target_c = user_gpu_target_c;
		strlcpy(aether_throttle_reason,
			(mode == AETHER_THERMAL_ESPORTS) ? "ESPORTS_BYPASS" :
			(locked_2208 ? "LOCKED_2208_BYPASS" : "DISABLED_BYPASS"),
			sizeof(aether_throttle_reason));

		aether_cpu_engine_bypass();
		aether_gpu_engine_bypass();
		aether_thermal_aptc_reset();

		/* In DISABLED mode or screen-off bypass, stop polling until mode/display changes */
		if ((mode == AETHER_THERMAL_DISABLED && !locked_2208) ||
		    !atomic_read(&aether_thermal_display_on)) {
			mutex_unlock(&aether_thermal_lock);
			return;
		}

		next_delay_ms = AETHER_THERMAL_WARM_IDLE_MS;
		mutex_unlock(&aether_thermal_lock);
		queue_delayed_work(system_power_efficient_wq, &aether_thermal_work,
				   msecs_to_jiffies(next_delay_ms));
		return;
	}

	aether_bypass_active = false;

	/* 3. Battery Thermal Tier & Coordinated Effective SoC Ceiling */
	aether_update_batt_tier(mode);

	eff_target_c = (mode == AETHER_THERMAL_COOL) ?
		       min(user_target_c, 65) : user_target_c;
	if (batt_tier_soc_cap_c[aether_batt_tier] < eff_target_c)
		eff_target_c = batt_tier_soc_cap_c[aether_batt_tier];

	eff_gpu_target_c = (mode == AETHER_THERMAL_COOL) ?
			   min(user_gpu_target_c, 65) : user_gpu_target_c;
	if ((batt_tier_soc_cap_c[aether_batt_tier] + 2) < eff_gpu_target_c)
		eff_gpu_target_c = batt_tier_soc_cap_c[aether_batt_tier] + 2;

	aether_thermal_budget_eval(now_kt, mode, aether_batt_tier, cur_temp_mc,
				   &aether_skin_temp_mc, &eff_target_c, &eff_gpu_target_c);

	aether_eff_target_c = eff_target_c;
	eff_target_mc = eff_target_c * 1000;
	aether_eff_gpu_target_c = eff_gpu_target_c;
	eff_gpu_target_mc = eff_gpu_target_c * 1000;

	/* 4. Adaptive Workqueue Sample Pacing (zero polling when screen-off & cool) */
	if (!atomic_read(&aether_thermal_display_on) &&
	    cur_temp_mc < 52000 && gpu_temp_mc < 52000 &&
	    aether_batt_filt_mc < 38000 &&
	    aether_cpu_engine_get_cur_opp() == 0 &&
	    aether_gpu_engine_get_cur_tier() == 0 && aether_batt_tier == 0 &&
	    slope_mc_s > -500 && slope_mc_s < 500 &&
	    gpu_slope_mc_s > -500 && gpu_slope_mc_s < 500) {
		screen_off_stop = true;
		next_delay_ms = AETHER_THERMAL_SCREEN_OFF_MS;
	} else if (cur_temp_mc < 46000 && gpu_temp_mc < 46000 &&
	    aether_cpu_engine_get_cur_opp() == 0 &&
	    aether_gpu_engine_get_cur_tier() == 0 && aether_batt_tier == 0 &&
	    slope_mc_s > -300 && slope_mc_s < 300 &&
	    gpu_slope_mc_s > -300 && gpu_slope_mc_s < 300)
		next_delay_ms = AETHER_THERMAL_COOL_IDLE_MS;
	else if (cur_temp_mc < 52000 && gpu_temp_mc < 52000 &&
		 aether_cpu_engine_get_cur_opp() == 0 &&
		 aether_gpu_engine_get_cur_tier() == 0 && aether_batt_tier == 0 &&
		 slope_mc_s > -500 && slope_mc_s < 500 &&
		 gpu_slope_mc_s > -500 && gpu_slope_mc_s < 500)
		next_delay_ms = AETHER_THERMAL_WARM_IDLE_MS;
	else
		next_delay_ms = AETHER_THERMAL_SAMPLE_MS;

	if ((aether_cpu_engine_get_cur_opp() > 0 ||
	     aether_gpu_engine_get_cur_tier() > 0 || aether_batt_tier >= 4 ||
	     cur_temp_mc >= AETHER_DANGEROUS_TEMP_MC ||
	     gpu_temp_mc >= AETHER_DANGEROUS_TEMP_MC) &&
	    ktime_ms_delta(now_kt, aether_last_limit_refresh_kt) >=
	    AETHER_LIMIT_REFRESH_MS) {
		force_refresh = true;
		aether_last_limit_refresh_kt = now_kt;
	}

	/* 5. Critical Junction Override (>= 82 C / 85 C on CPU or GPU) */
	if (cur_temp_mc >= AETHER_DANGEROUS_TEMP_MC ||
	    gpu_temp_mc >= AETHER_DANGEROUS_TEMP_MC) {
		int peak_mc = max(cur_temp_mc, gpu_temp_mc);

		strlcpy(aether_throttle_reason, "SOC_EMERGENCY",
			sizeof(aether_throttle_reason));
		aether_cpu_engine_emergency(peak_mc, force_refresh, now_kt);
		aether_gpu_engine_emergency(batt_tier_gpu_idx[aether_batt_tier],
					    force_refresh, now_kt);

		mutex_unlock(&aether_thermal_lock);
		queue_delayed_work(system_power_efficient_wq, &aether_thermal_work,
				   msecs_to_jiffies(next_delay_ms));
		return;
	}

	/* 6. Dual-Loop CPU & GPU Predictive PD + APTC + Battery Cruise */
	{
		struct aether_aptc_output aptc_out;
		unsigned int silver_cap_khz = batt_tier_silver_khz[aether_batt_tier];

		if (aether_skin_temp_mc >= 48000)
			silver_cap_khz = min(silver_cap_khz, 1363200U);
		else if (aether_skin_temp_mc >= 46500)
			silver_cap_khz = min(silver_cap_khz, 1516800U);
		else if (aether_skin_temp_mc >= 45000)
			silver_cap_khz = min(silver_cap_khz, 1593600U);

		aether_thermal_aptc_step(now_kt, mode, aether_skin_temp_mc,
					 cur_temp_mc, gpu_temp_mc,
					 aether_thermal_budget_is_burst_active(),
					 &aptc_out);
		aether_cpu_engine_step(cur_temp_mc, eff_target_mc, slope_mc_s,
				       aptc_out.gold_opp_floor, aether_batt_tier,
				       batt_tier_cpu_opp[aether_batt_tier],
				       silver_cap_khz,
				       force_refresh, now_kt, &soc_opp, &batt_opp);
	}
	aether_gpu_engine_step(mode, eff_gpu_target_mc, aether_skin_temp_mc,
			       batt_tier_gpu_idx[aether_batt_tier],
			       force_refresh, now_kt, &soc_gpu_tier);

	if (aether_batt_tier > 0 &&
	    (soc_opp > batt_opp || soc_gpu_tier > batt_tier_gpu_idx[aether_batt_tier]))
		strlcpy(aether_throttle_reason, "DUAL_SOC_BATT", sizeof(aether_throttle_reason));
	else if (aether_batt_tier > 0)
		strlcpy(aether_throttle_reason, "BATT_CRUISE", sizeof(aether_throttle_reason));
	else if (soc_opp > 0 || soc_gpu_tier > 0)
		strlcpy(aether_throttle_reason,
			(cur_temp_mc < eff_target_mc && gpu_temp_mc < eff_gpu_target_mc) ?
			"SOC_SLOPE" : "SOC_PD",
			sizeof(aether_throttle_reason));
	else
		strlcpy(aether_throttle_reason, "NONE", sizeof(aether_throttle_reason));

	mutex_unlock(&aether_thermal_lock);
	if (need_hbm_off) {
		(void)hbm_batt_mc;
		schedule_work(&aether_hbm_off_work);
	}
	if (!(screen_off_stop && !atomic_read(&aether_thermal_display_on)))
		queue_delayed_work(system_power_efficient_wq, &aether_thermal_work,
				   msecs_to_jiffies(next_delay_ms));
}

/* ========================================================================= */
/* Sysfs Telemetry & Control Interface (/sys/kernel/aether/thermal/)         */
/* ========================================================================= */

static struct kobject *aether_thermal_kobj;

static ssize_t mode_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	const char *str;
	int mode;

	if (!aether_caller_allowed())
		return -EACCES;

	mode = READ_ONCE(aether_thermal_mode);

	switch (mode) {
	case AETHER_THERMAL_PREDICTIVE_PD:
		str = "predictive_pd";
		break;
	case AETHER_THERMAL_ESPORTS:
		str = "esports_uncapped";
		break;
	case AETHER_THERMAL_COOL:
		str = "cool_mode";
		break;
	default:
		str = "disabled";
		break;
	}
	return scnprintf(buf, PAGE_SIZE, "%s\n", str);
}

static ssize_t mode_store(struct kobject *kobj, struct kobj_attribute *attr,
			  const char *buf, size_t count)
{
	int new_mode;

	if (!aether_caller_allowed())
		return -EACCES;

	if (sysfs_streq(buf, "predictive_pd") || sysfs_streq(buf, "1") || sysfs_streq(buf, "smart"))
		new_mode = AETHER_THERMAL_PREDICTIVE_PD;
	else if (sysfs_streq(buf, "esports_uncapped") || sysfs_streq(buf, "2") || sysfs_streq(buf, "esports"))
		new_mode = AETHER_THERMAL_ESPORTS;
	else if (sysfs_streq(buf, "cool_mode") || sysfs_streq(buf, "3") || sysfs_streq(buf, "cool"))
		new_mode = AETHER_THERMAL_COOL;
	else if (sysfs_streq(buf, "disabled") || sysfs_streq(buf, "0"))
		new_mode = AETHER_THERMAL_DISABLED;
	else
		return -EINVAL;

	mutex_lock(&aether_thermal_lock);
	aether_thermal_mode = new_mode;
	aether_mode_transition = true;
	if (new_mode == AETHER_THERMAL_ESPORTS || new_mode == AETHER_THERMAL_DISABLED) {
		aether_batt_tier = 0;
		aether_bypass_active = true;
	} else {
		aether_batt_tier = 0;
		aether_bypass_active = false;
		aether_cpu_engine_reset_for_mode();
	}
	mutex_unlock(&aether_thermal_lock);

	mod_delayed_work(system_power_efficient_wq, &aether_thermal_work, 0);
	pr_info("AETHER: Thermal controller mode set to %d\n", new_mode);
	return count;
}
static struct kobj_attribute mode_attr = __ATTR_RW(mode);

static ssize_t target_temp_c_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int val;

	if (!aether_caller_allowed())
		return -EACCES;
	val = READ_ONCE(aether_target_temp_c);
	return scnprintf(buf, PAGE_SIZE, "%d\n", val);
}

static ssize_t target_temp_c_store(struct kobject *kobj, struct kobj_attribute *attr,
				   const char *buf, size_t count)
{
	int val;

	if (!aether_caller_allowed())
		return -EACCES;

	if (kstrtoint(buf, 10, &val) < 0)
		return -EINVAL;

	if (val < AETHER_TARGET_MIN_TEMP_C)
		val = AETHER_TARGET_MIN_TEMP_C;
	if (val > AETHER_TARGET_MAX_TEMP_C)
		val = AETHER_TARGET_MAX_TEMP_C;

	mutex_lock(&aether_thermal_lock);
	aether_target_temp_c = val;
	mutex_unlock(&aether_thermal_lock);

	mod_delayed_work(system_power_efficient_wq, &aether_thermal_work, 0);
	pr_info("AETHER: Thermal target ceiling set to %d C\n", val);
	return count;
}
static struct kobj_attribute target_temp_c_attr = __ATTR_RW(target_temp_c);

static ssize_t gpu_target_temp_c_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int val;

	if (!aether_caller_allowed())
		return -EACCES;

	val = READ_ONCE(aether_gpu_target_temp_c);

	return scnprintf(buf, PAGE_SIZE, "%d\n", val);
}

static ssize_t gpu_target_temp_c_store(struct kobject *kobj, struct kobj_attribute *attr,
				       const char *buf, size_t count)
{
	int val;

	if (!aether_caller_allowed())
		return -EACCES;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	if (val < AETHER_TARGET_MIN_TEMP_C)
		val = AETHER_TARGET_MIN_TEMP_C;
	if (val > AETHER_TARGET_MAX_TEMP_C)
		val = AETHER_TARGET_MAX_TEMP_C;

	mutex_lock(&aether_thermal_lock);
	aether_gpu_target_temp_c = val;
	mutex_unlock(&aether_thermal_lock);

	mod_delayed_work(system_power_efficient_wq, &aether_thermal_work, 0);
	pr_info("AETHER: GPU thermal target ceiling set to %d C\n", val);
	return count;
}
static struct kobj_attribute gpu_target_temp_c_attr = __ATTR_RW(gpu_target_temp_c);

static ssize_t live_temp_c_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int t;

	if (!aether_caller_allowed())
		return -EACCES;
	t = aether_cpu_engine_get_live_temp_mc() / 1000;
	return scnprintf(buf, PAGE_SIZE, "%d\n", t);
}
static struct kobj_attribute live_temp_c_attr = __ATTR_RO(live_temp_c);

static ssize_t live_slope_c_s_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int slope, abs_val;

	if (!aether_caller_allowed())
		return -EACCES;

	slope = aether_cpu_engine_get_live_slope_mc_s();

	abs_val = (slope < 0) ? -slope : slope;
	return scnprintf(buf, PAGE_SIZE, "%s%d.%03d\n",
			 (slope < 0) ? "-" : "+",
			 abs_val / 1000,
			 abs_val % 1000);
}
static struct kobj_attribute live_slope_c_s_attr = __ATTR_RO(live_slope_c_s);

static ssize_t big_cap_mhz_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	unsigned int mhz;
	int opp;

	if (!aether_caller_allowed())
		return -EACCES;
	opp = aether_cpu_engine_get_cur_opp();
	if (opp < 0 || opp >= aether_gold_opp_count)
		opp = 0;
	mhz = aether_gold_opps[opp] / 1000;
	return scnprintf(buf, PAGE_SIZE, "%u\n", mhz);
}
static struct kobj_attribute big_cap_mhz_attr = __ATTR_RO(big_cap_mhz);

static ssize_t current_opp_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int opp;

	if (!aether_caller_allowed())
		return -EACCES;
	opp = aether_cpu_engine_get_cur_opp();
	return scnprintf(buf, PAGE_SIZE, "%d\n", opp);
}
static struct kobj_attribute current_opp_attr = __ATTR_RO(current_opp);

static ssize_t thermal_pressure_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int press;

	if (!aether_caller_allowed())
		return -EACCES;
	press = aether_cpu_engine_get_pressure();
	return scnprintf(buf, PAGE_SIZE, "%d\n", press);
}
static struct kobj_attribute thermal_pressure_attr = __ATTR_RO(thermal_pressure);

static ssize_t batt_temp_c_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int batt_tenth;

	if (!aether_caller_allowed())
		return -EACCES;
	batt_tenth = (READ_ONCE(aether_batt_filt_mc) + 50) / 100;
	return scnprintf(buf, PAGE_SIZE, "%d.%d\n",
			 batt_tenth / 10, abs(batt_tenth % 10));
}
static struct kobj_attribute batt_temp_c_attr = __ATTR_RO(batt_temp_c);

static ssize_t batt_slope_c_min_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int slope, abs_val;

	if (!aether_caller_allowed())
		return -EACCES;
	slope = READ_ONCE(aether_batt_slope_mc_min);
	abs_val = (slope < 0) ? -slope : slope;
	return scnprintf(buf, PAGE_SIZE, "%s%d.%02d\n",
			 (slope < 0) ? "-" : "+",
			 abs_val / 1000,
			 (abs_val % 1000) / 10);
}
static struct kobj_attribute batt_slope_c_min_attr = __ATTR_RO(batt_slope_c_min);

static ssize_t gpu_cap_mhz_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	unsigned int mhz;

	if (!aether_caller_allowed())
		return -EACCES;
	mhz = aether_gpu_engine_get_cap_mhz();
	return scnprintf(buf, PAGE_SIZE, "%u\n", mhz);
}
static struct kobj_attribute gpu_cap_mhz_attr = __ATTR_RO(gpu_cap_mhz);

static ssize_t bypass_active_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	bool bypass;

	if (!aether_caller_allowed())
		return -EACCES;
	bypass = READ_ONCE(aether_bypass_active);
	return scnprintf(buf, PAGE_SIZE, "%d\n", bypass ? 1 : 0);
}
static struct kobj_attribute bypass_active_attr = __ATTR_RO(bypass_active);

static ssize_t status_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	ssize_t len;

	if (!aether_caller_allowed())
		return -EACCES;

	mutex_lock(&aether_thermal_lock);
	len = scnprintf(buf, PAGE_SIZE,
		"AETHER_THERMAL_VERSION=2.1-EL1-DUAL-LOOP\n"
		"CONTROLLER_TYPE=DUAL_LOOP_CPU_BATT_GPU_PD\n"
		"MODE=%d\n"
		"TARGET_TEMP_C=%d\n"
		"EFF_TARGET_C=%d\n"
		"GPU_TARGET_TEMP_C=%d\n"
		"EFF_GPU_TARGET_C=%d\n"
		"LIVE_TEMP_MC=%d\n"
		"LIVE_SLOPE_MC_S=%d\n"
		"GPU_TEMP_MC=%d\n"
		"GPU_SLOPE_MC_S=%d\n"
		"BATT_RAW_MC=%d\n"
		"BATT_FILT_MC=%d\n"
		"BATT_PRED_MC=%d\n"
		"BATT_SLOPE_MC_MIN=%d\n"
		"BATT_TIER=%d\n"
		"SKIN_TEMP_MC=%d\n"
		"CURRENT_OPP=%d\n"
		"BIG_CAP_KHZ=%u\n"
		"SILVER_CAP_KHZ=%u\n"
		"GPU_TIER=%d\n"
		"GPU_CAP_MHZ=%u\n"
		"THERMAL_PRESSURE=%d\n"
		"BYPASS_ACTIVE=%d\n"
		"HBM_THROTTLED=%d\n"
		"THROTTLE_REASON=%s\n"
		"DEADBAND_MC=%d\n"
		"SLOPE_TRIGGER_MC_S=%d\n"
		"APTC_PRESSURE=%d\n"
		"APTC_PRED_SKIN_MC=%d\n"
		"APTC_SKIN_SLOPE_MC_S=%d\n",
		aether_thermal_mode,
		aether_target_temp_c,
		aether_eff_target_c,
		aether_gpu_target_temp_c,
		aether_eff_gpu_target_c,
		aether_cpu_engine_get_live_temp_mc(),
		aether_cpu_engine_get_live_slope_mc_s(),
		aether_gpu_engine_get_temp_mc(),
		aether_gpu_engine_get_slope_mc_s(),
		aether_batt_raw_mc,
		aether_batt_filt_mc,
		aether_batt_pred_mc,
		aether_batt_slope_mc_min,
		aether_batt_tier,
		aether_skin_temp_mc,
		aether_cpu_engine_get_cur_opp(),
		aether_gold_opps[aether_cpu_engine_get_cur_opp()],
		aether_cpu_engine_get_applied_silver_khz() ?
			aether_cpu_engine_get_applied_silver_khz() : AETHER_SILVER_FMAX_KHZ,
		aether_gpu_engine_get_cur_tier(),
		aether_gpu_engine_get_cap_mhz(),
		aether_cpu_engine_get_pressure(),
		aether_bypass_active ? 1 : 0,
		aether_hbm_throttled ? 1 : 0,
		aether_throttle_reason,
		AETHER_DEADBAND_MC,
		AETHER_SLOPE_TRIGGER_MC_S,
		aether_thermal_aptc_get_pressure(),
		aether_thermal_aptc_get_pred_skin_mc(),
		aether_thermal_aptc_get_skin_slope_mc_s());
	mutex_unlock(&aether_thermal_lock);
	return len;
}
static struct kobj_attribute status_attr = __ATTR_RO(status);

static struct attribute *aether_thermal_attrs[] = {
	&mode_attr.attr,
	&target_temp_c_attr.attr,
	&gpu_target_temp_c_attr.attr,
	&live_temp_c_attr.attr,
	&live_slope_c_s_attr.attr,
	&big_cap_mhz_attr.attr,
	&current_opp_attr.attr,
	&thermal_pressure_attr.attr,
	&batt_temp_c_attr.attr,
	&batt_slope_c_min_attr.attr,
	&gpu_cap_mhz_attr.attr,
	&bypass_active_attr.attr,
	&status_attr.attr,
	NULL,
};

static const struct attribute_group aether_thermal_attr_group = {
	.is_visible = aether_attr_is_visible,
	.attrs = aether_thermal_attrs,
};

static int aether_thermal_display_cb(struct notifier_block *nb,
				     unsigned long event, void *data)
{
	struct msm_drm_notifier *evdata = data;
	int blank;

	if (event != MSM_DRM_EVENT_BLANK || !evdata || !evdata->data)
		return 0;

	blank = *(int *)evdata->data;
	switch (blank) {
	case MSM_DRM_BLANK_POWERDOWN:
		/* Lockless flag update: never block DRM blanking path */
		atomic_set(&aether_thermal_display_on, 0);
		break;
	case MSM_DRM_BLANK_UNBLANK:
		atomic_set(&aether_thermal_display_on, 1);
		mod_delayed_work(system_power_efficient_wq,
				 &aether_thermal_work, 0);
		break;
	}

	return 0;
}

static struct notifier_block aether_thermal_display_nb = {
	.notifier_call = aether_thermal_display_cb,
};

int aether_thermal_init(struct kobject *parent)
{
	ktime_t now_kt;
	int ret;

	aether_thermal_kobj = kobject_create_and_add("thermal", parent);
	if (!aether_thermal_kobj) {
		pr_err("AETHER: Failed to create /sys/kernel/aether/thermal kobject\n");
		return -ENOMEM;
	}

	ret = sysfs_create_group(aether_thermal_kobj, &aether_thermal_attr_group);
	if (ret) {
		pr_err("AETHER: Failed to register thermal sysfs attributes (%d)\n", ret);
		kobject_put(aether_thermal_kobj);
		return ret;
	}

	now_kt = ktime_get_boottime();
	aether_cpu_engine_init(now_kt);
	aether_gpu_engine_init(now_kt);
	aether_last_batt_kt = ktime_sub_ms(now_kt, AETHER_BATT_SAMPLE_MS);
	aether_last_limit_refresh_kt = now_kt;

	INIT_DELAYED_WORK(&aether_thermal_work, aether_thermal_work_fn);
	if (msm_drm_register_client(&aether_thermal_display_nb))
		pr_warn("AETHER: Thermal DRM display notifier registration failed\n");
	queue_delayed_work(system_power_efficient_wq, &aether_thermal_work,
			   msecs_to_jiffies(AETHER_THERMAL_SAMPLE_MS));

	pr_info("AETHER: Dual-loop thermal controller initialized (target %d C)\n",
		aether_target_temp_c);
	return 0;
}

const char *aether_thermal_get_mode_str(void)
{
	switch (READ_ONCE(aether_thermal_mode)) {
	case AETHER_THERMAL_PREDICTIVE_PD:
		return "predictive_pd";
	case AETHER_THERMAL_ESPORTS:
		return "esports_uncapped";
	case AETHER_THERMAL_COOL:
		return "cool_mode";
	default:
		return "disabled";
	}
}
EXPORT_SYMBOL_GPL(aether_thermal_get_mode_str);

int aether_thermal_get_target_c(void)
{
	return READ_ONCE(aether_target_temp_c);
}
EXPORT_SYMBOL_GPL(aether_thermal_get_target_c);

int aether_thermal_get_gpu_target_c(void)
{
	return READ_ONCE(aether_gpu_target_temp_c);
}
EXPORT_SYMBOL_GPL(aether_thermal_get_gpu_target_c);
