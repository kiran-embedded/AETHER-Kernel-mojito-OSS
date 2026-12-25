// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2018-2019 Sultan Alsawaf <sultan@kerneltoast.com>.
 * Copyright (C) 2026 Kiran_Embedded (AETHER Kernel Project).
 *
 * Devfreq Memory Bus (BIMC / LLCC DDR) Touch & Wake Booster
 * Couples touchscreen input and display wake events to the DDR devfreq device.
 * Calibrated for SM6150 (Redmi Note 10) with battery profile safety.
 */

#define pr_fmt(fmt) "devfreq_boost: " fmt

#include <linux/devfreq_boost.h>
#include <linux/devfreq.h>
#include <linux/msm_drm_notify.h>
#include <linux/input.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/slab.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <uapi/linux/sched/types.h>

#ifdef CONFIG_KPROFILES
extern int kp_active_mode(void);
#endif

enum {
	SCREEN_OFF,
	INPUT_BOOST,
	MAX_BOOST
};

bool devfreq_boost_enabled = true;
module_param_named(devfreq_boost_enabled, devfreq_boost_enabled, bool, 0644);

unsigned int devfreq_boost_duration = CONFIG_DEVFREQ_INPUT_BOOST_DURATION_MS;
module_param_named(devfreq_boost_duration, devfreq_boost_duration, uint, 0644);

unsigned int devfreq_wake_boost_duration = CONFIG_DEVFREQ_WAKE_BOOST_DURATION_MS;
module_param_named(devfreq_wake_boost_duration, devfreq_wake_boost_duration, uint, 0644);

unsigned long devfreq_boost_freq = CONFIG_DEVFREQ_MSM_CPUBW_BOOST_FREQ;
module_param_named(devfreq_boost_freq, devfreq_boost_freq, ulong, 0644);

struct boost_dev {
	struct devfreq *df;
	struct delayed_work input_unboost;
	struct delayed_work max_unboost;
	wait_queue_head_t boost_waitq;
	atomic_long_t input_boost_expires;
	atomic_long_t max_boost_expires;
	unsigned long state;
};

struct df_boost_drv {
	struct boost_dev devices[DEVFREQ_MAX];
	struct notifier_block msm_drm_notif;
};

static void devfreq_input_unboost(struct work_struct *work);
static void devfreq_max_unboost(struct work_struct *work);

#define BOOST_DEV_INIT(b, dev) .devices[dev] = {				\
	.input_unboost =							\
		__DELAYED_WORK_INITIALIZER((b).devices[dev].input_unboost,	\
					   devfreq_input_unboost, 0),		\
	.max_unboost =								\
		__DELAYED_WORK_INITIALIZER((b).devices[dev].max_unboost,	\
					   devfreq_max_unboost, 0),		\
	.boost_waitq =								\
		__WAIT_QUEUE_HEAD_INITIALIZER((b).devices[dev].boost_waitq)	\
}

static struct df_boost_drv df_boost_drv_g __read_mostly = {
	BOOST_DEV_INIT(df_boost_drv_g, DEVFREQ_MSM_CPUBW)
};

static void __devfreq_boost_kick_for(struct boost_dev *b,
				     unsigned int duration_ms,
				     bool bypass_kprofiles)
{
	unsigned long boost_jiffies = msecs_to_jiffies(duration_ms);
	unsigned long curr_expires, new_expires;

	if (!READ_ONCE(b->df) || !devfreq_boost_enabled || test_bit(SCREEN_OFF, &b->state))
		return;

#ifdef CONFIG_KPROFILES
	/* Skip input boost in battery saver profile for maximum SOT */
	if (!bypass_kprofiles && kp_active_mode() == 1)
		return;
#endif

	do {
		curr_expires = atomic_long_read(&b->input_boost_expires);
		new_expires = jiffies + boost_jiffies;

		/* Don't let a shorter touch boost trim an active deep-sleep floor */
		if (test_bit(INPUT_BOOST, &b->state) &&
		    time_after(curr_expires, new_expires))
			return;
	} while (atomic_long_cmpxchg(&b->input_boost_expires, curr_expires,
				     new_expires) != curr_expires);

	set_bit(INPUT_BOOST, &b->state);
	if (!mod_delayed_work(system_unbound_wq, &b->input_unboost,
			      boost_jiffies)) {
		/* Set the bit again in case we raced with the unboost worker */
		set_bit(INPUT_BOOST, &b->state);
		wake_up(&b->boost_waitq);
	}
}

