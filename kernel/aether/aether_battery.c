// SPDX-License-Identifier: GPL-2.0
/*
 * AETHER Kernel Sandwiched Control Subsystem
 * Author: Kiran_Embedded
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 *
 * Module: Stock Xiaomi/MIUI Charging + Hardware Bypass & Charge Cutoff Engine
 * Target: Xiaomi Redmi Note 10 (mojito / sunny) - Qualcomm SM6150 (Snapdragon 678)
 *
 * Design:
 *  - Uses stock Xiaomi/MIUI charging (SMB5, TI BQ2597x, OEM JEITA/step-chg)
 *    for normal current, voltage, and thermal regulation.
 *  - Hardware bypass (instant_bypass / charge_cutoff_limit 50-100%) keeps USB
 *    input open (up to 3.0A) for direct system power while halting battery
 *    charging at the PMIC and BQ2597x level.
 *  - Deep-sleep optimization: stops polling when USB/AC is disconnected.
 */

#include "aether.h"
#include "aether_battery_internal.h"
#include <linux/power_supply.h>
#include <linux/workqueue.h>
#include <linux/pmic-voter.h>
#include <linux/mutex.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>

#define AETHER_CHARGE_HOLD_CLIENT "AETHER_CHARGE_HOLD_VOTER"
#define AETHER_USER_LIMIT_CLIENT "AETHER_USER_LIMIT_VOTER"

/* Charging current limit (uA, 0 = MIUI Turbo Unlimited) */
int aether_charge_current_limit = 0;

/* Native Xiaomi PMIC charge-hold / bypass controller */
static int aether_charge_cutoff_limit = 100; /* 0 = Off, 50-100 = Target Cutoff % */
static int aether_charge_cutoff_mode = 1;    /* 0 = Standby, 1 = Real Hardware Bypass */
static int aether_instant_bypass;            /* 0 = Normal, 1 = Instant Direct USB Power */
static int aether_screen_boost;              /* Legacy sysfs compatibility flag */
static bool aether_cutoff_hardware_active;
static int aether_last_applied_cutoff_mode = -1;
static bool aether_cutoff_work_ready;
static char aether_cutoff_status_buf[96] = "CHARGING_ACTIVE";
static struct delayed_work aether_cutoff_work;

static DEFINE_MUTEX(aether_power_mutex);
static DEFINE_SPINLOCK(aether_status_buf_lock);

static void aether_battery_set_status_str(const char *str)
{
	unsigned long flags;

	spin_lock_irqsave(&aether_status_buf_lock, flags);
	strlcpy(aether_cutoff_status_buf, str, sizeof(aether_cutoff_status_buf));
	spin_unlock_irqrestore(&aether_status_buf_lock, flags);
}

/*
 * aether_is_bypass_active:
 * Exported symbol queried by Qualcomm SMB5 and TI BQ2597x drivers.
 */
bool aether_is_bypass_active(void)
{
	return READ_ONCE(aether_instant_bypass) ||
	       (READ_ONCE(aether_cutoff_hardware_active) &&
		READ_ONCE(aether_charge_cutoff_mode) == 1);
}
EXPORT_SYMBOL(aether_is_bypass_active);

/*
 * aether_notify_usb_change:
 * Exported symbol invoked when USB cable is inserted/removed.
 * Wakes up the workqueue immediately for instant reaction.
 */
void aether_notify_usb_change(void)
{
	if (likely(READ_ONCE(aether_cutoff_work_ready)))
		mod_delayed_work(system_wq, &aether_cutoff_work, 0);
}
EXPORT_SYMBOL(aether_notify_usb_change);

/*
 * aether_set_cp_charging_enabled:
 * Enables or disables TI BQ2597x switched-capacitor charge pumps.
 */
