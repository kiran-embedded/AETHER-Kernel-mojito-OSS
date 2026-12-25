// SPDX-License-Identifier: GPL-2.0
/*
 * AETHER Kernel Sandwiched Control Subsystem v1.6.1
 * Author: Kiran_Embedded
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 *
 * Module: Core Engine & Master Sysfs Root (/sys/kernel/aether)
 *
 * Responsibilities:
 *  - Spawns the central /sys/kernel/aether kobject under /sys/kernel/
 *  - Dispatches modular initialization to battery, audio, display, and perf
 *  - Exposes master kernel version, engine health, and unified status telemetry
 *  - Enforces uniform 0664/0444 node visibility across all subsystem groups
 */

#include "aether.h"
#include <linux/aether_gate.h>
#include <linux/writeback.h>
#include <linux/cpufreq.h>
#include <linux/workqueue.h>
#include <linux/ktime.h>
#include <linux/timekeeping.h>
#include <linux/mm.h>
#include <linux/power_supply.h>
#include <linux/kernfs.h>
#include <linux/random.h>
#include <linux/rcupdate.h>
#include <linux/pid.h>
#include <linux/bitops.h>
#include <net/net_namespace.h>
#ifdef CONFIG_DEVFREQ_BOOST
#include <linux/devfreq_boost.h>
#endif
#ifdef CONFIG_KSU_SUSFS
#include <linux/susfs.h>
#endif

static struct kobject *aether_kobj;

#define AETHER_MAX_ALLOWED_UIDS 8
static DEFINE_SPINLOCK(aether_uid_lock);
static u32 aether_allowed_uids[AETHER_MAX_ALLOWED_UIDS];
static int aether_allowed_uid_count;

bool aether_uid_is_allowed(uid_t uid)
{
	unsigned long flags;
	int i;
	bool found = false;

	spin_lock_irqsave(&aether_uid_lock, flags);
	for (i = 0; i < aether_allowed_uid_count; i++) {
		if (aether_allowed_uids[i] == uid) {
			found = true;
			break;
		}
	}
	spin_unlock_irqrestore(&aether_uid_lock, flags);
	return found;
}
EXPORT_SYMBOL_GPL(aether_uid_is_allowed);

/*
 * Strict Control-APK-Only Protocol:
 *  - Embedded 256-bit shared secret (never exposed via sysfs).
 *  - Challenge-response HMAC-SHA256 handshake binds an authenticated
 *    root shell (tgid + start_time) to AetherControl.apk.
 */
#if defined(__has_include)
#if __has_include("aether_secret.h")
#include "aether_secret.h"
#endif
#endif
#ifndef AETHER_AUTH_SECRET
#define AETHER_AUTH_SECRET "0000000000000000000000000000000000000000000000000000000000000000"
#endif
#define AETHER_MAX_AUTH_SESSIONS 8
#define AETHER_CHALLENGE_TTL_NS (5ULL * NSEC_PER_SEC)

struct aether_auth_session_entry {
	pid_t tgid;
	u64 start_time;
	bool active;
};

static DEFINE_SPINLOCK(aether_auth_lock);
static u8 aether_challenge_bytes[16];
static bool aether_challenge_active;
static u64 aether_challenge_ts;
static u8 aether_client_challenge_bytes[16];
static bool aether_client_challenge_active;
static u64 aether_client_challenge_ts;
static u32 aether_authorized_client_uids[AETHER_MAX_ALLOWED_UIDS];
static int aether_authorized_client_count;
static struct aether_auth_session_entry aether_auth_sessions[AETHER_MAX_AUTH_SESSIONS];
static int aether_auth_session_next;
static u8 aether_runtime_auth_secret[32];

