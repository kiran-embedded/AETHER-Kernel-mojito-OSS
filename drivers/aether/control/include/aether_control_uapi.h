/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * AETHER Kernel Modular Control Framework — Userspace API (UAPI)
 * Target: Xiaomi Redmi Note 10 (mojito / sunny) | Qualcomm SM6150 (Snapdragon 678)
 *
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 *
 * This header defines the stable, versioned userspace-to-kernel control interface.
 * All types are fixed-width to guarantee binary compatibility across 32-bit and 64-bit ABI.
 */

#ifndef _UAPI_LINUX_AETHER_CONTROL_H
#define _UAPI_LINUX_AETHER_CONTROL_H

#include <linux/types.h>
#include <linux/ioctl.h>

#define AETHER_MAGIC                'A'
#define AETHER_CONTROL_ABI_VERSION  2

/* Maximum length for string-typed setting values and name identifiers */
#define AETHER_SETTING_STR_LEN      32
#define AETHER_STATUS_STR_LEN       64

/*
 * Registered Setting Identifiers
 * Stable enum values representing every controllable kernel parameter.
 */
enum aether_setting_id {
	AETHER_SET_NONE                     = 0,

	/* ── Virtual Memory & Reclaim ── */
	AETHER_SET_SWAPPINESS               = 1,   /* 0 - 200 */
	AETHER_SET_DIRECT_VM_SWAPPINESS     = 2,   /* 0 - 200 */
	AETHER_SET_VFS_CACHE_PRESSURE       = 3,   /* 0 - 200 */
	AETHER_SET_WATERMARK_SCALE          = 4,   /* 1 - 100 */
	AETHER_SET_MGLRU_MIN_TTL_MS         = 5,   /* 0 - 5000 ms */
	AETHER_SET_DIRTY_RATIO              = 6,   /* 1 - 50 % */
	AETHER_SET_DIRTY_BG_RATIO           = 7,   /* 1 - 30 % */
	AETHER_SET_PAGE_CLUSTER             = 8,   /* 0 - 3 (default: 0) */
	AETHER_SET_COMPACTION_PROACTIVENESS = 9,   /* 0 - 100 */

	/* ── ZRAM Swap Engine ── */
	AETHER_SET_ZRAM_SIZE_MB             = 10,  /* 1024 - 6144 MB */
	AETHER_SET_ZRAM_COMP_ALGO           = 11,  /* string: "lz4", "zstd" */

	/* ── CPU Clocks, Governors & Scheduler ── */
	AETHER_SET_CPU_GOV_LITTLE           = 12,  /* string: "schedutil", "performance", "powersave" */
	AETHER_SET_CPU_MAX_FREQ_LITTLE      = 13,  /* 300000 - 1804800 KHz */
	AETHER_SET_CPU_GOV_BIG              = 14,  /* string: "schedutil", "performance", "powersave" */
	AETHER_SET_CPU_MAX_FREQ_BIG         = 15,  /* 768000 - 2208000 KHz */
	AETHER_SET_SCHEDUTIL_UP_RATE        = 16,  /* 0 - 2000 us */
	AETHER_SET_CPU_BOOST_DUR_MS         = 17,  /* 0 - 200 ms */
	AETHER_SET_SCHED_BORE               = 18,  /* bool: 0, 1 */
	AETHER_SET_SCHED_BORE_SCALE         = 19,  /* 1000 - 2000 */
	AETHER_SET_SCHEDTUNE_PREFER_IDLE    = 20,  /* bool: 0, 1 */
	AETHER_SET_SCHED_IDLE_SEARCH        = 21,  /* bool: 0, 1 */

	/* ── GPU / Devfreq (Adreno 612) ── */
	AETHER_SET_GPU_GOVERNOR             = 22,  /* string: "msm-adreno-tz", "performance", "powersave" */
	AETHER_SET_GPU_MIN_MHZ              = 23,  /* 290, 435, 550, 700, 745, 845 MHz */
	AETHER_SET_GPU_IDLE_TIMER           = 24,  /* 16 - 200 ms */

	/* ── Battery & Hardware Bypass Charging ── */
	AETHER_SET_INSTANT_BYPASS           = 25,  /* bool: 0, 1 */
	AETHER_SET_CHARGE_CUTOFF_LIMIT      = 26,  /* 0, 50 - 100 % */
	AETHER_SET_CHARGE_CUTOFF_MODE       = 27,  /* bool: 0 (standby), 1 (bypass hold) */
	AETHER_SET_CHARGE_CURRENT_LIMIT     = 28,  /* 0, 500000 - 6000000 uA */
	AETHER_SET_SCREEN_BOOST             = 29,  /* bool: 0, 1 */

	/* ── Display Hardware ── */
	AETHER_SET_DC_DIMMING               = 30,  /* bool: 0, 1 */
	AETHER_SET_SUNLIGHT_HBM             = 31,  /* bool: 0, 1 */
	AETHER_SET_AOD_DIM_MODE             = 50,  /* bool: 0, 1 */
	AETHER_SET_AOD_MAX_LEVEL            = 51,  /* 20 - 1024 */
	AETHER_SET_MAX_CACHED_PROCESSES     = 52,  /* 8 - 128 (default: 32) */
	AETHER_SET_CPU_BOOST_DUR_MS_BIG     = 53,  /* 0 - 200 ms (big cluster 6-7) */

