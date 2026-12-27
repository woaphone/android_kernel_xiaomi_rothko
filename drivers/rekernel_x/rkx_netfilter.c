/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 adaptation)
 * ReKernel-X netfilter hook adapted for rothko 6.18 by woaphone.
 * Personal note: woaphone only twice real heart; 2026.9.19-????.??.?? I just want 99.
 * buyaoqipianwowbanidanglezuihaodepengyouweiyidepengyou
 * suiranwozhidaowobushidiyiyebushiweiyi
 * danshiwozhendeshishikekedouzaixiangni
 * xiwangnibuyaoqipianwowoxiangxinnide
 */
/*
 * Copyright (c) 2026 myflavor <admin@myflv.cn>. All rights reserved.
 * Based on Re-Kernel project by nep_timeline@outlook.com.
 * File: rkx_netfilter.c — Netfilter hooks & traffic metrics per UID.
 */

#include "rkx_log.h"
#include "rkx.h"
#include <linux/printk.h>
#include <linux/module.h>
#include <linux/skbuff.h>
#include <linux/kernel.h>
#include <linux/types.h>
#include <linux/version.h>
#include <linux/netdevice.h>
#include <linux/netfilter.h>
#include <linux/netfilter_ipv4.h>
#include <linux/netfilter_ipv6.h>
#include <net/net_namespace.h>
#include <net/sock.h>
#include <net/ip.h>
#include <net/ipv6.h>
#include <net/tcp.h>
#include <linux/rcupdate.h>
#include <linux/uidgid.h>

static inline uid_t rkx_sock_to_uid(const struct sock *sk)
{
	return sk ? from_kuid(&init_user_ns, sk_uid(sk)) : 0;
}

/*
 * Parse TCP payload length from an IPv4 packet without mutating shared skbs.
 * Returns 0 on success, -1 if the packet should be passed through.
 */
static int rkx_parse_tcp_ipv4(const struct sk_buff *skb, __u8 *proto, int *data_len)
{
	struct iphdr _iph;
	const struct iphdr *iph;
	struct tcphdr _th;
	const struct tcphdr *th;
	unsigned int ip_hdr_len, tcp_hdr_len, tot_len;

	iph = skb_header_pointer(skb, 0, sizeof(_iph), &_iph);
	if (!iph || iph->version != 4 || iph->ihl < 5 || iph->protocol != IPPROTO_TCP)
		return -1;

	ip_hdr_len = iph->ihl << 2;
	th = skb_header_pointer(skb, ip_hdr_len, sizeof(_th), &_th);
	if (!th || th->doff < 5)
		return -1;

	tcp_hdr_len = th->doff << 2;
	tot_len = ntohs(iph->tot_len);
	if (tot_len < ip_hdr_len + tcp_hdr_len)
		return -1;

	*data_len = (int)(tot_len - ip_hdr_len - tcp_hdr_len);
	if (*data_len <= 0 && !th->syn && !th->fin && !th->rst)
		return -1;

	*proto = RKX_NET_PROTO_IPV4;
	return 0;
}

#if IS_ENABLED(CONFIG_IPV6)
/*
 * Parse TCP payload length from an IPv6 packet without mutating shared skbs.
 * Returns 0 on success, -1 if the packet should be passed through.
 */
static int rkx_parse_tcp_ipv6(struct sk_buff *skb, __u8 *proto, int *data_len)
{
	unsigned int thoff = 0, tcp_hdr_len, ext_len, payload_len;
	unsigned short frag_off = 0;
	struct ipv6hdr _iph6;
	const struct ipv6hdr *iph6;
	struct tcphdr _th;
	const struct tcphdr *th;

	iph6 = skb_header_pointer(skb, 0, sizeof(_iph6), &_iph6);
	if (!iph6 || iph6->version != 6)
		return -1;

	if (ipv6_find_hdr(skb, &thoff, -1, &frag_off, NULL) != IPPROTO_TCP)
		return -1;
	if (thoff < sizeof(struct ipv6hdr))
		return -1;

	th = skb_header_pointer(skb, thoff, sizeof(_th), &_th);
	if (!th || th->doff < 5)
		return -1;

	tcp_hdr_len = th->doff << 2;
	ext_len = thoff - sizeof(struct ipv6hdr);
	payload_len = ntohs(iph6->payload_len);
	if (payload_len < ext_len + tcp_hdr_len)
		return -1;

	*data_len = (int)(payload_len - ext_len - tcp_hdr_len);
	if (*data_len <= 0 && !th->syn && !th->fin && !th->rst)
		return -1;

	*proto = RKX_NET_PROTO_IPV6;
	return 0;
}
#endif

