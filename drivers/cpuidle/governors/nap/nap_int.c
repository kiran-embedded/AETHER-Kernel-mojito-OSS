// SPDX-License-Identifier: GPL-2.0
/*
 * nap_int.c — Pure integer Q16.16 fixed-point NN & ordinal survival head
 *
 * Compiled with standard kernel flags (-mgeneral-regs-only, zero FP/SIMD) so
 * it can run safely inside cpuidle_select() even when IRQs are disabled and
 * may_use_simd() returns false on ARM64 Linux 4.14.
 */

#include <linux/bitops.h>
#include <linux/build_bug.h>
#include <linux/cpuidle.h>
#include <linux/math64.h>
#include <linux/percpu.h>
#include <linux/pm_qos.h>
#include <linux/sched/clock.h>
#include <linux/string.h>
#include <linux/tick.h>

#include "nap.h"

#define NAP_FLOOR_WIN		128
#define NAP_PRIOR_K		16
#define NAP_PRNG_SEED		42u

#define NAP_SURPRISE_DECAY_WIN	128u
#define NAP_SURPRISE_PRIOR_Q8	(4u << 8)
#define NAP_SURPRISE_PRIOR_TOT	(NAP_SURPRISE_PRIOR_Q8 * NAP_COST_BINS)
#define NAP_BASE_PWR		1000u
#define NAP_GOLD_BASE_PWR	1350u	/* Higher shallow-WFI leakage on Gold (cpu6..7) */
#define NAP_MAX_HORIZON_US	1000000ULL /* 1s cap (matches upstream v0.7) to prevent u64 wrap */

/* Logarithmic time bin upper edges (microseconds) for the cost model */
static const u32 nap_cost_edge_us[NAP_COST_BINS] = {
	16, 32, 64, 128, 256, 512, 1024, 2048,
	4096, 8192, 16384, 32768, 65536, 131072, 262144, 524288
};

static inline void nap_int_refresh_surp_inv(struct nap_cpu_data *d)
{
	u32 total_mass = d->int_surprise_total + NAP_SURPRISE_PRIOR_TOT;

	/* Floor at 2 so (1ULL << 32) / total_mass always fits in u32 */
	if (unlikely(total_mass < 2u))
		total_mass = 2u;
	d->int_surprise_inv_total = (u32)div_u64(1ULL << 32, total_mass);
}

static int nap_cost_bin(u64 us)
{
	int b;

	for (b = 0; b < NAP_COST_BINS - 1; b++) {
		if (us < nap_cost_edge_us[b])
			return b;
	}
	return NAP_COST_BINS - 1;
}

static void nap_int_init_cost_tables(struct nap_cpu_data *d,
				     struct cpuidle_driver *drv,
				     struct cpuidle_device *dev)
{
	int i, n = drv->state_count;
	bool use_drv_pwr = (n > 1 && drv->states[0].power_usage > 0);
	bool is_gold = (dev && dev->cpu >= 6);
	u32 base_pwr = is_gold ? NAP_GOLD_BASE_PWR : NAP_BASE_PWR;

	/* Verify driver power_usage is strictly decreasing with depth */
	if (use_drv_pwr) {
		for (i = 1; i < n; i++) {
			if (drv->states[i].power_usage <= 0 ||
			    drv->states[i].power_usage >= drv->states[i - 1].power_usage) {
				use_drv_pwr = false;
				break;
			}
		}
	}

	for (i = 0; i < n; i++) {
		u32 lat_us = drv->states[i].exit_latency;
		u32 pwr;

		if (use_drv_pwr) {
			pwr = (u32)div_u64((u64)drv->states[i].power_usage * base_pwr,
					   (u32)drv->states[0].power_usage);
			if (pwr < 50u)
				pwr = 50u;
		} else {
			/*
			 * Synthesize monotonically decreasing relative power
			 * when 4.14 ARM64 LPM drivers omit power_usage.
			 * Gold cores (cpu6..7) carry higher shallow-WFI leakage
			 * so they drop into deep rail-collapse slightly sooner
			 * after bursts finish.
			 */
			if (i == 0)
				pwr = base_pwr;
			else
				pwr = max_t(u32, 100u,
					    div_u64((u64)d->int_state_pwr[i - 1] * 45u, 100u));
		}

		d->int_state_pwr[i] = pwr;
		d->int_state_exit_us[i] = lat_us;
		/* Entry/exit energy overhead scaled by driver exit latency */
		d->int_state_entry_e[i] = (u32)min_t(u64,
			(u64)pwr * max_t(u32, lat_us, 1u), (u64)U32_MAX);
		d->int_lat_penalty_q8[i] = 0;
	}

