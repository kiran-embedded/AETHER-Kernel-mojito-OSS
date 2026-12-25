// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 * AETHER CPU Thermal Engine (Kryo 460 Gold + Silver)
 *
 * Handles Gold TSENS telemetry, predictive PD control, asymmetric deadband
 * slew-rate limiting, Silver cluster coordination, and 2208 MHz lock bypass.
 */

#include "aether_thermal_internal.h"
#include <linux/cpu_cooling.h>
#include <linux/cpufreq.h>

/* Native SM6150 Kryo 460 Gold (CPU 6-7) OPP Table [kHz] */
const unsigned int aether_gold_opps[] = {
	2208000, /* OPP 0: 2208.0 MHz — Peak single/dual-core turbo */
	2112000, /* OPP 1: 2112.0 MHz — First-step anticipatory ceiling */
	2016000, /* OPP 2: 2016.0 MHz — Efficient high-load sustain */
	1900800, /* OPP 3: 1900.8 MHz — Balanced sustained gaming point */
	1708800, /* OPP 4: 1708.8 MHz — Active thermal containment */
	1516800, /* OPP 5: 1516.8 MHz — Dual-cluster thermal pacing */
	1363200, /* OPP 6: 1363.2 MHz — Heavy thermal containment */
	1209600, /* OPP 7: 1209.6 MHz — Emergency thermal safe floor */
};
const int aether_gold_opp_count = ARRAY_SIZE(aether_gold_opps);

/* Native SM6150 Kryo 460 Silver (CPU 0-5) OPP Table [kHz] */
static const unsigned int aether_silver_opps[] = {
	1708800, /* OPP 0: 1708.8 MHz — Uncapped UI/scroll speed */
	1593600, /* OPP 1: 1593.6 MHz — Gentle trim at target + 10°C */
	1516800, /* OPP 2: 1516.8 MHz — Balanced sustain at target + 13°C */
	1363200, /* OPP 3: 1363.2 MHz — Heavy thermal control at target + 16°C */
	1209600, /* OPP 4: 1209.6 MHz — Emergency safe floor */
};

static struct aether_tsens_ring cpu_soc_ring = { .temp_mc = 50000 };
static struct thermal_zone_device *tz_cpu_gold[4] = {NULL};

static int cpu_live_temp_mc = 50000;
static int cpu_live_slope_mc_s = 0;
static int cpu_thermal_pressure = 0;
static int cpu_cur_opp = 0;
static int silver_cur_opp = 0;
static unsigned int cpu_applied_gold_khz = 0;
static unsigned int cpu_applied_silver_khz = 0;
static bool cpu_caps_owned = false;

static bool lock2208_seen = false;
static ktime_t lock2208_since_kt;
static ktime_t cpu_last_down_kt;
static ktime_t cpu_last_up_kt;
static ktime_t silver_last_down_kt;
static ktime_t silver_last_up_kt;

void aether_cpu_engine_init(ktime_t now_kt)
{
	cpu_last_down_kt = ktime_sub_ms(now_kt, AETHER_DOWN_SLEW_MS);
	cpu_last_up_kt = ktime_sub_ms(now_kt, AETHER_UP_RECOVERY_MS);
	silver_last_down_kt = ktime_sub_ms(now_kt, AETHER_DOWN_SLEW_MS);
	silver_last_up_kt = ktime_sub_ms(now_kt, AETHER_UP_RECOVERY_MS);
}

void aether_cpu_engine_probe_zones(void)
{
	static const char *const usr_names[4] = {
		"cpu-1-0-usr", "cpu-1-1-usr", "cpu-1-2-usr", "cpu-1-3-usr"
	};
	static const char *const step_names[4] = {
		"cpu-1-0-step", "cpu-1-1-step", "cpu-1-2-step", "cpu-1-3-step"
	};
	int i;

	for (i = 0; i < 4; i++) {
		if (!tz_cpu_gold[i]) {
			tz_cpu_gold[i] = aether_thermal_get_tz(usr_names[i]);
			if (!tz_cpu_gold[i])
				tz_cpu_gold[i] = aether_thermal_get_tz(step_names[i]);
		}
	}
}

