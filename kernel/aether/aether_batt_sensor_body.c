// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 * AETHER Battery Sensor Module: Body / Skin / Chassis Thermistors
 *
 * Auto-discovers and polls chassis/skin thermal zones on mojito/SM6150:
 *   - charger-skin-therm
 *   - quiet-therm
 *   - xo-therm
 *   - sdm-therm
 *
 * Provides true body temperature telemetry so charging stays <= 40.0°C even
 * when a local replacement battery has a broken or uncalibrated NTC.
 */

#include "aether_battery_internal.h"
#include "aether_thermal_internal.h"
#include <linux/thermal.h>
#include <linux/kernel.h>

#define BODY_MIN_VALID_MC   10000 /* 10.0°C */
#define BODY_MAX_VALID_MC   85000 /* 85.0°C */

static const char * const body_tz_names[] = {
	"charger-skin-therm",
	"quiet-therm",
	"xo-therm",
	"sdm-therm",
};

#define BODY_TZ_COUNT ARRAY_SIZE(body_tz_names)

static struct thermal_zone_device *body_tz[BODY_TZ_COUNT];

static void probe_body_zones(void)
{
	int i;

	for (i = 0; i < BODY_TZ_COUNT; i++) {
		if (!body_tz[i])
			body_tz[i] = aether_thermal_get_tz(body_tz_names[i]);
	}
}

void aether_batt_sensor_body_init(void)
{
	probe_body_zones();
}

void aether_batt_sensor_body_read(struct aether_batt_body_telemetry *out)
{
	int i, temp_mc = 0;
	int sum_tenth = 0, count = 0;
	int skin_pair_max = 0, fallback_max = 0;
	int vals[BODY_TZ_COUNT] = {0};

	memset(out, 0, sizeof(*out));
	probe_body_zones();

	for (i = 0; i < BODY_TZ_COUNT; i++) {
		if (!body_tz[i])
			continue;

		if (thermal_zone_get_temp(body_tz[i], &temp_mc) == 0 &&
		    temp_mc >= BODY_MIN_VALID_MC && temp_mc <= BODY_MAX_VALID_MC) {
			int tenth = temp_mc / 100;

			vals[i] = tenth;
			sum_tenth += tenth;
			count++;
			if (i <= 1 && tenth > skin_pair_max)
				skin_pair_max = tenth;
			if (tenth > fallback_max)
				fallback_max = tenth;
		}
	}

	out->charger_skin_tenth_c = vals[0];
	out->quiet_therm_tenth_c  = vals[1];
	out->xo_therm_tenth_c     = vals[2];
	out->sdm_therm_tenth_c    = vals[3];
	out->active_sensor_count  = count;
	/*
	 * quiet-therm accurately reflects chassis/battery-side skin temperature,
	 * whereas charger-skin-therm sits near the PMIC/SoC and spikes during boot/CPU load.
	 */
	out->skin_temp_tenth_c    = (vals[1] > 0) ? vals[1] :
				    ((vals[0] > 0) ? vals[0] : fallback_max);
	out->avg_body_tenth_c     = (count > 0) ? (sum_tenth / count) : 0;
}