static void aether_set_cp_charging_enabled(int enable)
{
	struct power_supply *cp_psy;
	union power_supply_propval val = { .intval = enable };

	cp_psy = power_supply_get_by_name("bq2597x-master");
	if (!cp_psy)
		cp_psy = power_supply_get_by_name("bq2597x-standalone");

	if (cp_psy) {
		power_supply_set_property(cp_psy, POWER_SUPPLY_PROP_CHARGING_ENABLED, &val);
		power_supply_put(cp_psy);
	}

	cp_psy = power_supply_get_by_name("bq2597x-slave");
	if (cp_psy) {
		power_supply_set_property(cp_psy, POWER_SUPPLY_PROP_CHARGING_ENABLED, &val);
		power_supply_put(cp_psy);
	}
}

/*
 * aether_set_hardware_bypass_locked:
 * Low-level hardware controller for switching between stock charging and bypass mode.
 * Must be called with aether_power_mutex held.
 */
static int aether_set_hardware_bypass_locked(bool disable)
{
	struct votable *chg_dis = find_votable("CHG_DISABLE");
	struct votable *usb_icl = find_votable("USB_ICL");
	struct votable *fcc = find_votable("FCC");
	struct power_supply *batt_psy = power_supply_get_by_name("battery");
	struct power_supply *usb_psy = power_supply_get_by_name("usb");
	struct power_supply *bms_psy = power_supply_get_by_name("bms");
	union power_supply_propval chg_val = { .intval = disable ? 0 : 1 };
	union power_supply_propval zero_val = { .intval = 0 };

	if (disable) {
		bool use_usb_bypass = aether_instant_bypass || (aether_charge_cutoff_mode == 1);

		/* Cut battery charging at PMIC silicon level */
		if (chg_dis)
			vote(chg_dis, AETHER_CHARGE_HOLD_CLIENT, true, 0);
		if (fcc)
			vote(fcc, AETHER_CHARGE_HOLD_CLIENT, true, 0);

		/* Mode 1 / Instant Bypass: keep USB input rail open (3.0A) for motherboard power.
		 * Mode 0 (Charge Pause): release USB_ICL vote so PMIC manages USB input normally. */
		if (usb_icl) {
			if (use_usb_bypass)
				vote(usb_icl, AETHER_CHARGE_HOLD_CLIENT, true, 3000000);
			else
				vote(usb_icl, AETHER_CHARGE_HOLD_CLIENT, false, 0);
		}

		/* Disable BQ2597x charge pump during charge hold */
		aether_set_cp_charging_enabled(0);
		aether_last_applied_cutoff_mode = use_usb_bypass ? 1 : 0;
	} else {
		/* Release bypass hardware clamps so stock MIUI charging runs freely */
		if (chg_dis)
			vote(chg_dis, AETHER_CHARGE_HOLD_CLIENT, false, 0);
		if (fcc)
			vote(fcc, AETHER_CHARGE_HOLD_CLIENT, false, 0);
		if (usb_icl)
			vote(usb_icl, AETHER_CHARGE_HOLD_CLIENT, false, 0);

		/* Re-enable BQ2597x charge pump for stock Turbo Charge */
		aether_set_cp_charging_enabled(1);
		aether_last_applied_cutoff_mode = -1;
	}

	/* Synchronize power_supply properties */
	if (batt_psy) {
		power_supply_set_property(batt_psy, POWER_SUPPLY_PROP_INPUT_SUSPEND, &zero_val);
		power_supply_set_property(batt_psy, POWER_SUPPLY_PROP_CHARGING_ENABLED, &chg_val);
		if (!disable) {
			union power_supply_propval fast_val = { .intval = 1 };

			power_supply_set_property(batt_psy, POWER_SUPPLY_PROP_BATTERY_CHARGING_ENABLED, &chg_val);
			power_supply_set_property(batt_psy, POWER_SUPPLY_PROP_FASTCHARGE_MODE, &fast_val);
		}
		power_supply_changed(batt_psy);
		power_supply_put(batt_psy);
	}

	if (usb_psy) {
		power_supply_set_property(usb_psy, POWER_SUPPLY_PROP_INPUT_SUSPEND, &zero_val);
		power_supply_changed(usb_psy);
		power_supply_put(usb_psy);
	}

	if (bms_psy) {
		power_supply_changed(bms_psy);
		power_supply_put(bms_psy);
	}

	return 0;
}