	memset(d->int_surprise_hist, 0, sizeof(d->int_surprise_hist));
	d->int_surprise_total = 0;
	nap_int_refresh_surp_inv(d);
}

static void nap_int_update_surprise(struct nap_cpu_data *d,
				    u64 measured_ns,
				    u64 sleep_length_ns,
				    int last_idx,
				    struct cpuidle_driver *drv)
{
	int b;
	u64 measured_us = div_u64(measured_ns, NSEC_PER_USEC);
	bool is_surprise = (sleep_length_ns > 0 &&
			    measured_ns < (sleep_length_ns - (sleep_length_ns >> 3)));

	if (is_surprise) {
		u32 total = 0;

		BUILD_BUG_ON(NAP_SURPRISE_DECAY_WIN != 128u);
		d->stats.surprise_wakeups++;
		for (b = 0; b < NAP_COST_BINS; b++) {
			d->int_surprise_hist[b] =
				(d->int_surprise_hist[b] * (NAP_SURPRISE_DECAY_WIN - 1u)) >> 7;
			total += d->int_surprise_hist[b];
		}
		b = nap_cost_bin(measured_us);
		d->int_surprise_hist[b] += (1u << 8);
		d->int_surprise_total = total + (1u << 8);
		nap_int_refresh_surp_inv(d);
	} else {
		/*
		 * Known timer woke us: do NOT pollute surprise arrival bins
		 * (key v0.7 insight — counting timers as arrivals is the
		 * largest prediction error).
		 */
		d->stats.timer_wakeups++;
	}

	/* Track per-state effective latency penalty on premature wakeups */
	if (last_idx > 0 && last_idx < drv->state_count) {
		u64 tres_ns = nap_state_target_residency_ns(&drv->states[last_idx]);
		u32 pen = d->int_lat_penalty_q8[last_idx];

		if (measured_ns < tres_ns) {
			u32 bump = min_t(u32, d->int_state_exit_us[last_idx] << 5, 256u << 8);

			pen = (pen * 31u + bump) >> 5;
		} else {
			pen = (pen * 63u) >> 6;
		}
		d->int_lat_penalty_q8[last_idx] = pen;
	}
}

/*
 * v0.7-inspired cost-based state selection (pure integer, zero FPU).
 * Minimizes expected energy + weighted wakeup delay over surprise bins
 * plus the known timer horizon T:
 *
 *   J(k) = sum_b q_b * (E(k, b) + lambda * X_eff(k)) + q_T * (E(k, T) + lambda * X_eff(k))
 */