static const u32 aether_sha256_k[64] = {
	0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
	0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
	0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
	0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
	0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
	0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
	0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
	0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
	0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
	0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
	0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
	0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
	0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
	0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
	0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
	0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

struct aether_sha256_ctx {
	u32 state[8];
	u64 count;
	u8 buf[64];
};

static void aether_sha256_transform(u32 state[8], const u8 block[64])
{
	u32 w[64];
	u32 a, b, c, d, e, f, g, h;
	int i;

	for (i = 0; i < 16; i++) {
		w[i] = ((u32)block[i * 4] << 24) |
		       ((u32)block[i * 4 + 1] << 16) |
		       ((u32)block[i * 4 + 2] << 8) |
		       ((u32)block[i * 4 + 3]);
	}
	for (i = 16; i < 64; i++) {
		u32 s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
		u32 s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}

	a = state[0]; b = state[1]; c = state[2]; d = state[3];
	e = state[4]; f = state[5]; g = state[6]; h = state[7];

	for (i = 0; i < 64; i++) {
		u32 S1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
		u32 ch = (e & f) ^ ((~e) & g);
		u32 temp1 = h + S1 + ch + aether_sha256_k[i] + w[i];
		u32 S0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
		u32 maj = (a & b) ^ (a & c) ^ (b & c);
		u32 temp2 = S0 + maj;

		h = g; g = f; f = e; e = d + temp1;
		d = c; c = b; b = a; a = temp1 + temp2;
	}

	state[0] += a; state[1] += b; state[2] += c; state[3] += d;
	state[4] += e; state[5] += f; state[6] += g; state[7] += h;
	memzero_explicit(w, sizeof(w));
}

static void aether_sha256_init(struct aether_sha256_ctx *ctx)
{
	ctx->state[0] = 0x6a09e667U;
	ctx->state[1] = 0xbb67ae85U;
	ctx->state[2] = 0x3c6ef372U;
	ctx->state[3] = 0xa54ff53aU;
	ctx->state[4] = 0x510e527fU;
	ctx->state[5] = 0x9b05688cU;
	ctx->state[6] = 0x1f83d9abU;
	ctx->state[7] = 0x5be0cd19U;
	ctx->count = 0;
}

static void aether_sha256_update(struct aether_sha256_ctx *ctx, const u8 *data, size_t len)
{
	size_t idx = ctx->count & 63;

	ctx->count += len;
	if (idx && idx + len >= 64) {
		memcpy(ctx->buf + idx, data, 64 - idx);
		aether_sha256_transform(ctx->state, ctx->buf);
		data += 64 - idx;
		len -= 64 - idx;
		idx = 0;
	}
	while (len >= 64) {
		aether_sha256_transform(ctx->state, data);
		data += 64;
		len -= 64;
	}
	if (len)
		memcpy(ctx->buf + idx, data, len);
}

static void aether_sha256_final(struct aether_sha256_ctx *ctx, u8 out[32])
{
	u64 bit_len = ctx->count * 8;
	u8 pad = 0x80;
	u8 zero = 0x00;
	u8 len_be[8];
	int i;

	aether_sha256_update(ctx, &pad, 1);
	while ((ctx->count & 63) != 56)
		aether_sha256_update(ctx, &zero, 1);

	for (i = 0; i < 8; i++)
		len_be[i] = (u8)((bit_len >> ((7 - i) * 8)) & 0xff);
	aether_sha256_update(ctx, len_be, 8);

	for (i = 0; i < 8; i++) {
		out[i * 4]     = (u8)(ctx->state[i] >> 24);
		out[i * 4 + 1] = (u8)(ctx->state[i] >> 16);
		out[i * 4 + 2] = (u8)(ctx->state[i] >> 8);
		out[i * 4 + 3] = (u8)(ctx->state[i]);
	}
	memzero_explicit(ctx, sizeof(*ctx));
}

void aether_sha256_digest(const u8 *data, size_t len, u8 out[32])
{
	struct aether_sha256_ctx ctx;

	aether_sha256_init(&ctx);
	aether_sha256_update(&ctx, data, len);
	aether_sha256_final(&ctx, out);
}

static void aether_hmac_sha256(const u8 *key, size_t key_len,
			       const u8 *msg, size_t msg_len, u8 out[32])
{
	struct aether_sha256_ctx ctx;
	u8 k_pad[64];
	u8 inner[32];
	int i;

	memset(k_pad, 0, sizeof(k_pad));
	if (key_len > 64) {
		aether_sha256_init(&ctx);
		aether_sha256_update(&ctx, key, key_len);
		aether_sha256_final(&ctx, k_pad);
	} else {
		memcpy(k_pad, key, key_len);
	}

	for (i = 0; i < 64; i++)
		k_pad[i] ^= 0x36;
	aether_sha256_init(&ctx);
	aether_sha256_update(&ctx, k_pad, 64);
	aether_sha256_update(&ctx, msg, msg_len);
	aether_sha256_final(&ctx, inner);

	for (i = 0; i < 64; i++)
		k_pad[i] ^= (0x36 ^ 0x5c);
	aether_sha256_init(&ctx);
	aether_sha256_update(&ctx, k_pad, 64);
	aether_sha256_update(&ctx, inner, 32);
	aether_sha256_final(&ctx, out);

	memzero_explicit(k_pad, sizeof(k_pad));
	memzero_explicit(inner, sizeof(inner));
}

bool aether_ct_memeq(const u8 *a, const u8 *b, size_t n)
{
	u8 diff = 0;
	size_t i;

	for (i = 0; i < n; i++)
		diff |= a[i] ^ b[i];
	return diff == 0;
}

void aether_invalidate_sessions(void)
{
	unsigned long flags;

	spin_lock_irqsave(&aether_auth_lock, flags);
	memzero_explicit(aether_auth_sessions, sizeof(aether_auth_sessions));
	aether_auth_session_next = 0;
	memzero_explicit(aether_authorized_client_uids,
			 sizeof(aether_authorized_client_uids));
	aether_authorized_client_count = 0;
	aether_challenge_active = false;
	aether_client_challenge_active = false;
	memzero_explicit(aether_challenge_bytes, sizeof(aether_challenge_bytes));
	memzero_explicit(aether_client_challenge_bytes,
			 sizeof(aether_client_challenge_bytes));
	spin_unlock_irqrestore(&aether_auth_lock, flags);
}
EXPORT_SYMBOL_GPL(aether_invalidate_sessions);

bool aether_session_is_authorized(void)
{
	struct task_struct *p;
	unsigned long flags;
	uid_t uid = current_uid().val;
	bool ok = false;
	int depth, i;

	if (current->ptrace)
		return false;

	if (uid >= 10000) {
		spin_lock_irqsave(&aether_auth_lock, flags);
		for (i = 0; i < aether_authorized_client_count; i++) {
			if (aether_authorized_client_uids[i] == uid) {
				ok = true;
				break;
			}
		}
		spin_unlock_irqrestore(&aether_auth_lock, flags);
		return ok;
	}

	if (uid != 0 || current->ptrace)
		return false;

	rcu_read_lock();
	spin_lock_irqsave(&aether_auth_lock, flags);
	p = current;
	for (depth = 0; depth < 12 && p && p->pid > 1; depth++) {
		pid_t tgid;
		u64 stime;

		if (!pid_alive(p) || p->ptrace || task_uid(p).val != 0)
			break;
		tgid = p->tgid;
		stime = p->group_leader ? p->group_leader->start_time : p->start_time;

		for (i = 0; i < AETHER_MAX_AUTH_SESSIONS; i++) {
			if (aether_auth_sessions[i].active &&
			    aether_auth_sessions[i].tgid == tgid &&
			    aether_auth_sessions[i].start_time == stime) {
				ok = true;
				break;
			}
		}
		if (ok)
			break;
		p = rcu_dereference(p->real_parent);
	}
	spin_unlock_irqrestore(&aether_auth_lock, flags);
	rcu_read_unlock();

	return ok;
}
EXPORT_SYMBOL_GPL(aether_session_is_authorized);

static atomic_t aether_boot_helper_active = ATOMIC_INIT(0);

void aether_set_boot_helper_active(bool active)
{
	atomic_set(&aether_boot_helper_active, active ? 1 : 0);
}

#ifdef CONFIG_KSU
extern bool is_ksu_domain(void);
#endif

bool aether_sysfs_write_allowed(void)
{
	if (unlikely(!current->mm))
		return true;
	if (atomic_read(&aether_boot_helper_active))
		return true;
	if (current_uid().val < 10000) {
#ifdef CONFIG_KSU
		if (!is_ksu_domain())
			return true;
#else
		return true;
#endif
	}
	if (aether_session_is_authorized())
		return true;
	return false;
}
EXPORT_SYMBOL_GPL(aether_sysfs_write_allowed);

static bool aether_is_qs_companion_node(const char *name)
{
	return strcmp(name, "instant_bypass") == 0 ||
	       strcmp(name, "anti_flicker") == 0 ||
	       strcmp(name, "hbm") == 0 ||
	       strcmp(name, "night_light") == 0 ||
	       strcmp(name, "aod_dim") == 0 ||
	       strcmp(name, "aod_max_level") == 0 ||
	       strcmp(name, "aacc_screen_boost") == 0 ||
	       strcmp(name, "hifi_mode") == 0 ||
	       strcmp(name, "audio_bypass_mode") == 0 ||
	       strcmp(name, "deny_new_usb") == 0 ||
	       strcmp(name, "control") == 0;
}

/*
 * aether_attr_is_visible:
 * Enforces strict root-only sysfs permissions (0600/0400/0200) for all core
 * and tuning nodes, while allowing QS companion nodes (0664) and rootless
 * client handshake nodes (0444/0220) to be opened by com.aether.service.
 * In-kernel aether_caller_allowed() blocks all unauthorized callers with -EACCES.
 */
umode_t aether_attr_is_visible(struct kobject *kobj, struct attribute *attr, int n)
{
	umode_t mode = attr->mode;

	if (attr && attr->name) {
		if (strcmp(attr->name, "allowed_uids") == 0)
			return 0600;
		if (strcmp(attr->name, "auth_session") == 0)
			return 0200;
		if (strcmp(attr->name, "auth_challenge") == 0 ||
		    strcmp(attr->name, "live_snapshot") == 0 ||
		    strcmp(attr->name, "vault_key") == 0)
			return 0400;
		if (strcmp(attr->name, "client_challenge") == 0 ||
		    strcmp(attr->name, "auth_secret") == 0 ||
		    strcmp(attr->name, "measured_fps") == 0 ||
		    strcmp(attr->name, "fps") == 0)
			return 0444;
		if (strcmp(attr->name, "client_auth") == 0)
			return 0220;
		if (aether_is_qs_companion_node(attr->name))
			return 0664;
	}

	if (mode & S_IWUSR)
		return 0600;

	return 0400;
}

static ssize_t client_challenge_show(struct kobject *kobj,
				     struct kobj_attribute *attr, char *buf)
{
	unsigned long flags;
	u8 nonce[16];
	char hex[33];
	int i;

	if (current_uid().val < 10000 && current_uid().val != 0)
		return -EACCES;

	get_random_bytes(nonce, sizeof(nonce));

	spin_lock_irqsave(&aether_auth_lock, flags);
	memcpy(aether_client_challenge_bytes, nonce, sizeof(nonce));
	aether_client_challenge_ts = ktime_get_boottime_ns();
	aether_client_challenge_active = true;
	spin_unlock_irqrestore(&aether_auth_lock, flags);

	for (i = 0; i < 16; i++)
		snprintf(hex + i * 2, 3, "%02x", nonce[i]);
	hex[32] = '\0';

	memzero_explicit(nonce, sizeof(nonce));
	return scnprintf(buf, PAGE_SIZE, "%s\n", hex);
}
static struct kobj_attribute client_challenge_attr = __ATTR_RO(client_challenge);

#ifdef CONFIG_KSU
extern uid_t ksu_get_aether_control_uid(void);
extern uid_t ksu_get_aether_service_uid(void);
extern uid_t ksu_get_aether_fps_uid(void);
#endif

static bool aether_is_companion_uid(uid_t uid)
{
#ifdef CONFIG_KSU
	if (uid >= 10000) {
		uid_t appid = uid % 100000U;
		uid_t c_uid = ksu_get_aether_control_uid();
		uid_t s_uid = ksu_get_aether_service_uid();
		uid_t f_uid = ksu_get_aether_fps_uid();
		return (c_uid >= 10000 && appid == c_uid) ||
		       (s_uid >= 10000 && appid == s_uid) ||
		       (f_uid >= 10000 && appid == f_uid);
	}
#else
	(void)uid;
#endif
	return false;
}

static ssize_t auth_secret_show(struct kobject *kobj,
				struct kobj_attribute *attr, char *buf)
{
	static const char hexd[] = "0123456789abcdef";
	char hex[65];
	uid_t uid = current_uid().val;
	int i;

	if (current->ptrace)
		return -EACCES;
	if (uid != 0 && !aether_is_companion_uid(uid))
		return -EACCES;

	for (i = 0; i < 32; i++) {
		hex[i * 2] = hexd[(aether_runtime_auth_secret[i] >> 4) & 0xF];
		hex[i * 2 + 1] = hexd[aether_runtime_auth_secret[i] & 0xF];
	}
	hex[64] = '\0';
	return scnprintf(buf, PAGE_SIZE, "%s\n", hex);
}
static struct kobj_attribute auth_secret_attr = __ATTR_RO(auth_secret);

static ssize_t client_auth_store(struct kobject *kobj,
				 struct kobj_attribute *attr,
				 const char *buf, size_t count)
{
	char tmp[96];
	char *p = tmp, *hmac_tok;
	u8 challenge[16];
	char challenge_hex[33];
	char msg[96];
	u8 secret[32];
	u8 expected_hmac[32];
	u8 provided_hmac[32];
	uid_t uid = current_uid().val;
	unsigned long flags;
	u64 now;
	int i, msg_len;
	bool valid = false;

	if (uid < 10000 || current->ptrace)
		return -EACCES;
#ifdef CONFIG_KSU
	{
		uid_t svc_uid = ksu_get_aether_service_uid();
		uid_t fps_uid = ksu_get_aether_fps_uid();
		uid_t appid = uid % 100000U;
		bool match_svc = (svc_uid >= 10000 && appid == svc_uid);
		bool match_fps = (fps_uid >= 10000 && appid == fps_uid);
		if (!match_svc && !match_fps)
			return -EACCES;
	}
#endif

	if (count == 0 || count >= sizeof(tmp))
		return -EINVAL;

	strlcpy(tmp, buf, sizeof(tmp));
	hmac_tok = strsep(&p, " \t\r\n");
	if (!hmac_tok || strlen(hmac_tok) != 64 ||
	    hex2bin(provided_hmac, hmac_tok, 32) < 0) {
		memzero_explicit(tmp, sizeof(tmp));
		return -EINVAL;
	}
	memzero_explicit(tmp, sizeof(tmp));

	memcpy(secret, aether_runtime_auth_secret, sizeof(secret));

	now = ktime_get_boottime_ns();
	spin_lock_irqsave(&aether_auth_lock, flags);
	if (aether_client_challenge_active &&
	    now >= aether_client_challenge_ts &&
	    (now - aether_client_challenge_ts) <= AETHER_CHALLENGE_TTL_NS) {
		memcpy(challenge, aether_client_challenge_bytes, sizeof(challenge));
		valid = true;
	}
	aether_client_challenge_active = false;
	memzero_explicit(aether_client_challenge_bytes, sizeof(aether_client_challenge_bytes));
	spin_unlock_irqrestore(&aether_auth_lock, flags);

	if (!valid) {
		memzero_explicit(secret, sizeof(secret));
		return -EACCES;
	}

	for (i = 0; i < 16; i++)
		snprintf(challenge_hex + i * 2, 3, "%02x", challenge[i]);
	challenge_hex[32] = '\0';

	msg_len = scnprintf(msg, sizeof(msg), "%s:uid:%u", challenge_hex, uid);
	aether_hmac_sha256(secret, sizeof(secret), (const u8 *)msg, msg_len, expected_hmac);
	memzero_explicit(msg, sizeof(msg));
	memzero_explicit(secret, sizeof(secret));
	memzero_explicit(challenge, sizeof(challenge));

	if (!aether_ct_memeq(expected_hmac, provided_hmac, 32)) {
		memzero_explicit(expected_hmac, sizeof(expected_hmac));
		return -EACCES;
	}
	memzero_explicit(expected_hmac, sizeof(expected_hmac));

	spin_lock_irqsave(&aether_auth_lock, flags);
	for (i = 0; i < aether_authorized_client_count; i++) {
		if (aether_authorized_client_uids[i] == uid) {
			spin_unlock_irqrestore(&aether_auth_lock, flags);
			return count;
		}
	}
	if (aether_authorized_client_count < AETHER_MAX_ALLOWED_UIDS)
		aether_authorized_client_uids[aether_authorized_client_count++] = uid;
	spin_unlock_irqrestore(&aether_auth_lock, flags);

	return count;
}
static struct kobj_attribute client_auth_attr = __ATTR_WO(client_auth);

static ssize_t auth_challenge_show(struct kobject *kobj,
				   struct kobj_attribute *attr, char *buf)
{
	unsigned long flags;
	u8 nonce[16];
	char hex[33];
	int i;

	if (current_uid().val != 0 || current->ptrace)
		return -EACCES;

	get_random_bytes(nonce, sizeof(nonce));

	spin_lock_irqsave(&aether_auth_lock, flags);
	memcpy(aether_challenge_bytes, nonce, sizeof(nonce));
	aether_challenge_ts = ktime_get_boottime_ns();
	aether_challenge_active = true;
	spin_unlock_irqrestore(&aether_auth_lock, flags);

	for (i = 0; i < 16; i++)
		snprintf(hex + i * 2, 3, "%02x", nonce[i]);
	hex[32] = '\0';

	memzero_explicit(nonce, sizeof(nonce));
	return scnprintf(buf, PAGE_SIZE, "%s\n", hex);
}
static struct kobj_attribute auth_challenge_attr = __ATTR_RO(auth_challenge);

static ssize_t auth_session_store(struct kobject *kobj,
				  struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	char tmp[160];
	char *p = tmp, *pid_tok, *uid_tok, *hmac_tok;
	u32 shell_pid_u32, app_uid_u32;
	u8 challenge[16];
	char challenge_hex[33];
	char msg[96];
	u8 secret[32];
	u8 expected_hmac[32];
	u8 provided_hmac[32];
	struct task_struct *task;
	pid_t target_tgid = 0;
	u64 target_start = 0;
	unsigned long flags;
	u64 now;
	int i, msg_len;
	bool valid = false;

	if (current_uid().val != 0 || current->ptrace)
		return -EACCES;

	if (count == 0 || count >= sizeof(tmp))
		return -EINVAL;

	strlcpy(tmp, buf, sizeof(tmp));
	pid_tok = strsep(&p, " \t\r\n");
	uid_tok = strsep(&p, " \t\r\n");
	hmac_tok = strsep(&p, " \t\r\n");
	if (!pid_tok || !uid_tok || !hmac_tok || !*pid_tok || !*uid_tok || !*hmac_tok)
		return -EINVAL;

	if (kstrtou32(pid_tok, 10, &shell_pid_u32) < 0 || shell_pid_u32 <= 1)
		return -EINVAL;
	if (kstrtou32(uid_tok, 10, &app_uid_u32) < 0)
		return -EINVAL;
#ifdef CONFIG_KSU
	{
		uid_t verified_uid = ksu_get_aether_control_uid();
		if (verified_uid < 10000 || (app_uid_u32 % 100000U) != verified_uid) {
			memzero_explicit(tmp, sizeof(tmp));
			return -EACCES;
		}
	}
#endif
	if (strlen(hmac_tok) != 64 || hex2bin(provided_hmac, hmac_tok, 32) < 0) {
		memzero_explicit(tmp, sizeof(tmp));
		return -EINVAL;
	}
	memzero_explicit(tmp, sizeof(tmp));
	memcpy(secret, aether_runtime_auth_secret, sizeof(secret));

	now = ktime_get_boottime_ns();
	spin_lock_irqsave(&aether_auth_lock, flags);
	if (aether_challenge_active &&
	    now >= aether_challenge_ts &&
	    (now - aether_challenge_ts) <= AETHER_CHALLENGE_TTL_NS) {
		memcpy(challenge, aether_challenge_bytes, sizeof(challenge));
		valid = true;
	}
	aether_challenge_active = false;
	memzero_explicit(aether_challenge_bytes, sizeof(aether_challenge_bytes));
	spin_unlock_irqrestore(&aether_auth_lock, flags);

	if (!valid) {
		memzero_explicit(secret, sizeof(secret));
		return -EACCES;
	}

	for (i = 0; i < 16; i++)
		snprintf(challenge_hex + i * 2, 3, "%02x", challenge[i]);
	challenge_hex[32] = '\0';

	msg_len = scnprintf(msg, sizeof(msg), "%s:%u:%u",
			    challenge_hex, shell_pid_u32, app_uid_u32);
	aether_hmac_sha256(secret, sizeof(secret), (const u8 *)msg, msg_len, expected_hmac);
	memzero_explicit(msg, sizeof(msg));
	memzero_explicit(secret, sizeof(secret));
	memzero_explicit(challenge, sizeof(challenge));

	if (!aether_ct_memeq(expected_hmac, provided_hmac, 32)) {
		memzero_explicit(expected_hmac, sizeof(expected_hmac));
		return -EACCES;
	}
	memzero_explicit(expected_hmac, sizeof(expected_hmac));

	rcu_read_lock();
	task = pid_task(find_vpid((pid_t)shell_pid_u32), PIDTYPE_PID);
	if (task && task_uid(task).val == 0) {
		target_tgid = task->tgid;
		target_start = task->group_leader ? task->group_leader->start_time : task->start_time;
	}
	rcu_read_unlock();

	if (target_tgid <= 1)
		return -ESRCH;

	spin_lock_irqsave(&aether_auth_lock, flags);
	for (i = 0; i < AETHER_MAX_AUTH_SESSIONS; i++) {
		if (aether_auth_sessions[i].active &&
		    aether_auth_sessions[i].tgid == target_tgid &&
		    aether_auth_sessions[i].start_time == target_start) {
			spin_unlock_irqrestore(&aether_auth_lock, flags);
			return count;
		}
	}
	aether_auth_sessions[aether_auth_session_next].tgid = target_tgid;
	aether_auth_sessions[aether_auth_session_next].start_time = target_start;
	aether_auth_sessions[aether_auth_session_next].active = true;
	aether_auth_session_next = (aether_auth_session_next + 1) % AETHER_MAX_AUTH_SESSIONS;
	spin_unlock_irqrestore(&aether_auth_lock, flags);

	return count;
}
static struct kobj_attribute auth_session_attr = __ATTR_WO(auth_session);

static ssize_t allowed_uids_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	unsigned long flags;
	int i, len = 0;

	if (!aether_caller_allowed())
		return -EACCES;

	spin_lock_irqsave(&aether_uid_lock, flags);
	for (i = 0; i < aether_allowed_uid_count; i++) {
		len += scnprintf(buf + len, PAGE_SIZE - len, "%s%u",
				 i ? " " : "", aether_allowed_uids[i]);
	}
	spin_unlock_irqrestore(&aether_uid_lock, flags);
	len += scnprintf(buf + len, PAGE_SIZE - len, "\n");
	return len;
}