static int aether_read_max_gold_temp_mc(bool *valid)
{
	int max_t = 0;
	int temp = 0;
	int i;

	for (i = 0; i < 4; i++) {
		if (tz_cpu_gold[i] &&
		    thermal_zone_get_temp(tz_cpu_gold[i], &temp) == 0) {
			if (temp >= 10000 && temp <= 125000 && temp > max_t)
				max_t = temp;
		}
	}

	if (max_t <= 0) {
		struct thermal_zone_device *fallback = aether_thermal_get_tz("cpuss-0-usr");

		if (!fallback)
			fallback = aether_thermal_get_tz("cpuss-0-step");
		if (fallback && thermal_zone_get_temp(fallback, &temp) == 0) {
			if (temp >= 10000 && temp <= 125000)
				max_t = temp;
		}
	}

	if (valid)
		*valid = (max_t > 0);

	return (max_t > 0) ? max_t : cpu_live_temp_mc;
}

void aether_cpu_engine_update_telemetry(ktime_t now_kt)
{
	bool valid = false;
	int cur_temp_mc = aether_read_max_gold_temp_mc(&valid);

	if (!valid)
		return;

	aether_tsens_ring_push(&cpu_soc_ring, cur_temp_mc, now_kt);
	cpu_live_temp_mc = cpu_soc_ring.temp_mc;
	cpu_live_slope_mc_s = cpu_soc_ring.slope_mc_s;
}

static bool aether_is_big_locked_2208(void)
{
	struct cpufreq_policy *policy = cpufreq_cpu_get(6);
	bool locked = false;

	if (policy) {
		locked = (policy->user_policy.min >= AETHER_GOLD_LOCK_MIN_KHZ);
		cpufreq_cpu_put(policy);
	}
	return locked;
}

bool aether_cpu_engine_is_locked_2208_debounced(ktime_t now_kt)
{
	if (aether_is_big_locked_2208()) {
		if (!lock2208_seen) {
			lock2208_seen = true;
			lock2208_since_kt = now_kt;
			return false;
		}
		return ktime_ms_delta(now_kt, lock2208_since_kt) >=
		       AETHER_LOCK2208_DEBOUNCE_MS;
	}
	lock2208_seen = false;
	return false;
}

void aether_cpu_engine_apply_caps(unsigned int gold_khz, unsigned int silver_khz,
				  bool force_sync)
{
	if (force_sync || gold_khz != cpu_applied_gold_khz) {
		cpu_applied_gold_khz = gold_khz;
		cpu_limits_set_level(6, gold_khz);
		cpu_limits_set_level(7, gold_khz);
	}
	if (force_sync || silver_khz != cpu_applied_silver_khz) {
		cpu_applied_silver_khz = silver_khz;
		cpu_limits_set_level(0, silver_khz);
	}
	cpu_caps_owned = (cpu_applied_gold_khz > 0 &&
			  cpu_applied_gold_khz < aether_gold_opps[0]) ||
			 (cpu_applied_silver_khz > 0 &&
			  cpu_applied_silver_khz < AETHER_SILVER_FMAX_KHZ);
}

void aether_cpu_engine_bypass(void)
{
	cpu_cur_opp = 0;
	silver_cur_opp = 0;
	cpu_thermal_pressure = 0;
	if (cpu_caps_owned)
		aether_cpu_engine_apply_caps(aether_gold_opps[0],
					     AETHER_SILVER_FMAX_KHZ, true);
}

/*
 * Reset Aether's cached cap bookkeeping when entering an active thermal mode
 * from bypass/Stock. Forces the next apply_caps() call to rewrite the cooling
 * device state even if the previous cached values matched max frequency, so
 * limits installed by stock mi_thermald/thermal-engine cannot linger.
 */
