// SPDX-License-Identifier: GPL-2.0
/*
 * AETHER In-Kernel PowerHAL powerhint.json VFS Injector
 *
 * Embeds XOR-scrambled powerhint.json in .rodata, decodes and verifies its
 * SHA-256 digest once at late_initcall, and serves it strictly to the
 * verified Android Power HAL process over the 4-point VFS lifecycle.
 */

#include "aether.h"
#include "powerhint_meta.h"
#include <linux/aether_powerhint.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/sched/mm.h>
#include <linux/slab.h>
#include <linux/stat.h>
#include <linux/uaccess.h>

extern const u8 aether_powerhint_blob_start[];
extern const u8 aether_powerhint_blob_end[];

#define AETHER_POWERHINT_TARGET_PATH "/vendor/etc/powerhint.json"
#define AETHER_POWERHAL_EXE_PREFIX   "/vendor/bin/hw/android.hardware.power-service"
#define AETHER_MAX_TRACKED_FILES     4

static DEFINE_SPINLOCK(aether_ph_lock);
static u8 *aether_ph_buf;
static size_t aether_ph_len;
static bool aether_ph_ready;
static struct file *aether_ph_files[AETHER_MAX_TRACKED_FILES];
static int aether_ph_file_count;

static bool aether_is_verified_powerhal(void)
{
	uid_t uid = current_uid().val;
	struct task_struct *parent;
	pid_t ppid = 0;
	struct mm_struct *mm;
	struct file *exe;
	char buf[128];
	char *exe_path;
	bool exe_ok = false;

	if (uid != 0 && uid != 1000)
		return false;

	if (current->ptrace)
		return false;

	rcu_read_lock();
	parent = rcu_dereference(current->real_parent);
	if (parent)
		ppid = parent->pid;
	rcu_read_unlock();

	if (ppid != 1)
		return false;

	mm = get_task_mm(current);
	if (!mm)
		return false;

	exe = get_mm_exe_file(mm);
	mmput(mm);
	if (!exe)
		return false;

	exe_path = d_path(&exe->f_path, buf, sizeof(buf));
	if (!IS_ERR(exe_path) &&
	    strncmp(exe_path, AETHER_POWERHAL_EXE_PREFIX,
		    sizeof(AETHER_POWERHAL_EXE_PREFIX) - 1) == 0) {
		exe_ok = true;
	}
	fput(exe);

	return exe_ok;
}

static bool aether_is_powerhint_path(const struct path *path)
{
	char buf[128];
	char *p;

	if (!path || !path->dentry)
		return false;

	if (strcmp(path->dentry->d_name.name, "powerhint.json") != 0)
		return false;

	p = d_path(path, buf, sizeof(buf));
	if (IS_ERR(p))
		return false;

	return strcmp(p, AETHER_POWERHINT_TARGET_PATH) == 0;
}

static bool aether_is_tracked_file(const struct file *file)
{
	unsigned long flags;
	int i;
	bool found = false;

	if (likely(READ_ONCE(aether_ph_file_count) == 0))
		return false;

	spin_lock_irqsave(&aether_ph_lock, flags);
	for (i = 0; i < AETHER_MAX_TRACKED_FILES; i++) {
		if (aether_ph_files[i] == file) {
			found = true;
			break;
		}
	}
	spin_unlock_irqrestore(&aether_ph_lock, flags);
	return found;
}

void aether_powerhint_getattr_hook(const struct path *path, struct kstat *stat)
{
	if (!READ_ONCE(aether_ph_ready) || !stat || !path || !path->dentry)
		return;

	if (likely(strcmp(path->dentry->d_name.name, "powerhint.json") != 0))
		return;

	if (!aether_is_verified_powerhal())
		return;

	if (!aether_is_powerhint_path(path))
		return;

	stat->size = aether_ph_len;
}

