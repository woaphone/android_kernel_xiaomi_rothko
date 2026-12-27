// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi Millet core netlink transport & procfs interface for Rothko (Linux 6.18).
 * Wire ABI aligned byte-for-byte with stock 6.1 millet_core.ko.
 */

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/netlink.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <net/net_namespace.h>
#include <net/netlink.h>
#include <net/sock.h>

#include "millet.h"

unsigned int millet_debug;
module_param(millet_debug, uint, 0644);

unsigned int frozen_uid_min = MILLET_DEFAULT_FROZEN_UID_MIN;
module_param(frozen_uid_min, uint, 0644);
EXPORT_SYMBOL_GPL(frozen_uid_min);

unsigned long binder_warn_ahead_space = MILLET_DEFAULT_WARN_AHEAD_SPACE;
module_param(binder_warn_ahead_space, ulong, 0644);
EXPORT_SYMBOL_GPL(binder_warn_ahead_space);

int millet_freeze_switch;
module_param(millet_freeze_switch, int, 0660);

int millet_v = MILLET_VERSION;
struct proc_dir_entry *millet_rootdir;

static struct millet_sock millet_sk;

static const char *const NAME_ARRAY[MILLET_TYPES_NUM + 1] = {
	[O_TYPE] = "NULL",
	[SIG_TYPE] = "SIG",
	[BINDER_TYPE] = "BINDER",
	[BINDER_STAT_TYPE] = "BINDER_STAT",
	[MEM_TYPE] = "MEM",
	[PKG_TYPE] = "PKG",
	[HANDSHK_TYPE] = "HANDSHK",
	[MILLET_TYPES_NUM] = "invalid",
};

static inline bool millet_type_valid(int type)
{
	return type > O_TYPE && type < MILLET_TYPES_NUM;
}

int judge_millet_freeze_switch(void)
{
	return READ_ONCE(millet_freeze_switch) == 1;
}
EXPORT_SYMBOL_GPL(judge_millet_freeze_switch);

static void dump_send_msg(const struct millet_data *msg)
{
	if (!READ_ONCE(millet_debug))
		return;

	pr_info("millet_millet-core: -----up-report msg-head dump-----\n");
	if (!msg) {
		pr_err("millet_millet-core: msg is NULL\n");
		return;
	}

	pr_info("millet_millet-core: up msg: %d\n", msg->msg_type);
	pr_info("millet_millet-core: up type: %d\n", msg->owner);
	pr_info("millet_millet-core: up src_port: 0x%lx\n", msg->src_port);
	pr_info("millet_millet-core: up dest_port: 0x%lx\n", msg->dst_port);
	pr_info("millet_millet-core: up uid: %d\n", msg->uid);
}

static void dump_recv_msg(const struct millet_userconf *msg)
{
	if (!READ_ONCE(millet_debug))
		return;

	pr_info("millet_millet-core: -----recv msg from user-----\n");
	if (!msg) {
		pr_err("millet_millet-core: msg is NULL\n");
		return;
	}

	pr_info("millet_millet-core: msg: %d\n", msg->msg_type);
	pr_info("millet_millet-core: type: %d\n", msg->owner);
	pr_info("millet_millet-core: src_port: 0x%lx\n", msg->src_port);
	pr_info("millet_millet-core: dest_port: 0x%lx\n", msg->dst_port);
}

int millet_sendto_user(struct task_struct *tsk, struct millet_data *data,
		       struct millet_sock *sk)
{
	struct sk_buff *skb;
	struct nlmsghdr *nlh;
	struct millet_data *msg;
	int owner, monitor;
	u32 dst_pid;
	int ret;

	if (!data || !sk || !sk->sock) {
		pr_err("millet_millet-core: %s:msg or msg type is invalid! %d\n",
		       __func__, data ? data->msg_type : -1);
		return MILLET_ERR;
	}

	if (data->msg_type <= O_MSG || data->msg_type >= MSG_END) {
		pr_err("millet_millet-core: %s:msg or msg type is invalid! %d\n",
		       __func__, data->msg_type);
		return MILLET_ERR;
	}

	owner = data->owner;
	if (!millet_type_valid(owner))
		return MILLET_ERR;

	monitor = READ_ONCE(sk->mod[owner].monitor);
	if (!millet_type_valid(monitor))
		monitor = owner;

	if (!READ_ONCE(sk->mod[monitor].active))
		return MILLET_ERR;