void aether_cpu_engine_reset_for_mode(void)
{
	cpu_cur_opp = 0;
	silver_cur_opp = 0;
	cpu_thermal_pressure = 0;
	cpu_applied_gold_khz = 0;
	cpu_applied_silver_khz = 0;
	cpu_caps_owned = false;
}

void aether_cpu_engine_emergency(int peak_mc, bool force_refresh, ktime_t now_kt)
{
	cpu_cur_opp = (peak_mc >= AETHER_EMERGENCY_TEMP_MC) ?
		      (aether_gold_opp_count - 1) :
		      (aether_gold_opp_count - 2);
	silver_cur_opp = ARRAY_SIZE(aether_silver_opps) - 1;
	cpu_thermal_pressure = (peak_mc >= AETHER_EMERGENCY_TEMP_MC) ?
			       99999 : 88888;
	cpu_last_down_kt = now_kt;
	cpu_last_up_kt = now_kt;
	silver_last_down_kt = now_kt;
	silver_last_up_kt = now_kt;

	aether_cpu_engine_apply_caps(aether_gold_opps[cpu_cur_opp],
				     AETHER_SILVER_SAFE_FLOOR_KHZ, force_refresh);
}

static int aether_compute_silver_opp(int cur_temp_mc, int eff_target_mc)
{
	(void)eff_target_mc;

	/* Silver stays at full 1708.8 MHz unless emergency SoC (>= 82 C) or body/battery caps engage */
	if (cur_temp_mc >= AETHER_DANGEROUS_TEMP_MC)
		return 4;

	return 0;
}

static int aether_silver_khz_to_opp(unsigned int khz)
{
	int i;

	for (i = 0; i < (int)ARRAY_SIZE(aether_silver_opps); i++) {
		if (khz >= aether_silver_opps[i])
			return i;
	}
	return ARRAY_SIZE(aether_silver_opps) - 1;
}

static unsigned int aether_compute_silver_khz(int cur_temp_mc,
					      int eff_target_mc,
					      unsigned int batt_silver_khz,
					      ktime_t now_kt)
{
	int cap_opp = aether_silver_khz_to_opp(batt_silver_khz);
	int target_opp = max(aether_compute_silver_opp(cur_temp_mc, eff_target_mc), cap_opp);
	int hyst_opp = max(aether_compute_silver_opp(cur_temp_mc + AETHER_DEADBAND_MC,
						     eff_target_mc), cap_opp);

	if (target_opp > silver_cur_opp) {
		if (ktime_ms_delta(now_kt, silver_last_down_kt) >= AETHER_DOWN_SLEW_MS) {
			silver_cur_opp = min(silver_cur_opp + 1, target_opp);
			silver_last_down_kt = now_kt;
			silver_last_up_kt = now_kt;
		}
	} else if (hyst_opp < silver_cur_opp) {
		if (ktime_ms_delta(now_kt, silver_last_up_kt) >= AETHER_UP_RECOVERY_MS) {
			silver_cur_opp = max(silver_cur_opp - 1, hyst_opp);
			silver_last_up_kt = now_kt;
			silver_last_down_kt = now_kt;
		}
	}

	return aether_silver_opps[silver_cur_opp];
}