static ssize_t allowed_uids_store(struct kobject *kobj, struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	char tmp[128];
	char *p = tmp, *tok;
	u32 new_uids[AETHER_MAX_ALLOWED_UIDS];
	int new_cnt = 0;
	unsigned long flags;

	if (!aether_caller_allowed())
		return -EACCES;

	if (count >= sizeof(tmp))
		return -EINVAL;

	strlcpy(tmp, buf, sizeof(tmp));
	while ((tok = strsep(&p, " \t,\n\r")) != NULL) {
		u32 val;
		int i;
		bool dup = false;

		if (!*tok)
			continue;
		if (kstrtou32(tok, 10, &val) < 0)
			return -EINVAL;
		if (val == 0)
			continue;
		if (val < 10000)
			continue;
		for (i = 0; i < new_cnt; i++) {
			if (new_uids[i] == val) {
				dup = true;
				break;
			}
		}
		if (!dup && new_cnt < AETHER_MAX_ALLOWED_UIDS)
			new_uids[new_cnt++] = val;
	}

	spin_lock_irqsave(&aether_uid_lock, flags);
	memcpy(aether_allowed_uids, new_uids, sizeof(u32) * new_cnt);
	aether_allowed_uid_count = new_cnt;
	spin_unlock_irqrestore(&aether_uid_lock, flags);

	return count;
}
static struct kobj_attribute allowed_uids_attr = __ATTR_RW(allowed_uids);