static int nap_int_select_cost(struct cpuidle_driver *drv,
			       struct cpuidle_device *dev,
			       struct nap_cpu_data *d,
			       u64 sleep_length_ns,
			       s64 latency_req)
{
	u64 sleep_us = div_u64(sleep_length_ns, NSEC_PER_USEC);
	u32 w_milli = READ_ONCE(d->latency_weight_milli);
	u32 inv_total = d->int_surprise_inv_total;
	u64 best_cost = U64_MAX;
	u64 expected_sleep_q12 = 0;
	u64 surv_sum = 0;
	int best_idx = 0;
	int b, k, max_bin;

	BUILD_BUG_ON(NAP_BASE_PWR != 1000u);

	if (unlikely(sleep_us == 0))
		return 0;

	/* Cap timer horizon at 1s so u64 energy multiplications can never wrap */
	if (sleep_us > NAP_MAX_HORIZON_US)
		sleep_us = NAP_MAX_HORIZON_US;

	if (unlikely(!w_milli))
		w_milli = NAP_WEIGHT_BALANCED_MILLI;

	if (unlikely(!inv_total)) {
		nap_int_refresh_surp_inv(d);
		inv_total = d->int_surprise_inv_total;
	}

	max_bin = nap_cost_bin(sleep_us);

	/*
	 * Single O(max_bin) pass with zero divisions:
	 *   E[min(X, T)]_Q12 = sum_{b<=max_bin} q_b * rep_b + q_T * T
	 * Because entry_e and pwr depend only on k, the expected energy factors
	 * cleanly as entry_e(k) + pwr(k) * E[min(X, T)], eliminating both the
	 * per-bin divisions and the nested O(states * bins) loop.
	 *
	 * Proof of no overflow:
	 *   mass <= 32768 + 1024 = 33792, inv_total <= 2^32 / 16384 = 262144
	 *   q_b = (mass * inv_total) >> 20 <= 4096 (exact floor Q12 probability)
	 *   sum(q_b) <= 4096, sleep_us <= 1e6 => expected_sleep_q12 <= 4.1e9
	 *   pwr <= 1350 => pwr * expected_sleep_q12 <= 5.5e12 << U64_MAX.
	 */
	for (b = 0; b <= max_bin; b++) {
		u32 mass = d->int_surprise_hist[b] + NAP_SURPRISE_PRIOR_Q8;
		u32 qb = (u32)(((u64)mass * inv_total) >> 20);
		u64 rep_us;

		if (b == 0)
			rep_us = min_t(u64, sleep_us, nap_cost_edge_us[0] >> 1);
		else
			rep_us = min_t(u64, sleep_us,
				       ((u64)nap_cost_edge_us[b - 1] +
					nap_cost_edge_us[b]) >> 1);

		surv_sum += qb;
		expected_sleep_q12 += (u64)qb * rep_us;
	}

	if (surv_sum < 4096u)
		expected_sleep_q12 += (4096u - surv_sum) * sleep_us;

	/* Evaluate expected cost J(k) for every feasible state */
	for (k = 0; k < drv->state_count; k++) {
		u64 lat_us_eff;
		u64 wait_cost;
		u64 expected_e;
		u64 total_cost;

		if (k > 0) {
			if (dev->states_usage[k].disable)
				continue;
			if (nap_state_exit_latency_ns(&drv->states[k]) > latency_req)
				continue;
			if (sleep_length_ns <
			    nap_state_target_residency_ns(&drv->states[k]))
				continue;
		}

		lat_us_eff = (u64)d->int_state_exit_us[k] +
			     (d->int_lat_penalty_q8[k] >> 8);
		/* NAP_BASE_PWR == 1000u cancels the /1000 scale factor exactly */
		wait_cost = (u64)w_milli * lat_us_eff;
		expected_e = (u64)d->int_state_entry_e[k] +
			     (((u64)d->int_state_pwr[k] * expected_sleep_q12 +
			       2048ULL) >> 12);

		total_cost = expected_e + wait_cost;
		if (total_cost < best_cost) {
			best_cost = total_cost;
			best_idx = k;
		}
	}

	return best_idx;
}

static inline s32 q16_mul(s32 a, s32 b)
{
	return (s32)(((s64)a * (s64)b) >> NAP_Q16_SHIFT);
}

/* Symmetric round-to-nearest Q16.16 multiply (eliminates floor-shift drift) */
static inline s32 q16_mul_round(s32 a, s32 b)
{
	s64 prod = (s64)a * (s64)b;
	const s64 half = 1LL << (NAP_Q16_SHIFT - 1);

	if (prod >= 0)
		return (s32)((prod + half) >> NAP_Q16_SHIFT);
	return -(s32)(((-prod) + half) >> NAP_Q16_SHIFT);
}

static inline s32 q16_clamp(s32 v, s32 lo, s32 hi)
{
	if (v < lo)
		return lo;
	if (v > hi)
		return hi;
	return v;
}