static int aether_compute_soc_opp(int cur_temp_mc, int eff_target_mc, int slope_mc_s,
				  int *pressure_out)
{
	int err_mc, p_term, d_term, u_t;

	if (cur_temp_mc < (eff_target_mc - 3000)) {
		*pressure_out = 0;
		return 0;
	}

	if (cur_temp_mc < eff_target_mc) {
		if (slope_mc_s >= AETHER_SLOPE_TRIGGER_MC_S) {
			*pressure_out = 500;
			return 1; /* Anticipatory single-step trim to 2112 MHz */
		}
		*pressure_out = 0;
		return 0;
	}

	err_mc = cur_temp_mc - eff_target_mc;
	p_term = err_mc * 1000;
	d_term = (slope_mc_s > 0) ? (slope_mc_s * 400) : 0;
	u_t = (p_term + d_term) / 1000;
	*pressure_out = u_t;

	if (u_t < 1800)
		return 1;
	if (u_t < 4200)
		return 2;
	if (u_t < 7500)
		return 3;
	if (u_t < 11500)
		return 4;
	if (u_t < 16000)
		return 5;
	return 6;
}

static void aether_cpu_slew_step(int target_opp, int hyst_target_opp, ktime_t now_kt)
{
	if (target_opp > cpu_cur_opp) {
		if (ktime_ms_delta(now_kt, cpu_last_down_kt) >= AETHER_DOWN_SLEW_MS) {
			cpu_cur_opp = min(cpu_cur_opp + 1, target_opp);
			cpu_last_down_kt = now_kt;
			cpu_last_up_kt = now_kt;
		}
	} else if (hyst_target_opp < cpu_cur_opp) {
		if (ktime_ms_delta(now_kt, cpu_last_up_kt) >= AETHER_UP_RECOVERY_MS) {
			cpu_cur_opp = max(cpu_cur_opp - 1, hyst_target_opp);
			cpu_last_up_kt = now_kt;
			cpu_last_down_kt = now_kt;
		}
	}
}

void aether_cpu_engine_step(int cur_temp_mc, int eff_target_mc, int slope_mc_s,
			    int aptc_gold_opp, int batt_tier, int batt_cpu_opp,
			    unsigned int batt_silver_khz,
			    bool force_refresh, ktime_t now_kt,
			    int *soc_opp_out, int *batt_opp_out)
{
	int dummy_press = 0;
	int soc_opp = aether_compute_soc_opp(cur_temp_mc, eff_target_mc, slope_mc_s,
					     &cpu_thermal_pressure);
	int hyst_soc_opp = aether_compute_soc_opp(cur_temp_mc + AETHER_DEADBAND_MC,
						  eff_target_mc, slope_mc_s, &dummy_press);
	int target_opp = max3(soc_opp, batt_cpu_opp, aptc_gold_opp);
	int hyst_target_opp = max3(hyst_soc_opp, batt_cpu_opp, aptc_gold_opp);
	unsigned int target_silver_khz;

	(void)batt_tier;
	aether_cpu_slew_step(target_opp, hyst_target_opp, now_kt);
	target_silver_khz = aether_compute_silver_khz(cur_temp_mc, eff_target_mc,
						      batt_silver_khz, now_kt);
	aether_cpu_engine_apply_caps(aether_gold_opps[cpu_cur_opp], target_silver_khz,
				     force_refresh);

	if (soc_opp_out)
		*soc_opp_out = soc_opp;
	if (batt_opp_out)
		*batt_opp_out = batt_cpu_opp;
}

int aether_cpu_engine_get_live_temp_mc(void) { return READ_ONCE(cpu_live_temp_mc); }
EXPORT_SYMBOL_GPL(aether_cpu_engine_get_live_temp_mc);
int aether_cpu_engine_get_live_slope_mc_s(void) { return READ_ONCE(cpu_live_slope_mc_s); }
int aether_cpu_engine_get_cur_opp(void) { return READ_ONCE(cpu_cur_opp); }
unsigned int aether_cpu_engine_get_applied_gold_khz(void) { return READ_ONCE(cpu_applied_gold_khz); }
unsigned int aether_cpu_engine_get_applied_silver_khz(void) { return READ_ONCE(cpu_applied_silver_khz); }
int aether_cpu_engine_get_pressure(void) { return READ_ONCE(cpu_thermal_pressure); }
bool aether_cpu_engine_caps_owned(void) { return READ_ONCE(cpu_caps_owned); }
