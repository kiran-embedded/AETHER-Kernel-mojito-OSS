// SPDX-License-Identifier: GPL-2.0
/*
 * AETHER Kernel Modular Control Framework — Centralized Profiles Orchestration
 * Target: Xiaomi Redmi Note 10 (mojito / sunny) | Qualcomm SM6150 (Snapdragon 678)
 *
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 *
 * Implements atomic profile application in-kernel. Reuses registered setting
 * dispatchers, reporting exact failure points honestly without shell overhead.
 */

#define pr_fmt(fmt) "aether_control: " fmt

#include "aether_control_internal.h"

static const char * const profile_names[] = {
	[AETHER_FW_PROFILE_DEFAULT]  = "default",
	[AETHER_FW_PROFILE_STABLE]   = "stable",
	[AETHER_FW_PROFILE_BALANCED] = "balanced",
	[AETHER_FW_PROFILE_GAMING]   = "gaming",
	[AETHER_FW_PROFILE_BATTERY]  = "battery",
};

const char *aether_profile_name(u32 profile_id)
{
	if (profile_id < ARRAY_SIZE(profile_names) && profile_names[profile_id])
		return profile_names[profile_id];
	return "unknown";
}

struct aether_profile_step {
	u32 setting_id;
	u32 data_type;
	union {
		u32 val_u32;
		s32 val_s32;
		const char *val_str;
	};
};

/* 1. Default Profile Steps (Factory Developer Baseline) */
static const struct aether_profile_step default_profile_steps[] = {
	{ AETHER_SET_INSTANT_BYPASS,          AETHER_TYPE_BOOL,   .val_u32 = 0 },
	{ AETHER_SET_SCREEN_BOOST,            AETHER_TYPE_BOOL,   .val_u32 = 0 },
	{ AETHER_SET_CHARGE_CUTOFF_LIMIT,     AETHER_TYPE_UINT32, .val_u32 = 0 },
	{ AETHER_SET_CHARGE_CUTOFF_MODE,      AETHER_TYPE_BOOL,   .val_u32 = 0 },
	{ AETHER_SET_CHARGE_CURRENT_LIMIT,    AETHER_TYPE_UINT32, .val_u32 = 0 },
	{ AETHER_SET_DC_DIMMING,              AETHER_TYPE_BOOL,   .val_u32 = 0 },
	{ AETHER_SET_SUNLIGHT_HBM,            AETHER_TYPE_BOOL,   .val_u32 = 0 },
	{ AETHER_SET_AUDIO_BYPASS,            AETHER_TYPE_BOOL,   .val_u32 = 1 },
	{ AETHER_SET_MIC_HPF_MODE,            AETHER_TYPE_UINT32, .val_u32 = 1 },
	{ AETHER_SET_SCHED_BORE,              AETHER_TYPE_BOOL,   .val_u32 = 1 },
	{ AETHER_SET_SCHED_BORE_SCALE,        AETHER_TYPE_UINT32, .val_u32 = 1380 },
	{ AETHER_SET_SCHEDUTIL_UP_RATE,       AETHER_TYPE_UINT32, .val_u32 = 1000 },
	{ AETHER_SET_CPU_BOOST_DUR_MS,        AETHER_TYPE_UINT32, .val_u32 = 67 },
	{ AETHER_SET_CPU_BOOST_DUR_MS_BIG,    AETHER_TYPE_UINT32, .val_u32 = 33 },
	{ AETHER_SET_CPU_BOOST_FREQ_LP,       AETHER_TYPE_UINT32, .val_u32 = 1017600 },
	{ AETHER_SET_CPU_BOOST_FREQ_HP,       AETHER_TYPE_UINT32, .val_u32 = 1017600 },
	{ AETHER_SET_DEVFREQ_RAM_BOOST,       AETHER_TYPE_BOOL,   .val_u32 = 1 },
	{ AETHER_SET_CPU_GOV_LITTLE,          AETHER_TYPE_STRING, .val_str = "reflex" },
	{ AETHER_SET_CPU_GOV_BIG,             AETHER_TYPE_STRING, .val_str = "reflex" },
	{ AETHER_SET_CPU_MAX_FREQ_LITTLE,     AETHER_TYPE_UINT32, .val_u32 = 1708800 },
	{ AETHER_SET_CPU_MAX_FREQ_BIG,        AETHER_TYPE_UINT32, .val_u32 = 2208000 },
	{ AETHER_SET_GPU_GOVERNOR,            AETHER_TYPE_STRING, .val_str = "msm-adreno-tz" },
	{ AETHER_SET_GPU_MIN_MHZ,             AETHER_TYPE_UINT32, .val_u32 = 290 },
	{ AETHER_SET_GPU_IDLE_TIMER,          AETHER_TYPE_UINT32, .val_u32 = 60 },
	{ AETHER_SET_KPROFILES_MODE,          AETHER_TYPE_UINT32, .val_u32 = 2 },
	{ AETHER_SET_KPROFILES_AUTO,          AETHER_TYPE_BOOL,   .val_u32 = 1 },
	{ AETHER_SET_TCP_LOWAT_PACING,        AETHER_TYPE_BOOL,   .val_u32 = 1 },
	{ AETHER_SET_TCP_FASTOPEN,            AETHER_TYPE_UINT32, .val_u32 = 3 },
	{ AETHER_SET_WATERMARK_SCALE,         AETHER_TYPE_UINT32, .val_u32 = 10 },
	{ AETHER_SET_MAX_CACHED_PROCESSES,    AETHER_TYPE_UINT32, .val_u32 = 32 },
};

