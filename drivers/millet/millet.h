/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ROTHKO_MILLET_H
#define _ROTHKO_MILLET_H

#include <linux/build_bug.h>
#include <linux/cgroup.h>
#include <linux/freezer.h>
#include <linux/netlink.h>
#include <linux/sched.h>
#include <linux/sched/jobctl.h>
#include <linux/seq_file.h>
#include <linux/spinlock.h>
#include <linux/time64.h>
#include <linux/types.h>
#include <linux/uidgid.h>

/*
 * Stock Rothko 6.1 millet_core.ko Netlink protocol & wire constants.
 * Protocol 23 (NETLINK_SMC + 1) does not collide with any other Rothko 6.18
 * netlink protocol (rekernel_x=16, wlan=25, fgd=26, fp=29, vis=30, frs=31).
 */
#ifndef NETLINK_MILLET
#define NETLINK_MILLET			23
#endif

#define MILLET_KERNEL_ID		0x12341234UL
#define MILLET_USER_ID			0xabcddcbaUL

#define MILLET_EXT_LEN			6
#define MILLET_NAME_MAXLEN		32
#define MILLET_MAX_ALLOWED_UID		1000U
#define MILLET_DEFAULT_FROZEN_UID_MIN	10000U
#define MILLET_DEFAULT_WARN_AHEAD_SPACE	(1UL << 17)
#define MILLET_VERSION			1

#define MILLET_OK			1
#define MILLET_SKIP			0
#define MILLET_ERR			(-1)

enum MILLET_TYPE {
	O_TYPE = 0,
	SIG_TYPE = 1,
	BINDER_TYPE = 2,
	BINDER_STAT_TYPE = 3,
	MEM_TYPE = 4,
	PKG_TYPE = 5,
	HANDSHK_TYPE = 6,
	MILLET_TYPES_NUM = 7,
};

enum MSG_TYPE {
	O_MSG = 0,
	LOOPBACK_MSG = 1,
	MSG_TO_USER = 2,
	MSG_TO_KERN = 3,
	MSG_END = 4,
};

enum PKG_CMD {
	CMD_NOP = 0,
	ADD_UID = 1,
	DEL_UID = 2,
	CLEAR_ALL_UID = 3,
	CMD_END = 4,
};

enum BINDER_TRANS_TYPE {
	BINDER_OVERFLOW = 0,
	BINDER_REPLY = 1,
	BINDER_TRANS = 2,
	BINDER_WAIT4 = 3,
};

enum BINDER_STAT {
	BINDER_IN_IDLE = 0,
	BINDER_IN_BUSY = 1,
	BINDER_THREAD_IN_BUSY = 2,
	BINDER_PROC_IN_BUSY = 3,
	BINDER_IN_TRANSACTION = 4,
	BINDER_ST_NUM = 5,
};

enum SIG_STAT {
	KILLED_BY_PRO = 0,
	KILLED_BY_LMK = 1,
};

/*
 * Kernel -> userspace wire payload (144 bytes = 0x90).
 * Layout verified byte-for-byte against stock 6.1 millet_*.ko.
 */
struct millet_data {
	enum MILLET_TYPE owner;
	enum MILLET_TYPE monitor;
	enum MSG_TYPE msg_type;
	unsigned long src_port;
	unsigned long dst_port;
	int uid;
	struct timespec64 tm;
	unsigned long pri[MILLET_EXT_LEN];
	union {
		union {
			union {
				struct {
					void *caller_task;
					void *target_task;
					int caller_uid;
					int caller_pid;
					int caller_tid;
					int target_pid;
					bool is_oneway;
					int code;
				} trans;
				struct {
					void *task;
					int pid;
					enum BINDER_STAT reason;
					int extra;
				} stat;
			} binder;
			struct {
				void *caller_task;
				void *killed_task;
				int killed_pid;
				enum SIG_STAT reason;
			} sig;
			struct {
				int pkg_owner;
				int owner_pid;
			} pkg;
			struct {
				int reserve;
			} hs;
		} k_priv;
	} mod;
};

/*
 * Userspace -> kernel wire payload (80 bytes = 0x50).
 * Layout verified byte-for-byte against stock 6.1 millet_core/pkg/binder.ko.
 */
struct millet_userconf {
	enum MILLET_TYPE owner;
	enum MSG_TYPE msg_type;
	unsigned long src_port;
	unsigned long dst_port;
	unsigned long pri[MILLET_EXT_LEN];
	union {
		union {
			struct {
				enum PKG_CMD cmd;
				int uid;
			} pkg;
			struct {
				int uid;
			} binder_st;
			u64 raw;
		} u_priv;
	} mod;
};