static inline s32 q16_min(s32 a, s32 b)
{
	return a < b ? a : b;
}

static inline s32 q16_max(s32 a, s32 b)
{
	return a > b ? a : b;
}

/*
 * Fast integer log2(x) in Q16.16 for x >= 1.
 * Uses the same cubic polynomial on [1, 2) as fast_log2f().
 */
static s32 nap_int_log2(u64 x)
{
	int exp;
	u32 m;
	s32 p;

	if (x <= 1ULL)
		return 0;

	exp = fls64(x) - 1;
	if (exp >= NAP_Q16_SHIFT)
		m = (u32)((x >> (exp - NAP_Q16_SHIFT)) - NAP_Q16_ONE);
	else
		m = (u32)((x << (NAP_Q16_SHIFT - exp)) - NAP_Q16_ONE);

	/* m * (1.4425 - m * (0.7213 - m * 0.4808)) in Q16.16 */
	p = q16_mul((s32)m, 31510);	/* 0.4808 */
	p = 47271 - p;			/* 0.7213 */
	p = q16_mul((s32)m, p);
	p = 94536 - p;			/* 1.4425 */
	p = q16_mul((s32)m, p);

	return ((s32)exp << NAP_Q16_SHIFT) + p;
}

/*
 * Logistic sigmoid(x) in Q16.16 -> [0, NAP_Q16_ONE].
 * sigmoid(x) = 1 / (1 + 2^(-1.442695 * x))
 */
static s32 nap_int_sigmoid(s32 x_q16)
{
	s32 z, xi, f, e_f;
	u64 exp2_z;

	x_q16 = q16_clamp(x_q16, -10 * NAP_Q16_ONE, 10 * NAP_Q16_ONE);
	z = -q16_mul(x_q16, 94548);	/* -1.442695 * x */

	xi = z >> NAP_Q16_SHIFT;
	f = z - (xi << NAP_Q16_SHIFT);

	/* 2^f on [0, 1): 1 + f*(0.6931472 + f*(0.2402265 + f*0.0555041)) */
	e_f = q16_mul(f, 3637);		/* 0.0555041 */
	e_f = 15743 + e_f;		/* 0.2402265 */
	e_f = q16_mul(f, e_f);
	e_f = 45426 + e_f;		/* 0.6931472 */
	e_f = NAP_Q16_ONE + q16_mul(f, e_f);

	if (xi >= 16)
		return 0;
	if (xi <= -16)
		return NAP_Q16_ONE;

	if (xi >= 0)
		exp2_z = (u64)e_f << xi;
	else
		exp2_z = (u64)e_f >> (-xi);

	return (s32)div64_u64((u64)NAP_Q16_ONE << NAP_Q16_SHIFT,
			      (u64)NAP_Q16_ONE + exp2_z);
}

static inline s32 nap_prng_q16(u32 *state, s32 scale_q16)
{
	s32 r_q15;

	*state = *state * 1664525u + 1013904223u;
	r_q15 = (s32)*state >> 16;	/* [-32768, 32767] */
	return (s32)(((s64)r_q15 * (s64)scale_q16) >> 15);
}

static void nap_int_init_weights(struct nap_cpu_data *d)
{
	u32 rng = NAP_PRNG_SEED;
	/* sqrt(6 / 16) ≈ 0.612372 -> 40132 in Q16.16; 0.01 -> 655 */
	const s32 scale_h1 = 40132;
	const s32 scale_out = 655;
	int i, j;

	for (i = 0; i < NAP_INPUT_SIZE; i++)
		for (j = 0; j < NAP_HIDDEN_SIZE; j++)
			d->int_w_h1[i][j] = nap_prng_q16(&rng, scale_h1);

	memset(d->int_b_h1, 0, sizeof(d->int_b_h1));

	for (j = 0; j < NAP_HIDDEN_SIZE; j++)
		d->int_w_out[j] = nap_prng_q16(&rng, scale_out);

	d->int_b_out = 0;

	/* Neuron 0 pass-through for feature[0] = log2(sleep_length) */
	for (i = 0; i < NAP_INPUT_SIZE; i++)
		d->int_w_h1[i][0] = 0;
	d->int_w_h1[0][0] = NAP_Q16_ONE;
	d->int_b_h1[0] = 0;
	d->int_w_out[0] = NAP_Q16_ONE;
}

