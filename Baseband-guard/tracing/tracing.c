#include "kernel_compat.h"
#include <linux/security.h>
#include <linux/errno.h>
#include <linux/cred.h>
#include <asm/barrier.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/string.h>

int bb_cred_prepare(struct cred *new, const struct cred *old, gfp_t gfp);
void bb_cred_transfer(struct cred *new, const struct cred *old);
int bb_bprm_set_creds(struct linux_binprm *bprm);

int __maybe_unused bbg_process_setpermissive(void);
int __maybe_unused bbg_test_domain_transition(u32 target_secid);

#ifdef BBG_USE_DEFINE_LSM
struct lsm_blob_sizes bbg_blob_sizes __ro_after_init = {
	.lbs_cred = sizeof(struct bbg_cred_security_struct),
};
#elif !defined(BBG_COMPAT_SELINUX_CRED)
static inline struct task_security_struct *selinux_cred(const struct cred *cred)
{
	return cred->security;
}
#endif

/*
 * SELinux domains a root implementation transitions into on execve.  A
 * process that passes through one of these, and every process it later
 * forks or execs, is treated as untrusted.
 */
static const char * const bbg_root_contexts[] = {
	"u:r:su:s0",		/* KernelSU (legacy), APatch */
	"u:r:ksu:s0",		/* KernelSU (current) */
	"u:r:magisk:s0",	/* Magisk */
};

static u32 bbg_root_sids[ARRAY_SIZE(bbg_root_contexts)];
static bool bbg_root_sids_valid;
static unsigned long bbg_resolve_deadline;

/*
 * A context string that no policy can define.  Before the first policy load
 * security_ctx_to_sid() answers every unrecognised context with
 * SECINITSID_KERNEL and reports success (security/selinux/ss/services.c,
 * the !selinux_initialized() branch), so a lookup that succeeds proves
 * nothing on its own.  While this probe still resolves, SELinux is not
 * ready and no result may be believed or cached.
 */
#define BBG_ABSENT_CONTEXT "u:r:baseband_guard_absent_probe:s0"

static bool bbg_selinux_ready(void)
{
	u32 sid;

	return security_secctx_to_secid(BBG_ABSENT_CONTEXT,
					strlen(BBG_ABSENT_CONTEXT), &sid) != 0;
}

/*
 * KernelSU injects its su domain into the already-loaded policy, so the
 * first execve after the policy load can still be too early to see it.
 * Keep re-resolving until one of the contexts appears, then latch.  Give up
 * and latch the empty result after this long so that a genuinely root-free
 * build does not pay for the lookups on every execve forever.
 */
#define BBG_RESOLVE_SETTLE (120 * HZ)

/*
 * Racing callers compute identical values, so the array contents never
 * disagree.  A policy reload can in principle renumber these SIDs; Android
 * loads its policy once during early init, so this is not handled.
 */
static bool bbg_is_root_domain(u32 secid)
{
	unsigned int i;

	if (!secid)
		return false;

	/*
	 * Pairs with the smp_store_release() below: a reader that sees the
	 * flag set must also see every bbg_root_sids[] store before it.
	 */
	if (!smp_load_acquire(&bbg_root_sids_valid)) {
		u32 sids[ARRAY_SIZE(bbg_root_contexts)];
		bool resolved_any = false;
		unsigned long deadline;

		if (!bbg_selinux_ready())
			return false;

		deadline = READ_ONCE(bbg_resolve_deadline);
		if (!deadline) {
			deadline = jiffies + BBG_RESOLVE_SETTLE;
			if (!deadline)
				deadline = 1;	/* 0 means "not armed yet" */
			WRITE_ONCE(bbg_resolve_deadline, deadline);
		}

		for (i = 0; i < ARRAY_SIZE(bbg_root_contexts); i++) {
			const char *ctx = bbg_root_contexts[i];

			if (security_secctx_to_secid(ctx, strlen(ctx), &sids[i]))
				sids[i] = 0;
			else
				resolved_any = true;
		}

		if (!resolved_any && time_before(jiffies, deadline))
			return false;

		for (i = 0; i < ARRAY_SIZE(bbg_root_contexts); i++)
			bbg_root_sids[i] = sids[i];

		/* Publish the table before the flag that advertises it. */
		smp_store_release(&bbg_root_sids_valid, true);
	}

	for (i = 0; i < ARRAY_SIZE(bbg_root_contexts); i++)
		if (secid == bbg_root_sids[i])
			return true;

	return false;
}

int bb_cred_prepare(struct cred *new, const struct cred *old,
					gfp_t gfp)
{
	const struct bbg_cred_security_struct *old_tsec = bbg_cred(old);
	struct bbg_cred_security_struct *tsec = bbg_cred(new);

	*tsec = *old_tsec;
	return 0;
}
void bb_cred_transfer(struct cred *new, const struct cred *old)
{
	const struct bbg_cred_security_struct *old_tsec = bbg_cred(old);
	struct bbg_cred_security_struct *tsec = bbg_cred(new);

	*tsec = *old_tsec;
}

int bb_bprm_set_creds(struct linux_binprm *bprm)
{
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 18, 0)
	struct task_security_struct *new_selinux_tsec;
	const struct task_security_struct *old_selinux_tsec;
#else
	struct cred_security_struct *new_selinux_tsec;
	const struct cred_security_struct *old_selinux_tsec;
#endif
	const struct bbg_cred_security_struct *old_bbg_tsec;
	struct bbg_cred_security_struct *new_bbg_tsec;

	old_selinux_tsec = selinux_cred(current_cred());
	new_selinux_tsec = selinux_cred(bprm->cred);
	new_bbg_tsec = bbg_cred(bprm->cred);
	old_bbg_tsec = bbg_cred(current_cred());

	new_bbg_tsec->is_untrusted_process = old_bbg_tsec->is_untrusted_process;

	if (new_bbg_tsec->is_untrusted_process) {
		return 0; // already flag as untrusted_process, no need check current domain
	}

	if (unlikely(
		bbg_is_root_domain(old_selinux_tsec->sid) ||
		bbg_is_root_domain(old_selinux_tsec->osid) ||
		bbg_is_root_domain(new_selinux_tsec->sid) ||
		bbg_is_root_domain(new_selinux_tsec->osid)
	)) {
		new_bbg_tsec->is_untrusted_process = 1;
		pr_info("baseband_guard: pid %d has been marked as untrusted process due to its selinux domain\n",
			current->pid);
	}

	return 0;
}

int __maybe_unused bbg_process_setpermissive(void)
{
	return 0;
}

int __maybe_unused bbg_test_domain_transition(u32 target_secid)
{
	return 0;
}

#ifndef BBG_USE_DEFINE_LSM
struct bbg_cred_security_struct* bbg_cred(const struct cred *cred) {
	return &((struct task_security_struct *)cred->security)->bbg_cred;
}
#endif