static bool aether_is_power_connected(void)
{
	struct power_supply *psy;
	union power_supply_propval pval = {0};
	bool connected = false;

	psy = power_supply_get_by_name("usb");
	if (psy) {
		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_PRESENT, &pval) == 0 && pval.intval)
			connected = true;
		if (!connected && power_supply_get_property(psy, POWER_SUPPLY_PROP_ONLINE, &pval) == 0 && pval.intval)
			connected = true;
		power_supply_put(psy);
	}

	if (connected)
		return true;

	psy = power_supply_get_by_name("main");
	if (psy) {
		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_PRESENT, &pval) == 0 && pval.intval)
			connected = true;
		if (!connected && power_supply_get_property(psy, POWER_SUPPLY_PROP_ONLINE, &pval) == 0 && pval.intval)
			connected = true;
		power_supply_put(psy);
	}

	if (connected)
		return true;

	psy = power_supply_get_by_name("battery");
	if (psy) {
		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_STATUS, &pval) == 0 &&
		    pval.intval == POWER_SUPPLY_STATUS_CHARGING)
			connected = true;
		power_supply_put(psy);
	}

	return connected;
}

/*
 * aether_cutoff_workfunc:
 * Background workqueue handling bypass and target charge cutoff;
 * normal current, voltage, and thermal control remain with stock PMIC/MIUI.
 */
