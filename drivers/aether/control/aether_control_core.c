// SPDX-License-Identifier: GPL-2.0
/*
 * AETHER Kernel Modular Control Framework — Core Lifecycle & IOCTL Entrypoint
 * Target: Xiaomi Redmi Note 10 (mojito / sunny) | Qualcomm SM6150 (Snapdragon 678)
 *
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 *
 * Implements:
 *  - Central concurrency serialization mutex (aether_control_lock)
 *  - Character device IOCTL multiplexer on /dev/aether_ctl (commands 10..14)
 *  - High-performance sysfs control interface (/sys/kernel/aether/control)
 *  - Unified telemetry node (/sys/kernel/aether/state)
 */

#define pr_fmt(fmt) "aether_control: " fmt

#include "aether_control_internal.h"
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/ctype.h>
#include "../../../kernel/aether/aether.h"

/* Central control serialization mutex */
DEFINE_MUTEX(aether_control_lock);
EXPORT_SYMBOL_GPL(aether_control_lock);

/* Root kobject reference from kernel/aether/aether_core.c */
extern struct kobject *aether_get_root_kobj(void);

/* ── IOCTL Multiplexer Entrypoint ── */

long aether_control_ioctl_handler(struct file *file, unsigned int cmd, unsigned long arg)
{
	long ret = 0;

	switch (cmd) {
	case AETHER_IOC_GET_SCHEMA: {
		struct aether_schema_info schema;

		memset(&schema, 0, sizeof(schema));
		schema.abi_version = AETHER_CONTROL_ABI_VERSION;
		schema.total_settings = aether_registry_count();
		schema.total_profiles = AETHER_FW_PROFILE_COUNT;
		schema.capability_flags = 0;

		if (copy_to_user((void __user *)arg, &schema, sizeof(schema)))
			ret = -EFAULT;
		break;
	}

	case AETHER_IOC_GET_SETTING: {
		struct aether_setting_req req;

		if (copy_from_user(&req, (void __user *)arg, sizeof(req))) {
			ret = -EFAULT;
			break;
		}

		ret = aether_dispatch_get(&req);
		req.error_code = ret;
		if (copy_to_user((void __user *)arg, &req, sizeof(req)))
			ret = -EFAULT;
		break;
	}

	case AETHER_IOC_SET_SETTING: {
		struct aether_setting_req req;

		if (copy_from_user(&req, (void __user *)arg, sizeof(req))) {
			ret = -EFAULT;
			break;
		}

		mutex_lock(&aether_control_lock);
		ret = aether_dispatch_set(&req);
		mutex_unlock(&aether_control_lock);
		req.error_code = ret;
		if (copy_to_user((void __user *)arg, &req, sizeof(req)))
			ret = -EFAULT;
		break;
	}

	case AETHER_IOC_APPLY_PROFILE: {
		struct aether_profile_req prof_req;

		if (copy_from_user(&prof_req, (void __user *)arg, sizeof(prof_req))) {
			ret = -EFAULT;
			break;
		}

		mutex_lock(&aether_control_lock);
		ret = aether_profile_apply(prof_req.profile_id, &prof_req);
		mutex_unlock(&aether_control_lock);
		if (copy_to_user((void __user *)arg, &prof_req, sizeof(prof_req)))
			ret = -EFAULT;
		break;
	}

	case AETHER_IOC_SNAPSHOT_STATE: {
		struct aether_hardware_snapshot *snap;

		snap = kzalloc(sizeof(*snap), GFP_KERNEL);
		if (!snap) {
			ret = -ENOMEM;
			break;
		}

		ret = aether_state_snapshot(snap);
		if (ret == 0) {
			if (copy_to_user((void __user *)arg, snap, sizeof(*snap)))
				ret = -EFAULT;
		}

		kfree(snap);
		break;
	}

	default:
		ret = -ENOTTY;
		break;
	}

	return ret;
}
EXPORT_SYMBOL_GPL(aether_control_ioctl_handler);

/* ── Sysfs Interface Implementations ── */

/*
 * /sys/kernel/aether/control:
 * Direct text-command interface for shell scripts and WebUI.
 * Syntax:
 *   set <id|key_name> <value>
 *   profile <0..4|default|stable|balanced|gaming|battery>
 *   help
 */
static ssize_t control_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;

	return scnprintf(buf, PAGE_SIZE,
		"AETHER Modular Control Framework v%d\n"
		"Registered Settings: %u\n"
		"Profiles: 0=default, 1=stable, 2=balanced, 3=gaming, 4=battery\n"
		"Usage:\n"
		"  echo \"set <id|name> <value>\" > control\n"
		"  echo \"profile <id|name>\" > control\n",
		AETHER_CONTROL_ABI_VERSION,
		aether_registry_count());
}