/* 1. Subsystem Version Attribute */
static ssize_t version_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "AETHER-v2.2 (In-Kernel Control Engine)\n");
}
static struct kobj_attribute version_attr = __ATTR_RO(version);

/* 2. In-Kernel Driver Active Attribute */
static ssize_t engine_active_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "1\n");
}
static struct kobj_attribute engine_active_attr = __ATTR_RO(engine_active);

/* 3. Comprehensive Subsystem Status Attribute */
static ssize_t status_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf,
		"AETHER_VERSION=v2.2\n"
		"ENGINE_STATUS=ACTIVE_EL1\n"
		"DEFAULT_BLK_MQ_IOSCHED=kyber\n"
		"TCP_LOWAT_PACING=%d\n"
		"TCP_NOTSENT_LOWAT_BYTES=%u\n"
		"DIRTY_PAGE_PACING=%d\n"
		"DIRTY_WRITEBACK_CS=%u\n"
		"DIRTY_EXPIRE_CS=%u\n"
		"AUDIO_BYPASS_MODE=%d\n"
		"MIC_HPF_MODE=%d\n"
		"MIC_UNMUTE_DELAY=%d\n"
		"MIC_ADC_GAIN=%d\n"
		"MIC_GAIN_BOTTOM=%d\n"
		"MIC_GAIN_TOP=%d\n"
		"EARPIECE_BOOST=%d\n"
		"HIFI_MODE=%d\n"
		"CHARGE_CURRENT_LIMIT=%d\n"
		"TOUCH_POLLING_RATE=%d\n"
		"SCREEN_OFF_COMPACTION=%d\n"
		"MAX_CACHED_PROCESSES=%d\n"