static void aether_cutoff_workfunc(struct work_struct *work)
{
	struct power_supply *batt_psy;
	union power_supply_propval pval = {0};
	int soc = -1;
	int batt_status = -1;
	int ibat_ua = 0;
	int vbat_uv = 0;
	bool power_connected = aether_is_power_connected();
	bool target_disable = false;
	const char *target_status = "CHARGING_ACTIVE";
	unsigned int next_delay_ms = 5000;

	mutex_lock(&aether_power_mutex);

	/* If unplugged and instant bypass is off, restore normal state & stop polling */
	if (!power_connected && !aether_instant_bypass) {
		if (aether_cutoff_hardware_active) {
			aether_cutoff_hardware_active = false;
			aether_set_hardware_bypass_locked(false);
		}
		aether_battery_set_status_str("DISCONNECTED");
		mutex_unlock(&aether_power_mutex);
		return;
	}

	batt_psy = power_supply_get_by_name("battery");
	if (batt_psy) {
		if (power_supply_get_property(batt_psy, POWER_SUPPLY_PROP_CAPACITY, &pval) == 0)
			soc = pval.intval;
		if (power_supply_get_property(batt_psy, POWER_SUPPLY_PROP_STATUS, &pval) == 0)
			batt_status = pval.intval;
		if (power_supply_get_property(batt_psy, POWER_SUPPLY_PROP_CURRENT_NOW, &pval) == 0)
			ibat_ua = pval.intval;
		if (power_supply_get_property(batt_psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &pval) == 0)
			vbat_uv = pval.intval;
		power_supply_put(batt_psy);
	}

	if (aether_instant_bypass) {
		target_disable = true;
		target_status = "CHARGE_HOLD_ACTIVE bypass";
	} else if (aether_charge_cutoff_limit > 0 && soc > 0) {
		bool mode_bypass = (aether_charge_cutoff_mode == 1);

		if (aether_charge_cutoff_limit < 100) {
			if (soc >= aether_charge_cutoff_limit) {
				target_disable = true;
				target_status = mode_bypass ?
					"CHARGE_HOLD_ACTIVE bypass" :
					"CHARGE_HOLD_ACTIVE pause";
			} else if (aether_cutoff_hardware_active && soc > (aether_charge_cutoff_limit - 3)) {
				target_disable = true;
				target_status = mode_bypass ?
					"CHARGE_HOLD_ACTIVE bypass" :
					"CHARGE_HOLD_ACTIVE pause";
			} else {
				target_disable = false;
				target_status = "CHARGING_ACTIVE";
			}
		} else {
			/* 100% Target Cutoff: enter charge hold only on PMIC EOC / full saturation */
			if (batt_status == POWER_SUPPLY_STATUS_FULL && soc >= 95) {
				target_disable = true;
				target_status = mode_bypass ?
					"CHARGE_HOLD_ACTIVE bypass" :
					"CHARGE_HOLD_ACTIVE pause";
			} else if (soc >= 100) {
				if (batt_status == POWER_SUPPLY_STATUS_FULL || abs(ibat_ua) < 200000) {
					target_disable = true;
					target_status = mode_bypass ?
						"CHARGE_HOLD_ACTIVE bypass" :
						"CHARGE_HOLD_ACTIVE pause";
				} else if (aether_cutoff_hardware_active) {
					target_disable = true;
					target_status = mode_bypass ?
						"CHARGE_HOLD_ACTIVE bypass" :
						"CHARGE_HOLD_ACTIVE pause";
				} else {
					target_disable = false;
					target_status = "CHARGING_ACTIVE";
				}
			} else if (aether_cutoff_hardware_active && soc >= 98) {
				target_disable = true;
				target_status = mode_bypass ?
					"CHARGE_HOLD_ACTIVE bypass" :
					"CHARGE_HOLD_ACTIVE pause";
			} else {
				target_disable = false;
				target_status = "CHARGING_ACTIVE";
			}
		}
	}

	if (target_disable) {
		int desired_mode = (aether_instant_bypass || aether_charge_cutoff_mode == 1) ? 1 : 0;

		if (!aether_cutoff_hardware_active || aether_last_applied_cutoff_mode != desired_mode) {
			aether_cutoff_hardware_active = true;
			aether_set_hardware_bypass_locked(true);
		}
		next_delay_ms = 10000;
	} else {
		if (aether_cutoff_hardware_active) {
			aether_cutoff_hardware_active = false;
			aether_set_hardware_bypass_locked(false);
		}
		next_delay_ms = 5000;
	}

	aether_battery_set_status_str(target_status);

	/* If cutoff is disabled and instant bypass is off, no need to keep polling */
	if (aether_charge_cutoff_limit == 0 && !aether_instant_bypass) {
		mutex_unlock(&aether_power_mutex);
		return;
	}

	mutex_unlock(&aether_power_mutex);
	schedule_delayed_work(&aether_cutoff_work, msecs_to_jiffies(next_delay_ms));
}

/* --- Sysfs Attribute Implementations --- */

static ssize_t charge_current_limit_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "%d\n", aether_charge_current_limit);
}

static ssize_t charge_current_limit_store(struct kobject *kobj, struct kobj_attribute *attr,
					  const char *buf, size_t count)
{
	int limit;

	if (!aether_caller_allowed())
		return -EACCES;

	if (kstrtoint(buf, 10, &limit) < 0 || limit < 0)
		return -EINVAL;

	if (aether_battery_set_current_limit(limit))
		return -EINVAL;

	return count;
}
static struct kobj_attribute charge_current_limit_attr = __ATTR_RW(charge_current_limit);

static ssize_t aacc_status_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;

	return sprintf(buf,
		"CHARGING_ENGINE=STOCK_XIAOMI_MIUI_BYPASS\n"
		"AACC_ACTIVE=%d\n"
		"CHARGING_MODE=%s\n"
		"STATUS=%s\n",
		aether_is_bypass_active() ? 1 : 0,
		aether_instant_bypass ? "INSTANT_BYPASS" :
		(aether_charge_cutoff_limit > 0 ? "TARGET_CUTOFF" : "STOCK_MIUI_CHARGING"),
		aether_cutoff_status_buf);
}
static struct kobj_attribute aacc_status_attr = __ATTR_RO(aacc_status);

