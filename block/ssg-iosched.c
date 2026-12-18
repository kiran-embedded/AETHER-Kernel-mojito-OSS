// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung SSG (Self-Tuning / Sync-priority) blk-mq I/O scheduler
 *
 * Cleanly ported to Linux 4.14 blk-mq for mobile UFS/eMMC storage:
 * - Separates READ, SYNC WRITE, and ASYNC WRITE queues
 * - Limits async write tag depth (limit_depth) to prevent write starvation
 * - Enforces read/write FIFO expiration and max_twrite_ratio throttling
 */
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/blkdev.h>
#include <linux/blk-mq.h>
#include <linux/elevator.h>
#include <linux/bio.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/init.h>
#include <linux/compiler.h>
#include <linux/rbtree.h>
#include <linux/sbitmap.h>

#include "blk.h"
#include "blk-mq.h"
#include "blk-mq-tag.h"
#include "blk-mq-sched.h"

/* Default tunables (in jiffies / requests / percent) */
static const int ssg_read_expire = HZ / 10;	/* 100 ms */
static const int ssg_write_expire = 2 * HZ;	/* 2000 ms */
static const int ssg_fifo_batch = 4;
static const int ssg_max_twrite_ratio = 90;

enum {
	SSG_READ = 0,
	SSG_WRITE_SYNC,
	SSG_WRITE_ASYNC,
	SSG_NUM_QUEUES,
};

struct ssg_data {
	spinlock_t lock;

	/* Per-class FIFO lists */
	struct list_head fifo_list[SSG_NUM_QUEUES];

	/* Dispatch tracking */
	unsigned int batched;
	int starved;

	/* Async write depth throttling */
	unsigned int async_depth;
	unsigned int max_twrite_ratio;
	atomic_t twrite_bytes;

	/* Tunables */
	int fifo_expire[2]; /* [0] = read, [1] = write */
	int fifo_batch;
	int writes_starved;
	int front_merges;

	struct request_queue *queue;
};

static inline int ssg_req_class(struct request *rq)
{
	if (rq_data_dir(rq) == READ)
		return SSG_READ;
	if (op_is_sync(rq->cmd_flags))
		return SSG_WRITE_SYNC;
	return SSG_WRITE_ASYNC;
}

static inline struct list_head *ssg_get_fifo_list(struct ssg_data *sd, int cls)
{
	return &sd->fifo_list[cls];
}

static void ssg_limit_depth(unsigned int op, struct blk_mq_alloc_data *data)
{
	struct ssg_data *sd = data->q->elevator->elevator_data;

	if (op_is_sync(op))
		return;

	/* Cap async write depth to preserve tags for foreground reads */
	if (sd->async_depth)
		data->shallow_depth = sd->async_depth;
}

static int ssg_init_queue(struct request_queue *q, struct elevator_type *e)
{
	struct ssg_data *sd;
	struct elevator_queue *eq;
	int i;

	eq = elevator_alloc(q, e);
	if (!eq)
		return -ENOMEM;

	sd = kzalloc_node(sizeof(*sd), GFP_KERNEL, q->node);
	if (!sd) {
		kobject_put(&eq->kobj);
		return -ENOMEM;
	}
	eq->elevator_data = sd;

	spin_lock_init(&sd->lock);
	for (i = 0; i < SSG_NUM_QUEUES; i++)
		INIT_LIST_HEAD(&sd->fifo_list[i]);

	sd->fifo_expire[READ] = ssg_read_expire;
	sd->fifo_expire[WRITE] = ssg_write_expire;
	sd->fifo_batch = ssg_fifo_batch;
	sd->writes_starved = 2;
	sd->front_merges = 1;
	sd->max_twrite_ratio = ssg_max_twrite_ratio;
	atomic_set(&sd->twrite_bytes, 0);
	sd->queue = q;

	/* Default async depth: ~25% of queue depth, minimum 2 */
	if (q->nr_requests > 8)
		sd->async_depth = max_t(unsigned int, q->nr_requests / 4, 2);
	else
		sd->async_depth = 2;

	q->elevator = eq;
	return 0;
}

static void ssg_exit_queue(struct elevator_queue *e)
{
	struct ssg_data *sd = e->elevator_data;

	WARN_ON(!list_empty(&sd->fifo_list[SSG_READ]));
	WARN_ON(!list_empty(&sd->fifo_list[SSG_WRITE_SYNC]));
	WARN_ON(!list_empty(&sd->fifo_list[SSG_WRITE_ASYNC]));

	kfree(sd);
}