/* Compile-time ABI verification against stock 6.1 millet_*.ko */
static_assert(sizeof(struct millet_data) == 144, "millet_data wire size must be 144 bytes");
static_assert(offsetof(struct millet_data, owner) == 0);
static_assert(offsetof(struct millet_data, monitor) == 4);
static_assert(offsetof(struct millet_data, msg_type) == 8);
static_assert(offsetof(struct millet_data, src_port) == 16);
static_assert(offsetof(struct millet_data, dst_port) == 24);
static_assert(offsetof(struct millet_data, uid) == 32);
static_assert(offsetof(struct millet_data, tm) == 40);
static_assert(offsetof(struct millet_data, pri) == 56);
static_assert(offsetof(struct millet_data, mod) == 104);
static_assert(offsetof(struct millet_data, mod.k_priv.binder.trans.caller_task) == 104);
static_assert(offsetof(struct millet_data, mod.k_priv.binder.trans.target_task) == 112);
static_assert(offsetof(struct millet_data, mod.k_priv.binder.trans.caller_uid) == 120);
static_assert(offsetof(struct millet_data, mod.k_priv.binder.trans.caller_pid) == 124);
static_assert(offsetof(struct millet_data, mod.k_priv.binder.trans.caller_tid) == 128);
static_assert(offsetof(struct millet_data, mod.k_priv.binder.trans.target_pid) == 132);
static_assert(offsetof(struct millet_data, mod.k_priv.binder.trans.is_oneway) == 136);
static_assert(offsetof(struct millet_data, mod.k_priv.binder.trans.code) == 140);
static_assert(offsetof(struct millet_data, mod.k_priv.binder.stat.task) == 104);
static_assert(offsetof(struct millet_data, mod.k_priv.binder.stat.pid) == 112);
static_assert(offsetof(struct millet_data, mod.k_priv.binder.stat.reason) == 116);
static_assert(offsetof(struct millet_data, mod.k_priv.binder.stat.extra) == 120);
static_assert(offsetof(struct millet_data, mod.k_priv.sig.caller_task) == 104);
static_assert(offsetof(struct millet_data, mod.k_priv.sig.killed_task) == 112);
static_assert(offsetof(struct millet_data, mod.k_priv.sig.killed_pid) == 120);
static_assert(offsetof(struct millet_data, mod.k_priv.sig.reason) == 124);
static_assert(offsetof(struct millet_data, mod.k_priv.pkg.pkg_owner) == 104);
static_assert(offsetof(struct millet_data, mod.k_priv.pkg.owner_pid) == 108);

static_assert(sizeof(struct millet_userconf) == 80, "millet_userconf wire size must be 80 bytes");
static_assert(offsetof(struct millet_userconf, owner) == 0);
static_assert(offsetof(struct millet_userconf, msg_type) == 4);
static_assert(offsetof(struct millet_userconf, src_port) == 8);
static_assert(offsetof(struct millet_userconf, dst_port) == 16);
static_assert(offsetof(struct millet_userconf, pri) == 24);
static_assert(offsetof(struct millet_userconf, mod) == 72);
static_assert(offsetof(struct millet_userconf, mod.u_priv.pkg.cmd) == 72);
static_assert(offsetof(struct millet_userconf, mod.u_priv.pkg.uid) == 76);
static_assert(offsetof(struct millet_userconf, mod.u_priv.binder_st.uid) == 72);

struct millet_sock;

typedef void (*recv_hook)(void *data, unsigned int len);
typedef int (*send_hook)(struct task_struct *tsk, struct millet_data *data,
			 struct millet_sock *sk);
typedef void (*init_hook)(struct millet_sock *sk);

struct mod_info {
	enum MILLET_TYPE id;
	enum MILLET_TYPE monitor;
	u32 pid;
	int in_use;
	recv_hook recv_from;
	send_hook send_to;
	init_hook init;
	spinlock_t lock;
	u64 send_suc;
	u64 send_fail;
	u64 runtime;
	char name[MILLET_NAME_MAXLEN];
	void *priv;
	int active;
};

struct millet_sock {
	struct sock *sock;
	struct mod_info mod[MILLET_TYPES_NUM];
};

extern unsigned int millet_debug;
extern unsigned int frozen_uid_min;
extern unsigned long binder_warn_ahead_space;
extern int millet_freeze_switch;
extern int millet_v;
extern struct proc_dir_entry *millet_rootdir;

int judge_millet_freeze_switch(void);
int millet_sendto_user(struct task_struct *tsk, struct millet_data *data,
		       struct millet_sock *sk);
int millet_sendmsg(enum MILLET_TYPE type, struct task_struct *tsk,
		   struct millet_data *data);
int register_millet_hook(int type, recv_hook recv_from, send_hook send_to,
			 init_hook init);
int unregister_millet_hook(int type);
int init_millet_subsystem(int type);
int pkg_stat_show(struct seq_file *m, void *v);

static inline bool millet_frozen_task_group(struct task_struct *task)
{
	if (!task)
		return false;

	if (freezing(task) ||
	    (READ_ONCE(task->__state) & TASK_FROZEN) ||
	    cgroup_task_frozen(task) ||
	    (READ_ONCE(task->jobctl) & JOBCTL_TRAP_FREEZE))
		return true;

	if (!(task->flags & PF_KTHREAD) && cgroup_freezing(task))
		return true;

	return false;
}

#endif /* _ROTHKO_MILLET_H */