static ssize_t aacc_thermalguard_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int temp_mc;
	const char *mode_str;

	if (!aether_caller_allowed())
		return -EACCES;

	temp_mc = aether_battery_get_safe_temp_mc();
	mode_str = aether_is_bypass_active() ?
		"BYPASS" :
		"CHARGING";

	return sprintf(buf,
		"THERMALGUARD_ENGINE=STOCK\n"
		"STATE=%s\n"
		"BATTERY_TEMP_C=%d.%d\n"
		"STATUS=%s\n",
		mode_str,
		temp_mc / 1000, abs((temp_mc % 1000) / 100),
		aether_cutoff_status_buf);
}
static struct kobj_attribute aacc_thermalguard_attr = __ATTR_RO(aacc_thermalguard);

static ssize_t aacc_screen_boost_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "%d\n", aether_screen_boost);
}

static ssize_t aacc_screen_boost_store(struct kobject *kobj, struct kobj_attribute *attr,
				       const char *buf, size_t count)
{
	bool val;

	if (!aether_caller_allowed())
		return -EACCES;

	if (strtobool(buf, &val) < 0)
		return -EINVAL;

	aether_screen_boost = val ? 1 : 0;
	return count;
}
static struct kobj_attribute aacc_screen_boost_attr = __ATTR_RW(aacc_screen_boost);
static struct kobj_attribute screen_boost_attr = __ATTR(screen_boost, 0664, aacc_screen_boost_show, aacc_screen_boost_store);

static ssize_t aacc_idle_mode_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "%d\n", aether_instant_bypass);
}

static ssize_t aacc_idle_mode_store(struct kobject *kobj, struct kobj_attribute *attr,
				    const char *buf, size_t count)
{
	bool val;

	if (!aether_caller_allowed())
		return -EACCES;

	if (strtobool(buf, &val) < 0)
		return -EINVAL;

	aether_battery_set_instant_bypass(val ? 1 : 0);
	return count;
}
static struct kobj_attribute aacc_idle_mode_attr = __ATTR_RW(aacc_idle_mode);

static ssize_t charge_cutoff_limit_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "%d\n", aether_charge_cutoff_limit);
}

static ssize_t charge_cutoff_limit_store(struct kobject *kobj, struct kobj_attribute *attr,
					 const char *buf, size_t count)
{
	int val;

	if (!aether_caller_allowed())
		return -EACCES;

	if (kstrtoint(buf, 10, &val) < 0)
		return -EINVAL;

	if (aether_battery_set_cutoff_limit(val))
		return -EINVAL;

	return count;
}
static struct kobj_attribute charge_cutoff_limit_attr = __ATTR_RW(charge_cutoff_limit);

static ssize_t charge_cutoff_mode_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "%d\n", aether_charge_cutoff_mode);
}

static ssize_t charge_cutoff_mode_store(struct kobject *kobj, struct kobj_attribute *attr,
					const char *buf, size_t count)
{
	int val;

	if (!aether_caller_allowed())
		return -EACCES;

	if (kstrtoint(buf, 10, &val) < 0)
		return -EINVAL;

	aether_battery_set_cutoff_mode(val);
	return count;
}
static struct kobj_attribute charge_cutoff_mode_attr = __ATTR_RW(charge_cutoff_mode);

static ssize_t instant_bypass_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "%d\n", aether_instant_bypass);
}

static ssize_t instant_bypass_store(struct kobject *kobj, struct kobj_attribute *attr,
				    const char *buf, size_t count)
{
	bool val;

	if (!aether_caller_allowed())
		return -EACCES;

	if (strtobool(buf, &val) < 0)
		return -EINVAL;

	aether_battery_set_instant_bypass(val ? 1 : 0);
	return count;
}
static struct kobj_attribute instant_bypass_attr = __ATTR_RW(instant_bypass);

static ssize_t charge_cutoff_status_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "%s\n", aether_cutoff_status_buf);
}
static struct kobj_attribute charge_cutoff_status_attr = __ATTR_RO(charge_cutoff_status);

