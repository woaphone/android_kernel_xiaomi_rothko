// SPDX-License-Identifier: GPL-2.0
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: Xiaomi thermal-message and power_save sysfs bridge for rothko 6.18.
 */
/* Xiaomi thermal message and power_save ABI for thermald and Android framework. */

#include <linux/cpufreq.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pm_qos.h>
#include <linux/power_supply.h>
#include <linux/sysfs.h>

#include "../thermal_core.h"
#include <linux/rothko_hwid.h>
#if IS_BUILTIN(CONFIG_DRM_MEDIATEK_MT6989)
#include "../../gpu/drm/mediatek/mt6989/mediatek_v2/mtk_disp_notify.h"
#endif

#define MESSAGE_SIZE	128

static DEFINE_MUTEX(message_lock);
static const char *board_sensor = "invalid";
static char boost[MESSAGE_SIZE];
static char board_sensor_temp[MESSAGE_SIZE] = "0\n";
static char special_cpu_limit[MESSAGE_SIZE] = "0\n";

#define THERMAL_MESSAGE_INT(_name, _initial)				\
static int mi_therm_##_name = (_initial);				\
static ssize_t _name##_show(struct device *dev,				\
			    struct device_attribute *attr, char *buf)	\
{									\
	return sysfs_emit(buf, "%d\n", READ_ONCE(mi_therm_##_name));	\
}									\
static ssize_t _name##_store(struct device *dev,			\
			     struct device_attribute *attr,		\
			     const char *buf, size_t count)		\
{									\
	int ret, value;							\
									\
	ret = kstrtoint(buf, 10, &value);				\
	if (ret)							\
		return ret;						\
	if (xchg(&mi_therm_##_name, value) != value)			\
		sysfs_notify(&dev->kobj, NULL, attr->attr.name);	\
	return count;							\
}									\
static DEVICE_ATTR(_name, 0664, _name##_show, _name##_store)

/* /sys/class/thermal/thermal_message/<attr> integer attributes (stock parity). */
THERMAL_MESSAGE_INT(temp_state, 0);
THERMAL_MESSAGE_INT(sconfig, -1);
THERMAL_MESSAGE_INT(balance_mode, 0);
THERMAL_MESSAGE_INT(video_mode, -1);
THERMAL_MESSAGE_INT(modem_level, 0);
THERMAL_MESSAGE_INT(modem_limit, 0);
THERMAL_MESSAGE_INT(poor_modem_limit, 0);
THERMAL_MESSAGE_INT(voice_limit, 0);
THERMAL_MESSAGE_INT(super_hdr, 0);
THERMAL_MESSAGE_INT(cloud_game, 0);
THERMAL_MESSAGE_INT(market_download_limit, 0);
THERMAL_MESSAGE_INT(wifi_limit, 0);
THERMAL_MESSAGE_INT(thermal_max_brightness, 0);
THERMAL_MESSAGE_INT(flash_state, 0);
THERMAL_MESSAGE_INT(torch_level, 0);
THERMAL_MESSAGE_INT(torch_real_level, -1);
THERMAL_MESSAGE_INT(connsys_limit, 0);
THERMAL_MESSAGE_INT(atc_enable, -1);
THERMAL_MESSAGE_INT(charger_temp, -1);

/* /sys/class/thermal/power_save/<attr> integer attributes (stock parity). */
THERMAL_MESSAGE_INT(powersave_mode, -1);
THERMAL_MESSAGE_INT(power_level, -1);

static ssize_t message_show(char *buf, const char *message)
{
	ssize_t len;

	mutex_lock(&message_lock);
	len = sysfs_emit(buf, "%s", message);
	mutex_unlock(&message_lock);

	return len;
}

static ssize_t message_store(struct device *dev, struct device_attribute *attr,
			     char *message, const char *buf, size_t count)
{
	size_t len = min_t(size_t, count, MESSAGE_SIZE - 1);
	bool changed;

	mutex_lock(&message_lock);
	changed = (strlen(message) != len || memcmp(message, buf, len) != 0);
	memcpy(message, buf, len);
	message[len] = '\0';
	mutex_unlock(&message_lock);

	if (changed)
		sysfs_notify(&dev->kobj, NULL, attr->attr.name);

	return count;
}

static ssize_t boost_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	return message_show(buf, boost);
}

static ssize_t boost_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	return message_store(dev, attr, boost, buf, count);
}
static DEVICE_ATTR(boost, 0664, boost_show, boost_store);

static ssize_t board_sensor_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%s", board_sensor);
}
static DEVICE_ATTR_RO(board_sensor);

static ssize_t ambient_sensor_temp_show(struct device *dev,
					struct device_attribute *attr,
					char *buf)
{
	return sysfs_emit(buf, "0\n");
}
static DEVICE_ATTR_RO(ambient_sensor_temp);

static ssize_t board_sensor_temp_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return message_show(buf, board_sensor_temp);
}