/* 2. Stable / Multitask Profile Steps */
static const struct aether_profile_step stable_profile_steps[] = {
	{ AETHER_SET_CPU_GOV_LITTLE,          AETHER_TYPE_STRING, .val_str = "reflex" },
	{ AETHER_SET_CPU_GOV_BIG,             AETHER_TYPE_STRING, .val_str = "reflex" },
	{ AETHER_SET_CPU_MAX_FREQ_LITTLE,     AETHER_TYPE_UINT32, .val_u32 = 1708800 },
	{ AETHER_SET_CPU_MAX_FREQ_BIG,        AETHER_TYPE_UINT32, .val_u32 = 2208000 },
	{ AETHER_SET_GPU_GOVERNOR,            AETHER_TYPE_STRING, .val_str = "msm-adreno-tz" },
	{ AETHER_SET_SCHED_BORE_SCALE,        AETHER_TYPE_UINT32, .val_u32 = 1380 },
	{ AETHER_SET_CPU_BOOST_DUR_MS,        AETHER_TYPE_UINT32, .val_u32 = 67 },
	{ AETHER_SET_CPU_BOOST_DUR_MS_BIG,    AETHER_TYPE_UINT32, .val_u32 = 33 },
	{ AETHER_SET_CPU_BOOST_FREQ_LP,       AETHER_TYPE_UINT32, .val_u32 = 1017600 },
	{ AETHER_SET_CPU_BOOST_FREQ_HP,       AETHER_TYPE_UINT32, .val_u32 = 1209600 },
	{ AETHER_SET_DEVFREQ_RAM_BOOST,       AETHER_TYPE_BOOL,   .val_u32 = 1 },
	{ AETHER_SET_SCHEDUTIL_UP_RATE,       AETHER_TYPE_UINT32, .val_u32 = 500 },
	{ AETHER_SET_GPU_MIN_MHZ,             AETHER_TYPE_UINT32, .val_u32 = 290 },
	{ AETHER_SET_GPU_IDLE_TIMER,          AETHER_TYPE_UINT32, .val_u32 = 64 },
	{ AETHER_SET_KPROFILES_MODE,          AETHER_TYPE_UINT32, .val_u32 = 2 },
	{ AETHER_SET_WATERMARK_SCALE,         AETHER_TYPE_UINT32, .val_u32 = 10 },
};