static struct attribute *aether_battery_attrs[] = {
	&charge_current_limit_attr.attr,
	&aacc_status_attr.attr,
	&aacc_thermalguard_attr.attr,
	&aacc_screen_boost_attr.attr,
	&screen_boost_attr.attr,
	&aacc_idle_mode_attr.attr,
	&charge_cutoff_limit_attr.attr,
	&charge_cutoff_mode_attr.attr,
	&instant_bypass_attr.attr,
	&charge_cutoff_status_attr.attr,
	NULL,
};

static const struct attribute_group aether_battery_attr_group = {
	.is_visible = aether_attr_is_visible,
	.attrs = aether_battery_attrs,
};

int aether_battery_init(struct kobject *parent)
{
	int ret;

	ret = sysfs_create_group(parent, &aether_battery_attr_group);
	if (ret) {
		pr_err("AETHER: Failed to register battery sysfs attributes (%d)\n", ret);
		return ret;
	}

	INIT_DELAYED_WORK(&aether_cutoff_work, aether_cutoff_workfunc);
	WRITE_ONCE(aether_cutoff_work_ready, true);
	schedule_delayed_work(&aether_cutoff_work, msecs_to_jiffies(3000));

	pr_info("AETHER: Stock Xiaomi/MIUI Charging + Hardware Bypass Subsystem initialized\n");
	return 0;
}

/* ── Exported Accessors for Modular Control Framework ── */

int aether_battery_get_instant_bypass(void)
{
	return aether_instant_bypass;
}
EXPORT_SYMBOL_GPL(aether_battery_get_instant_bypass);

int aether_battery_set_instant_bypass(int val)
{
	mutex_lock(&aether_power_mutex);
	aether_instant_bypass = val ? 1 : 0;
	if (aether_instant_bypass) {
		aether_cutoff_hardware_active = true;
		aether_set_hardware_bypass_locked(true);
		aether_battery_set_status_str("CHARGE_HOLD_ACTIVE bypass");
	} else {
		aether_cutoff_hardware_active = false;
		aether_set_hardware_bypass_locked(false);
		aether_battery_set_status_str("CHARGING_ACTIVE");
	}
	mutex_unlock(&aether_power_mutex);

	if (likely(READ_ONCE(aether_cutoff_work_ready)))
		mod_delayed_work(system_wq, &aether_cutoff_work, 0);
	return 0;
}
EXPORT_SYMBOL_GPL(aether_battery_set_instant_bypass);

int aether_battery_get_cutoff_limit(void)
{
	return aether_charge_cutoff_limit;
}
EXPORT_SYMBOL_GPL(aether_battery_get_cutoff_limit);

int aether_battery_set_cutoff_limit(int val)
{
	int old_limit;

	if (val != 0 && (val < 50 || val > 100))
		return -EINVAL;

	mutex_lock(&aether_power_mutex);
	old_limit = aether_charge_cutoff_limit;
	aether_charge_cutoff_limit = val;

	/*
	 * If the user raised the cutoff ceiling (e.g. 80% -> 100% at 98% SoC) or
	 * disabled cutoff (0), clear any latched cutoff hold immediately so
	 * charging resumes without requiring an Off -> 100% workaround.
	 */
	if (!aether_instant_bypass && aether_cutoff_hardware_active &&
	    (val == 0 || val > old_limit)) {
		aether_cutoff_hardware_active = false;
		aether_set_hardware_bypass_locked(false);
		aether_battery_set_status_str("CHARGING_ACTIVE");
	}
	mutex_unlock(&aether_power_mutex);

	if (likely(READ_ONCE(aether_cutoff_work_ready)))
		mod_delayed_work(system_wq, &aether_cutoff_work, 0);
	return 0;
}
EXPORT_SYMBOL_GPL(aether_battery_set_cutoff_limit);

int aether_battery_get_cutoff_mode(void)
{
	return aether_charge_cutoff_mode;
}
EXPORT_SYMBOL_GPL(aether_battery_get_cutoff_mode);