static void __devfreq_boost_kick(struct boost_dev *b)
{
	__devfreq_boost_kick_for(b, devfreq_boost_duration, false);
}

void devfreq_boost_kick(enum df_device device)
{
	struct df_boost_drv *d = &df_boost_drv_g;

	if (device < DEVFREQ_MAX)
		__devfreq_boost_kick(d->devices + device);
}
EXPORT_SYMBOL(devfreq_boost_kick);

static void __devfreq_boost_kick_max(struct boost_dev *b, unsigned int duration_ms)
{
	unsigned long boost_jiffies = msecs_to_jiffies(duration_ms);
	unsigned long curr_expires, new_expires;

	if (!READ_ONCE(b->df) || !devfreq_boost_enabled || test_bit(SCREEN_OFF, &b->state))
		return;

	do {
		curr_expires = atomic_long_read(&b->max_boost_expires);
		new_expires = jiffies + boost_jiffies;

		/* Skip this boost if there's a longer boost in effect */
		if (time_after(curr_expires, new_expires))
			return;
	} while (atomic_long_cmpxchg(&b->max_boost_expires, curr_expires,
				     new_expires) != curr_expires);

	set_bit(MAX_BOOST, &b->state);
	if (!mod_delayed_work(system_unbound_wq, &b->max_unboost,
			      boost_jiffies)) {
		/* Set the bit again in case we raced with the unboost worker */
		set_bit(MAX_BOOST, &b->state);
		wake_up(&b->boost_waitq);
	}
}

void devfreq_boost_kick_max(enum df_device device, unsigned int duration_ms)
{
	struct df_boost_drv *d = &df_boost_drv_g;

	if (device < DEVFREQ_MAX)
		__devfreq_boost_kick_max(d->devices + device, duration_ms);
}
EXPORT_SYMBOL(devfreq_boost_kick_max);

void devfreq_register_boost_device(enum df_device device, struct devfreq *df)
{
	struct df_boost_drv *d = &df_boost_drv_g;
	struct boost_dev *b;

	if (device >= DEVFREQ_MAX || !df)
		return;

	df->is_boost_device = true;
	b = d->devices + device;
	WRITE_ONCE(b->df, df);
	pr_info("Registered boost device %d for %s\n", device,
		df->dev.parent ? dev_name(df->dev.parent) : "devfreq");
}
EXPORT_SYMBOL(devfreq_register_boost_device);

static void devfreq_input_unboost(struct work_struct *work)
{
	struct boost_dev *b = container_of(to_delayed_work(work),
					   typeof(*b), input_unboost);

	clear_bit(INPUT_BOOST, &b->state);
	atomic_long_set(&b->input_boost_expires, jiffies);
	wake_up(&b->boost_waitq);
}

static void devfreq_max_unboost(struct work_struct *work)
{
	struct boost_dev *b = container_of(to_delayed_work(work),
					   typeof(*b), max_unboost);

	clear_bit(MAX_BOOST, &b->state);
	wake_up(&b->boost_waitq);
}

static void devfreq_update_boosts(struct boost_dev *b, unsigned long state)
{
	struct devfreq *df = b->df;
	unsigned long min_floor;

	if (!df)
		return;

	min_floor = (df->profile && df->profile->freq_table) ? df->profile->freq_table[0] : 0;

	mutex_lock(&df->lock);
	if (test_bit(SCREEN_OFF, &state) || !devfreq_boost_enabled) {
		df->min_freq = min_floor;
		df->max_boost = false;
	} else {
		df->min_freq = test_bit(INPUT_BOOST, &state) ?
			       min(devfreq_boost_freq, df->max_freq ? df->max_freq : ULONG_MAX) :
			       min_floor;
		df->max_boost = test_bit(MAX_BOOST, &state);
	}
	update_devfreq(df);
	mutex_unlock(&df->lock);
}

