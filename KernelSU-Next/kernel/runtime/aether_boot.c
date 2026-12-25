// SPDX-License-Identifier: GPL-2.0
/*
 * aether_boot.c - Zero-libc, static arm64 native post-boot helper
 *
 * Executed asynchronously from KernelSU on_boot_completed() delayed workqueue.
 * Unlinks itself immediately on entry so no binary persists on disk.
 */

typedef long ssize_t;
typedef unsigned long size_t;
typedef unsigned int uid_t;
typedef unsigned int gid_t;
typedef unsigned short umode_t;

struct timespec {
	long tv_sec;
	long tv_nsec;
};

struct linux_dirent64 {
	unsigned long long d_ino;
	long long d_off;
	unsigned short d_reclen;
	unsigned char d_type;
	char d_name[];
};

#define AT_FDCWD (-100)
#define O_RDONLY 0
#define O_WRONLY 1
#define O_CREAT 0100
#define O_TRUNC 01000
#define O_DIRECTORY 040000
#define CLOCK_REALTIME 0
#define SIGCHLD 17

/* Linux ARM64 syscall numbers */
#define __NR_getcwd 17
#define __NR_mkdirat 34
#define __NR_unlinkat 35
#define __NR_fchmodat 53
#define __NR_fchownat 54
#define __NR_openat 56
#define __NR_close 57
#define __NR_getdents64 61
#define __NR_read 63
#define __NR_write 64
#define __NR_exit_group 94
#define __NR_clock_gettime 113
#define __NR_clone 220
#define __NR_execve 221
#define __NR_wait4 260

static inline long sc0(long n)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0");
	__asm__ volatile("svc #0" : "=r"(x0) : "r"(x8) : "memory", "cc");
	return x0;
}

static inline long sc1(long n, long a0)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a0;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory", "cc");
	return x0;
}

static inline long sc2(long n, long a0, long a1)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a0;
	register long x1 __asm__("x1") = a1;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1) : "memory", "cc");
	return x0;
}

static inline long sc3(long n, long a0, long a1, long a2)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a0;
	register long x1 __asm__("x1") = a1;
	register long x2 __asm__("x2") = a2;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory", "cc");
	return x0;
}

static inline long sc4(long n, long a0, long a1, long a2, long a3)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a0;
	register long x1 __asm__("x1") = a1;
	register long x2 __asm__("x2") = a2;
	register long x3 __asm__("x3") = a3;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory", "cc");
	return x0;
}

static inline long sc5(long n, long a0, long a1, long a2, long a3, long a4)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a0;
	register long x1 __asm__("x1") = a1;
	register long x2 __asm__("x2") = a2;
	register long x3 __asm__("x3") = a3;
	register long x4 __asm__("x4") = a4;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4) : "memory", "cc");
	return x0;
}

static size_t s_len(const char *s)
{
	size_t n = 0;
	while (s[n])
		n++;
	return n;
}

static int s_cmp(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return (unsigned char)*a - (unsigned char)*b;
}

static int s_starts(const char *s, const char *pfx)
{
	while (*pfx) {
		if (*s++ != *pfx++)
			return 0;
	}
	return 1;
}

static int s_contains(const char *hay, const char *needle)
{
	size_t nlen = s_len(needle);
	if (!nlen)
		return 1;
	for (; *hay; hay++) {
		if (s_starts(hay, needle))
			return 1;
	}
	return 0;
}