int aether_battery_set_cutoff_mode(int val)
{
	aether_charge_cutoff_mode = !!val;
	if (likely(READ_ONCE(aether_cutoff_work_ready)))
		mod_delayed_work(system_wq, &aether_cutoff_work, 0);
	return 0;
}
EXPORT_SYMBOL_GPL(aether_battery_set_cutoff_mode);

int aether_battery_get_screen_boost(void)
{
	return aether_screen_boost;
}
EXPORT_SYMBOL_GPL(aether_battery_get_screen_boost);

int aether_battery_set_screen_boost(int val)
{
	aether_screen_boost = !!val;
	return 0;
}
EXPORT_SYMBOL_GPL(aether_battery_set_screen_boost);

int aether_battery_get_current_limit(void)
{
	return aether_charge_current_limit;
}
EXPORT_SYMBOL_GPL(aether_battery_get_current_limit);

int aether_battery_set_current_limit(int limit)
{
	struct votable *fcc;
	struct power_supply *batt_psy;

	if (limit < 0)
		return -EINVAL;

	mutex_lock(&aether_power_mutex);
	aether_charge_current_limit = limit;

	fcc = find_votable("FCC");
	if (fcc) {
		if (limit > 0)
			vote(fcc, AETHER_USER_LIMIT_CLIENT, true, limit);
		else
			vote(fcc, AETHER_USER_LIMIT_CLIENT, false, 0);
	}
	mutex_unlock(&aether_power_mutex);

	batt_psy = power_supply_get_by_name("battery");
	if (batt_psy) {
		power_supply_changed(batt_psy);
		power_supply_put(batt_psy);
	}

	return 0;
}
EXPORT_SYMBOL_GPL(aether_battery_set_current_limit);

const char *aether_battery_get_status_buf(void)
{
	return aether_cutoff_status_buf;
}
EXPORT_SYMBOL_GPL(aether_battery_get_status_buf);

/*
 * aether_battery_copy_status:
 * Thread-safe, non-blocking copy of the current charge/cutoff status string.
 */
void aether_battery_copy_status(char *dst, size_t len)
{
	unsigned long flags;

	if (!dst || !len)
		return;

	spin_lock_irqsave(&aether_status_buf_lock, flags);
	strlcpy(dst, aether_cutoff_status_buf, len);
	spin_unlock_irqrestore(&aether_status_buf_lock, flags);
}
EXPORT_SYMBOL_GPL(aether_battery_copy_status);

int aether_battery_get_safe_temp_mc(void)
{
	struct power_supply *batt_psy;
	union power_supply_propval pval = {0};
	int temp_mc = 0;

	batt_psy = power_supply_get_by_name("battery");
	if (batt_psy) {
		if (power_supply_get_property(batt_psy, POWER_SUPPLY_PROP_TEMP, &pval) == 0)
			temp_mc = pval.intval * 100;
		power_supply_put(batt_psy);
	}

	return temp_mc;
}
EXPORT_SYMBOL_GPL(aether_battery_get_safe_temp_mc);

bool aether_battery_is_fast_charging(void)
{
	struct power_supply *batt_psy;
	union power_supply_propval pval = {0};
	int status = -1;
	int ibat_ua = 0;

	if (aether_is_bypass_active() || !aether_is_power_connected())
		return false;

	batt_psy = power_supply_get_by_name("battery");
	if (batt_psy) {
		if (power_supply_get_property(batt_psy, POWER_SUPPLY_PROP_STATUS, &pval) == 0)
			status = pval.intval;
		if (power_supply_get_property(batt_psy, POWER_SUPPLY_PROP_CURRENT_NOW, &pval) == 0)
			ibat_ua = pval.intval;
		power_supply_put(batt_psy);
	}

	return (status == POWER_SUPPLY_STATUS_CHARGING) && (abs(ibat_ua) >= 2000000);
}
EXPORT_SYMBOL_GPL(aether_battery_is_fast_charging);
