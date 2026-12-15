// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi Millet network packet wake-up submodule for Rothko (Linux 6.18).
 * Aligned with stock 6.1 millet_pkg.ko.
 */

#include <linux/atomic.h>
#include <linux/init.h>
#include <linux/ip.h>
#include <linux/ipv6.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/netfilter.h>
#include <linux/netfilter_ipv4.h>
#include <linux/netfilter_ipv6.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <net/ipv6.h>
#include <net/net_namespace.h>
#include <net/sock.h>

#include "millet.h"

#define MAX_REC_UID		64

static u32 uid_rec[MAX_REC_UID];
static DEFINE_SPINLOCK(pkg_uid_lock);

int pkg_stat_show(struct seq_file *m, void *v)
{
	int i;

	for (i = 0; i < MAX_REC_UID; i++) {
		u32 uid = READ_ONCE(uid_rec[i]);

		if (uid)
			seq_printf(m, "%u\t", uid);
	}
	seq_puts(m, "\n");
	return 0;
}
EXPORT_SYMBOL_GPL(pkg_stat_show);

static void pkg_add_uid(u32 uid)
{
	unsigned long flags;
	int i, empty_slot = MAX_REC_UID;

	if (!uid)
		return;

	spin_lock_irqsave(&pkg_uid_lock, flags);
	for (i = 0; i < MAX_REC_UID; i++) {
		u32 cur = READ_ONCE(uid_rec[i]);

		if (cur == uid) {
			spin_unlock_irqrestore(&pkg_uid_lock, flags);
			return;
		}
		if (cur == 0 && empty_slot == MAX_REC_UID)
			empty_slot = i;
	}

	if (empty_slot < MAX_REC_UID) {
		WRITE_ONCE(uid_rec[empty_slot], uid);
		spin_unlock_irqrestore(&pkg_uid_lock, flags);
		return;
	}
	spin_unlock_irqrestore(&pkg_uid_lock, flags);

	pr_err("millet-millet_pkg: %s : add uid:%u failed (full)!\n",
	       __func__, uid);
}

static void pkg_del_uid(u32 uid)
{
	unsigned long flags;
	int i;

	if (!uid)
		return;

	spin_lock_irqsave(&pkg_uid_lock, flags);
	for (i = 0; i < MAX_REC_UID; i++) {
		if (READ_ONCE(uid_rec[i]) == uid) {
			WRITE_ONCE(uid_rec[i], 0);
			break;
		}
	}
	spin_unlock_irqrestore(&pkg_uid_lock, flags);
}

static void pkg_clear_all_uid(void)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&pkg_uid_lock, flags);
	for (i = 0; i < MAX_REC_UID; i++)
		WRITE_ONCE(uid_rec[i], 0);
	spin_unlock_irqrestore(&pkg_uid_lock, flags);
}

static void pkg_recv_hook(void *data, unsigned int len)
{
	const struct millet_userconf *conf = data;

	if (!conf || len < sizeof(*conf))
		return;

	switch (conf->mod.u_priv.pkg.cmd) {
	case ADD_UID:
		pkg_add_uid((u32)conf->mod.u_priv.pkg.uid);
		break;
	case DEL_UID:
		pkg_del_uid((u32)conf->mod.u_priv.pkg.uid);
		break;
	case CLEAR_ALL_UID:
		pkg_clear_all_uid();
		break;
	default:
		break;
	}
}

static int pkg_sendmsg(struct task_struct *tsk, struct millet_data *data,
		       struct millet_sock *sk)
{
	if (!tsk || !data || !sk) {
		pr_err("millet-millet_pkg: %s input invalid\n", __func__);
		return MILLET_ERR;
	}

	data->msg_type = MSG_TO_USER;
	data->owner = PKG_TYPE;
	data->uid = data->mod.k_priv.pkg.pkg_owner;
	return millet_sendto_user(tsk, data, sk);
}

static void pkg_init_millet(struct millet_sock *sk)
{
	if (!sk)
		return;

	sk->mod[PKG_TYPE].monitor = PKG_TYPE;
	sk->mod[PKG_TYPE].active = 1;
}