static void nap_int_init_log2_tres(struct nap_cpu_data *d,
				   struct cpuidle_driver *drv)
{
	int i;

	for (i = 0; i < drv->state_count; i++) {
		u64 tres = nap_state_target_residency_ns(&drv->states[i]);

		d->int_log2_tres[i] = nap_int_log2(tres > 1ULL ? tres : 1ULL);
	}

	for (i = 1; i < drv->state_count; i++)
		d->int_thr_ord[i - 1] = d->int_log2_tres[i];
}

static void nap_int_extract_features(struct cpuidle_driver *drv,
				     struct cpuidle_device *dev,
				     struct nap_cpu_data *d,
				     u64 sleep_length_ns,
				     s64 latency_req,
				     bool update_history)
{
	u64 sleep_ns, last_ns, busy_ns, abs_err_us;
	s64 err_us;
	s32 r0, r1, r2, r3;
	int i, n, prev;
	s64 sum;
	s32 lmin, lmax;
	u64 deepest_lat;

	sleep_ns = max_t(u64, sleep_length_ns, 1ULL);
	last_ns = max_t(u64, (u64)dev->last_residency * NSEC_PER_USEC, 1ULL);
	busy_ns = max_t(u64, local_clock() - d->prev_idle_exit, 1ULL);

	err_us = d->last_prediction_error / 1000;
	abs_err_us = (u64)(err_us >= 0 ? err_us : -err_us);

	r0 = nap_int_log2(sleep_ns);
	r1 = nap_int_log2(last_ns);
	r2 = nap_int_log2(busy_ns);
	r3 = nap_int_log2(abs_err_us + 1ULL);

	d->int_features[0] = r0;
	d->int_features[1] = r1;
	d->int_features[6] = r2;
	d->int_features[5] = (err_us < 0) ? -r3 : r3;

	if (update_history) {
		prev = (d->hist_idx - 1 + NAP_HISTORY_SIZE) % NAP_HISTORY_SIZE;
		d->int_log_history[prev] = r1;
	}

	n = d->hist_count;
	if (n == 0) {
		d->int_features[2] = 0;
		d->int_features[3] = 0;
		d->int_features[4] = 0;
	} else {
		sum = d->int_log_history[0];
		lmin = d->int_log_history[0];
		lmax = d->int_log_history[0];

		for (i = 1; i < n; i++) {
			s32 v = d->int_log_history[i];

			sum += v;
			lmin = q16_min(lmin, v);
			lmax = q16_max(lmax, v);
		}
		d->int_features[2] = (s32)div64_s64(sum, n);
		d->int_features[3] = lmin;
		d->int_features[4] = lmax;
	}

	deepest_lat = nap_state_exit_latency_ns(&drv->states[drv->state_count - 1]);
	if (latency_req < PM_QOS_LATENCY_ANY_NS && deepest_lat > 0) {
		u64 lreq = (u64)max_t(s64, latency_req, 1LL);

		d->int_features[7] = nap_int_log2(lreq) - nap_int_log2(deepest_lat);
	} else {
		d->int_features[7] = 0;
	}

	d->last_predicted_ns = (s64)sleep_length_ns;
}

static void nap_int_forward(struct nap_cpu_data *d)
{
	s64 acc[NAP_HIDDEN_SIZE];
	s64 sum;
	int i, j;

	for (j = 0; j < NAP_HIDDEN_SIZE; j++)
		acc[j] = (s64)d->int_b_h1[j] << NAP_Q16_SHIFT;

	for (i = 0; i < NAP_INPUT_SIZE; i++) {
		s64 x = d->int_features[i];

		for (j = 0; j < NAP_HIDDEN_SIZE; j++)
			acc[j] += (s64)d->int_w_h1[i][j] * x;
	}

	for (j = 0; j < NAP_HIDDEN_SIZE; j++) {
		s32 h = (s32)(acc[j] >> NAP_Q16_SHIFT);

		d->int_hidden_out[j] = h > 0 ? h : 0;
	}

	sum = (s64)d->int_b_out << NAP_Q16_SHIFT;
	for (j = 0; j < NAP_HIDDEN_SIZE; j++)
		sum += (s64)d->int_w_out[j] * (s64)d->int_hidden_out[j];

	d->int_nn_output = (s32)(sum >> NAP_Q16_SHIFT);
}