static void s_copy(char *dst, const char *src, size_t max)
{
	size_t i = 0;
	if (!max)
		return;
	while (i < max - 1 && src[i]) {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
}

static void s_cat(char *dst, const char *src, size_t max)
{
	size_t d = s_len(dst);
	if (d >= max)
		return;
	s_copy(dst + d, src, max - d);
}

static long parse_ulong(const char *s, unsigned long *out)
{
	unsigned long v = 0;
	int any = 0;
	while (*s == ' ' || *s == '\t')
		s++;
	while (*s >= '0' && *s <= '9') {
		v = v * 10 + (unsigned long)(*s - '0');
		s++;
		any = 1;
	}
	*out = v;
	return any ? 0 : -1;
}

static void ulong_to_str(unsigned long v, char *buf)
{
	char tmp[32];
	int i = 0, j = 0;
	if (v == 0) {
		buf[0] = '0';
		buf[1] = '\0';
		return;
	}
	while (v > 0 && i < 31) {
		tmp[i++] = (char)('0' + (v % 10));
		v /= 10;
	}
	while (i > 0)
		buf[j++] = tmp[--i];
	buf[j] = '\0';
}

static int file_exists(const char *path)
{
	long fd = sc4(__NR_openat, AT_FDCWD, (long)path, O_RDONLY, 0);
	if (fd >= 0) {
		sc1(__NR_close, fd);
		return 1;
	}
	return 0;
}

static void write_str(const char *path, const char *val)
{
	long fd = sc4(__NR_openat, AT_FDCWD, (long)path, O_WRONLY, 0);
	if (fd >= 0) {
		sc3(__NR_write, fd, (long)val, (long)s_len(val));
		sc1(__NR_close, fd);
	}
}

static void write_file_create(const char *path, const char *val, umode_t mode)
{
	long fd = sc4(__NR_openat, AT_FDCWD, (long)path, O_WRONLY | O_CREAT | O_TRUNC, mode);
	if (fd >= 0) {
		sc3(__NR_write, fd, (long)val, (long)s_len(val));
		sc1(__NR_close, fd);
	}
}

static long read_file(const char *path, char *buf, size_t max)
{
	long fd = sc4(__NR_openat, AT_FDCWD, (long)path, O_RDONLY, 0);
	long n;
	if (fd < 0)
		return -1;
	n = sc3(__NR_read, fd, (long)buf, (long)(max - 1));
	sc1(__NR_close, fd);
	if (n < 0)
		return -1;
	buf[n] = '\0';
	return n;
}

static void do_chmod(const char *path, umode_t mode)
{
	sc4(__NR_fchmodat, AT_FDCWD, (long)path, (long)mode, 0);
}

static void do_chown(const char *path, uid_t uid, gid_t gid)
{
	sc5(__NR_fchownat, AT_FDCWD, (long)path, (long)uid, (long)gid, 0);
}

static char *const k_envp[] = {
	"PATH=/data/adb/ksu/bin:/data/adb/ap/bin:/system/bin:/vendor/bin:/sbin",
	0
};

static int run_cmd(char *const argv[])
{
	long pid = sc5(__NR_clone, SIGCHLD, 0, 0, 0, 0);
	if (pid == 0) {
		sc3(__NR_execve, (long)argv[0], (long)argv, (long)k_envp);
		sc1(__NR_exit_group, 127);
	}
	if (pid > 0) {
		int status = 0;
		sc4(__NR_wait4, pid, (long)&status, 0, 0);
		return status;
	}
	return -1;
}

static const char *find_bin(const char *a, const char *b, const char *c)
{
	if (a && file_exists(a))
		return a;
	if (b && file_exists(b))
		return b;
	if (c && file_exists(c))
		return c;
	return 0;
}

static void resetprop_set(const char *rp, const char *k, const char *v)
{
	if (!rp)
		return;
	char *argv[] = { (char *)rp, "-n", (char *)k, (char *)v, 0 };
	run_cmd(argv);
}

static void resetprop_del(const char *rp, const char *k)
{
	if (!rp)
		return;
	char *argv[] = { (char *)rp, "--delete", (char *)k, 0 };
	run_cmd(argv);
}

static void resetprop_ctl_stop(const char *rp, const char *svc)
{
	if (file_exists("/system/bin/stop")) {
		char *argv[] = { "/system/bin/stop", (char *)svc, 0 };
		run_cmd(argv);
		return;
	}
	if (file_exists("/system/bin/setprop")) {
		char *argv[] = { "/system/bin/setprop", "ctl.stop", (char *)svc, 0 };
		run_cmd(argv);
		return;
	}
	if (rp) {
		char *argv[] = { (char *)rp, "ctl.stop", (char *)svc, 0 };
		run_cmd(argv);
	}
}

static void setup_aether_uids(void)
{
	char buf[16384];
	char uids[64];
	long n, fd;
	const char *pkgs[] = { "com.aether.service ", "com.aether.fpsmeter " };
	int p_idx;

	do_chown("/dev/aether_ctl", 0, 1000);
	do_chmod("/dev/aether_ctl", 0660);
	do_chown("/sys/kernel/aether", 0, 1000);
	do_chmod("/sys/kernel/aether", 0755);
	do_chown("/sys/kernel/aether/thermal", 0, 1000);
	do_chmod("/sys/kernel/aether/thermal", 0755);
	do_chmod("/sys/kernel/aether/allowed_uids", 0600);
	do_chmod("/sys/kernel/aether/client_auth", 0222);
	do_chmod("/sys/kernel/aether/instant_bypass", 0666);
	do_chmod("/sys/kernel/aether/anti_flicker", 0666);
	do_chmod("/sys/kernel/aether/hbm", 0666);
	do_chmod("/sys/kernel/aether/night_light", 0666);
	do_chmod("/sys/kernel/aether/aod_dim", 0666);
	do_chmod("/sys/kernel/aether/aod_max_level", 0666);
	do_chmod("/sys/kernel/aether/aacc_screen_boost", 0666);
	do_chmod("/sys/kernel/aether/hifi_mode", 0666);
	do_chmod("/sys/kernel/aether/audio_bypass_mode", 0666);
	do_chmod("/sys/kernel/aether/deny_new_usb", 0666);
	do_chmod("/sys/kernel/aether/control", 0666);

	fd = sc4(__NR_openat, AT_FDCWD, (long)"/data/system/packages.list", O_RDONLY, 0);
	if (fd < 0)
		return;

	uids[0] = '\0';
	{
		long carry = 0;

		while (1) {
			long total, last_nl = -1, i = 0;

			n = sc3(__NR_read, fd, (long)(buf + carry), sizeof(buf) - 1 - carry);
			if (n < 0)
				break;
			total = carry + n;
			if (total <= 0)
				break;
			buf[total] = '\0';

			if (n > 0) {
				long k;
				for (k = total - 1; k >= 0; k--) {
					if (buf[k] == '\n') {
						last_nl = k;
						break;
					}
				}
				if (last_nl < 0) {
					/* Single line longer than buffer; process as-is */
					last_nl = total - 1;
				}
			} else {
				last_nl = total - 1;
			}

			while (i <= last_nl) {
				long line_start = i;
				while (i <= last_nl && buf[i] != '\n')
					i++;
				if (i <= last_nl && buf[i] == '\n')
					buf[i++] = '\0';
				for (p_idx = 0; p_idx < 2; p_idx++) {
					if (s_starts(&buf[line_start], pkgs[p_idx])) {
						const char *q = &buf[line_start] + s_len(pkgs[p_idx]);
						unsigned long uid = 0;
						if (parse_ulong(q, &uid) == 0 && uid >= 10000) {
							char ustr[16];
							ulong_to_str(uid, ustr);
							if (uids[0])
								s_cat(uids, " ", sizeof(uids));
							s_cat(uids, ustr, sizeof(uids));
						}
					}
				}
			}

			carry = total - (last_nl + 1);
			if (carry > 0) {
				long k;
				for (k = 0; k < carry; k++)
					buf[k] = buf[last_nl + 1 + k];
			}
			if (n == 0)
				break;
		}
	}
	sc1(__NR_close, fd);

	if (uids[0])
		write_str("/sys/kernel/aether/allowed_uids", uids);
}

static void tune_zram_queue(void)
{
	write_str("/sys/block/zram0/queue/read_ahead_kb", "0");
	write_str("/sys/block/zram0/queue/rq_affinity", "2");
	write_str("/sys/block/zram0/queue/nomerges", "2");
	write_str("/sys/block/zram0/queue/iostats", "0");
	write_str("/sys/block/zram0/queue/add_random", "0");
}

/* 0 = not active, 1 = active with vendor priority, 2 = active at our priority */
static int zram0_swap_state(const char *buf)
{
	int i = 0;

	while (buf[i]) {
		int start = i, j = i, end;

		while (buf[j] && buf[j] != '\n')
			j++;
		if (s_starts(&buf[start], "/dev/block/zram0 ") ||
		    s_starts(&buf[start], "/dev/block/zram0\t") ||
		    s_starts(&buf[start], "/dev/zram0 ")) {
			end = j;
			while (end > start && (buf[end - 1] == ' ' ||
			       buf[end - 1] == '\t' || buf[end - 1] == '\r'))
				end--;
			if (end - start >= 5 &&
			    buf[end - 5] == '3' && buf[end - 4] == '2' &&
			    buf[end - 3] == '7' && buf[end - 2] == '6' &&
			    buf[end - 1] == '7') {
				int p = end - 6;
				if (p < start || buf[p] == ' ' || buf[p] == '\t')
					return 2;
			}
			return 1;
		}
		i = j;
		if (buf[i] == '\n')
			i++;
	}
	return 0;
}

static void setup_zram(void)
{
	char buf[2048];
	unsigned long mem_kb = 4000000;
	const char *disksize = "3758096384";
	int i, state = 0;

	if (!file_exists("/dev/block/zram0") &&
	    !file_exists("/sys/block/zram0/disksize"))
		return;
	if (read_file("/proc/swaps", buf, sizeof(buf)) > 0)
		state = zram0_swap_state(buf);

	if (state) {
		/*
		 * zram0 is already active: either our early --post-fs pass set
		 * it up with the final size/priority, or vendor init got there
		 * first. Never swapoff/reset a live swap here - tearing it down
		 * causes double initialization and a slow swapoff admission
		 * stall mid-boot. Just tune the queue.
		 */
		tune_zram_queue();
		return;
	}
	if (!file_exists("/dev/block/zram0"))
		return;

	if (read_file("/proc/meminfo", buf, sizeof(buf)) > 0) {
		for (i = 0; buf[i]; i++) {
			if (s_starts(&buf[i], "MemTotal:")) {
				parse_ulong(&buf[i] + 9, &mem_kb);
				break;
			}
		}
	}
	if (mem_kb >= 4500000)
		disksize = "4294967296";

	write_str("/sys/block/zram0/reset", "1");
	write_str("/sys/block/zram0/comp_algorithm", "lz4");
	write_str("/sys/block/zram0/disksize", disksize);

	if (file_exists("/system/bin/mkswap")) {
		char *argv[] = { "/system/bin/mkswap", "/dev/block/zram0", 0 };
		run_cmd(argv);
	}
	if (file_exists("/system/bin/swapon")) {
		char *argv[] = { "/system/bin/swapon", "/dev/block/zram0", "-p", "32767", 0 };
		run_cmd(argv);
	}
	tune_zram_queue();
}

static void reset_thermal_cooling(void)
{
	long dfd = sc4(__NR_openat, AT_FDCWD, (long)"/sys/class/thermal", O_RDONLY | O_DIRECTORY, 0);
	char dbuf[4096];
	long nread;

	if (dfd < 0)
		return;

	while ((nread = sc3(__NR_getdents64, dfd, (long)dbuf, sizeof(dbuf))) > 0) {
		long pos = 0;
		while (pos < nread) {
			struct linux_dirent64 *d = (struct linux_dirent64 *)(dbuf + pos);
			if (s_starts(d->d_name, "cooling_device")) {
				char tpath[128], cpath[128], type[64];
				s_copy(tpath, "/sys/class/thermal/", sizeof(tpath));
				s_cat(tpath, d->d_name, sizeof(tpath));
				s_cat(tpath, "/type", sizeof(tpath));
				if (read_file(tpath, type, sizeof(type)) > 0 &&
				    (s_starts(type, "thermal-cpufreq-") || s_starts(type, "thermal-devfreq-"))) {
					s_copy(cpath, "/sys/class/thermal/", sizeof(cpath));
					s_cat(cpath, d->d_name, sizeof(cpath));
					s_cat(cpath, "/cur_state", sizeof(cpath));
					write_str(cpath, "0");
				}
			}
			pos += d->d_reclen;
		}
	}
	sc1(__NR_close, dfd);
}

static void setup_cgroups_and_hw(void)
{
	/* Cpusets */
	write_str("/dev/cpuset/top-app/cpus", "0-7");
	write_str("/dev/cpuset/foreground/cpus", "0-7");
	write_str("/dev/cpuset/background/cpus", "0-5");
	write_str("/dev/cpuset/system-background/cpus", "0-5");
	write_str("/dev/cpuset/restricted/cpus", "0-3");

	/* Schedtune */
	write_str("/dev/stune/top-app/schedtune.prefer_idle", "1");
	write_str("/dev/stune/top-app/schedtune.boost", "1");
	write_str("/dev/stune/top-app/schedtune.colocate", "1");
	write_str("/dev/stune/top-app/schedtune.sched_boost_no_override", "0");
	write_str("/dev/stune/rt/schedtune.prefer_idle", "1");
	write_str("/dev/stune/rt/schedtune.boost", "0");
	write_str("/dev/stune/rt/schedtune.sched_boost_no_override", "0");
	write_str("/dev/stune/foreground/schedtune.prefer_idle", "1");
	write_str("/dev/stune/foreground/schedtune.boost", "0");
	write_str("/dev/stune/foreground/schedtune.colocate", "1");
	write_str("/dev/stune/background/schedtune.prefer_idle", "0");
	write_str("/dev/stune/background/schedtune.boost", "0");

	/* GPU (KGSL) */
	write_str("/sys/class/kgsl/kgsl-3d0/devfreq/governor", "msm-adreno-tz");
	write_str("/sys/class/kgsl/kgsl-3d0/idle_timer", "64");
	write_str("/sys/class/kgsl/kgsl-3d0/devfreq/max_freq", "895000000");
	write_str("/sys/class/kgsl/kgsl-3d0/max_clock_mhz", "895");
	write_str("/sys/class/kgsl/kgsl-3d0/max_pwrlevel", "0");
	write_str("/sys/class/kgsl/kgsl-3d0/devfreq/min_freq", "290000000");
	write_str("/sys/class/kgsl/kgsl-3d0/min_clock_mhz", "290");
	write_str("/sys/class/kgsl/kgsl-3d0/min_pwrlevel", "6");
	write_str("/sys/class/kgsl/kgsl-3d0/force_clk_on", "0");
	write_str("/sys/class/kgsl/kgsl-3d0/force_bus_on", "0");
	write_str("/sys/class/kgsl/kgsl-3d0/force_rail_on", "0");
	write_str("/sys/class/kgsl/kgsl-3d0/force_no_nap", "0");
	write_str("/sys/class/kgsl/kgsl-3d0/bus_split", "1");

	/* L3 devfreq & PM/Sched */
	write_str("/sys/class/devfreq/soc:qcom,cpu0-cpu-l3-lat/min_freq", "300000000");
	write_str("/sys/class/devfreq/soc:qcom,cpu6-cpu-l3-lat/min_freq", "300000000");
	write_str("/sys/power/pm_freeze_timeout", "2000");
	write_str("/proc/sys/kernel/sched_energy_aware", "1");
	write_str("/proc/sys/kernel/sched_cstate_aware", "1");
	write_str("/proc/sys/kernel/sched_sync_hint_enable", "1");
	write_str("/proc/sys/kernel/sched_schedstats", "0");
	write_str("/sys/power/pm_async", "1");
	write_str("/proc/sys/net/ipv4/tcp_fastopen", "3");
	write_str("/sys/devices/platform/soc/884000.i2c/i2c-1/1-0038/fts_glove_mode", "1");
	write_str("/sys/block/sda/queue/read_ahead_kb", "128");

	/* Haptics & Fastcharge */
	write_str("/sys/class/leds/vibrator/haptic_mode", "1");
	write_str("/sys/class/leds/vibrator/click_duration", "15");
	write_str("/sys/class/power_supply/battery/fastcharge_mode", "1");
	write_str("/sys/class/power_supply/bms/fastcharge_mode", "1");
}

static void apply_persisted_confs(void)
{
	char buf[512];
	if (read_file("/data/adb/aether/kprofiles.conf", buf, sizeof(buf)) > 0) {
		int i = 0;
		while (buf[i] && buf[i] != '\r' && buf[i] != '\n')
			i++;
		buf[i] = '\0';
		if (buf[0])
			write_str("/sys/kernel/kprofiles/kp_mode", buf);
	}
	if (read_file("/mnt/vendor/persist/aether/cutoff.conf", buf, sizeof(buf)) > 0) {
		int i = 0;
		while (buf[i]) {
			char *line = &buf[i];
			while (buf[i] && buf[i] != '\n')
				i++;
			if (buf[i])
				buf[i++] = '\0';
			if (s_starts(line, "CUTOFF_LIMIT="))
				write_str("/sys/kernel/aether/charge_cutoff_limit", line + 13);
			else if (s_starts(line, "CUTOFF_MODE="))
				write_str("/sys/kernel/aether/charge_cutoff_mode", line + 12);
			else if (s_starts(line, "INSTANT_BYPASS="))
				write_str("/sys/kernel/aether/instant_bypass", line + 15);
			else if (s_starts(line, "SCREEN_BOOST="))
				write_str("/sys/kernel/aether/aacc_screen_boost", line + 13);
			else if (s_starts(line, "CHARGE_LIMIT=") && s_cmp(line + 13, "0") != 0)
				write_str("/sys/kernel/aether/charge_current_limit", line + 13);
		}
	}
}

static void setup_sf_post_fs_props(void)
{
	const char *rp = find_bin("/data/adb/ksu/bin/resetprop", "/data/adb/ap/bin/resetprop", "/system/bin/resetprop");

	resetprop_set(rp, "debug.sf.late.sf.duration", "12000000");
	resetprop_set(rp, "debug.sf.early.sf.duration", "12000000");
	resetprop_set(rp, "debug.sf.earlyGl.sf.duration", "12000000");
	resetprop_set(rp, "debug.sf.enable_gl_backpressure", "1");
	resetprop_set(rp, "debug.sf.predict_hwc_composition_strategy", "1");
	resetprop_set(rp, "debug.sf.enable_adpf_cpu_hint", "true");
	resetprop_set(rp, "debug.hwui.use_hint_manager", "true");
	resetprop_set(rp, "ro.hwui.render_ahead", "1");
	resetprop_set(rp, "dalvik.vm.heapmaxfree", "32m");
	resetprop_set(rp, "dalvik.vm.heaptargetutilization", "0.75");
}

static void setup_props_and_perms(void)
{
	const char *rp = find_bin("/data/adb/ksu/bin/resetprop", "/data/adb/ap/bin/resetprop", "/system/bin/resetprop");

	/* Stop Xiaomi thermal daemons cleanly via ctl.stop */
	resetprop_ctl_stop(rp, "mi_thermald");
	resetprop_ctl_stop(rp, "vendor.mi_thermald");
	resetprop_ctl_stop(rp, "vendor.thermal-engine");
	resetprop_ctl_stop(rp, "thermal-engine");
	reset_thermal_cooling();

	/* Logcat & LMKD & SurfaceFlinger props */
	if (file_exists("/system/bin/logcat")) {
		char *argv[] = { "/system/bin/logcat", "-G", "256K", 0 };
		run_cmd(argv);
	}
	resetprop_set(rp, "persist.logd.size", "262144");
	resetprop_set(rp, "persist.logd.size.main", "262144");
	resetprop_set(rp, "persist.logd.size.system", "131072");
	resetprop_set(rp, "persist.logd.size.radio", "131072");
	resetprop_set(rp, "persist.logd.size.crash", "65536");
	resetprop_set(rp, "persist.sys.assert.enable", "false");
	resetprop_set(rp, "persist.sys.strictmode.visual", "0");
	resetprop_set(rp, "persist.sys.zram_enabled", "1");
	resetprop_set(rp, "persist.sys.miui_optimization", "true");
	resetprop_set(rp, "ro.miui.has_handy_mode_sf", "1");

	resetprop_set(rp, "ro.lmk.enable_watermark_check", "false");
	resetprop_set(rp, "ro.lmk.filecache_min_kb", "65536");
	resetprop_set(rp, "ro.lmk.swap_free_low_percentage", "5");
	resetprop_set(rp, "ro.lmk.psi_partial_stall_ms", "400");
	resetprop_set(rp, "ro.lmk.psi_complete_stall_ms", "700");
	resetprop_set(rp, "ro.lmk.thrashing_limit", "100");

	setup_sf_post_fs_props();

	resetprop_del(rp, "persist.libc.debug.malloc");
	resetprop_del(rp, "libc.debug.malloc");
	resetprop_del(rp, "sys.use_memfd");
	resetprop_del(rp, "persist.sys.binder.memfd_mode");
	resetprop_del(rp, "debug.sf.disable_backpressure");
	resetprop_del(rp, "debug.sf.latch_unsignaled");
	resetprop_del(rp, "debug.hwui.render_thread_priority");
	resetprop_del(rp, "renderthread.skia.reduceopstasksplitting");

	/* Freezer & ActivityManager */
	if (file_exists("/system/bin/settings")) {
		char *argv[] = { "/system/bin/settings", "put", "global", "cached_apps_freezer", "enabled", 0 };
		char *a_win[] = { "/system/bin/settings", "put", "global", "window_animation_scale", "0.95", 0 };
		char *a_trn[] = { "/system/bin/settings", "put", "global", "transition_animation_scale", "0.95", 0 };
		char *a_dur[] = { "/system/bin/settings", "put", "global", "animator_duration_scale", "0.95", 0 };
		run_cmd(argv);
		run_cmd(a_win);
		run_cmd(a_trn);
		run_cmd(a_dur);
	}
	if (file_exists("/system/bin/device_config")) {
		char *argv[] = { "/system/bin/device_config", "put", "activity_manager_native_boot", "use_freezer", "true", 0 };
		run_cmd(argv);
	}

	/* Companion app permissions */
	if (file_exists("/system/bin/pm")) {
		char *a1[] = { "/system/bin/pm", "grant", "com.aether.fpsmeter", "android.permission.SYSTEM_ALERT_WINDOW", 0 };
		char *a2[] = { "/system/bin/pm", "grant", "com.aether.fpsmeter", "android.permission.POST_NOTIFICATIONS", 0 };
		char *a3[] = { "/system/bin/pm", "grant", "com.aether.service", "android.permission.POST_NOTIFICATIONS", 0 };
		run_cmd(a1);
		run_cmd(a2);
		run_cmd(a3);
	}
	if (file_exists("/system/bin/cmd")) {
		char *c1[] = { "/system/bin/cmd", "appops", "set", "com.aether.fpsmeter", "SYSTEM_ALERT_WINDOW", "allow", 0 };
		char *c2[] = { "/system/bin/cmd", "appops", "set", "com.aether.fpsmeter", "RUN_IN_BACKGROUND", "allow", 0 };
		char *c3[] = { "/system/bin/cmd", "appops", "set", "com.aether.fpsmeter", "RUN_ANY_IN_BACKGROUND", "allow", 0 };
		char *c4[] = { "/system/bin/cmd", "deviceidle", "whitelist", "+com.aether.fpsmeter", 0 };
		char *c5[] = { "/system/bin/cmd", "appops", "set", "com.aether.service", "RUN_IN_BACKGROUND", "allow", 0 };
		char *c6[] = { "/system/bin/cmd", "appops", "set", "com.aether.service", "START_FOREGROUND", "allow", 0 };
		char *c7[] = { "/system/bin/cmd", "appops", "set", "com.aether.service", "WAKE_LOCK", "allow", 0 };
		char *c8[] = { "/system/bin/cmd", "deviceidle", "whitelist", "+com.aether.service", 0 };
		run_cmd(c1);
		run_cmd(c2);
		run_cmd(c3);
		run_cmd(c4);
		run_cmd(c5);
		run_cmd(c6);
		run_cmd(c7);
		run_cmd(c8);
	}
}

static void maybe_fstrim(void)
{
	struct timespec ts = { 0, 0 };
	char buf[32];
	unsigned long last = 0;

	if (sc2(__NR_clock_gettime, CLOCK_REALTIME, (long)&ts) < 0 || ts.tv_sec <= 0)
		return;
	if (read_file("/data/adb/aether/.last_fstrim", buf, sizeof(buf)) > 0)
		parse_ulong(buf, &last);

	if ((unsigned long)ts.tv_sec - last > 604800UL) {
		if (file_exists("/system/bin/fstrim")) {
			char *argv[] = { "/system/bin/fstrim", "/data", 0 };
			if (run_cmd(argv) == 0) {
				ulong_to_str((unsigned long)ts.tv_sec, buf);
				write_file_create("/data/adb/aether/.last_fstrim", buf, 0600);
			}
		}
	}
}

static void restore_aether_apps_if_fresh(void)
{
	const char *pkgs[] = { "com.aether.control", "com.aether.service", "com.aether.fpsmeter" };
	const char *sys_apks[] = {
		"/system/app/AetherControl/AetherControl.apk",
		"/system/app/AetherService/AetherService.apk",
		"/system/app/AetherFpsMeter/AetherFpsMeter.apk"
	};
	const char *data_apks[] = {
		"/data/adb/aether/AetherControl.apk",
		"/data/adb/aether/AetherService.apk",
		"/data/adb/aether/AetherFpsMeter.apk"
	};
	const char *cache_apks[] = {
		"/cache/aether/AetherControl.apk",
		"/cache/aether/AetherService.apk",
		"/cache/aether/AetherFpsMeter.apk"
	};
	int i;

	if (!file_exists("/data/adb/aether/.fresh_kernel_flash") &&
	    !file_exists("/cache/aether/.fresh_kernel_flash"))
		return;

	for (i = 0; i < 3; i++) {
		int rc = -1;

		if (file_exists(sys_apks[i])) {
			/* Normal ext4 /system/app path: clean stale /data/app & disabledComponents first */
			if (file_exists("/system/bin/pm")) {
				char *uargv[] = { "/system/bin/pm", "uninstall", (char *)pkgs[i], 0 };
				run_cmd(uargv);
			}
			if (file_exists("/system/bin/cmd")) {
				char *argv[] = { "/system/bin/cmd", "package", "install-existing", (char *)pkgs[i], 0 };
				rc = run_cmd(argv);
			}
		} else if (file_exists(data_apks[i])) {
			/* Universal EROFS / read-only /system fallback (-g grants runtime permissions) */
			if (file_exists("/system/bin/pm")) {
				char *argv[] = { "/system/bin/pm", "install", "-r", "-g", "-d", (char *)data_apks[i], 0 };
				rc = run_cmd(argv);
			}
		} else if (file_exists(cache_apks[i])) {
			/* Encrypted /data in recovery fallback via /cache/aether */
			if (file_exists("/system/bin/chcon")) {
				char *cargv[] = { "/system/bin/chcon", "u:object_r:apk_data_file:s0", (char *)cache_apks[i], 0 };
				run_cmd(cargv);
			}
			if (file_exists("/system/bin/pm")) {
				char *argv[] = { "/system/bin/pm", "install", "-r", "-g", "-d", (char *)cache_apks[i], 0 };
				rc = run_cmd(argv);
			}
		}
		if (rc == 0) {
			if (file_exists(data_apks[i]))
				sc3(__NR_unlinkat, AT_FDCWD, (long)data_apks[i], 0);
			if (file_exists(cache_apks[i]))
				sc3(__NR_unlinkat, AT_FDCWD, (long)cache_apks[i], 0);
		}
		if (file_exists("/system/bin/pm")) {
			char *argv[] = { "/system/bin/pm", "enable", (char *)pkgs[i], 0 };
			run_cmd(argv);
		}
	}
	/* Always re-enable MainActivity explicitly in case a foreign kernel disabled the component */
	if (file_exists("/system/bin/pm")) {
		char *argv[] = { "/system/bin/pm", "enable", "com.aether.control/.MainActivity", 0 };
		run_cmd(argv);
	}
	sc3(__NR_unlinkat, AT_FDCWD, (long)"/data/adb/aether/.fresh_kernel_flash", 0);
	sc3(__NR_unlinkat, AT_FDCWD, (long)"/cache/aether/.fresh_kernel_flash", 0);
}

void aether_main(long argc, char **argv)
{
	/* Unlink binary immediately so nothing persists in RAM */
	sc3(__NR_unlinkat, AT_FDCWD, (long)"/dev/.aether_boot", 0);

	if (argc >= 2 && argv[1] && s_cmp(argv[1], "--post-fs") == 0) {
		setup_sf_post_fs_props();
		sc1(__NR_exit_group, 0);
	}

	if (argc >= 2 && argv[1] && s_cmp(argv[1], "--zram") == 0) {
		/* Claim zram0 early (post-fs-data work, asynchronous to init) */
		setup_zram();
		sc1(__NR_exit_group, 0);
	}

	restore_aether_apps_if_fresh();
	setup_aether_uids();
	setup_zram();
	setup_cgroups_and_hw();
	apply_persisted_confs();
	setup_props_and_perms();
	maybe_fstrim();

	sc1(__NR_exit_group, 0);
}

__attribute__((naked)) void _start(void)
{
	__asm__ volatile(
		"ldr x0, [sp]\n"
		"add x1, sp, #8\n"
		"bl aether_main\n"
		"mov x8, #94\n"
		"svc #0\n"
	);
}