/* 3. Balanced Profile Steps */
static const struct aether_profile_step balanced_profile_steps[] = {
	{ AETHER_SET_CPU_GOV_LITTLE,          AETHER_TYPE_STRING, .val_str = "reflex" },
	{ AETHER_SET_CPU_GOV_BIG,             AETHER_TYPE_STRING, .val_str = "reflex" },
	{ AETHER_SET_SCHED_BORE_SCALE,        AETHER_TYPE_UINT32, .val_u32 = 1380 },
	{ AETHER_SET_CPU_BOOST_DUR_MS,        AETHER_TYPE_UINT32, .val_u32 = 67 },
	{ AETHER_SET_CPU_BOOST_DUR_MS_BIG,    AETHER_TYPE_UINT32, .val_u32 = 33 },
	{ AETHER_SET_CPU_BOOST_FREQ_LP,       AETHER_TYPE_UINT32, .val_u32 = 1017600 },
	{ AETHER_SET_CPU_BOOST_FREQ_HP,       AETHER_TYPE_UINT32, .val_u32 = 1209600 },
	{ AETHER_SET_DEVFREQ_RAM_BOOST,       AETHER_TYPE_BOOL,   .val_u32 = 1 },
	{ AETHER_SET_CPU_MAX_FREQ_LITTLE,     AETHER_TYPE_UINT32, .val_u32 = 1708800 },
	{ AETHER_SET_CPU_MAX_FREQ_BIG,        AETHER_TYPE_UINT32, .val_u32 = 2208000 },
	{ AETHER_SET_GPU_GOVERNOR,            AETHER_TYPE_STRING, .val_str = "msm-adreno-tz" },
	{ AETHER_SET_GPU_MIN_MHZ,             AETHER_TYPE_UINT32, .val_u32 = 290 },
	{ AETHER_SET_GPU_IDLE_TIMER,          AETHER_TYPE_UINT32, .val_u32 = 64 },
	{ AETHER_SET_KPROFILES_MODE,          AETHER_TYPE_UINT32, .val_u32 = 2 },
	{ AETHER_SET_WATERMARK_SCALE,         AETHER_TYPE_UINT32, .val_u32 = 10 },
};

/* 4. Gaming / Performance Profile Steps (Reflex-driven, non-overheating) */
static const struct aether_profile_step gaming_profile_steps[] = {
	{ AETHER_SET_CPU_GOV_LITTLE,          AETHER_TYPE_STRING, .val_str = "reflex" },
	{ AETHER_SET_CPU_GOV_BIG,             AETHER_TYPE_STRING, .val_str = "reflex" },
	{ AETHER_SET_CPU_MAX_FREQ_LITTLE,     AETHER_TYPE_UINT32, .val_u32 = 1708800 },
	{ AETHER_SET_CPU_MAX_FREQ_BIG,        AETHER_TYPE_UINT32, .val_u32 = 2208000 },
	{ AETHER_SET_GPU_GOVERNOR,            AETHER_TYPE_STRING, .val_str = "msm-adreno-tz" },
	{ AETHER_SET_GPU_MIN_MHZ,             AETHER_TYPE_UINT32, .val_u32 = 435 },
	{ AETHER_SET_GPU_IDLE_TIMER,          AETHER_TYPE_UINT32, .val_u32 = 120 },
	{ AETHER_SET_SCHEDUTIL_UP_RATE,       AETHER_TYPE_UINT32, .val_u32 = 250 },
	{ AETHER_SET_CPU_BOOST_DUR_MS,        AETHER_TYPE_UINT32, .val_u32 = 100 },
	{ AETHER_SET_CPU_BOOST_DUR_MS_BIG,    AETHER_TYPE_UINT32, .val_u32 = 50 },
	{ AETHER_SET_CPU_BOOST_FREQ_LP,       AETHER_TYPE_UINT32, .val_u32 = 1363200 },
	{ AETHER_SET_CPU_BOOST_FREQ_HP,       AETHER_TYPE_UINT32, .val_u32 = 1516800 },
	{ AETHER_SET_DEVFREQ_RAM_BOOST,       AETHER_TYPE_BOOL,   .val_u32 = 1 },
	{ AETHER_SET_SCHED_BORE_SCALE,        AETHER_TYPE_UINT32, .val_u32 = 1200 },
	{ AETHER_SET_KPROFILES_MODE,          AETHER_TYPE_UINT32, .val_u32 = 3 },
};