static void nap_int_learn(struct nap_cpu_data *d,
			  s32 d_out_q16,
			  s32 lr_q16,
			  s32 clamp_q16)
{
	s32 d_hid[NAP_HIDDEN_SIZE];
	s32 lo = -clamp_q16;
	s32 hi = clamp_q16;
	int i, j;

	for (j = 0; j < NAP_HIDDEN_SIZE; j++) {
		if (d->int_hidden_out[j] > 0)
			d_hid[j] = q16_mul_round(d->int_w_out[j], d_out_q16);
		else
			d_hid[j] = 0;
	}

	for (j = 0; j < NAP_HIDDEN_SIZE; j++) {
		s32 g = q16_clamp(q16_mul_round(d->int_hidden_out[j], d_out_q16), lo, hi);

		d->int_w_out[j] -= q16_mul_round(lr_q16, g);
	}

	d->int_b_out -= q16_mul_round(lr_q16, q16_clamp(d_out_q16, lo, hi));

	for (i = 0; i < NAP_INPUT_SIZE; i++) {
		s32 vf = d->int_features[i];

		for (j = 0; j < NAP_HIDDEN_SIZE; j++) {
			s32 g = q16_clamp(q16_mul_round(vf, d_hid[j]), lo, hi);

			d->int_w_h1[i][j] -= q16_mul_round(lr_q16, g);
		}
	}

	for (j = 0; j < NAP_HIDDEN_SIZE; j++) {
		s32 g = q16_clamp(d_hid[j], lo, hi);

		d->int_b_h1[j] -= q16_mul_round(lr_q16, g);
	}
}

