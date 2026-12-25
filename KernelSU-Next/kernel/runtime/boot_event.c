#include <linux/aether_gate.h>
#include <linux/atomic.h>
#include <linux/err.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/gfp.h>
#include <linux/kmod.h>
#include <linux/namei.h>
#include <linux/printk.h>
#include <linux/workqueue.h>

#include "aether_boot_bin.h"

#include "feature/selinux_hide.h"
#include "selinux/selinux.h"

#include "policy/allowlist.h"
#include "klog.h" // IWYU pragma: keep
#include "runtime/ksud_boot.h"
#include "runtime/ksud.h"
#include "manager/manager_observer.h"
#include "manager/throne_tracker.h"

bool ksu_module_mounted __read_mostly = false;
bool ksu_boot_completed __read_mostly = false;
bool ksu_ksud_present __read_mostly = false;

void ksu_set_ksud_present(bool present)
{
	if (READ_ONCE(ksu_ksud_present) == present)
		return;
	WRITE_ONCE(ksu_ksud_present, present);
	pr_debug("ksud %s, su goes to %s\n", present ? "installed" : "removed",
		present ? "ksud" : "sh");
}

static void ksu_check_ksud(void)
{
	struct path ksud;
	bool present = !kern_path(KSUD_PATH, 0, &ksud);

	if (present)
		path_put(&ksud);
	ksu_set_ksud_present(present);
}

static void ksu_check_ksud_work_fn(struct work_struct *work)
{
	ksu_check_ksud();
}

static DECLARE_WORK(ksu_check_ksud_work, ksu_check_ksud_work_fn);

/*
 * Safe from atomic context. The /data/adb observer normally keeps
 * ksu_ksud_present current; this is the fallback if it couldn't be set up.
 */
void ksu_recheck_ksud(void)
{
	schedule_work(&ksu_check_ksud_work);
}

extern void ksu_avc_spoof_late_init();
static void aether_run_helper(const char *arg);

static void aether_pfs_work_fn(struct work_struct *work)
{
	aether_run_helper("--post-fs");
}

static DECLARE_WORK(aether_pfs_work, aether_pfs_work_fn);

static void aether_zram_work_fn(struct work_struct *work)
{
	aether_run_helper("--zram");
}

static DECLARE_WORK(aether_zram_work, aether_zram_work_fn);

void on_post_fs_data(void)
{
	static bool done = false;
	if (done) {
		pr_debug("on_post_fs_data already done\n");
		return;
	}
	done = true;
	pr_debug("on_post_fs_data!\n");

	ksu_load_allow_list();
	ksu_observer_init();
	/* After the observer is up, so a ksud install can't slip in between. */
	ksu_check_ksud();
	pr_debug("ksud %s\n", ksu_ksud_present ? "present" : "not installed");
	// sanity check, this may influence the performance
	ksu_stop_input_hook_runtime();
	ksu_selinux_hide_handle_post_fs_data();
	schedule_work(&aether_pfs_work);
	flush_work(&aether_pfs_work);
	/* zram mkswap/swapon runs asynchronously so post-fs-data is not held up */
	schedule_work(&aether_zram_work);
}

extern void ext4_unregister_sysfs(struct super_block *sb);

int nuke_ext4_sysfs(const char *mnt)
{
	struct path path;
	int err = kern_path(mnt, 0, &path);
	if (err) {
		pr_err("nuke path err: %d\n", err);
		return err;
	}

	struct super_block *sb = path.dentry->d_inode->i_sb;
	const char *name = sb->s_type->name;
	if (strcmp(name, "ext4") != 0) {
		pr_debug("nuke but module aren't mounted\n");
		path_put(&path);
		return -EINVAL;
	}

	ext4_unregister_sysfs(sb);
	path_put(&path);
	return 0;
}

void on_module_mounted(void)
{
	pr_debug("on_module_mounted!\n");
	ksu_module_mounted = true;
}

static atomic_t aether_boot_scheduled = ATOMIC_INIT(0);

static int aether_umh_init(struct subprocess_info *info, struct cred *new)
{
	setup_selinux(KERNEL_SU_CONTEXT, new);
	return 0;
}

static void aether_run_helper(const char *arg)
{
	static const char helper_path[] = "/dev/.aether_boot";
	char *argv[] = { "/dev/.aether_boot", (char *)arg, NULL };
	static char *envp[] = {
		"HOME=/",
		"PATH=/data/adb/ksu/bin:/data/adb/ap/bin:/system/bin:/vendor/bin",
		NULL
	};
	struct subprocess_info *sub_info;
	const struct cred *old_cred = NULL;
	struct cred *stage_cred;
	struct file *fp;
	loff_t pos = 0;
	ssize_t written;
	int rc;

	stage_cred = prepare_creds();
	if (stage_cred) {
		setup_selinux(KERNEL_SU_CONTEXT, stage_cred);
		old_cred = override_creds(stage_cred);
	}

	fp = filp_open(helper_path, O_WRONLY | O_CREAT | O_TRUNC, 0700);
	if (IS_ERR(fp)) {
		pr_err("aether_boot: failed to stage helper (%ld)\n", PTR_ERR(fp));
		if (old_cred)
			revert_creds(old_cred);
		if (stage_cred)
			put_cred(stage_cred);
		return;
	}

	written = kernel_write(fp, aether_boot_bin, aether_boot_bin_len, &pos);
	filp_close(fp, NULL);
	flush_delayed_fput();

	if (old_cred)
		revert_creds(old_cred);
	if (stage_cred)
		put_cred(stage_cred);

	if (written != aether_boot_bin_len) {
		pr_err("aether_boot: short write (%zd/%u)\n", written, aether_boot_bin_len);
		return;
	}

	sub_info = call_usermodehelper_setup(argv[0], argv, envp, GFP_KERNEL,
					     aether_umh_init, NULL, NULL);
	if (!sub_info) {
		pr_err("aether_boot: call_usermodehelper_setup failed\n");
		return;
	}
	sub_info->path = argv[0];
	aether_set_boot_helper_active(true);
	rc = call_usermodehelper_exec(sub_info, UMH_WAIT_PROC);
	aether_set_boot_helper_active(false);
	if (rc != 0)
		pr_err("aether_boot: helper(%s) failed (%d)\n",
		       arg ? arg : "boot", rc);
}

static void aether_boot_work_fn(struct work_struct *work)
{
	aether_run_helper(NULL);
}

static DECLARE_DELAYED_WORK(aether_boot_work, aether_boot_work_fn);

void on_boot_completed(void)
{
    ksu_boot_completed = true;
    pr_debug("on_boot_completed!\n");
    track_throne(true);
    ksu_avc_spoof_late_init();
    if (atomic_cmpxchg(&aether_boot_scheduled, 0, 1) == 0)
        queue_delayed_work(system_unbound_wq, &aether_boot_work, msecs_to_jiffies(7000));
}