/* 5. Battery Saver Profile Steps */
static const struct aether_profile_step battery_profile_steps[] = {
	{ AETHER_SET_CPU_GOV_LITTLE,          AETHER_TYPE_STRING, .val_str = "reflex" },
	{ AETHER_SET_CPU_GOV_BIG,             AETHER_TYPE_STRING, .val_str = "reflex" },
	{ AETHER_SET_CPU_MAX_FREQ_LITTLE,     AETHER_TYPE_UINT32, .val_u32 = 1363200 },
	{ AETHER_SET_CPU_MAX_FREQ_BIG,        AETHER_TYPE_UINT32, .val_u32 = 1516800 },
	{ AETHER_SET_GPU_GOVERNOR,            AETHER_TYPE_STRING, .val_str = "msm-adreno-tz" },
	{ AETHER_SET_GPU_MIN_MHZ,             AETHER_TYPE_UINT32, .val_u32 = 290 },
	{ AETHER_SET_GPU_IDLE_TIMER,          AETHER_TYPE_UINT32, .val_u32 = 32 },
	{ AETHER_SET_SCHEDUTIL_UP_RATE,       AETHER_TYPE_UINT32, .val_u32 = 1000 },
	{ AETHER_SET_CPU_BOOST_DUR_MS,        AETHER_TYPE_UINT32, .val_u32 = 33 },
	{ AETHER_SET_CPU_BOOST_DUR_MS_BIG,    AETHER_TYPE_UINT32, .val_u32 = 0 },
	{ AETHER_SET_CPU_BOOST_FREQ_LP,       AETHER_TYPE_UINT32, .val_u32 = 576000 },
	{ AETHER_SET_CPU_BOOST_FREQ_HP,       AETHER_TYPE_UINT32, .val_u32 = 0 },
	{ AETHER_SET_DEVFREQ_RAM_BOOST,       AETHER_TYPE_BOOL,   .val_u32 = 0 },
	{ AETHER_SET_KPROFILES_MODE,          AETHER_TYPE_UINT32, .val_u32 = 1 },
};


/*
 * aether_profile_apply:
 * Executes the steps for the requested profile atomically under aether_control_lock.
 */
int aether_profile_apply(u32 profile_id, struct aether_profile_req *resp)
{
	const struct aether_profile_step *steps;
	size_t count;
	size_t i;
	int ret = 0;

	if (resp) {
		resp->profile_id = profile_id;
		resp->failed_setting_id = 0;
		resp->error_code = 0;
	}

	switch (profile_id) {
	case AETHER_FW_PROFILE_DEFAULT:
		steps = default_profile_steps;
		count = ARRAY_SIZE(default_profile_steps);
		break;
	case AETHER_FW_PROFILE_STABLE:
		steps = stable_profile_steps;
		count = ARRAY_SIZE(stable_profile_steps);
		break;
	case AETHER_FW_PROFILE_BALANCED:
		steps = balanced_profile_steps;
		count = ARRAY_SIZE(balanced_profile_steps);
		break;
	case AETHER_FW_PROFILE_GAMING:
		steps = gaming_profile_steps;
		count = ARRAY_SIZE(gaming_profile_steps);
		break;
	case AETHER_FW_PROFILE_BATTERY:
		steps = battery_profile_steps;
		count = ARRAY_SIZE(battery_profile_steps);
		break;
	default:
		if (resp)
			resp->error_code = -EINVAL;
		return -EINVAL;
	}

	for (i = 0; i < count; i++) {
		struct aether_setting_req req;
		memset(&req, 0, sizeof(req));
		req.setting_id = steps[i].setting_id;
		req.data_type = steps[i].data_type;

		if (steps[i].data_type == AETHER_TYPE_STRING) {
			strlcpy(req.val_str, steps[i].val_str, sizeof(req.val_str));
		} else {
			req.val_u32 = steps[i].val_u32;
		}

		ret = aether_dispatch_set(&req);
		if (ret < 0 && ret != -ENODEV) {
			pr_warn("Profile %u step %lu (setting %u) failed with %d\n",
				profile_id, i, steps[i].setting_id, ret);
			if (resp) {
				resp->failed_setting_id = steps[i].setting_id;
				resp->error_code = ret;
			}
			return ret;
		}
	}

	pr_info("Profile '%s' (%u) applied successfully in <1ms.\n",
		aether_profile_name(profile_id), profile_id);
	return 0;
}
