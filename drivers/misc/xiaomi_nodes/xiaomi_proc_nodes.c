// SPDX-License-Identifier: GPL-2.0-only
/*
 * Xiaomi HyperOS userspace proc-node compatibility for Linux 6.18 (rothko).
 *
 * Exposes the two write-only compatibility nodes that HyperOS userspace
 * touches during every gesture / power-hint event but that have no kernel
 * consumer in this GKI-based 6.18 tree:
 *
 *   /proc/mi_mem_engine/scene_tid
 *       system_server's UnfairMemoryAllocationStubImpl (doBoostSceneMemBegin /
 *       doBoostSceneMemEnd) opens this with FileWriter and writes the scene
 *       thread ids.  On rothko 6.18 there is no mi_mem_engine driver, so the
 *       only observed effect of the missing node is a 560-entry storm of
 *       java.io.FileNotFoundException / ErrnoException(ENOENT) stack traces.
 *
 *   /proc/touch_boost/force_stop_boost
 *       libPowerHal opens this to issue the "force stop touch boost" hint.
 *       There is no in-kernel touch-boost state on this tree either (the
 *       touch_boost daemon runs in userspace), so accepting and discarding
 *       the hint changes no performance behaviour; it only removes the
 *       repeated "Could not open ... error : 2" lines.
 *
 * Both nodes validate the user buffer with copy_from_user() and discard it.
 * Reads return EOF.  No scheduler, thermal or display state is modified.
 *
 * /proc/perfmgr_sbe/sbe_ioctl is intentionally NOT provided: logcat shows it
 * is only existence-probed by apps, and offering a stub would invite unknown
 * ioctl traffic with no ABI evidence.
 */

#define pr_fmt(fmt) "xiaomi-proc-nodes: " fmt

#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/types.h>
#include <linux/uaccess.h>

#define SINK_BUFSZ 64U

/*
 * Validate and discard everything userspace writes.  Returning the full
 * count is what FileWriter / libPowerHal expect for a successful write.
 */
static ssize_t sink_write(struct file *filp, const char __user *buf,
			  size_t count, loff_t *ppos)
{
	char kbuf[SINK_BUFSZ];
	size_t left = count;

	while (left) {
		size_t chunk = min_t(size_t, left, sizeof(kbuf));

		if (copy_from_user(kbuf, buf, chunk))
			return -EFAULT;
		buf += chunk;
		left -= chunk;
	}

	return count;
}

static ssize_t sink_read(struct file *filp, char __user *buf,
			 size_t count, loff_t *ppos)
{
	return 0;
}

static const struct proc_ops sink_proc_ops = {
	.proc_read	= sink_read,
	.proc_write	= sink_write,
	.proc_lseek	= noop_llseek,
};

static struct proc_dir_entry *mi_mem_engine_dir;
static struct proc_dir_entry *touch_boost_dir;

static int __init xiaomi_proc_nodes_init(void)
{
	mi_mem_engine_dir = proc_mkdir("mi_mem_engine", NULL);
	if (!mi_mem_engine_dir) {
		pr_err("failed to create /proc/mi_mem_engine\n");
		return -ENOMEM;
	}

	if (!proc_create("scene_tid", 0666, mi_mem_engine_dir,
			 &sink_proc_ops)) {
		pr_err("failed to create /proc/mi_mem_engine/scene_tid\n");
		remove_proc_entry("mi_mem_engine", NULL);
		mi_mem_engine_dir = NULL;
		return -ENOMEM;
	}

#if !IS_ENABLED(CONFIG_ROTHKO_TOUCH_BOOST)
		touch_boost_dir = proc_mkdir("touch_boost", NULL);
		if (!touch_boost_dir) {
			pr_err("failed to create /proc/touch_boost\n");
			remove_proc_entry("scene_tid", mi_mem_engine_dir);
			remove_proc_entry("mi_mem_engine", NULL);
			mi_mem_engine_dir = NULL;
			return -ENOMEM;
		}

		if (!proc_create("force_stop_boost", 0666, touch_boost_dir,
				 &sink_proc_ops)) {
			pr_err("failed to create /proc/touch_boost/force_stop_boost\n");
			remove_proc_entry("touch_boost", NULL);
			touch_boost_dir = NULL;
			remove_proc_entry("scene_tid", mi_mem_engine_dir);
			remove_proc_entry("mi_mem_engine", NULL);
			mi_mem_engine_dir = NULL;
			return -ENOMEM;
		}

#endif

	pr_info("registered /proc/mi_mem_engine/scene_tid%s\n",
		IS_ENABLED(CONFIG_ROTHKO_TOUCH_BOOST) ? "" :
		" and /proc/touch_boost/force_stop_boost");
	return 0;
}

static void __exit xiaomi_proc_nodes_exit(void)
{
	if (touch_boost_dir) {
		remove_proc_entry("force_stop_boost", touch_boost_dir);
		remove_proc_entry("touch_boost", NULL);
	}
	remove_proc_entry("scene_tid", mi_mem_engine_dir);
	remove_proc_entry("mi_mem_engine", NULL);
}

module_init(xiaomi_proc_nodes_init);
module_exit(xiaomi_proc_nodes_exit);

MODULE_DESCRIPTION("Xiaomi HyperOS write-only /proc compatibility nodes");
MODULE_LICENSE("GPL");