static int devfreq_boost_thread(void *data)
{
	static const struct sched_param sched_max_rt_prio = {
		.sched_priority = MAX_RT_PRIO - 1
	};
	struct boost_dev *b = data;
	unsigned long old_state = 0;

	sched_setscheduler_nocheck(current, SCHED_FIFO, &sched_max_rt_prio);

	while (!kthread_should_stop()) {
		unsigned long curr_state;

		wait_event_interruptible(b->boost_waitq,
			(curr_state = READ_ONCE(b->state)) != old_state ||
			kthread_should_stop());

		if (kthread_should_stop())
			break;

		old_state = curr_state;
		devfreq_update_boosts(b, curr_state);
	}

	return 0;
}

#define DEVFREQ_NORMAL_WAKE_BOOST_MS 60
#define DEVFREQ_WAKE_THRESHOLD_NS (10ULL * NSEC_PER_SEC)
#define DEVFREQ_DEEP_SLEEP_THRESHOLD_NS (60ULL * NSEC_PER_SEC)
#define DEVFREQ_DEEP_SLEEP_FLOOR_MS 350

static u64 sleep_offset_at_off;
static unsigned int active_wake_dur_ms = DEVFREQ_NORMAL_WAKE_BOOST_MS;

static int msm_drm_notifier_cb(struct notifier_block *nb, unsigned long action,
			       void *data)
{
	struct df_boost_drv *d = container_of(nb, typeof(*d), msm_drm_notif);
	struct msm_drm_notifier *evdata = data;
	bool deep_sleep_wake = false;
	int i, *blank;

	if (action != MSM_DRM_EARLY_EVENT_BLANK && action != MSM_DRM_EVENT_BLANK)
		return NOTIFY_OK;

	if (!evdata || !evdata->data)
		return NOTIFY_OK;

	blank = evdata->data;

	if (*blank == MSM_DRM_BLANK_UNBLANK) {
		if (test_bit(SCREEN_OFF, &d->devices[0].state)) {
			u64 now_off = ktime_get_boottime_ns() - ktime_get_ns();
			u64 slept_ns = (now_off > sleep_offset_at_off) ?
				       (now_off - sleep_offset_at_off) : 0;

			active_wake_dur_ms = (slept_ns >= DEVFREQ_WAKE_THRESHOLD_NS) ?
					     devfreq_wake_boost_duration :
					     DEVFREQ_NORMAL_WAKE_BOOST_MS;
			deep_sleep_wake =
				(slept_ns >= DEVFREQ_DEEP_SLEEP_THRESHOLD_NS);
		}
	} else if (*blank == MSM_DRM_BLANK_POWERDOWN) {
		if (!test_bit(SCREEN_OFF, &d->devices[0].state))
			sleep_offset_at_off =
				ktime_get_boottime_ns() - ktime_get_ns();
	}

	for (i = 0; i < DEVFREQ_MAX; i++) {
		struct boost_dev *b = d->devices + i;

		if (*blank == MSM_DRM_BLANK_UNBLANK) {
			clear_bit(SCREEN_OFF, &b->state);
			__devfreq_boost_kick_max(b, active_wake_dur_ms);
			if (deep_sleep_wake)
				__devfreq_boost_kick_for(b,
						DEVFREQ_DEEP_SLEEP_FLOOR_MS,
						true);
		} else if (*blank == MSM_DRM_BLANK_POWERDOWN) {
			set_bit(SCREEN_OFF, &b->state);
			wake_up(&b->boost_waitq);
		}
	}

	return NOTIFY_OK;
}

static u64 last_input_jiffies;

static void devfreq_boost_input_event(struct input_handle *handle,
				      unsigned int type, unsigned int code,
				      int value)
{
	struct df_boost_drv *d = handle->handler->private;
	int i;

	WRITE_ONCE(last_input_jiffies, get_jiffies_64());
	for (i = 0; i < DEVFREQ_MAX; i++)
		__devfreq_boost_kick(d->devices + i);
}