	if (!READ_ONCE(sk->mod[monitor].in_use)) {
		if (READ_ONCE(millet_debug))
			pr_err("millet_millet-core: monitor %d no hand shake!!\n",
			       monitor);
		return MILLET_ERR;
	}

	skb = nlmsg_new(sizeof(struct millet_data), GFP_ATOMIC);
	if (!skb) {
		pr_err("millet_millet-core: %s alloc_skb failed! %d\n",
		       __func__, owner);
		return MILLET_ERR;
	}

	nlh = nlmsg_put(skb, 0, 0, 0, sizeof(struct millet_data), 0);
	if (!nlh) {
		nlmsg_free(skb);
		return MILLET_ERR;
	}

	msg = nlmsg_data(nlh);
	memset(msg, 0, sizeof(*msg));
	memcpy(msg, data, sizeof(*msg));
	msg->src_port = MILLET_KERNEL_ID;
	msg->dst_port = MILLET_USER_ID;
	msg->monitor = monitor;
	ktime_get_ts64(&msg->tm);

	dump_send_msg(msg);

	dst_pid = READ_ONCE(sk->mod[monitor].pid);
	ret = netlink_unicast(sk->sock, skb, dst_pid, MSG_DONTWAIT);
	if (ret < 0) {
		if (READ_ONCE(millet_debug))
			pr_err("millet_millet-core: nlmsg_unicast failed! %s errno %d\n",
			       __func__, ret);
		return MILLET_ERR;
	}

	if (READ_ONCE(millet_debug))
		pr_info("millet_millet-core: nlmsg_unicast snd msg success to %u\n",
			dst_pid);

	return MILLET_OK;
}
EXPORT_SYMBOL_GPL(millet_sendto_user);

int millet_sendmsg(enum MILLET_TYPE type, struct task_struct *tsk,
		   struct millet_data *data)
{
	send_hook send_fn;
	ktime_t start, end;
	s64 delta_us;
	unsigned long flags;
	int ret;

	if (!millet_type_valid(type)) {
		pr_err("millet_millet-core: wrong type valid %d\n", type);
		return MILLET_ERR;
	}

	send_fn = READ_ONCE(millet_sk.mod[type].send_to);
	if (!send_fn) {
		pr_err("millet_millet-core: mod %d send_to interface is NULL\n",
		       type);
		return MILLET_ERR;
	}

	start = ktime_get();
	ret = send_fn(tsk, data, &millet_sk);

	if (READ_ONCE(millet_sk.mod[type].active)) {
		struct mod_info *mod = &millet_sk.mod[type];

		spin_lock_irqsave(&mod->lock, flags);
		if (ret > 0)
			mod->send_suc++;
		else if (ret < 0)
			mod->send_fail++;

		end = ktime_get();
		delta_us = ktime_us_delta(end, start);
		if (delta_us > 0)
			mod->runtime += (u64)delta_us;
		spin_unlock_irqrestore(&mod->lock, flags);
	}

	return ret;
}
EXPORT_SYMBOL_GPL(millet_sendmsg);

int register_millet_hook(int type, recv_hook recv_from, send_hook send_to,
			 init_hook init)
{
	struct mod_info *mod;

	if (!millet_type_valid(type)) {
		pr_err("millet_millet-core: %s: type is invalid! %d\n",
		       __func__, type);
		return MILLET_ERR;
	}

	mod = &millet_sk.mod[type];
	if (READ_ONCE(mod->init)) {
		pr_err("millet_millet-core: %s: init has been registered %d\n",
		       __func__, type);
		return MILLET_ERR;
	}
	WRITE_ONCE(mod->init, init);

	if (READ_ONCE(mod->recv_from)) {
		pr_err("millet_millet-core: %s: recv_from has been registered %d\n",
		       __func__, type);
		return MILLET_ERR;
	}
	WRITE_ONCE(mod->recv_from, recv_from);

	if (READ_ONCE(mod->send_to)) {
		pr_err("millet_millet-core: %s: send_to has been registered %d\n",
		       __func__, type);
		return MILLET_ERR;
	}
	WRITE_ONCE(mod->send_to, send_to);

	if (READ_ONCE(millet_debug)) {
		pr_info("millet_millet-core: type %d register hook\n", type);
		dump_stack();
	}

	return 0;
}
EXPORT_SYMBOL_GPL(register_millet_hook);