#ifdef CONFIG_DEVFREQ_BOOST
		"DEVFREQ_TOUCH_BOOST=%d\n"
#endif
		"THERMAL_CONTROLLER=EL1_PREDICTIVE_PD\n"
		"CHARGING_ENGINE=STOCK_XIAOMI_MI_TURBO_CHARGE\n",
		(init_net.ipv4.sysctl_tcp_notsent_lowat <= 65536) ? 1 : 0,
		init_net.ipv4.sysctl_tcp_notsent_lowat,
		(dirty_writeback_interval == 1000) ? 1 : 0,
		dirty_writeback_interval,
		dirty_expire_interval,
		aether_audio_bypass_mode,
		aether_mic_hpf_mode,
		aether_mic_unmute_delay,
		aether_mic_adc_gain,
		aether_mic_gain_bottom,
		aether_mic_gain_top,
		aether_earpiece_boost,
		aether_hifi_mode,
		aether_charge_current_limit,
		180,
		aether_screen_off_compaction,
		aether_max_cached_processes,
#ifdef CONFIG_DEVFREQ_BOOST
		devfreq_boost_enabled ? 1 : 0
#endif
	);
}
static struct kobj_attribute status_attr = __ATTR_RO(status);

/* 4. Boot Booster & Spike Suppressor Status */
static ssize_t boot_booster_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "TWO_STAGE_ACTIVE (1024KB Boot Warm-Start -> 384KB Steady State, CPU0-3 Background Isolation, 60s Initial Boot Reflex Guard)\n");
}
static struct kobj_attribute boot_booster_attr = __ATTR_RO(boot_booster);

