// SPDX-License-Identifier: GPL-2.0
/*
 * AETHER Kernel Sandwiched Control Subsystem
 * Author: Kiran_Embedded
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 *
 * Module: Screen-Off Maintenance & ZRAM Compaction Engine
 *
 * Responsibilities:
 *  - Triggers async dirty-page writeback on sustained screen-off
 *  - Compacts ZRAM zsmalloc pool when allocated >= 64 MB (30-min cooldown)
 *  - Preserves hot dentry/inode slabs and avoids sync RAM compaction stalls
 *  - Reserves full drop_slab() + compact_nodes() for explicit manual triggers
 */

#include "aether.h"
#include "aether_perf_internal.h"
#include <linux/writeback.h>
#include <linux/msm_drm_notify.h>
#include <linux/workqueue.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/timekeeping.h>
#include <linux/atomic.h>
#include <linux/mm.h>
#include <linux/vmstat.h>

extern void drop_slab(void);
extern void compact_nodes(void);
extern int aether_zram_compact(void);
extern int aether_zram_get_stats(u64 *disksize, u64 *orig_size, u64 *mem_used,
				 char *algo, size_t algo_len);

int aether_screen_off_compaction = 1;
EXPORT_SYMBOL(aether_screen_off_compaction);

static struct delayed_work aether_compaction_work;
static struct work_struct aether_force_compaction_work;
static ktime_t aether_last_compaction_kt;
static bool aether_compaction_seeded;
static atomic_t aether_maint_running = ATOMIC_INIT(0);
static atomic_t aether_display_on = ATOMIC_INIT(1);

#define AETHER_COMPACTION_COOLDOWN_MS  (1800 * 1000)         /* 30 minutes wall cooldown */
#define AETHER_SCREEN_OFF_SETTLE_MS    (60 * 1000)           /* 60 seconds sustained screen-off */
#define AETHER_ZRAM_COMPACT_MIN_BYTES  (64ULL * 1024 * 1024) /* Compact ZRAM only when >= 64 MB used */

static bool aether_should_abort_maint(bool force)
{
	return !force && atomic_read(&aether_display_on);
}

static void aether_do_maintenance(bool force)
{
	ktime_t now_kt;
	u64 zram_mem_used = 0;
	bool compacted_ram = false;
	bool compacted_zram = false;
	bool dropped_slab = false;
	bool flushed_dirty = false;
	int old_nice;

	if (atomic_cmpxchg(&aether_maint_running, 0, 1) != 0)
		return;

	old_nice = task_nice(current);
	set_user_nice(current, MAX_NICE);

	if (!force && (!READ_ONCE(aether_screen_off_compaction) ||
		       aether_should_abort_maint(false)))
		goto out_unlock;

	now_kt = ktime_get_boottime();
	if (!force && aether_compaction_seeded) {
		s64 elapsed_ms = ktime_ms_delta(now_kt, aether_last_compaction_kt);

		if (elapsed_ms >= 0 && elapsed_ms < AETHER_COMPACTION_COOLDOWN_MS) {
			unsigned int remaining = (unsigned int)div_s64(
				AETHER_COMPACTION_COOLDOWN_MS - elapsed_ms, 1000);

			pr_info("AETHER: Screen-off maintenance deferred (cooldown active: %u s remaining)\n",
				remaining);
			goto out_unlock;
		}
	}

	if (global_node_page_state(NR_FILE_DIRTY) > 0) {
		wakeup_flusher_threads(0, WB_REASON_LAPTOP_TIMER);
		flushed_dirty = true;
	}

	if (force) {
		drop_slab();
		dropped_slab = true;
		cond_resched();

		compact_nodes();
		compacted_ram = true;
		cond_resched();

		if (aether_zram_compact() == 0)
			compacted_zram = true;
	} else {
		if (aether_should_abort_maint(false)) {
			pr_info("AETHER: Screen-off maintenance aborted on display wake\n");
			goto out_unlock;
		}

		if (aether_zram_get_stats(NULL, NULL, &zram_mem_used, NULL, 0) == 0 &&
		    zram_mem_used >= AETHER_ZRAM_COMPACT_MIN_BYTES &&
		    !aether_should_abort_maint(false)) {
			if (aether_zram_compact() == 0)
				compacted_zram = true;
		}
	}

	aether_last_compaction_kt = ktime_get_boottime();
	aether_compaction_seeded = true;
	if (flushed_dirty || dropped_slab || compacted_ram || compacted_zram) {
		pr_info("AETHER: Screen-off maintenance:%s%s%s%s\n",
			flushed_dirty ? " flushed dirty" : "",
			dropped_slab ? " reclaimed slabs" : "",
			compacted_ram ? " compacted RAM" : "",
			compacted_zram ? " compacted ZRAM" : "");
	}

out_unlock:
	set_user_nice(current, old_nice);
	atomic_set(&aether_maint_running, 0);
}

static void aether_compaction_work_fn(struct work_struct *work)
{
	aether_do_maintenance(false);
}

static void aether_force_compaction_work_fn(struct work_struct *work)
{
	aether_do_maintenance(true);
}

static int aether_display_notifier_cb(struct notifier_block *nb,
				      unsigned long event, void *data)
{
	struct msm_drm_notifier *evdata = data;
	int blank;

	if (event != MSM_DRM_EVENT_BLANK || !evdata || !evdata->data)
		return 0;

	blank = *(int *)evdata->data;
	switch (blank) {
	case MSM_DRM_BLANK_POWERDOWN:
		atomic_set(&aether_display_on, 0);
		if (READ_ONCE(aether_screen_off_compaction))
			mod_delayed_work(system_unbound_wq,
					 &aether_compaction_work,
					 msecs_to_jiffies(AETHER_SCREEN_OFF_SETTLE_MS));
		break;
	case MSM_DRM_BLANK_UNBLANK:
		atomic_set(&aether_display_on, 1);
		cancel_delayed_work(&aether_compaction_work);
		break;
	}

	return 0;
}

static struct notifier_block aether_display_nb = {
	.notifier_call = aether_display_notifier_cb,
};

void aether_perf_maint_set_enabled(bool enabled)
{
	WRITE_ONCE(aether_screen_off_compaction, enabled ? 1 : 0);
	if (!enabled)
		cancel_delayed_work(&aether_compaction_work);
}

void aether_perf_maint_trigger(void)
{
	queue_work(system_unbound_wq, &aether_force_compaction_work);
}

void aether_perf_maint_init(void)
{
	int ret;

	INIT_DELAYED_WORK(&aether_compaction_work, aether_compaction_work_fn);
	INIT_WORK(&aether_force_compaction_work, aether_force_compaction_work_fn);
	ret = msm_drm_register_client(&aether_display_nb);
	if (ret)
		pr_warn("AETHER: Failed to register DRM display notifier for compaction (%d)\n", ret);
}