static void pkg_check_and_report(const struct sk_buff *skb, const char *caller)
{
	struct sock *sk;
	u32 uid;
	int i;

	sk = skb_to_full_sk(skb);
	if (!sk || !sk_fullsock(sk))
		return;

	uid = from_kuid(&init_user_ns, sk_uid(sk));
	if (uid < READ_ONCE(frozen_uid_min))
		return;

	for (i = 0; i < MAX_REC_UID; i++) {
		if (READ_ONCE(uid_rec[i]) != uid)
			continue;

		/* One-shot atomic consume matching stock millet_pkg.ko */
		if (cmpxchg(&uid_rec[i], uid, 0) == uid) {
			struct millet_data msg;

			memset(&msg, 0, sizeof(msg));
			msg.mod.k_priv.pkg.pkg_owner = (int)uid;
			msg.mod.k_priv.pkg.owner_pid = 0;
			if (millet_sendmsg(PKG_TYPE, current, &msg) < 0)
				pr_err("millet-millet_pkg: %s : up report failed!\n",
				       caller);
		}
		break;
	}
}

static unsigned int pkg_ip4_in(void *priv, struct sk_buff *skb,
			       const struct nf_hook_state *state)
{
	struct iphdr _iph;
	const struct iphdr *iph;

	if (!skb)
		return NF_ACCEPT;

	iph = skb_header_pointer(skb, 0, sizeof(_iph), &_iph);
	if (!iph || iph->protocol != IPPROTO_TCP)
		return NF_ACCEPT;

	pkg_check_and_report(skb, __func__);
	return NF_ACCEPT;
}

#if IS_BUILTIN(CONFIG_IPV6)
static unsigned int pkg_ip6_in(void *priv, struct sk_buff *skb,
			       const struct nf_hook_state *state)
{
	unsigned int thoff = 0;
	unsigned short frag_off = 0;

	if (!skb)
		return NF_ACCEPT;

	if (ipv6_find_hdr(skb, &thoff, -1, &frag_off, NULL) != IPPROTO_TCP)
		return NF_ACCEPT;

	pkg_check_and_report(skb, __func__);
	return NF_ACCEPT;
}
#endif

static unsigned int pkg_ip4_out(void *priv, struct sk_buff *skb,
				const struct nf_hook_state *state)
{
	return NF_ACCEPT;
}

#if IS_BUILTIN(CONFIG_IPV6)
static unsigned int pkg_ip6_out(void *priv, struct sk_buff *skb,
				const struct nf_hook_state *state)
{
	return NF_ACCEPT;
}
#endif

static struct nf_hook_ops pkg_nf_ops[] = {
	{
		.hook = pkg_ip4_in,
		.pf = NFPROTO_IPV4,
		.hooknum = NF_INET_LOCAL_IN,
		.priority = NF_IP_PRI_SELINUX_LAST + 1,
	},
#if IS_BUILTIN(CONFIG_IPV6)
	{
		.hook = pkg_ip6_in,
		.pf = NFPROTO_IPV6,
		.hooknum = NF_INET_LOCAL_IN,
		.priority = NF_IP6_PRI_SELINUX_LAST + 1,
	},
#endif
	{
		.hook = pkg_ip4_out,
		.pf = NFPROTO_IPV4,
		.hooknum = NF_INET_LOCAL_OUT,
		.priority = NF_IP_PRI_SELINUX_LAST + 1,
	},
#if IS_BUILTIN(CONFIG_IPV6)
	{
		.hook = pkg_ip6_out,
		.pf = NFPROTO_IPV6,
		.hooknum = NF_INET_LOCAL_OUT,
		.priority = NF_IP6_PRI_SELINUX_LAST + 1,
	},
#endif
};

static int __init millet_pkg_init(void)
{
	int ret;

	pr_info("millet-millet_pkg: enter millet_pkg_init func!\n");
	pkg_clear_all_uid();

	ret = nf_register_net_hooks(&init_net, pkg_nf_ops,
				    ARRAY_SIZE(pkg_nf_ops));
	if (ret < 0) {
		pr_err("millet-millet_pkg: nf_register_hooks(millet hooks) error\n");
		return ret;
	}

	pr_info("millet-millet_pkg: nf_register_hooks(millet hooks) success\n");
	register_millet_hook(PKG_TYPE, pkg_recv_hook, pkg_sendmsg,
			     pkg_init_millet);
	init_millet_subsystem(PKG_TYPE);
	return 0;
}

late_initcall(millet_pkg_init);