int unregister_millet_hook(int type)
{
	struct mod_info *mod;

	if (!millet_type_valid(type)) {
		pr_err("millet_millet-core: %s: type is invalid! %d\n",
		       __func__, type);
		return MILLET_ERR;
	}

	mod = &millet_sk.mod[type];
	WRITE_ONCE(mod->active, 0);
	WRITE_ONCE(mod->recv_from, NULL);
	WRITE_ONCE(mod->send_to, NULL);
	WRITE_ONCE(mod->init, NULL);
	return 0;
}
EXPORT_SYMBOL_GPL(unregister_millet_hook);

int init_millet_subsystem(int type)
{
	struct mod_info *mod;
	init_hook init_fn;

	if (!millet_type_valid(type)) {
		pr_err("millet_millet-core: %s: type is invalid! %d\n",
		       __func__, type);
		return MILLET_ERR;
	}

	mod = &millet_sk.mod[type];
	mod->id = type;
	WRITE_ONCE(mod->pid, 0);
	WRITE_ONCE(mod->in_use, 0);
	spin_lock_init(&mod->lock);

	init_fn = READ_ONCE(mod->init);
	if (init_fn)
		init_fn(&millet_sk);

	strscpy(mod->name, NAME_ARRAY[type], sizeof(mod->name));
	return 0;
}
EXPORT_SYMBOL_GPL(init_millet_subsystem);

static void recv_handler(struct sk_buff *skb)
{
	struct nlmsghdr *nlh;
	struct millet_userconf *conf;
	uid_t sender_uid;
	int owner;

	if (!skb) {
		pr_err("millet_millet-core: recv_handler %s: skb is NULL!\n",
		       __func__);
		return;
	}

	sender_uid = from_kuid(&init_user_ns, NETLINK_CREDS(skb)->uid);
	if (sender_uid > MILLET_MAX_ALLOWED_UID) {
		pr_err("millet_millet-core: uid: %u, permission denied\n",
		       sender_uid);
		return;
	}

	if (READ_ONCE(millet_debug))
		pr_info("millet_millet-core: kernel millet receive msg now\n");

	if (skb->len < NLMSG_HDRLEN) {
		pr_err("millet_millet-core: msg len is invalid\n");
		return;
	}

	nlh = nlmsg_hdr(skb);
	if (nlh->nlmsg_len < NLMSG_LENGTH(sizeof(struct millet_userconf)) ||
	    nlh->nlmsg_len > skb->len) {
		pr_err("millet_millet-core: msg len err %u need %u\n",
		       nlh->nlmsg_len,
		       (unsigned int)NLMSG_LENGTH(sizeof(struct millet_userconf)));
		return;
	}

	conf = nlmsg_data(nlh);
	if (conf->src_port != MILLET_USER_ID) {
		if (READ_ONCE(millet_debug)) {
			pr_err("millet_millet-core: src_port %lx invalid! from %u need len %u len %u\n",
			       conf->src_port, nlh->nlmsg_pid,
			       (unsigned int)NLMSG_LENGTH(sizeof(struct millet_userconf)),
			       nlh->nlmsg_len);
			pr_err("millet_millet-core: -------invalid msg dump------\n");
			pr_err("millet_millet-core: **current pid %d****\n",
			       task_pid_nr(current));
		}
		dump_recv_msg(conf);
		return;
	}

	if (conf->dst_port != MILLET_KERNEL_ID) {
		pr_err("millet_millet-core: dst_port is %lx not kernel!\n",
		       conf->dst_port);
		return;
	}

	owner = conf->owner;
	if (!millet_type_valid(owner)) {
		pr_err("millet_millet-core: mod %d is not valid!\n", owner);
		return;
	}

	if (conf->msg_type == LOOPBACK_MSG) {
		struct millet_data msg;

		memset(&msg, 0, sizeof(msg));
		msg.owner = owner;
		msg.msg_type = LOOPBACK_MSG;

		WRITE_ONCE(millet_sk.mod[owner].pid, nlh->nlmsg_pid);
		WRITE_ONCE(millet_sk.mod[owner].in_use, 1);

		dump_recv_msg(conf);
		millet_sendto_user(current, &msg, &millet_sk);
	} else if (conf->msg_type == MSG_TO_KERN) {
		recv_hook recv_fn = READ_ONCE(millet_sk.mod[owner].recv_from);

		if (recv_fn)
			recv_fn(conf, sizeof(*conf));

		dump_recv_msg(conf);
	} else {
		pr_err("millet_millet-core: msg type is valid %d\n",
		       conf->msg_type);
	}
}

