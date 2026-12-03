// SPDX-License-Identifier: GPL-2.0-only
/* MediaTek Frame Rate Smoother protocol used by the Rothko vendor daemon. */

#include <linux/cred.h>
#include <linux/kobject.h>
#include <linux/mutex.h>
#include <linux/netlink.h>
#include <linux/skbuff.h>
#include <linux/sysfs.h>
#include <net/net_namespace.h>
#include <net/netlink.h>
#include <net/sock.h>

#include <mt-plat/fpsgo_common.h>

#include "fbt_cpu.h"
#include "fstb.h"
#include "rothko_frs.h"

#define FRS_NETLINK_PROTO	31
#define FRS_MAX_FRAMES		10
#define FRS_NAME_LEN		16

struct frs_update {
	s32 type;
	s32 request;
	s32 is_camera;
	s32 pid[FRS_MAX_FRAMES];
	u64 buffer_id[FRS_MAX_FRAMES];
	s32 target_fps[FRS_MAX_FRAMES];
	s32 real_fps[FRS_MAX_FRAMES];
	s32 margin[FRS_MAX_FRAMES];
	s32 hwui[FRS_MAX_FRAMES];
	char process_name[FRS_MAX_FRAMES][FRS_NAME_LEN];
	s32 process_id[FRS_MAX_FRAMES];
};

struct frs_enable {
	s32 type;
	s32 enable;
	s32 pid;
};

static_assert(sizeof(struct frs_update) == 496);
static_assert(offsetof(struct frs_update, buffer_id) == 56);
static_assert(sizeof(struct frs_enable) == 12);

extern int (*eara_pre_change_fp)(void);
extern int (*eara_pre_change_single_fp)(int pid, unsigned long long buffer_id,
				       int target_fps);

static DEFINE_MUTEX(frs_lock);
static struct sock *frs_socket;
static u32 frs_portid;

static int frs_send(const struct frs_update *update)
{
	struct nlmsghdr *nlh;
	struct sk_buff *skb;
	int ret = -1;

	mutex_lock(&frs_lock);
	if (!frs_socket || !frs_portid)
		goto out;

	skb = nlmsg_new(sizeof(*update), GFP_KERNEL);
	if (!skb)
		goto out;

	nlh = nlmsg_put(skb, 0, 0, NLMSG_DONE, sizeof(*update), 0);
	if (!nlh) {
		kfree_skb(skb);
		goto out;
	}

	memcpy(nlmsg_data(nlh), update, sizeof(*update));
	ret = netlink_unicast(frs_socket, skb, frs_portid, MSG_DONTWAIT);
	if (ret == -ECONNREFUSED || ret == -ESRCH)
		WRITE_ONCE(frs_portid, 0);
	ret = ret < 0 ? -1 : 0;
out:
	mutex_unlock(&frs_lock);
	return ret;
}

static int frs_send_frame(int pid, unsigned long long buffer_id, int target_fps)
{
	struct frs_update update = {
		.request = 1,
		.pid = { pid },
		.buffer_id = { buffer_id },
		.target_fps = { target_fps },
	};

	return frs_send(&update);
}

static int frs_send_frames(void)
{
	struct frs_update update = {};

	if (!READ_ONCE(frs_portid))
		return -1;

	eara2fstb_get_tfps(FRS_MAX_FRAMES, &update.is_camera, update.pid,
			   update.buffer_id, update.target_fps, update.real_fps,
			   update.hwui, update.process_name, update.process_id);
	return frs_send(&update);
}