static ssize_t board_sensor_temp_store(struct device *dev,
				       struct device_attribute *attr,
				       const char *buf, size_t count)
{
	/* The thermal daemon supplies this reading for other userspace clients. */
	if (!count || !buf[0] || buf[0] == '\n')
		return count;
	return message_store(dev, attr, board_sensor_temp, buf, count);
}
static DEVICE_ATTR(board_sensor_temp, 0664, board_sensor_temp_show,
		   board_sensor_temp_store);

static ssize_t special_cpu_limit_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return message_show(buf, special_cpu_limit);
}

static ssize_t special_cpu_limit_store(struct device *dev,
				       struct device_attribute *attr,
				       const char *buf, size_t count)
{
	return message_store(dev, attr, special_cpu_limit, buf, count);
}
static DEVICE_ATTR(special_cpu_limit, 0664, special_cpu_limit_show,
		   special_cpu_limit_store);

static ssize_t usb_online_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	int online = 0;

#if IS_ENABLED(CONFIG_POWER_SUPPLY)
	struct power_supply *psy = power_supply_get_by_name("usb");
	union power_supply_propval val = { 0 };

	if (psy) {
		if (!power_supply_get_property(psy,
				IS_ENABLED(CONFIG_MTK_ROTHKO_USB_POWER_SUPPLY) ?
				POWER_SUPPLY_PROP_PRESENT : POWER_SUPPLY_PROP_ONLINE, &val))
			online = val.intval;
		power_supply_put(psy);
	}
#endif
	return sysfs_emit(buf, "%d\n", online);
}
static DEVICE_ATTR_RO(usb_online);

static bool screen_on = true;
static struct device *mi_thermal_msg_dev;

#if IS_BUILTIN(CONFIG_DRM_MEDIATEK_MT6989)
static int thermal_screen_notify(struct notifier_block *nb,
				 unsigned long event, void *value)
{
	int blank;
	bool new_state;

	if (event != MTK_DISP_EVENT_BLANK || !value)
		return NOTIFY_DONE;

	blank = *(int *)value;
	if (blank != MTK_DISP_BLANK_UNBLANK && blank != MTK_DISP_BLANK_POWERDOWN)
		return NOTIFY_DONE;

	new_state = (blank == MTK_DISP_BLANK_UNBLANK);
	if (READ_ONCE(screen_on) != new_state) {
		WRITE_ONCE(screen_on, new_state);
		if (mi_thermal_msg_dev)
			sysfs_notify(&mi_thermal_msg_dev->kobj, NULL,
				     "screen_state");
	}
	return NOTIFY_OK;
}

static struct notifier_block thermal_screen_notifier = {
	.notifier_call = thermal_screen_notify,
};
#endif

static ssize_t screen_state_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(screen_on));
}
static DEVICE_ATTR_RO(screen_state);

#define MI_THERMAL_NR_CLUSTERS	3U

struct mi_cpu_limit_entry {
	struct freq_qos_request max_req;
	unsigned int max_khz;
	bool qos_added;
};

static DEFINE_MUTEX(mi_cpu_limits_lock);
static struct mi_cpu_limit_entry mi_cpu_limits[MI_THERMAL_NR_CLUSTERS];

static int mi_cpu_to_cluster(unsigned int cpu)
{
	if (cpu < 4)
		return 0;
	if (cpu < 7)
		return 1;
	if (cpu == 7)
		return 2;
	return -EINVAL;
}

static ssize_t cpu_limits_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	static const unsigned int ccpu[MI_THERMAL_NR_CLUSTERS] = { 0, 4, 7 };
	int len = 0;
	unsigned int i;

	mutex_lock(&mi_cpu_limits_lock);
	for (i = 0; i < MI_THERMAL_NR_CLUSTERS; i++)
		len += sysfs_emit_at(buf, len, "cpu%u %u\n", ccpu[i],
				     mi_cpu_limits[i].max_khz);
	mutex_unlock(&mi_cpu_limits_lock);
	return len;
}

static struct cpufreq_policy *mi_cluster_get_policy(int cluster,
						    unsigned int hint_cpu)
{
	static const unsigned int cstart[MI_THERMAL_NR_CLUSTERS] = { 0, 4, 7 };
	static const unsigned int cend[MI_THERMAL_NR_CLUSTERS] = { 3, 6, 7 };
	struct cpufreq_policy *policy;
	unsigned int c;

	policy = cpufreq_cpu_get(hint_cpu);
	if (policy)
		return policy;

	for (c = cstart[cluster]; c <= cend[cluster]; c++) {
		if (c == hint_cpu || !cpu_online(c))
			continue;
		policy = cpufreq_cpu_get(c);
		if (policy)
			return policy;
	}

	return NULL;
}