	/* ── Pro Audio Engine ── */
	AETHER_SET_AUDIO_BYPASS             = 32,  /* bool: 0 (custom), 1 (stock) */
	AETHER_SET_MIC_HPF_MODE             = 33,  /* 0=flat, 1=75Hz, 2=150Hz */
	AETHER_SET_MIC_UNMUTE_DELAY         = 34,  /* 5 - 200 ms */
	AETHER_SET_MIC_ADC_GAIN             = 35,  /* 8 - 15 */
	AETHER_SET_MIC_GAIN_BOTTOM          = 36,  /* -12 - +12 dB */
	AETHER_SET_MIC_GAIN_TOP             = 37,  /* -12 - +12 dB */
	AETHER_SET_EARPIECE_BOOST           = 38,  /* 0 - 6 dB */
	AETHER_SET_HIFI_MODE                = 39,  /* bool: 0, 1 */

	/* ── KProfiles & Networking ── */
	AETHER_SET_KPROFILES_MODE           = 40,  /* 0=Auto, 1=Battery, 2=Performance */
	AETHER_SET_KPROFILES_AUTO           = 41,  /* bool: 0, 1 */
	AETHER_SET_TCP_LOWAT_PACING         = 42,  /* bool: 0, 1 */
	AETHER_SET_TCP_FASTOPEN             = 43,  /* 1, 3 */
	AETHER_SET_UFS_READ_AHEAD_KB        = 44,  /* 128, 256, 512, 1024 KB */
	AETHER_SET_CPU_BOOST_FREQ_LP        = 45,  /* 0 - 1804800 KHz */
	AETHER_SET_CPU_BOOST_FREQ_HP        = 46,  /* 0 - 2208000 KHz */
	AETHER_SET_DEVFREQ_RAM_BOOST        = 47,  /* bool: 0, 1 */
	AETHER_SET_CPU_UNDERVOLT_MV         = 48,  /* 0 - 40 mV */
	AETHER_SET_IOSCHED                  = 49,  /* string: "kyber", "none", "mq-deadline", "bfq", "deadline" */

	AETHER_SET_MAX_INDEX
};


/* Data types for registered settings */
enum aether_data_type {
	AETHER_TYPE_INT32   = 0,
	AETHER_TYPE_UINT32  = 1,
	AETHER_TYPE_STRING  = 2,
	AETHER_TYPE_BOOL    = 3,
};

/* Unified Profile Modes */
enum aether_fw_profile_id {
	AETHER_FW_PROFILE_DEFAULT   = 0,  /* Factory stock developer baseline */
	AETHER_FW_PROFILE_STABLE    = 1,  /* Multitask (Recommended daily) */
	AETHER_FW_PROFILE_BALANCED  = 2,  /* Balanced daily driver */
	AETHER_FW_PROFILE_GAMING    = 3,  /* Performance gaming mode */
	AETHER_FW_PROFILE_BATTERY   = 4,  /* Maximum battery conservation */
	AETHER_FW_PROFILE_COUNT     = 5,
};

/* Schema metadata descriptor */
struct aether_schema_info {
	__u32 abi_version;
	__u32 total_settings;
	__u32 total_profiles;
	__u32 capability_flags;
};

/* Individual setting read/write request */
struct aether_setting_req {
	__u32 setting_id;                      /* enum aether_setting_id */
	__u32 data_type;                       /* enum aether_data_type */
	union {
		__s32 val_s32;
		__u32 val_u32;
		char  val_str[AETHER_SETTING_STR_LEN];
	};
	__s32 error_code;                      /* 0 on success, negative errno on failure */
};

/* Atomic Profile switch request */
struct aether_profile_req {
	__u32 profile_id;                      /* enum aether_fw_profile_id */
	__u32 failed_setting_id;               /* Setting ID that triggered error (if any) */
	__s32 error_code;                      /* 0 on success, negative errno on failure */
};

/*
 * Hardware Telemetry Snapshot
 * Captures core device metrics directly from kernel state.
 */
struct aether_hardware_snapshot {
	__u64 timestamp_ns;
	__u32 cpu_little_cur_freq_khz;
	__u32 cpu_big_cur_freq_khz;
	__u32 gpu_cur_freq_hz;
	__u16 gpu_busy_pct;
	__u16 batt_temp_tenth_c;
	__u16 batt_capacity_pct;
	__s32 batt_current_ma;
	__u16 measured_fps_x10;
	__u8  kp_mode;
	__u8  dc_dimming_active;
	__u8  hbm_active;
	__u8  bypass_active;
	__u8  screen_boost_active;
	__u8  cutoff_limit;
	__u8  sched_bore_active;
	__u8  mglru_enabled;
	__u32 mglru_min_ttl_ms;
	__u32 mem_available_kb;
	__u32 mem_cached_kb;
	__u64 zram_disksize_bytes;
	__u64 zram_orig_size_bytes;
	__u64 zram_compr_size_bytes;
	__u32 cpu_undervolt_mv;
	char  cutoff_status[AETHER_STATUS_STR_LEN];
	char  gpu_governor[16];
	char  zram_algo[16];
};

/* New Control IOCTL Commands (Command numbers start at 10 to preserve 1..4) */
#define AETHER_IOC_GET_SCHEMA      _IOR(AETHER_MAGIC, 10, struct aether_schema_info)
#define AETHER_IOC_GET_SETTING     _IOWR(AETHER_MAGIC, 11, struct aether_setting_req)
#define AETHER_IOC_SET_SETTING     _IOWR(AETHER_MAGIC, 12, struct aether_setting_req)
#define AETHER_IOC_APPLY_PROFILE   _IOWR(AETHER_MAGIC, 13, struct aether_profile_req)
#define AETHER_IOC_SNAPSHOT_STATE  _IOR(AETHER_MAGIC, 14, struct aether_hardware_snapshot)

#endif /* _UAPI_LINUX_AETHER_CONTROL_H */