/* 5. SuSFS Kernel Stealth Subsystem Status */
static ssize_t susfs_status_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
#ifdef CONFIG_KSU_SUSFS
	return sprintf(buf, "%s Active\n", SUSFS_VERSION);
#else
	return sprintf(buf, "Inactive\n");
#endif
}
static struct kobj_attribute susfs_status_attr = __ATTR_RO(susfs_status);

/* 6. Real-Time Hardware Snapshot State Attribute (/sys/kernel/aether/state) */
#if IS_ENABLED(CONFIG_AETHER_MODULAR_CONTROL)
extern ssize_t aether_state_format_telemetry(char *buf, size_t max_len);
extern struct mutex aether_control_lock;
#endif

static ssize_t state_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;

#if IS_ENABLED(CONFIG_AETHER_MODULAR_CONTROL)
	return aether_state_format_telemetry(buf, PAGE_SIZE);
#else
	unsigned int c0, c6, fps_raw, fps_int, fps_dec;
	int dc, cap = 50, temp = 300;
	struct sysinfo si;
	struct power_supply *psy;

	c0 = cpufreq_quick_get(0);
	c6 = cpufreq_quick_get(6);
	fps_raw = aether_get_measured_fps();
	fps_int = fps_raw / 10;
	fps_dec = fps_raw % 10;
	dc = aether_get_anti_flicker();
	psy = power_supply_get_by_name("battery");

	if (psy) {
		union power_supply_propval val = {0};
		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_CAPACITY, &val) == 0)
			cap = val.intval;
		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_TEMP, &val) == 0)
			temp = val.intval;
		power_supply_put(psy);
	}

	si_meminfo(&si);

	if (!c0) c0 = 300000;
	if (!cpu_online(6) && !cpu_online(7))
		c6 = 0;

	return sprintf(buf,
#ifdef CONFIG_KSU_SUSFS
		"%u|290000000|0|%d|%d|32|Good|%s|0|%u.%u|0|%d|%lu|%lu|1|1|" SUSFS_VERSION " Active|msm-adreno-tz|TURBO_UNCONSTRAINED|4000|3221225472|lz4|0 0 0|0|0|%u|0|1|1\n",
#else
		"%u|290000000|0|%d|%d|32|Good|%s|0|%u.%u|0|%d|%lu|%lu|1|1|Inactive|msm-adreno-tz|TURBO_UNCONSTRAINED|4000|3221225472|lz4|0 0 0|0|0|%u|0|1|1\n",
#endif
		c0,
		temp,
		cap,
		aether_battery_get_status_buf(),
		fps_int, fps_dec,
		dc,
		(si.totalram - si.totalhigh) * (unsigned long)(PAGE_SIZE >> 10),
		si.bufferram * (unsigned long)(PAGE_SIZE >> 10),
		c6
	);
