/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 * AETHER Kernel Sandwiched Control Subsystem
 * Internal Header: Battery Bypass & Cross-Subsystem Telemetry Interface
 */

#ifndef _AETHER_BATTERY_INTERNAL_H
#define _AETHER_BATTERY_INTERNAL_H

#include <linux/types.h>

struct aether_batt_body_telemetry {
	int skin_temp_tenth_c;     /* Max body/skin temp (charger-skin/quiet/xo/sdm) */
	int avg_body_tenth_c;      /* Average across valid chassis thermistors */
	int charger_skin_tenth_c;  /* charger-skin-therm */
	int quiet_therm_tenth_c;   /* quiet-therm */
	int xo_therm_tenth_c;      /* xo-therm */
	int sdm_therm_tenth_c;     /* sdm-therm */
	int active_sensor_count;   /* Number of valid body thermal zones */
};

/* Body / Skin / Chassis sensor module (aether_batt_sensor_body.c) */
void aether_batt_sensor_body_init(void);
void aether_batt_sensor_body_read(struct aether_batt_body_telemetry *out);

/* Cross-subsystem read-only accessors (aether_battery.c) */
int aether_battery_get_safe_temp_mc(void);
bool aether_battery_is_fast_charging(void);

#endif /* _AETHER_BATTERY_INTERNAL_H */