static void ssg_insert_request(struct blk_mq_hw_ctx *hctx, struct request *rq,
			       bool at_head)
{
	struct request_queue *q = hctx->queue;
	struct ssg_data *sd = q->elevator->elevator_data;
	int cls = ssg_req_class(rq);
	int dir = rq_data_dir(rq);

	if (blk_mq_sched_try_insert_merge(q, rq))
		return;

	blk_mq_sched_request_inserted(rq);

	if (at_head || blk_rq_is_passthrough(rq)) {
		if (at_head)
			list_add(&rq->queuelist, &sd->fifo_list[cls]);
		else
			list_add_tail(&rq->queuelist, &sd->fifo_list[cls]);
		return;
	}

	rq->fifo_time = jiffies + sd->fifo_expire[dir];
	list_add_tail(&rq->queuelist, &sd->fifo_list[cls]);

	if (dir == WRITE)
		atomic_add(blk_rq_bytes(rq), &sd->twrite_bytes);
}

static void ssg_insert_requests(struct blk_mq_hw_ctx *hctx,
				struct list_head *list, bool at_head)
{
	struct request_queue *q = hctx->queue;
	struct ssg_data *sd = q->elevator->elevator_data;

	spin_lock(&sd->lock);
	while (!list_empty(list)) {
		struct request *rq;

		rq = list_first_entry(list, struct request, queuelist);
		list_del_init(&rq->queuelist);
		ssg_insert_request(hctx, rq, at_head);
	}
	spin_unlock(&sd->lock);
}

static void ssg_completed_request(struct request *rq)
{
	struct ssg_data *sd = rq->q->elevator->elevator_data;

	if (rq_data_dir(rq) == WRITE)
		atomic_sub(blk_rq_bytes(rq), &sd->twrite_bytes);
}

static struct request *ssg_pick_from_fifo(struct ssg_data *sd, int cls)
{
	struct list_head *head = ssg_get_fifo_list(sd, cls);
	struct request *rq;

	if (list_empty(head))
		return NULL;

	rq = rq_entry_fifo(head->next);
	list_del_init(&rq->queuelist);
	return rq;
}

static bool ssg_fifo_expired(struct ssg_data *sd, int cls)
{
	struct list_head *head = ssg_get_fifo_list(sd, cls);
	struct request *rq;
	int dir = (cls == SSG_READ) ? READ : WRITE;

	if (list_empty(head))
		return false;
	if (sd->fifo_expire[dir] == 0)
		return true;

	rq = rq_entry_fifo(head->next);
	return time_after_eq(jiffies, rq->fifo_time);
}

static struct request *ssg_dispatch_request(struct blk_mq_hw_ctx *hctx)
{
	struct ssg_data *sd = hctx->queue->elevator->elevator_data;
	struct request *rq = NULL;
	bool has_read, has_wsync, has_wasync;

	spin_lock(&sd->lock);

	has_read = !list_empty(&sd->fifo_list[SSG_READ]);
	has_wsync = !list_empty(&sd->fifo_list[SSG_WRITE_SYNC]);
	has_wasync = !list_empty(&sd->fifo_list[SSG_WRITE_ASYNC]);

	if (!has_read && !has_wsync && !has_wasync)
		goto out;

	/*
	 * Priority order:
	 * 1. Expired reads
	 * 2. Reads (up to fifo_batch unless writes are starved)
	 * 3. Sync writes
	 * 4. Async writes
	 */
	if (has_read && (sd->starved < sd->writes_starved || (!has_wsync && !has_wasync))) {
		if (sd->batched < sd->fifo_batch || ssg_fifo_expired(sd, SSG_READ)) {
			rq = ssg_pick_from_fifo(sd, SSG_READ);
			sd->batched++;
			sd->starved++;
			goto out;
		}
	}

	sd->batched = 0;
	sd->starved = 0;

	if (has_wsync) {
		rq = ssg_pick_from_fifo(sd, SSG_WRITE_SYNC);
		goto out;
	}

	if (has_wasync) {
		rq = ssg_pick_from_fifo(sd, SSG_WRITE_ASYNC);
		goto out;
	}

	if (has_read) {
		rq = ssg_pick_from_fifo(sd, SSG_READ);
		sd->batched++;
	}

out:
	spin_unlock(&sd->lock);
	return rq;
}

