// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal "oplus_hans" generic netlink family for ColorOS HANS.
 *
 * Protocol derived from OPlus' published source:
 *   vendor/oplus/kernel/hans/{hans.c,hans.h}
 *   oppo-source/android_kernel_modules_and_devicetree_oppo_sm8650
 *
 * ColorOS ships /system_ext/bin/hans, which resolves "oplus_hans" and then
 * performs a LOOP_BACK handshake before it starts serving. When the family
 * is missing the service exits at once and init respawns it every few tens
 * of milliseconds, burning CPU and flooding logcat.
 *
 * This module implements the family lookup and the LOOP_BACK/PKG handshake
 * only. Process freezing (FROZEN_TRANS/SYNC_BINDER/SIGNAL) is accepted and
 * ignored, so the client reaches steady state without pulling in binder
 * internals.
 */

#define pr_fmt(fmt) "oplus_hans: " fmt

#include <linux/atomic.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/netlink.h>
#include <linux/skbuff.h>
#include <linux/string.h>
#include <linux/net_namespace.h>
#include <net/genetlink.h>

#define HANS_FAMILY		"oplus_hans"
#define HANS_FAMILY_VERSION	1
#define HANS_CMD_GENL		1
#define HANS_ATTR_MSG_GENL	1
#define HANS_ATTR_MSG_MAX	1
#define NETLINK_PORT_HANS	0x15356
#define CPUCTL_VERSION		2
#define HANS_USE_CGRPV2		(-99)
#define INTERFACETOKEN_BUFF_SIZE 140
#define NLA_DATA_P(na)		((char *)((char *)(na) + NLA_HDRLEN))
#define NLA_PAYLOAD_P(len)	((int)(len) - NLA_HDRLEN)

struct hans_message {
	int type;
	int port;
	int caller_uid;
	int caller_pid;
	int target_pid;
	int target_uid;
	int pkg_cmd;
	int code;
	char rpc_name[INTERFACETOKEN_BUFF_SIZE];
	int persistent;
};

enum message_type {
	ASYNC_BINDER = 0,
	SYNC_BINDER,
	FROZEN_TRANS,
	SIGNAL,
	PKG,
	SYNC_BINDER_CPUCTL,
	SIGNAL_CPUCTL,
	CPUCTL_TRANS,
	LOOP_BACK,
	TYPE_MAX
};

static atomic_t hans_daemon_port = ATOMIC_INIT(-1);

static struct genl_family hans_genl_family;

static int hans_report(enum message_type type, const char *name, int code)
{
	struct hans_message data;
	struct sk_buff *skb;
	void *head;
	size_t size = nla_total_size(sizeof(data));
	pid_t port = (pid_t)atomic_read(&hans_daemon_port);
	int ret;

	if (port == -1 || type >= TYPE_MAX)
		return -EINVAL;

	skb = genlmsg_new(size, GFP_ATOMIC);
	if (!skb)
		return -ENOMEM;

	head = genlmsg_put(skb, port, 0, &hans_genl_family, 0, HANS_CMD_GENL);
	if (!head) {
		nlmsg_free(skb);
		return -EMSGSIZE;
	}

	memset(&data, 0, sizeof(data));
	data.type = type;
	data.port = NETLINK_PORT_HANS;
	data.caller_uid = -1;
	data.caller_pid = -1;
	data.target_pid = -1;
	data.target_uid = -1;
	data.pkg_cmd = -1;
	data.code = code;
	strscpy(data.rpc_name, name, INTERFACETOKEN_BUFF_SIZE);

	ret = nla_put(skb, HANS_ATTR_MSG_GENL, sizeof(data), &data);
	if (ret) {
		nlmsg_free(skb);
		return ret;
	}
	genlmsg_end(skb, head);

	ret = genlmsg_unicast(&init_net, skb, port);
	if (ret)
		pr_err("genlmsg_unicast failed: %d\n", ret);
	return ret;
}

static int hans_handler(struct sk_buff *skb, struct genl_info *info)
{
	struct hans_message *msg;
	int len;

	if (!skb)
		return -EINVAL;

	if (!info->attrs[HANS_ATTR_MSG_GENL])
		return -EINVAL;

	msg = (struct hans_message *)nla_data(info->attrs[HANS_ATTR_MSG_GENL]);
	len = nla_len(info->attrs[HANS_ATTR_MSG_GENL]);

	if (len < (int)(sizeof(struct hans_message) - sizeof(int)))
		return -EINVAL;

	if (msg->port < 0 || msg->type < 0 || msg->type >= TYPE_MAX)
		return -EINVAL;

	if (atomic_read(&hans_daemon_port) == -1 && msg->type != LOOP_BACK)
		return -EAGAIN;

	switch (msg->type) {
	case LOOP_BACK:
		atomic_set(&hans_daemon_port, msg->port);
		hans_report(LOOP_BACK, "loop back", CPUCTL_VERSION);
		hans_report(PKG, "PKG", HANS_USE_CGRPV2);
		pr_info("handshake done, port = %d\n", msg->port);
		break;
	default:
		/* Freezing is not implemented; accept and ignore. */
		break;
	}

	return 0;
}

static const struct nla_policy hans_genl_policy[HANS_ATTR_MSG_MAX + 1] = {
	[HANS_ATTR_MSG_GENL] = NLA_POLICY_RANGE(
		NLA_BINARY,
		sizeof(struct hans_message) - sizeof(int),
		sizeof(struct hans_message)),
};

static const struct genl_ops hans_genl_ops[] = {
	{
		.cmd = HANS_CMD_GENL,
		.flags = GENL_ADMIN_PERM,
		.doit = hans_handler,
	},
};

static struct genl_family hans_genl_family = {
	.hdrsize	= 0,
	.name		= HANS_FAMILY,
	.version	= HANS_FAMILY_VERSION,
	.maxattr	= HANS_ATTR_MSG_MAX,
	.policy		= hans_genl_policy,
	.ops		= hans_genl_ops,
	.n_ops		= ARRAY_SIZE(hans_genl_ops),
	.resv_start_op	= HANS_CMD_GENL + 1,
	.module		= THIS_MODULE,
};

static int __init hans_init(void)
{
	int ret = genl_register_family(&hans_genl_family);

	if (ret) {
		pr_err("failed to register family: %d\n", ret);
		return ret;
	}
	pr_info("registered %s family (id %u)\n", HANS_FAMILY, hans_genl_family.id);
	return 0;
}

static void __exit hans_exit(void)
{
	genl_unregister_family(&hans_genl_family);
}

module_init(hans_init);
module_exit(hans_exit);

MODULE_DESCRIPTION("Minimal oplus_hans generic netlink family for ColorOS HANS");
MODULE_LICENSE("GPL");