static void frs_receive(struct sk_buff *skb)
{
	const struct nlmsghdr *nlh = nlmsg_hdr(skb);
	u32 portid = NETLINK_CB(skb).portid;
	struct frs_enable enable;
	struct frs_update update;
	s32 type;
	int i;

	if (!portid || !uid_eq(NETLINK_CREDS(skb)->uid, GLOBAL_ROOT_UID) ||
	    !nlmsg_ok(nlh, skb->len) || nlmsg_len(nlh) < sizeof(type))
		return;

	memcpy(&type, nlmsg_data(nlh), sizeof(type));
	if (type) {
		if (nlmsg_len(nlh) != sizeof(enable))
			return;
		memcpy(&enable, nlmsg_data(nlh), sizeof(enable));
		if ((enable.enable != 0 && enable.enable != 1) ||
		    (enable.enable && enable.pid != portid))
			return;

		mutex_lock(&frs_lock);
		if (frs_socket && (enable.enable || frs_portid == portid))
			WRITE_ONCE(frs_portid, enable.enable ? portid : 0);
		mutex_unlock(&frs_lock);
		return;
	}

	if (portid != READ_ONCE(frs_portid) ||
	    nlmsg_len(nlh) != sizeof(update))
		return;

	memcpy(&update, nlmsg_data(nlh), sizeof(update));
	for (i = 0; i < FRS_MAX_FRAMES && update.pid[i]; i++) {
		int fps = update.target_fps[i];
		int margin = update.margin[i];
		u64 deadline = 0;

		if (update.pid[i] < 0 || fps <= 0 || fps > 1000 ||
		    margin < -fps || margin > fps)
			continue;

		eara2fstb_tfps_mdiff(update.pid[i], update.buffer_id[i], margin, fps);
		if (margin)
			deadline = 2ULL * (NSEC_PER_SEC / fps);
		eara2fbt_set_2nd_t2wnt(update.pid[i], update.buffer_id[i], deadline);
	}
}

static ssize_t frs_nl_id_show(struct kobject *kobj, struct kobj_attribute *attr,
			      char *buf)
{
	return sysfs_emit(buf, "%u\n", FRS_NETLINK_PROTO);
}

static ssize_t frs_pid_show(struct kobject *kobj, struct kobj_attribute *attr,
			   char *buf)
{
	u32 portid = READ_ONCE(frs_portid);

	return sysfs_emit(buf, "%d\n", portid ? (int)portid : -1);
}

static struct kobj_attribute frs_nl_id_attr = __ATTR_RO(frs_nl_id);
static struct kobj_attribute frs_pid_attr = __ATTR_RO(frs_pid);
static struct attribute *frs_attrs[] = {
	&frs_nl_id_attr.attr,
	&frs_pid_attr.attr,
	NULL,
};

static const struct attribute_group frs_group = {
	.name = "thermal",
	.attrs = frs_attrs,
};

int rothko_frs_init(void)
{
	struct netlink_kernel_cfg cfg = { .input = frs_receive };
	struct sock *sk;
	int ret;

	sk = netlink_kernel_create(&init_net, FRS_NETLINK_PROTO, &cfg);
	if (!sk)
		return -EADDRINUSE;

	mutex_lock(&frs_lock);
	frs_socket = sk;
	mutex_unlock(&frs_lock);

	ret = sysfs_merge_group(kernel_kobj, &frs_group);
	if (ret) {
		mutex_lock(&frs_lock);
		frs_socket = NULL;
		WRITE_ONCE(frs_portid, 0);
		mutex_unlock(&frs_lock);
		netlink_kernel_release(sk);
		return ret;
	}

	WRITE_ONCE(eara_pre_change_fp, frs_send_frames);
	WRITE_ONCE(eara_pre_change_single_fp, frs_send_frame);
	return 0;
}

void rothko_frs_exit(void)
{
	struct sock *sk;

	WRITE_ONCE(eara_pre_change_fp, NULL);
	WRITE_ONCE(eara_pre_change_single_fp, NULL);

	mutex_lock(&frs_lock);
	sk = frs_socket;
	frs_socket = NULL;
	WRITE_ONCE(frs_portid, 0);
	mutex_unlock(&frs_lock);
	if (!sk)
		return;

	sysfs_unmerge_group(kernel_kobj, &frs_group);
	netlink_kernel_release(sk);
}