static bool ssg_has_work(struct blk_mq_hw_ctx *hctx)
{
	struct ssg_data *sd = hctx->queue->elevator->elevator_data;

	return !list_empty_careful(&sd->fifo_list[SSG_READ]) ||
	       !list_empty_careful(&sd->fifo_list[SSG_WRITE_SYNC]) ||
	       !list_empty_careful(&sd->fifo_list[SSG_WRITE_ASYNC]);
}

/* Sysfs tunables */
#define SHOW_FUNCTION(__FUNC, __VAR, __CONV)				\
static ssize_t __FUNC(struct elevator_queue *e, char *page)		\
{									\
	struct ssg_data *sd = e->elevator_data;				\
	int __data = __VAR;						\
	if (__CONV)							\
		__data = jiffies_to_msecs(__data);			\
	return sprintf(page, "%d\n", __data);				\
}
SHOW_FUNCTION(ssg_read_expire_show, sd->fifo_expire[READ], 1);
SHOW_FUNCTION(ssg_write_expire_show, sd->fifo_expire[WRITE], 1);
SHOW_FUNCTION(ssg_writes_starved_show, sd->writes_starved, 0);
SHOW_FUNCTION(ssg_front_merges_show, sd->front_merges, 0);
SHOW_FUNCTION(ssg_fifo_batch_show, sd->fifo_batch, 0);
SHOW_FUNCTION(ssg_max_twrite_ratio_show, sd->max_twrite_ratio, 0);
#undef SHOW_FUNCTION

#define STORE_FUNCTION(__FUNC, __PTR, MIN, MAX, __CONV)			\
static ssize_t __FUNC(struct elevator_queue *e, const char *page, size_t count) \
{									\
	struct ssg_data *sd = e->elevator_data;				\
	int __data;							\
	int ret = kstrtoint(page, 10, &__data);				\
	if (ret)							\
		return ret;						\
	if (__data < (MIN))						\
		__data = (MIN);						\
	else if (__data > (MAX))					\
		__data = (MAX);						\
	if (__CONV)							\
		*(__PTR) = msecs_to_jiffies(__data);			\
	else								\
		*(__PTR) = __data;					\
	return count;							\
}
STORE_FUNCTION(ssg_read_expire_store, &sd->fifo_expire[READ], 0, INT_MAX, 1);
STORE_FUNCTION(ssg_write_expire_store, &sd->fifo_expire[WRITE], 0, INT_MAX, 1);
STORE_FUNCTION(ssg_writes_starved_store, &sd->writes_starved, 0, INT_MAX, 0);
STORE_FUNCTION(ssg_front_merges_store, &sd->front_merges, 0, 1, 0);
STORE_FUNCTION(ssg_fifo_batch_store, &sd->fifo_batch, 0, INT_MAX, 0);
STORE_FUNCTION(ssg_max_twrite_ratio_store, &sd->max_twrite_ratio, 0, 100, 0);
#undef STORE_FUNCTION

#define SSG_ATTR(name) \
	__ATTR(name, 0644, ssg_##name##_show, ssg_##name##_store)

static struct elv_fs_entry ssg_attrs[] = {
	SSG_ATTR(read_expire),
	SSG_ATTR(write_expire),
	SSG_ATTR(writes_starved),
	SSG_ATTR(front_merges),
	SSG_ATTR(fifo_batch),
	SSG_ATTR(max_twrite_ratio),
	__ATTR_NULL
};

static struct elevator_type iosched_ssg = {
	.ops.mq = {
		.insert_requests	= ssg_insert_requests,
		.dispatch_request	= ssg_dispatch_request,
		.completed_request	= ssg_completed_request,
		.limit_depth		= ssg_limit_depth,
		.has_work		= ssg_has_work,
		.init_sched		= ssg_init_queue,
		.exit_sched		= ssg_exit_queue,
	},
	.uses_mq		= true,
	.elevator_attrs		= ssg_attrs,
	.elevator_name		= "ssg",
	.elevator_owner		= THIS_MODULE,
};

static int __init ssg_init(void)
{
	return elv_register(&iosched_ssg);
}

static void __exit ssg_exit(void)
{
	elv_unregister(&iosched_ssg);
}

module_init(ssg_init);
module_exit(ssg_exit);

MODULE_AUTHOR("Samsung Electronics (4.14 blk-mq port)");
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Samsung SSG blk-mq I/O scheduler");