static int millet_sock_show(struct seq_file *m, void *v)
{
	u64 send_suc[MILLET_TYPES_NUM] = { 0 };
	u64 send_fail[MILLET_TYPES_NUM] = { 0 };
	u64 runtime[MILLET_TYPES_NUM] = { 0 };
	u64 total_suc = 0, total_fail = 0, total_rt = 0;
	unsigned long flags;
	int i;

	for (i = SIG_TYPE; i < MILLET_TYPES_NUM; i++) {
		struct mod_info *mod = &millet_sk.mod[i];

		spin_lock_irqsave(&mod->lock, flags);
		send_suc[i] = mod->send_suc;
		send_fail[i] = mod->send_fail;
		runtime[i] = mod->runtime;
		spin_unlock_irqrestore(&mod->lock, flags);
	}

	seq_puts(m, "-----------------------------\n");
	for (i = SIG_TYPE; i < MILLET_TYPES_NUM; i++) {
		if (!(send_suc[i] | send_fail[i]))
			continue;

		total_suc += send_suc[i];
		total_fail += send_fail[i];
		total_rt += runtime[i];

		seq_printf(m, "name: %s mod id %d:\n",
			   millet_sk.mod[i].name[0] ? millet_sk.mod[i].name : NAME_ARRAY[i],
			   i);
		seq_printf(m, "send suc: %llu\n", send_suc[i]);
		seq_printf(m, "send fail: %llu\n", send_fail[i]);
		seq_printf(m, "runtime: %llu us\n", runtime[i]);
	}

	seq_puts(m, "---------total info--------------------\n");
	seq_printf(m, "send_suc: %llu\n", total_suc);
	seq_printf(m, "send_fail: %llu\n", total_fail);
	seq_printf(m, "runtime: %llu us\n", total_rt);
	return 0;
}

static int millet_stat_open(struct inode *inode, struct file *file)
{
	return single_open(file, millet_sock_show, NULL);
}

static ssize_t millet_stat_write(struct file *file, const char __user *buf,
				 size_t count, loff_t *ppos)
{
	long val = 0;
	unsigned long flags;
	int i;

	if (count == 0)
		return 0;

	if (kstrtol_from_user(buf, count, 10, &val) < 0)
		val = 0;

	pr_info("millet_millet-core: input value number: %ld\n", val);
	if (val == 1) {
		for (i = SIG_TYPE; i < MILLET_TYPES_NUM; i++) {
			struct mod_info *mod = &millet_sk.mod[i];

			spin_lock_irqsave(&mod->lock, flags);
			mod->send_suc = 0;
			mod->send_fail = 0;
			mod->runtime = 0;
			spin_unlock_irqrestore(&mod->lock, flags);
		}
		pr_warn("millet_millet-core: stat reset now\n");
	}

	return count;
}

static const struct proc_ops millet_proc_fops = {
	.proc_open = millet_stat_open,
	.proc_read = seq_read,
	.proc_write = millet_stat_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int millet_version_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", millet_v);
	return 0;
}

static int millet_version_open(struct inode *inode, struct file *file)
{
	return single_open(file, millet_version_show, NULL);
}

static const struct proc_ops millet_version_fops = {
	.proc_open = millet_version_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int __init millet_init(void)
{
	struct netlink_kernel_cfg cfg = {
		.input = recv_handler,
	};
	int i;

	pr_info("millet_millet-core: enter millet_init func!\n");

	for (i = 0; i < MILLET_TYPES_NUM; i++) {
		spin_lock_init(&millet_sk.mod[i].lock);
		strscpy(millet_sk.mod[i].name, NAME_ARRAY[i],
			sizeof(millet_sk.mod[i].name));
	}

	millet_sk.sock = netlink_kernel_create(&init_net, NETLINK_MILLET, &cfg);
	if (!millet_sk.sock) {
		pr_err("millet_millet-core: %s: create socket error!\n",
		       __func__);
		return -ENOMEM;
	}

	millet_rootdir = proc_mkdir("millet", NULL);
	if (!millet_rootdir) {
		pr_err("millet_millet-core: create /proc/millet failed\n");
		return 0;
	}

	if (!proc_create("millet_stat", 0644, millet_rootdir, &millet_proc_fops))
		pr_err("millet_millet-core: create millet stat failed\n");

	if (!proc_create("version", 0644, millet_rootdir, &millet_version_fops))
		pr_err("millet_millet-core: create millet version failed\n");

	return 0;
}

fs_initcall(millet_init);