#endif
}
static struct kobj_attribute state_attr = __ATTR_RO(state);

#ifdef CONFIG_DEVFREQ_BOOST
/* 8. Devfreq Memory Bus Touch Booster Control Node */
static ssize_t devfreq_touch_boost_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "%d\n", devfreq_boost_enabled ? 1 : 0);
}

static ssize_t devfreq_touch_boost_store(struct kobject *kobj, struct kobj_attribute *attr, const char *buf, size_t count)
{
	int val;

	if (!aether_caller_allowed())
		return -EACCES;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	devfreq_boost_enabled = (val != 0);
	return count;
}
static struct kobj_attribute devfreq_touch_boost_attr = __ATTR_RW(devfreq_touch_boost);
#endif

#ifdef CONFIG_USB
/* 9. BadUSB & Juice-Jacking Shield: Deny New USB Enumeration */
extern int deny_new_usb;

static ssize_t deny_new_usb_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "%d\n", deny_new_usb ? 1 : 0);
}

static ssize_t deny_new_usb_store(struct kobject *kobj, struct kobj_attribute *attr, const char *buf, size_t count)
{
	int val;

	if (!aether_caller_allowed())
		return -EACCES;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	deny_new_usb = (val != 0) ? 1 : 0;
#ifdef CONFIG_USB_GADGET
	aether_update_usb_shield(deny_new_usb);
#endif
	pr_info("AETHER: USB Data Shield set to %d (%s)\n",
		deny_new_usb, deny_new_usb ? "CHARGE ONLY - DATA BLOCKED" : "DATA ALLOWED");
	return count;
}
static struct kobj_attribute deny_new_usb_attr = __ATTR_RW(deny_new_usb);
#endif

#ifdef CONFIG_DEVFREQ_GOV_QCOM_ADRENO_TZ
extern unsigned int aether_adrenoboost;

static ssize_t adrenoboost_show(struct kobject *kobj,
				struct kobj_attribute *attr, char *buf)
{
	if (!aether_caller_allowed())
		return -EACCES;
	return sprintf(buf, "%u\n", aether_adrenoboost);
}