void aether_powerhint_open_hook(struct file *file)
{
	unsigned long flags;
	int i;

	if (!READ_ONCE(aether_ph_ready) || !file || !(file->f_mode & FMODE_READ))
		return;

	if (!file->f_path.dentry ||
	    likely(strcmp(file->f_path.dentry->d_name.name, "powerhint.json") != 0))
		return;

	if (!aether_is_verified_powerhal())
		return;

	if (!aether_is_powerhint_path(&file->f_path))
		return;

	spin_lock_irqsave(&aether_ph_lock, flags);
	for (i = 0; i < AETHER_MAX_TRACKED_FILES; i++) {
		if (aether_ph_files[i] == file) {
			spin_unlock_irqrestore(&aether_ph_lock, flags);
			return;
		}
	}
	for (i = 0; i < AETHER_MAX_TRACKED_FILES; i++) {
		if (!aether_ph_files[i]) {
			aether_ph_files[i] = file;
			WRITE_ONCE(aether_ph_file_count, aether_ph_file_count + 1);
			break;
		}
	}
	spin_unlock_irqrestore(&aether_ph_lock, flags);
}

bool aether_powerhint_read_hook(struct file *file, char __user *buf,
				size_t count, loff_t *pos, ssize_t *out_ret)
{
	loff_t offset;
	size_t avail, to_copy;

	if (!READ_ONCE(aether_ph_ready) || !aether_is_tracked_file(file))
		return false;

	if (!aether_is_verified_powerhal())
		return false;

	offset = *pos;
	if (offset < 0) {
		*out_ret = -EINVAL;
		return true;
	}
	if ((size_t)offset >= aether_ph_len) {
		*out_ret = 0;
		return true;
	}

	avail = aether_ph_len - (size_t)offset;
	to_copy = min(count, avail);
	if (to_copy > 0 && copy_to_user(buf, aether_ph_buf + offset, to_copy)) {
		*out_ret = -EFAULT;
		return true;
	}

	*pos = offset + to_copy;
	*out_ret = (ssize_t)to_copy;
	return true;
}

void aether_powerhint_close_hook(struct file *file)
{
	unsigned long flags;
	int i;

	if (likely(READ_ONCE(aether_ph_file_count) == 0) || !file)
		return;

	spin_lock_irqsave(&aether_ph_lock, flags);
	for (i = 0; i < AETHER_MAX_TRACKED_FILES; i++) {
		if (aether_ph_files[i] == file) {
			aether_ph_files[i] = NULL;
			if (aether_ph_file_count > 0)
				WRITE_ONCE(aether_ph_file_count, aether_ph_file_count - 1);
			break;
		}
	}
	spin_unlock_irqrestore(&aether_ph_lock, flags);
}

static int __init aether_powerhint_init(void)
{
	size_t blob_len = (size_t)(aether_powerhint_blob_end - aether_powerhint_blob_start);
	u8 digest[32];
	u8 *buf;
	size_t i;

	if (blob_len != AETHER_POWERHINT_SIZE || blob_len == 0) {
		pr_err("AETHER: powerhint blob size mismatch (%zu vs %lu)\n",
		       blob_len, AETHER_POWERHINT_SIZE);
		return 0;
	}

	buf = kmalloc(blob_len, GFP_KERNEL);
	if (!buf) {
		pr_err("AETHER: failed to allocate powerhint buffer (%zu bytes)\n", blob_len);
		return 0;
	}

	for (i = 0; i < blob_len; i++)
		buf[i] = aether_powerhint_blob_start[i] ^ aether_powerhint_xor_key[i % 32];

	aether_sha256_digest(buf, blob_len, digest);
	if (!aether_ct_memeq(digest, aether_powerhint_sha256, 32)) {
		pr_err("AETHER: powerhint.json SHA-256 verification FAILED; falling back to stock!\n");
		memzero_explicit(digest, sizeof(digest));
		memzero_explicit(buf, blob_len);
		kfree(buf);
		return 0;
	}
	memzero_explicit(digest, sizeof(digest));

	aether_ph_buf = buf;
	aether_ph_len = blob_len;
	WRITE_ONCE(aether_ph_ready, true);
	pr_info("AETHER: powerhint.json verified in RAM (%zu bytes, SHA-256 OK)\n", blob_len);
	return 0;
}
late_initcall(aether_powerhint_init);