static ssize_t control_store(struct kobject *kobj, struct kobj_attribute *attr,
			    const char *buf, size_t count)
{
	char cmd_buf[128];
	char *token, *key_str, *val_str;
	char *p = cmd_buf;
	int ret = 0;

	if (!aether_caller_allowed())
		return -EACCES;

	if (count >= sizeof(cmd_buf))
		return -EINVAL;

	strlcpy(cmd_buf, buf, sizeof(cmd_buf));
	/* Trim trailing newline and spaces */
	while (p[0] && (p[strlen(p) - 1] == '\n' || p[strlen(p) - 1] == '\r' || isspace(p[strlen(p) - 1])))
		p[strlen(p) - 1] = '\0';

	token = strsep(&p, " \t=");
	if (!token || !*token)
		return count;

	mutex_lock(&aether_control_lock);

	if (strcasecmp(token, "set") == 0) {
		const struct aether_setting_entry *entry = NULL;
		struct aether_setting_req req;
		unsigned long id_num;

		key_str = strsep(&p, " \t=");
		val_str = p ? skip_spaces(p) : NULL;

		if (!key_str || !val_str || !*val_str) {
			pr_warn("control: 'set' requires <setting_id|name> <value>\n");
			ret = -EINVAL;
			goto out_unlock;
		}

		/* Check if key_str is numeric ID */
		if (kstrtoul(key_str, 10, &id_num) == 0)
			entry = aether_registry_find((u32)id_num);
		else
			entry = aether_registry_find_by_name(key_str);

		if (!entry) {
			pr_warn("control: setting '%s' not found in registry\n", key_str);
			ret = -ENOENT;
			goto out_unlock;
		}

		memset(&req, 0, sizeof(req));
		req.setting_id = entry->id;
		req.data_type = entry->data_type;

		switch (entry->data_type) {
		case AETHER_TYPE_BOOL: {
			bool bval;
			if (strtobool(val_str, &bval) < 0) {
				ret = -EINVAL;
				goto out_unlock;
			}
			req.val_u32 = bval ? 1 : 0;
			break;
		}
		case AETHER_TYPE_UINT32: {
			u32 uval;
			if (kstrtou32(val_str, 10, &uval) < 0) {
				ret = -EINVAL;
				goto out_unlock;
			}
			req.val_u32 = uval;
			break;
		}
		case AETHER_TYPE_INT32: {
			s32 sval;
			if (kstrtos32(val_str, 10, &sval) < 0) {
				ret = -EINVAL;
				goto out_unlock;
			}
			req.val_s32 = sval;
			break;
		}
		case AETHER_TYPE_STRING:
			strlcpy(req.val_str, val_str, sizeof(req.val_str));
			break;
		default:
			ret = -EINVAL;
			goto out_unlock;
		}

		ret = aether_dispatch_set(&req);
	} else if (strcasecmp(token, "profile") == 0) {
		struct aether_profile_req prof_req;
		u32 profile_id = AETHER_FW_PROFILE_DEFAULT;

		val_str = p ? skip_spaces(p) : NULL;
		if (!val_str || !*val_str) {
			ret = -EINVAL;
			goto out_unlock;
		}

		if (strcasecmp(val_str, "default") == 0 || strcmp(val_str, "0") == 0)
			profile_id = AETHER_FW_PROFILE_DEFAULT;
		else if (strcasecmp(val_str, "stable") == 0 || strcmp(val_str, "1") == 0)
			profile_id = AETHER_FW_PROFILE_STABLE;
		else if (strcasecmp(val_str, "balanced") == 0 || strcmp(val_str, "2") == 0)
			profile_id = AETHER_FW_PROFILE_BALANCED;
		else if (strcasecmp(val_str, "gaming") == 0 || strcmp(val_str, "3") == 0)
			profile_id = AETHER_FW_PROFILE_GAMING;
		else if (strcasecmp(val_str, "battery") == 0 || strcmp(val_str, "4") == 0)
			profile_id = AETHER_FW_PROFILE_BATTERY;
		else {
			pr_warn("control: invalid profile '%s'\n", val_str);
			ret = -EINVAL;
			goto out_unlock;
		}

		ret = aether_profile_apply(profile_id, &prof_req);
	} else {
		pr_warn("control: unknown command '%s'\n", token);
		ret = -EINVAL;
	}

out_unlock:
	mutex_unlock(&aether_control_lock);
	return ret ? ret : count;
}
static struct kobj_attribute control_attr = __ATTR_RW(control);

static struct attribute *aether_control_attrs[] = {
	&control_attr.attr,
	NULL,
};

static umode_t aether_control_is_visible(struct kobject *kobj, struct attribute *attr, int n)
{
	umode_t mode = attr->mode;

	if (mode & S_IWUSR)
		mode = 0664;
	else
		mode = 0444;

	return mode;
}

static const struct attribute_group aether_control_attr_group = {
	.is_visible = aether_control_is_visible,
	.attrs = aether_control_attrs,
};

/* ── Lifecycle Initialization ── */

int aether_control_attach_sysfs(struct kobject *root_kobj)
{
	int ret;

	if (!root_kobj)
		return -EINVAL;

	ret = sysfs_create_group(root_kobj, &aether_control_attr_group);
	if (ret) {
		pr_err("Failed to create control sysfs attributes (%d)\n", ret);
		return ret;
	}

	pr_info("Modular Control Framework sysfs attached to /sys/kernel/aether\n");
	return 0;
}
EXPORT_SYMBOL_GPL(aether_control_attach_sysfs);

int aether_control_core_init(void)
{
	struct kobject *root_kobj;
	int ret;

	pr_info("Initializing Modular Control Framework v%d...\n",
		AETHER_CONTROL_ABI_VERSION);

	ret = aether_registry_init();
	if (ret) {
		pr_err("Failed to initialize settings registry (%d)\n", ret);
		return ret;
	}

	root_kobj = aether_get_root_kobj();
	if (root_kobj) {
		ret = aether_control_attach_sysfs(root_kobj);
		if (ret)
			pr_warn("Immediate attach to /sys/kernel/aether failed (%d)\n", ret);
	} else {
		pr_info("Root /sys/kernel/aether kobject not yet available; deferred attach active\n");
	}

	return 0;
}

void aether_control_core_exit(void)
{
	struct kobject *root_kobj = aether_get_root_kobj();

	if (root_kobj)
		sysfs_remove_group(root_kobj, &aether_control_attr_group);

	pr_info("Modular Control Framework unloaded.\n");
}

subsys_initcall_sync(aether_control_core_init);