bool devfreq_boost_within_input(unsigned int window_ms)
{
	u64 last = READ_ONCE(last_input_jiffies);

	if (!last)
		return false;

	return time_before64(get_jiffies_64(),
			     last + msecs_to_jiffies(window_ms));
}
EXPORT_SYMBOL(devfreq_boost_within_input);

static int devfreq_boost_input_connect(struct input_handler *handler,
				       struct input_dev *dev,
				       const struct input_device_id *id)
{
	struct input_handle *handle;
	int ret;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;

	handle->dev = dev;
	handle->handler = handler;
	handle->name = "devfreq_boost_handle";

	ret = input_register_handle(handle);
	if (ret)
		goto free_handle;

	ret = input_open_device(handle);
	if (ret)
		goto unregister_handle;

	return 0;

unregister_handle:
	input_unregister_handle(handle);
free_handle:
	kfree(handle);
	return ret;
}

static void devfreq_boost_input_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
}

static const struct input_device_id devfreq_boost_ids[] = {
	/* Multi-touch touchscreen */
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT |
			INPUT_DEVICE_ID_MATCH_ABSBIT,
		.evbit = { BIT_MASK(EV_ABS) },
		.absbit = { [BIT_WORD(ABS_MT_POSITION_X)] =
			BIT_MASK(ABS_MT_POSITION_X) |
			BIT_MASK(ABS_MT_POSITION_Y) }
	},
	/* Touchpad */
	{
		.flags = INPUT_DEVICE_ID_MATCH_KEYBIT |
			INPUT_DEVICE_ID_MATCH_ABSBIT,
		.keybit = { [BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH) },
		.absbit = { [BIT_WORD(ABS_X)] =
			BIT_MASK(ABS_X) | BIT_MASK(ABS_Y) }
	},
	/* Keypad */
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT,
		.evbit = { BIT_MASK(EV_KEY) }
	},
	{ }
};

static struct input_handler devfreq_boost_input_handler = {
	.event		= devfreq_boost_input_event,
	.connect	= devfreq_boost_input_connect,
	.disconnect	= devfreq_boost_input_disconnect,
	.name		= "devfreq_boost_handler",
	.id_table	= devfreq_boost_ids
};

static int __init devfreq_boost_init(void)
{
	struct df_boost_drv *d = &df_boost_drv_g;
	struct task_struct *thread[DEVFREQ_MAX];
	int i, ret;

	for (i = 0; i < DEVFREQ_MAX; i++) {
		struct boost_dev *b = d->devices + i;

		thread[i] = kthread_run(devfreq_boost_thread, b,
					"devfreq_boostd/%d", i);
		if (IS_ERR(thread[i])) {
			ret = PTR_ERR(thread[i]);
			pr_err("Failed to create kthread, err: %d\n", ret);
			goto stop_kthreads;
		}
	}

	devfreq_boost_input_handler.private = d;
	ret = input_register_handler(&devfreq_boost_input_handler);
	if (ret) {
		pr_err("Failed to register input handler, err: %d\n", ret);
		goto stop_kthreads;
	}

	d->msm_drm_notif.notifier_call = msm_drm_notifier_cb;
	d->msm_drm_notif.priority = INT_MAX;
	ret = msm_drm_register_client(&d->msm_drm_notif);
	if (ret) {
		pr_err("Failed to register display notifier, err: %d\n", ret);
		goto unregister_handler;
	}

	pr_info("Devfreq memory bus touch booster initialized (freq: %lu MB/s, duration: %u ms)\n",
		devfreq_boost_freq, devfreq_boost_duration);
	return 0;

unregister_handler:
	input_unregister_handler(&devfreq_boost_input_handler);
stop_kthreads:
	while (i--)
		kthread_stop(thread[i]);
	return ret;
}
late_initcall(devfreq_boost_init);

MODULE_AUTHOR("Sultan Alsawaf <sultan@kerneltoast.com>");
MODULE_AUTHOR("Kiran_Embedded (AETHER Kernel Project)");
MODULE_DESCRIPTION("Devfreq memory bus touch booster driver");
MODULE_LICENSE("GPL v2");