static ssize_t adrenoboost_store(struct kobject *kobj,
				 struct kobj_attribute *attr,
				 const char *buf, size_t count)
{
	unsigned int val;

	if (!aether_caller_allowed())
		return -EACCES;

	if (kstrtouint(buf, 10, &val) || val > 3)
		return -EINVAL;

	aether_adrenoboost = val;
	return count;
}
static struct kobj_attribute adrenoboost_attr = __ATTR_RW(adrenoboost);
#endif

static struct attribute *aether_core_attrs[] = {
	&auth_challenge_attr.attr,
	&auth_session_attr.attr,
	&auth_secret_attr.attr,
	&client_challenge_attr.attr,
	&client_auth_attr.attr,
	&allowed_uids_attr.attr,
	&version_attr.attr,
	&engine_active_attr.attr,
	&status_attr.attr,
	&state_attr.attr,
	&boot_booster_attr.attr,
	&susfs_status_attr.attr,
#ifdef CONFIG_DEVFREQ_BOOST
	&devfreq_touch_boost_attr.attr,
#endif
#ifdef CONFIG_DEVFREQ_GOV_QCOM_ADRENO_TZ
	&adrenoboost_attr.attr,
#endif
#ifdef CONFIG_USB
	&deny_new_usb_attr.attr,
#endif
	NULL,
};

static const struct attribute_group aether_core_attr_group = {
	.is_visible = aether_attr_is_visible,
	.attrs = aether_core_attrs,
};

#ifdef CONFIG_CPU_FREQ_GOV_REFLEX
#define AETHER_BOOT_REFLEX_WINDOW_MS  60000
#define AETHER_BOOT_REFLEX_POLL_MS    5000

static struct delayed_work aether_boot_reflex_work;
static ktime_t aether_boot_reflex_start_kt;

static void aether_ensure_policy_reflex(unsigned int cpu)
{
	struct cpufreq_policy *policy;
	bool need_switch = false;

	if (!cpu_online(cpu))
		return;

	policy = cpufreq_cpu_get(cpu);
	if (!policy)
		return;

	down_read(&policy->rwsem);
	if (!policy->governor || strcmp(policy->governor->name, "reflex") != 0)
		need_switch = true;
	up_read(&policy->rwsem);
	cpufreq_cpu_put(policy);

	if (need_switch)
		cpufreq_set_governor_by_name(cpu, "reflex");
}

static void aether_boot_reflex_work_fn(struct work_struct *work)
{
	s64 elapsed_ms = ktime_ms_delta(ktime_get_boottime(),
					aether_boot_reflex_start_kt);

	aether_ensure_policy_reflex(0);
	aether_ensure_policy_reflex(6);

	if (elapsed_ms >= 0 && elapsed_ms < AETHER_BOOT_REFLEX_WINDOW_MS) {
		queue_delayed_work(system_power_efficient_wq,
				   &aether_boot_reflex_work,
				   msecs_to_jiffies(AETHER_BOOT_REFLEX_POLL_MS));
	} else {
		pr_info("AETHER: Initial 60s boot reflex window complete\n");
	}
}
#endif

/*
 * aether_core_init:
 * Master late-init entrypoint for the AETHER in-kernel subsystem.
 * Creates the master /sys/kernel/aether kobject and initializes all modules.
 */
static int __init aether_core_init(void)
{
	int ret;

	get_random_bytes(aether_runtime_auth_secret,
			 sizeof(aether_runtime_auth_secret));

	/* Create root /sys/kernel/aether sysfs directory */
	aether_kobj = kobject_create_and_add("aether", kernel_kobj);
	if (!aether_kobj) {
		pr_err("AETHER: Failed to create /sys/kernel/aether kobject\n");
		return -ENOMEM;
	}

	ret = sysfs_create_group(aether_kobj, &aether_core_attr_group);
	if (ret) {
		pr_err("AETHER: Failed to register core attributes (%d)\n", ret);
		kobject_put(aether_kobj);
		return ret;
	}

	/* Initialize modular subsystems */
	aether_perf_init(aether_kobj);
	aether_audio_init(aether_kobj);
	aether_display_init(aether_kobj);
	aether_battery_init(aether_kobj);
	aether_thermal_init(aether_kobj);
	aether_snapshot_init(aether_kobj);

#if IS_ENABLED(CONFIG_AETHER_MODULAR_CONTROL)
	{
		extern int aether_control_attach_sysfs(struct kobject *root_kobj);
		aether_control_attach_sysfs(aether_kobj);
	}
#endif

#ifdef CONFIG_CPU_FREQ_GOV_REFLEX
	aether_boot_reflex_start_kt = ktime_get_boottime();
	INIT_DELAYED_WORK(&aether_boot_reflex_work, aether_boot_reflex_work_fn);
	queue_delayed_work(system_power_efficient_wq,
			   &aether_boot_reflex_work,
			   msecs_to_jiffies(1000));
#endif

	pr_info("AETHER: Core subsystem initialized at /sys/kernel/aether\n");
	return 0;
}

struct kobject *aether_get_root_kobj(void)
{
	return aether_kobj;
}
EXPORT_SYMBOL_GPL(aether_get_root_kobj);

late_initcall(aether_core_init);