int nap_int_select(struct cpuidle_driver *drv,
		   struct cpuidle_device *dev,
		   struct nap_cpu_data *d,
		   u64 sleep_length_ns,
		   s64 latency_req)
{
	u8 gov_mode = READ_ONCE(d->gov_mode);
	bool update_history = false;

	if (unlikely(!d->int_initialized || READ_ONCE(d->reset_pending))) {
		nap_int_init_weights(d);
		nap_int_init_log2_tres(d, drv);
		nap_int_init_cost_tables(d, drv, dev);
		memset(d->int_bin_count, 0, sizeof(d->int_bin_count));
		memset(d->int_log_history, 0, sizeof(d->int_log_history));
		d->cached_lr_q16 = nap_millths_to_q16(READ_ONCE(d->learning_rate_millths));
		d->cached_clamp_q16 = nap_millths_to_q16(READ_ONCE(d->max_grad_norm_millths));
		d->cached_conf_q16 = nap_millths_to_q16(READ_ONCE(d->conf_millths));
		d->have_sample = false;
		d->stats.learn_count = 0;
		d->needs_learn = false;
		d->int_nn_valid = false;
		WRITE_ONCE(d->reset_pending, false);
		d->int_initialized = true;
	}

	/*
	 * Fast path for cost mode (default v0.7+):
	 * Update only the empirical surprise histogram & overshoot penalty EMA,
	 * skipping the unused NN feature extraction, MLP forward pass, backprop,
	 * and floor histogram completely.
	 */
	if (gov_mode == NAP_MODE_COST) {
		if (d->have_sample) {
			nap_int_update_surprise(d, d->learn_actual_ns,
						d->last_sleep_length_ns,
						d->last_selected_idx, drv);
			d->needs_learn = false;
			d->have_sample = false;
		}
		d->int_nn_valid = false;
		d->last_sleep_length_ns = sleep_length_ns;
		d->stats.cost_selects++;
		return nap_int_select_cost(drv, dev, d, sleep_length_ns,
					   latency_req);
	}

	/* Survival mode (v0.5 ordinal survival head + calibrated NN prior) */
	if (d->have_sample) {
		int k, label_bin = 0;

		nap_int_update_surprise(d, d->learn_actual_ns,
					d->last_sleep_length_ns,
					d->last_selected_idx, drv);

		if (d->needs_learn && d->int_nn_valid) {
			s32 base_lr = READ_ONCE(d->cached_lr_q16);
			s32 clamp_val = READ_ONCE(d->cached_clamp_q16);
			s32 s = d->int_nn_output;
			s32 g = 0;

			for (k = 1; k < drv->state_count; k++) {
				s32 th = d->int_thr_ord[k - 1];
				s32 q = nap_int_sigmoid(s - th);
				s32 y = (d->learn_actual_ns >=
					 nap_state_target_residency_ns(&drv->states[k]))
					? NAP_Q16_ONE : 0;
				s32 err = q - y;
				s32 lo = d->int_log2_tres[k] - (6 << NAP_Q16_SHIFT);
				s32 hi = d->int_log2_tres[k] + (6 << NAP_Q16_SHIFT);
				s32 step = q16_clamp(q16_mul_round(base_lr, err),
						     -clamp_val, clamp_val);

				g += err;
				d->int_thr_ord[k - 1] = q16_clamp(th + step, lo, hi);
			}

			d->stats.learn_count++;
			nap_int_learn(d, g, base_lr, clamp_val);
		}
		d->needs_learn = false;

		BUILD_BUG_ON(NAP_FLOOR_WIN != 128);
		for (k = 1; k < drv->state_count; k++) {
			if (d->learn_actual_ns >=
			    nap_state_target_residency_ns(&drv->states[k]))
				label_bin = k;
		}
		for (k = 0; k < drv->state_count; k++) {
			d->int_bin_count[k] =
				(s32)(((u64)(u32)d->int_bin_count[k] *
				       (NAP_FLOOR_WIN - 1u)) >> 7);
		}
		d->int_bin_count[label_bin] += NAP_Q16_ONE;

		update_history = true;
		d->have_sample = false;
	}

	nap_int_extract_features(drv, dev, d, sleep_length_ns, latency_req,
				 update_history);
	nap_int_forward(d);
	d->int_nn_valid = true;
	d->last_sleep_length_ns = sleep_length_ns;

	d->stats.survival_selects++;
	{
		s32 conf = READ_ONCE(d->cached_conf_q16);
		s32 s = d->int_nn_output;
		s32 sleep_log2 = d->int_features[0];
		s64 suffix[CPUIDLE_STATE_MAX];
		s64 total = 0;
		s32 qmin = NAP_Q16_ONE;
		int k, m = 0, idx = 0;

		for (k = 0; k < drv->state_count; k++)
			total += d->int_bin_count[k];

		suffix[drv->state_count - 1] = d->int_bin_count[drv->state_count - 1];
		for (k = drv->state_count - 2; k >= 0; k--)
			suffix[k] = suffix[k + 1] + d->int_bin_count[k];

		for (k = 1; k < drv->state_count; k++) {
			s32 q_nn = nap_int_sigmoid(s - d->int_thr_ord[k - 1]);
			s64 num = ((s64)NAP_PRIOR_K * (s64)q_nn) + suffix[k];
			s64 den = ((s64)NAP_PRIOR_K << NAP_Q16_SHIFT) + total;
			s32 q = (den > 0) ? (s32)div64_s64(num << NAP_Q16_SHIFT, den) : 0;

			if (d->int_log2_tres[k] > sleep_log2)
				q = 0;
			if (q < qmin)
				qmin = q;
			q = qmin;

			if (q >= conf)
				m = k;
			else
				break;
		}

		for (k = m; k >= 1; k--) {
			if (dev->states_usage[k].disable)
				continue;
			if (nap_state_exit_latency_ns(&drv->states[k]) > latency_req)
				continue;
			idx = k;
			break;
		}
		return idx;
	}
}