static unsigned int rkx_nf_local_in(void *priv, struct sk_buff *skb,
	const struct nf_hook_state *state)
{
	struct sock *sk;
	uid_t uid;
	int data_len;
	__u8 proto;

	if (!skb || !skb->len || !state)
		return NF_ACCEPT;

	if (state->hook != NF_INET_LOCAL_IN || !state->in)
		return NF_ACCEPT;

	sk = skb_to_full_sk(skb);
	if (!sk || !sk_fullsock(sk))
		return NF_ACCEPT;

	uid = rkx_sock_to_uid(sk);
	if (uid < RKX_MIN_APP_UID)
		return NF_ACCEPT;

	rcu_read_lock();
	if (!rkx_net_uid_monitored_rcu(uid)) {
		rcu_read_unlock();
		return NF_ACCEPT;
	}
	rcu_read_unlock();

	if (state->pf == NFPROTO_IPV4) {
		if (rkx_parse_tcp_ipv4(skb, &proto, &data_len) < 0)
			return NF_ACCEPT;
#if IS_ENABLED(CONFIG_IPV6)
	} else if (state->pf == NFPROTO_IPV6) {
		if (rkx_parse_tcp_ipv6(skb, &proto, &data_len) < 0)
			return NF_ACCEPT;
#endif
	} else {
		return NF_ACCEPT;
	}

	rkx_log_debug("Receive net data! target=%d\n", uid);
	if (rkx_netlink_ready()) {
		struct rkx_event event = {
			.type = RKX_EVT_NETWORK,
			.u.network = {
				.proto = proto,
				.target_uid = uid,
				.data_len = data_len,
			},
		};
		rkx_send_message(&event);
	}

	return NF_ACCEPT;
}

/* Only monitor input network packages */
static struct nf_hook_ops rkx_nf_ops[] = {
	{
		.hook     = rkx_nf_local_in,
		.pf       = NFPROTO_IPV4,
		.hooknum  = NF_INET_LOCAL_IN,
		.priority = NF_IP_PRI_SELINUX_LAST + 1,
	},
#if IS_ENABLED(CONFIG_IPV6)
	{
		.hook     = rkx_nf_local_in,
		.pf       = NFPROTO_IPV6,
		.hooknum  = NF_INET_LOCAL_IN,
		.priority = NF_IP6_PRI_SELINUX_LAST + 1,
	}
#endif
};

static bool rkx_netfilter_registered;

static int __net_init rkx_net_init(struct net *net)
{
	return nf_register_net_hooks(net, rkx_nf_ops, ARRAY_SIZE(rkx_nf_ops));
}

static void __net_exit rkx_net_exit(struct net *net)
{
	nf_unregister_net_hooks(net, rkx_nf_ops, ARRAY_SIZE(rkx_nf_ops));
}

static struct pernet_operations rkx_net_ops = {
	.init = rkx_net_init,
	.exit = rkx_net_exit,
};

void rkx_unregister_netfilter(void)
{
	if (rkx_netfilter_registered) {
		unregister_pernet_subsys(&rkx_net_ops);
		rkx_netfilter_registered = false;
	}
}

int rkx_register_netfilter(void)
{
	int rc;

	rc = register_pernet_subsys(&rkx_net_ops);
	if (rc) {
		rkx_log_err("register pernet netfilter subsys failed, rc=%d\n", rc);
		return RKX_ERROR;
	}

	rkx_netfilter_registered = true;
	return RKX_SUCCESS;
}