static ssize_t cpu_limits_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	unsigned int cpu;
	int freq, cluster;
	struct cpufreq_policy *policy;
	struct mi_cpu_limit_entry *e;
	s32 qos_val;

	if (sscanf(buf, "cpu%u %d", &cpu, &freq) != 2)
		return -EINVAL;
	cluster = mi_cpu_to_cluster(cpu);
	if (cluster < 0)
		return -EINVAL;
	/* Reject implausibly small values (e.g. MHz written as kHz would
	 * pin the cluster at ~2 MHz). freq<=0 (0 or -1) removes the limit. */
	if (freq < -1 || (freq > 0 && freq < 100000))
		return -EINVAL;

	mutex_lock(&mi_cpu_limits_lock);
	e = &mi_cpu_limits[cluster];
	if (freq <= 0) {
		/* 0 or -1 releases any previously installed limit. */
		if (e->qos_added) {
			freq_qos_remove_request(&e->max_req);
			e->qos_added = false;
		}
		e->max_khz = 0;
		mutex_unlock(&mi_cpu_limits_lock);
		return count;
	}
	policy = mi_cluster_get_policy(cluster, cpu);
	if (!policy) {
		mutex_unlock(&mi_cpu_limits_lock);
		return -ENODEV;
	}
	if (!e->qos_added &&
	    freq_qos_add_request(&policy->constraints, &e->max_req,
				 FREQ_QOS_MAX,
				 FREQ_QOS_MAX_DEFAULT_VALUE) < 0) {
		cpufreq_cpu_put(policy);
		mutex_unlock(&mi_cpu_limits_lock);
		return -EIO;
	}
	e->qos_added = true;
	qos_val = ((unsigned int)freq >= policy->cpuinfo.max_freq) ?
		  FREQ_QOS_MAX_DEFAULT_VALUE : (s32)freq;
	if (freq_qos_update_request(&e->max_req, qos_val) < 0) {
		cpufreq_cpu_put(policy);
		mutex_unlock(&mi_cpu_limits_lock);
		return -EIO;
	}
	e->max_khz = (unsigned int)freq;
	cpufreq_cpu_put(policy);
	mutex_unlock(&mi_cpu_limits_lock);
	return count;
}
static DEVICE_ATTR(cpu_limits, 0664, cpu_limits_show, cpu_limits_store);

static struct attribute *mi_thermal_attrs[] = {
	&dev_attr_temp_state.attr,
	&dev_attr_cpu_limits.attr,
	&dev_attr_special_cpu_limit.attr,
	&dev_attr_sconfig.attr,
	&dev_attr_screen_state.attr,
	&dev_attr_boost.attr,
	&dev_attr_board_sensor.attr,
	&dev_attr_board_sensor_temp.attr,
	&dev_attr_ambient_sensor_temp.attr,
	&dev_attr_balance_mode.attr,
	&dev_attr_video_mode.attr,
	&dev_attr_modem_level.attr,
	&dev_attr_modem_limit.attr,
	&dev_attr_poor_modem_limit.attr,
	&dev_attr_voice_limit.attr,
	&dev_attr_super_hdr.attr,
	&dev_attr_cloud_game.attr,
	&dev_attr_market_download_limit.attr,
	&dev_attr_wifi_limit.attr,
	&dev_attr_thermal_max_brightness.attr,
	&dev_attr_flash_state.attr,
	&dev_attr_torch_level.attr,
	&dev_attr_torch_real_level.attr,
	&dev_attr_connsys_limit.attr,
	&dev_attr_atc_enable.attr,
	&dev_attr_charger_temp.attr,
	&dev_attr_usb_online.attr,
	NULL,
};
ATTRIBUTE_GROUPS(mi_thermal);

static struct attribute *mi_powersave_attrs[] = {
	&dev_attr_powersave_mode.attr,
	&dev_attr_power_level.attr,
	NULL,
};
ATTRIBUTE_GROUPS(mi_powersave);

static int __init mi_thermal_message_init(void)
{
	struct device_node *np;
	struct device *dev;
	int ret;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
			pr_info("woaphone rothko mi_thermal: xiwangnibuyaoqipianwo woxiangxinnide\n");
		}
	}

	np = of_find_node_by_path("/odm/thermal-message");
	if (!np)
		np = of_find_node_by_path("/soc/thermal-message");
	if (!np)
		np = of_find_node_by_name(NULL, "thermal-message");
	if (np) {
		if (of_device_is_available(np))
			of_property_read_string(np, "board-sensor",
						&board_sensor);
		of_node_put(np);
	}

	dev = thermal_class_device_register("thermal_message", NULL,
					    mi_thermal_groups);
	if (IS_ERR(dev))
		return PTR_ERR(dev);
	mi_thermal_msg_dev = dev;

	dev = thermal_class_device_register("power_save", NULL,
					    mi_powersave_groups);
	if (IS_ERR(dev))
		pr_warn("mi_thermal: failed to register power_save sysfs node: %ld\n",
			PTR_ERR(dev));

	ret = 0;
#if IS_BUILTIN(CONFIG_DRM_MEDIATEK_MT6989)
	ret = mtk_disp_notifier_register("thermal_message",
					 &thermal_screen_notifier);
#endif
	return ret;
}
device_initcall(mi_thermal_message_init);
