// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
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

/* Early init /system/build.prop VFS patcher for unified 12ms SF + ADPF */
static DEFINE_SPINLOCK(aether_bp_lock);
static struct file *aether_bp_done_file;
static const char aether_buildprop_patch[] =
	"\n"
	"debug.sf.late.sf.duration=12000000\n"
	"debug.sf.early.sf.duration=12000000\n"
	"debug.sf.earlyGl.sf.duration=12000000\n"
	"debug.sf.enable_adpf_cpu_hint=true\n"
	"debug.hwui.use_hint_manager=true\n";

struct aether_bp_repl {
	const char *from;
	const char *to;
	size_t len;
};

static const struct aether_bp_repl aether_bp_repls[] = {
	{ "debug.sf.early.sf.duration=16600000",   "debug.sf.early.sf.duration=12000000",   35 },
	{ "debug.sf.earlyGl.sf.duration=16600000", "debug.sf.earlyGl.sf.duration=12000000", 37 },
	{ "debug.sf.late.sf.duration=10500000",    "debug.sf.late.sf.duration=12000000",    34 },
};

static void aether_bp_patch_inplace(char __user *buf, ssize_t len)
{
	char *kbuf;
	int i, replaced = 0;

	if (len <= 0 || len > 65536)
		return;

	kbuf = kmalloc((size_t)len, GFP_KERNEL);
	if (!kbuf)
		return;

	if (copy_from_user(kbuf, buf, (size_t)len)) {
		kfree(kbuf);
		return;
	}

	for (i = 0; i < ARRAY_SIZE(aether_bp_repls); i++) {
		const struct aether_bp_repl *r = &aether_bp_repls[i];
		size_t off = 0;

		while (off + r->len <= (size_t)len) {
			if (memcmp(kbuf + off, r->from, r->len) == 0) {
				memcpy(kbuf + off, r->to, r->len);
				replaced++;
				off += r->len;
			} else {
				off++;
			}
		}
	}

	if (replaced > 0) {
		if (!copy_to_user(buf, kbuf, (size_t)len))
			pr_info("aether_sf: patched %d SF duration lines in /system/build.prop\n",
				replaced);
	}
	kfree(kbuf);
}

static bool aether_buildprop_eof_hook(struct file *file, char __user *buf,
				      size_t count, loff_t *pos,
				      ssize_t *out_ret)
{
	struct dentry *dentry, *parent;
	unsigned long flags;
	ssize_t ret;
	bool already_done;
	const size_t patch_len = sizeof(aether_buildprop_patch) - 1;

	if (likely(current->tgid != 1) || !file || !pos)
		return false;

	dentry = file->f_path.dentry;
	if (!dentry || dentry->d_name.len != 10 ||
	    memcmp(dentry->d_name.name, "build.prop", 10) != 0)
		return false;

	parent = dentry->d_parent;
	if (!parent || parent == dentry || parent->d_name.len != 6 ||
	    memcmp(parent->d_name.name, "system", 6) != 0)
		return false;

	/* Must be /system/build.prop (grandparent is root "/") */
	if (!parent->d_parent || parent->d_parent->d_parent != parent->d_parent)
		return false;

	ret = __vfs_read(file, buf, count, pos);
	if (ret > 0) {
		aether_bp_patch_inplace(buf, ret);
		*out_ret = ret;
		return true;
	}
	if (ret != 0 || *pos <= 0 || count < patch_len) {
		*out_ret = ret;
		return true;
	}

	spin_lock_irqsave(&aether_bp_lock, flags);
	already_done = (aether_bp_done_file == file);
	if (!already_done)
		aether_bp_done_file = file;
	spin_unlock_irqrestore(&aether_bp_lock, flags);

	if (already_done) {
		*out_ret = 0;
		return true;
	}

	if (copy_to_user(buf, aether_buildprop_patch, patch_len)) {
		*out_ret = -EFAULT;
		return true;
	}

	*pos += (loff_t)patch_len;
	*out_ret = (ssize_t)patch_len;
	pr_info("aether_sf: injected 12ms SF + ADPF EOF into /system/build.prop\n");
	return true;
}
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

	if (unlikely(current->tgid == 1) &&
	    aether_buildprop_eof_hook(file, buf, count, pos, out_ret))
		return true;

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

	if (unlikely(file && READ_ONCE(aether_bp_done_file) == file)) {
		spin_lock_irqsave(&aether_bp_lock, flags);
		if (aether_bp_done_file == file)
			aether_bp_done_file = NULL;
		spin_unlock_irqrestore(&aether_bp_lock, flags);
	}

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
