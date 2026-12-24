// SPDX-License-Identifier: GPL-2.0-only
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 custom driver port)
 * Note: Xiaomi touch ioctl/FOD/gesture bridge written by woaphone.
 */
/* Xiaomi touch v3 userspace transport backed by the bound touch controller. */
#include <linux/compat.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/gfp.h>
#include <linux/limits.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/poll.h>
#include <linux/wait.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/string.h>

#include "xiaomi_touch_common.h"
#include <linux/rothko_hwid.h>

#define THP_IC_MAX_WORDS	256

static_assert(sizeof(struct xiaomi_touch_request) == 520);
static_assert(sizeof(struct xiaomi_touch_info) == 214);

struct xiaomi_touch_mode_entry {
	s32 cur;
	s32 def;
	s32 min;
	s32 max;
};

struct xiaomi_touch_backend {
	struct class *class;
	struct device *sysdev;
	struct miscdevice misc;
	const struct xiaomi_touch_ops *ops;
	void *data;
	u32 factor;
	u8 selected_touch_id;
	bool fod_pressed;
	bool touch_raw_enabled;
	u32 thp_cmd;
	u32 thp_out[THP_IC_MAX_WORDS];
	size_t thp_out_len;
	struct xiaomi_touch_mode_entry modes[XIAOMI_TOUCH_MODE_COUNT];
	s32 thp_modes[XIAOMI_TOUCH_MODE_THP_COUNT];
	s32 thp_ic_modes[XIAOMI_TOUCH_MODE_THP_IC_COUNT];
	s32 edge_values[128];
	u16 edge_length;
	struct {
		u16 mode;
		s32 val;
		bool used;
	} ext_modes[64];
	void *mmap_page;
	wait_queue_head_t poll_wq;
};

struct xiaomi_touch_fd {
	u8 touch_id;
	u8 mmap_cmd;
};

/* Also serializes unbind against open descriptors and backend requests. */
static DEFINE_MUTEX(xiaomi_touch_lock);
/* FOD reports can be made from a backend request holding xiaomi_touch_lock. */
static DEFINE_MUTEX(xiaomi_touch_fod_lock);
static struct xiaomi_touch_backend *xiaomi_touch;

static ssize_t resolution_factor_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	struct xiaomi_touch_backend *backend = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", backend->factor);
}
static DEVICE_ATTR_RO(resolution_factor);

static ssize_t palm_sensor_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct xiaomi_touch_backend *backend = dev_get_drvdata(dev);
	u8 palm;
	int ret;

	if (!backend || !backend->ops || !backend->ops->read_palm)
		return -EOPNOTSUPP;

	ret = backend->ops->read_palm(backend->data, &palm);
	return ret ? ret : sysfs_emit(buf, "%u\n", palm);
}

static ssize_t palm_sensor_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct xiaomi_touch_backend *backend = dev_get_drvdata(dev);
	bool enable;
	int ret;

	if (!backend || !backend->ops || !backend->ops->write_palm)
		return -EOPNOTSUPP;

	ret = kstrtobool(buf, &enable);
	if (ret)
		return ret;
	ret = backend->ops->write_palm(backend->data, enable);
	return ret ? ret : count;
}
/* Vendor xiaomi_touch_common.ko dev_attr_palm_sensor mode is 0x1b4 (0664);
 * group-write is only granted when a controller has a real write_palm, since
 * is_visible() downgrades the node to 0444 when the op is absent. */
static DEVICE_ATTR(palm_sensor, 0664, palm_sensor_show, palm_sensor_store);

static ssize_t fod_press_status_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct xiaomi_touch_backend *backend = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(backend->fod_pressed));
}
static DEVICE_ATTR_RO(fod_press_status);

static ssize_t abnormal_event_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "0\n");
}
static DEVICE_ATTR_RO(abnormal_event);

/* Stock xiaomi_touch_common.ko exposes enable_touch_raw / touch_thp_ic_cmd /
 * touch_thp_ic_cmd_data as the controller-backed raw-data channel. Every
 * indirect ops call is NULL-guarded before the CFI-checked branch. */
static ssize_t enable_touch_raw_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct xiaomi_touch_backend *backend = dev_get_drvdata(dev);

	if (!backend || !backend->ops || !backend->ops->enable_touch_raw)
		return -EOPNOTSUPP;
	return sysfs_emit(buf, "%d\n", READ_ONCE(backend->touch_raw_enabled));
}

static ssize_t enable_touch_raw_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct xiaomi_touch_backend *backend = dev_get_drvdata(dev);
	bool enable;
	int ret;

	if (!backend || !backend->ops || !backend->ops->enable_touch_raw)
		return -EOPNOTSUPP;
	ret = kstrtobool(buf, &enable);
	if (ret)
		return ret;
	ret = backend->ops->enable_touch_raw(backend->data, enable);
	if (ret)
		return ret;
	WRITE_ONCE(backend->touch_raw_enabled, enable);
	return count;
}
static DEVICE_ATTR_RW(enable_touch_raw);

static ssize_t touch_thp_ic_cmd_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct xiaomi_touch_backend *backend = dev_get_drvdata(dev);

	if (!backend || !backend->ops || !backend->ops->thp_cmd)
		return -EOPNOTSUPP;
	return sysfs_emit(buf, "%u\n", READ_ONCE(backend->thp_cmd));
}

static ssize_t touch_thp_ic_cmd_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct xiaomi_touch_backend *backend = dev_get_drvdata(dev);
	u32 cmd;
	int ret;

	if (!backend || !backend->ops || !backend->ops->thp_cmd)
		return -EOPNOTSUPP;
	ret = kstrtou32(buf, 0, &cmd);
	if (ret)
		return ret;
	if (cmd > U8_MAX)
		return -EINVAL;
	WRITE_ONCE(backend->thp_cmd, cmd);
	return count;
}
static DEVICE_ATTR_RW(touch_thp_ic_cmd);

static ssize_t touch_thp_ic_cmd_data_show(struct device *dev,
					  struct device_attribute *attr, char *buf)
{
	struct xiaomi_touch_backend *backend = dev_get_drvdata(dev);
	size_t len = 0;
	size_t i;
	ssize_t n;

	if (!backend || !backend->ops || !backend->ops->thp_cmd)
		return -EOPNOTSUPP;
	mutex_lock(&xiaomi_touch_lock);
	for (i = 0; i < backend->thp_out_len; i++) {
		n = sysfs_emit_at(buf, len, "%s%u", i ? " " : "", backend->thp_out[i]);
		if (n < 0) {
			mutex_unlock(&xiaomi_touch_lock);
			return n;
		}
		len += n;
	}
	if (len)
		len += sysfs_emit_at(buf, len, "\n");
	mutex_unlock(&xiaomi_touch_lock);
	return len;
}

static ssize_t touch_thp_ic_cmd_data_store(struct device *dev,
					   struct device_attribute *attr,
					   const char *buf, size_t count)
{
	struct xiaomi_touch_backend *backend = dev_get_drvdata(dev);
	u32 in[THP_IC_MAX_WORDS];
	size_t in_len = 0, out_len = ARRAY_SIZE(backend->thp_out);
	char *copy, *tok, *sep;
	int ret = -EINVAL;

	if (!backend || !backend->ops || !backend->ops->thp_cmd)
		return -EOPNOTSUPP;
	if (count > THP_IC_MAX_WORDS * 12)
		return -EINVAL;
	copy = kmemdup_nul(buf, count, GFP_KERNEL);
	if (!copy)
		return -ENOMEM;

	tok = strim(copy);
	while (tok && *tok && in_len < ARRAY_SIZE(in)) {
		unsigned long val;

		sep = strpbrk(tok, ", \t\n");
		if (sep)
			*sep = '\0';

		ret = kstrtoul(tok, 0, &val);
		if (ret)
			goto out;
		if (val > U32_MAX) {
			ret = -EINVAL;
			goto out;
		}
		in[in_len++] = (u32)val;
		if (!sep)
			break;
		tok = sep + 1;
		while (*tok && strchr(", \t\n", *tok))
			tok++;
	}
	if (!in_len) {
		ret = -EINVAL;
		goto out;
	}

	mutex_lock(&xiaomi_touch_lock);
	backend->thp_out_len = 0;
	ret = backend->ops->thp_cmd(backend->data, READ_ONCE(backend->thp_cmd),
				    in, in_len, backend->thp_out, &out_len);
	if (!ret)
		backend->thp_out_len = min_t(size_t, out_len,
					     ARRAY_SIZE(backend->thp_out));
	mutex_unlock(&xiaomi_touch_lock);
out:
	kfree(copy);
	return ret ? ret : count;
}
static DEVICE_ATTR_RW(touch_thp_ic_cmd_data);

static struct attribute *xiaomi_touch_attrs[] = {
	&dev_attr_resolution_factor.attr,
	&dev_attr_palm_sensor.attr,
	&dev_attr_fod_press_status.attr,
	&dev_attr_abnormal_event.attr,
	&dev_attr_enable_touch_raw.attr,
	&dev_attr_touch_thp_ic_cmd.attr,
	&dev_attr_touch_thp_ic_cmd_data.attr,
	NULL,
};
static umode_t xiaomi_touch_attr_is_visible(struct kobject *kobj,
					   struct attribute *attr, int index)
{
	struct xiaomi_touch_backend *backend = dev_get_drvdata(kobj_to_dev(kobj));

	if (!backend || !backend->ops)
		return 0;
	if (attr == &dev_attr_palm_sensor.attr && !backend->ops->write_palm)
		return 0444;
	if (attr == &dev_attr_fod_press_status.attr && !backend->ops->reports_fod)
		return 0;
	if (attr == &dev_attr_enable_touch_raw.attr &&
	    !backend->ops->enable_touch_raw)
		return 0;
	if ((attr == &dev_attr_touch_thp_ic_cmd.attr ||
	     attr == &dev_attr_touch_thp_ic_cmd_data.attr) &&
	    !backend->ops->thp_cmd)
		return 0;
	return attr->mode;
}

static const struct attribute_group xiaomi_touch_group = {
	.attrs = xiaomi_touch_attrs,
	.is_visible = xiaomi_touch_attr_is_visible,
};
__ATTRIBUTE_GROUPS(xiaomi_touch);

static void xiaomi_touch_init_modes(struct xiaomi_touch_backend *backend)
{
	static const struct xiaomi_touch_mode_entry defaults[XIAOMI_TOUCH_MODE_COUNT] = {
		[XIAOMI_TOUCH_MODE_GAME_MODE]          = { 0, 0, 0, 1 },
		[XIAOMI_TOUCH_MODE_ACTIVE_MODE]        = { 0, 0, 0, 1 },
		[XIAOMI_TOUCH_MODE_UP_THRESHOLD]       = { 3, 3, 0, 4 },
		[XIAOMI_TOUCH_MODE_TOLERANCE]          = { 2, 2, 0, 4 },
		[XIAOMI_TOUCH_MODE_AIM_SENSITIVITY]    = { 2, 2, 0, 4 },
		[XIAOMI_TOUCH_MODE_TAP_STABILITY]      = { 2, 2, 0, 4 },
		[XIAOMI_TOUCH_MODE_EXPERT_MODE]        = { 1, 1, 1, 3 },
		[XIAOMI_TOUCH_MODE_EDGE_FILTER]        = { 0, 0, 0, 3 },
		[XIAOMI_TOUCH_MODE_PANEL_ORIENTATION]  = { 0, 0, 0, 3 },
		[XIAOMI_TOUCH_MODE_REPORT_RATE_LEGACY] = { 0, 0, 0, 1 },
		[XIAOMI_TOUCH_MODE_FOD_ENABLE]         = { 0, 0, 0, 3 },
		[XIAOMI_TOUCH_MODE_AOD_ENABLE]         = { 0, 0, 0, 1 },
		[XIAOMI_TOUCH_MODE_RESIST_RF]          = { 0, 0, 0, 1 },
		[XIAOMI_TOUCH_MODE_IDLE_TIME]          = { 0, 0, 0, 100 },
		[XIAOMI_TOUCH_MODE_DOUBLETAP]          = { 0, 0, 0, 1 },
		[XIAOMI_TOUCH_MODE_GRIP_MODE]          = { 0, 0, 0, 100 },
		[XIAOMI_TOUCH_MODE_FOD_ICON]           = { 0, 0, 0, 1 },
		[XIAOMI_TOUCH_MODE_NONUI]              = { 0, 0, 0, 2 },
		[XIAOMI_TOUCH_MODE_DEBUG_LEVEL]        = { 0, 0, 0, 4 },
		[XIAOMI_TOUCH_MODE_POWER_STATUS]       = { 0, 0, 0, 1 },
	};
	size_t i;

	memcpy(backend->modes, defaults, sizeof(defaults));
	for (i = XIAOMI_TOUCH_MODE_THP_MIN; i < XIAOMI_TOUCH_MODE_COUNT; i++) {
		backend->modes[i].cur = 0;
		backend->modes[i].def = 0;
		backend->modes[i].min = 0;
		backend->modes[i].max = 1;
	}
}

static bool xiaomi_touch_is_thp_mode(u16 mode)
{
	return mode >= XIAOMI_TOUCH_MODE_THP_MIN && mode <= XIAOMI_TOUCH_MODE_THP_MAX;
}

static bool xiaomi_touch_is_thp_ic_mode(u16 mode)
{
	return mode >= XIAOMI_TOUCH_MODE_THP_IC_BASE &&
	       mode < XIAOMI_TOUCH_MODE_THP_IC_BASE + XIAOMI_TOUCH_MODE_THP_IC_COUNT;
}

static bool xiaomi_touch_is_ext_mode(u16 mode)
{
	return (mode >= 1000 && mode < 2000) || (mode >= 10000 && mode < 12000);
}

static void xiaomi_touch_ext_set(struct xiaomi_touch_backend *backend,
				 u16 mode, s32 val)
{
	size_t i, empty = ARRAY_SIZE(backend->ext_modes);

	for (i = 0; i < ARRAY_SIZE(backend->ext_modes); i++) {
		if (backend->ext_modes[i].used &&
		    backend->ext_modes[i].mode == mode) {
			backend->ext_modes[i].val = val;
			return;
		}
		if (!backend->ext_modes[i].used && empty == ARRAY_SIZE(backend->ext_modes))
			empty = i;
	}
	if (empty < ARRAY_SIZE(backend->ext_modes)) {
		backend->ext_modes[empty].mode = mode;
		backend->ext_modes[empty].val = val;
		backend->ext_modes[empty].used = true;
	}
}

static s32 xiaomi_touch_ext_get(struct xiaomi_touch_backend *backend, u16 mode)
{
	size_t i;

	for (i = 0; i < ARRAY_SIZE(backend->ext_modes); i++) {
		if (backend->ext_modes[i].used &&
		    backend->ext_modes[i].mode == mode)
			return backend->ext_modes[i].val;
	}
	return 0;
}

static void xiaomi_touch_cache_cur(struct xiaomi_touch_backend *backend,
				   u16 mode, s32 val)
{
	if (mode < XIAOMI_TOUCH_MODE_COUNT)
		backend->modes[mode].cur = val;
	if (xiaomi_touch_is_thp_mode(mode))
		backend->thp_modes[mode - XIAOMI_TOUCH_MODE_THP_MIN] = val;
	else if (xiaomi_touch_is_thp_ic_mode(mode))
		backend->thp_ic_modes[mode - XIAOMI_TOUCH_MODE_THP_IC_BASE] = val;
	else if (xiaomi_touch_is_ext_mode(mode))
		xiaomi_touch_ext_set(backend, mode, val);
}

static int xiaomi_touch_read_cached(struct xiaomi_touch_backend *backend,
				    u8 command, u16 mode, s32 *out)
{
	if (mode < XIAOMI_TOUCH_MODE_COUNT) {
		const struct xiaomi_touch_mode_entry *e = &backend->modes[mode];

		switch (command) {
		case XIAOMI_TOUCH_CMD_GET_CUR_VALUE:
		case XIAOMI_TOUCH_CMD_GET_THP_IC_CUR_VALUE:
			*out = e->cur;
			return 0;
		case XIAOMI_TOUCH_CMD_GET_DEF_VALUE:
			*out = e->def;
			return 0;
		case XIAOMI_TOUCH_CMD_GET_MIN_VALUE:
			*out = e->min;
			return 0;
		case XIAOMI_TOUCH_CMD_GET_MAX_VALUE:
			*out = e->max;
			return 0;
		default:
			return -EOPNOTSUPP;
		}
	}
	if (xiaomi_touch_is_thp_mode(mode)) {
		switch (command) {
		case XIAOMI_TOUCH_CMD_GET_CUR_VALUE:
		case XIAOMI_TOUCH_CMD_GET_THP_IC_CUR_VALUE:
			*out = backend->thp_modes[mode - XIAOMI_TOUCH_MODE_THP_MIN];
			return 0;
		case XIAOMI_TOUCH_CMD_GET_DEF_VALUE:
		case XIAOMI_TOUCH_CMD_GET_MIN_VALUE:
			*out = 0;
			return 0;
		case XIAOMI_TOUCH_CMD_GET_MAX_VALUE:
			*out = 1;
			return 0;
		default:
			return -EOPNOTSUPP;
		}
	}
	if (xiaomi_touch_is_thp_ic_mode(mode) &&
	    (command == XIAOMI_TOUCH_CMD_GET_CUR_VALUE ||
	     command == XIAOMI_TOUCH_CMD_GET_THP_IC_CUR_VALUE)) {
		*out = backend->thp_ic_modes[mode - XIAOMI_TOUCH_MODE_THP_IC_BASE];
		return 0;
	}
	if (xiaomi_touch_is_ext_mode(mode)) {
		switch (command) {
		case XIAOMI_TOUCH_CMD_GET_CUR_VALUE:
		case XIAOMI_TOUCH_CMD_GET_THP_IC_CUR_VALUE:
			*out = xiaomi_touch_ext_get(backend, mode);
			return 0;
		case XIAOMI_TOUCH_CMD_GET_DEF_VALUE:
		case XIAOMI_TOUCH_CMD_GET_MIN_VALUE:
			*out = 0;
			return 0;
		case XIAOMI_TOUCH_CMD_GET_MAX_VALUE:
			*out = 1000;
			return 0;
		default:
			return -EOPNOTSUPP;
		}
	}
	return -EOPNOTSUPP;
}

static int xiaomi_touch_handle_request(struct xiaomi_touch_backend *backend,
				       struct xiaomi_touch_request *req)
{
	u16 mode = req->mode;
	int ret = -EOPNOTSUPP;
	s32 val;

	switch (req->command) {
	case XIAOMI_TOUCH_CMD_SET_CUR_VALUE:
		val = req->values[0];
		if (xiaomi_touch_is_thp_mode(mode)) {
			xiaomi_touch_cache_cur(backend, mode, val);
			return 0;
		}
		if (backend->ops && backend->ops->request)
			ret = backend->ops->request(backend->data, req);
		if (!ret) {
			xiaomi_touch_cache_cur(backend, mode, val);
			return 0;
		}
		if (ret == -EOPNOTSUPP &&
		    (mode < XIAOMI_TOUCH_MODE_COUNT ||
		     xiaomi_touch_is_thp_ic_mode(mode) ||
		     xiaomi_touch_is_ext_mode(mode))) {
			xiaomi_touch_cache_cur(backend, mode, val);
			return 0;
		}
		return ret;

	case XIAOMI_TOUCH_CMD_GET_CUR_VALUE:
	case XIAOMI_TOUCH_CMD_GET_DEF_VALUE:
	case XIAOMI_TOUCH_CMD_GET_MIN_VALUE:
	case XIAOMI_TOUCH_CMD_GET_MAX_VALUE:
		if (backend->ops && backend->ops->request)
			ret = backend->ops->request(backend->data, req);
		if (!ret) {
			if (req->command == XIAOMI_TOUCH_CMD_GET_CUR_VALUE &&
			    req->length >= 1)
				xiaomi_touch_cache_cur(backend, mode, req->values[0]);
			return 0;
		}
		if (ret != -EOPNOTSUPP)
			return ret;
		ret = xiaomi_touch_read_cached(backend, req->command, mode, &val);
		if (ret)
			return ret;
		req->values[0] = val;
		req->length = 1;
		return 0;

	case XIAOMI_TOUCH_CMD_GET_MODE_ALL:
		if (backend->ops && backend->ops->request)
			ret = backend->ops->request(backend->data, req);
		if (!ret)
			return 0;
		if (ret != -EOPNOTSUPP)
			return ret;
		if (mode < XIAOMI_TOUCH_MODE_COUNT) {
			const struct xiaomi_touch_mode_entry *e = &backend->modes[mode];

			req->values[0] = e->cur;
			req->values[1] = e->def;
			req->values[2] = e->min;
			req->values[3] = e->max;
			req->length = 4;
			return 0;
		}
		if (xiaomi_touch_is_thp_mode(mode)) {
			req->values[0] = backend->thp_modes[mode - XIAOMI_TOUCH_MODE_THP_MIN];
			req->values[1] = 0;
			req->values[2] = 0;
			req->values[3] = 1;
			req->length = 4;
			return 0;
		}
		return -EOPNOTSUPP;

	case XIAOMI_TOUCH_CMD_RESET_MODE:
		if (mode < XIAOMI_TOUCH_MODE_COUNT) {
			s32 def = backend->modes[mode].def;

			xiaomi_touch_cache_cur(backend, mode, def);
			if (mode == XIAOMI_TOUCH_MODE_GRIP_MODE) {
				memset(backend->edge_values, 0, sizeof(backend->edge_values));
				backend->edge_length = 0;
			}
			if (xiaomi_touch_is_thp_mode(mode))
				return 0;
			if (backend->ops && backend->ops->request) {
				req->command = XIAOMI_TOUCH_CMD_SET_CUR_VALUE;
				req->length = 1;
				req->values[0] = def;
				ret = backend->ops->request(backend->data, req);
				req->command = XIAOMI_TOUCH_CMD_RESET_MODE;
				if (ret && ret != -EOPNOTSUPP)
					return ret;
			}
			return 0;
		}
		if (xiaomi_touch_is_thp_mode(mode)) {
			backend->thp_modes[mode - XIAOMI_TOUCH_MODE_THP_MIN] = 0;
			return 0;
		}
		if (xiaomi_touch_is_ext_mode(mode)) {
			xiaomi_touch_ext_set(backend, mode, 0);
			return 0;
		}
		if (backend->ops && backend->ops->request)
			return backend->ops->request(backend->data, req);
		return -EOPNOTSUPP;

	case XIAOMI_TOUCH_CMD_SET_LONG_VALUE:
		if (req->length == 0 || req->length > ARRAY_SIZE(req->values))
			return -EINVAL;
		if (mode == XIAOMI_TOUCH_MODE_GRIP_MODE) {
			memcpy(backend->edge_values, req->values,
			       req->length * sizeof(req->values[0]));
			backend->edge_length = req->length;
			backend->modes[XIAOMI_TOUCH_MODE_GRIP_MODE].cur = req->values[0];
		}
		if (backend->ops && backend->ops->request)
			ret = backend->ops->request(backend->data, req);
		if (!ret)
			return 0;
		if (ret == -EOPNOTSUPP &&
		    (mode == XIAOMI_TOUCH_MODE_GRIP_MODE ||
		     xiaomi_touch_is_thp_mode(mode) ||
		     xiaomi_touch_is_ext_mode(mode))) {
			xiaomi_touch_cache_cur(backend, mode, req->values[0]);
			return 0;
		}
		return ret;

	case XIAOMI_TOUCH_CMD_SET_THP_IC_CUR_VALUE:
		val = req->values[0];
		if (backend->ops && backend->ops->request)
			ret = backend->ops->request(backend->data, req);
		if (!ret || ret == -EOPNOTSUPP) {
			xiaomi_touch_cache_cur(backend, mode, val);
			return 0;
		}
		return ret;

	case XIAOMI_TOUCH_CMD_GET_THP_IC_CUR_VALUE:
		if (backend->ops && backend->ops->request)
			ret = backend->ops->request(backend->data, req);
		if (!ret) {
			if (req->length >= 1)
				xiaomi_touch_cache_cur(backend, mode, req->values[0]);
			return 0;
		}
		if (ret != -EOPNOTSUPP)
			return ret;
		ret = xiaomi_touch_read_cached(backend, req->command, mode, &val);
		if (ret)
			return ret;
		req->values[0] = val;
		req->length = 1;
		return 0;

	case XIAOMI_TOUCH_CMD_COMMON_DATA:
		return 0;

	case XIAOMI_TOUCH_CMD_SET_PALM:
		val = req->length >= 1 ? (req->values[0] != 0) : 0;
		if (backend->ops && backend->ops->write_palm) {
			ret = backend->ops->write_palm(backend->data, val != 0);
			if (ret)
				return ret;
		}
		xiaomi_touch_cache_cur(backend, XIAOMI_TOUCH_MODE_PALM_SENSOR, val);
		return 0;

	default:
		return -EOPNOTSUPP;
	}
}

static long xiaomi_touch_ioctl_mode(unsigned int cmd, unsigned long arg)
{
	struct xiaomi_touch_request request;
	int ret;

	if (_IOC_SIZE(cmd) != sizeof(request))
		return -EINVAL;
	if (copy_from_user(&request, (void __user *)arg, sizeof(request)))
		return -EFAULT;
	if (request.touch_id || request.length > ARRAY_SIZE(request.values))
		return -EINVAL;
	mutex_lock(&xiaomi_touch_lock);
	if (!xiaomi_touch)
		ret = -ENODEV;
	else
		ret = xiaomi_touch_handle_request(xiaomi_touch, &request);
	mutex_unlock(&xiaomi_touch_lock);
	if (ret)
		return ret;
	if (copy_to_user((void __user *)arg, &request, sizeof(request)))
		return -EFAULT;
	return 0;
}

static long xiaomi_touch_ioctl_get_info(unsigned int cmd, unsigned long arg)
{
	struct xiaomi_touch_info info;

	if (_IOC_SIZE(cmd) != sizeof(info))
		return -EINVAL;
	memset(&info, 0, sizeof(info));
	mutex_lock(&xiaomi_touch_lock);
	if (!xiaomi_touch) {
		mutex_unlock(&xiaomi_touch_lock);
		return -ENODEV;
	}
	info.x_resolution = 1220;
	info.y_resolution = 2712;
	info.rx_num = 18;
	info.tx_num = 39;
	info.super_resolution_factor = (u8)min_t(u32, xiaomi_touch->factor, U8_MAX);
	info.frame_page_size = 1;
	info.frame_buf_cnt = 1;
	info.common_page_size = 1;
	info.common_buf_cnt = 1;
	strscpy(info.driver_version, "rothko-6.18", sizeof(info.driver_version));
	mutex_unlock(&xiaomi_touch_lock);
	if (copy_to_user((void __user *)arg, &info, sizeof(info)))
		return -EFAULT;
	return 0;
}

static long xiaomi_touch_ioctl_select_id(unsigned int cmd, unsigned long arg)
{
	unsigned int size = _IOC_SIZE(cmd);
	u8 touch_id;

	if (size == 0) {
		if (arg > 1)
			return -EINVAL;
		touch_id = (u8)arg;
	} else if (size == sizeof(s32)) {
		s32 id32;

		if (copy_from_user(&id32, (void __user *)arg, sizeof(id32)))
			return -EFAULT;
		if (id32 < 0 || id32 > 1)
			return -EINVAL;
		touch_id = (u8)id32;
	} else if (size == sizeof(u8)) {
		if (copy_from_user(&touch_id, (void __user *)arg, sizeof(touch_id)))
			return -EFAULT;
		if (touch_id > 1)
			return -EINVAL;
	} else {
		return -EINVAL;
	}

	mutex_lock(&xiaomi_touch_lock);
	if (!xiaomi_touch) {
		mutex_unlock(&xiaomi_touch_lock);
		return -ENODEV;
	}
	xiaomi_touch->selected_touch_id = touch_id;
	mutex_unlock(&xiaomi_touch_lock);
	return 0;
}

static int xiaomi_touch_dev_open(struct inode *inode, struct file *file)
{
	struct xiaomi_touch_fd *fd;

	fd = kzalloc(sizeof(*fd), GFP_KERNEL);
	if (!fd)
		return -ENOMEM;
	file->private_data = fd;
	return 0;
}

static int xiaomi_touch_dev_release(struct inode *inode, struct file *file)
{
	kfree(file->private_data);
	file->private_data = NULL;
	return 0;
}

static __poll_t xiaomi_touch_dev_poll(struct file *file, poll_table *wait)
{
	struct xiaomi_touch_backend *backend;

	mutex_lock(&xiaomi_touch_lock);
	backend = xiaomi_touch;
	if (backend)
		poll_wait(file, &backend->poll_wq, wait);
	mutex_unlock(&xiaomi_touch_lock);

	return backend ? 0 : (EPOLLHUP | EPOLLERR);
}

static int xiaomi_touch_dev_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct xiaomi_touch_fd *fd = file->private_data;
	unsigned long size = vma->vm_end - vma->vm_start;
	unsigned long pfn;
	int ret = -EINVAL;

	if (!fd || !size || size > PAGE_SIZE)
		return -EINVAL;
	if (fd->mmap_cmd < 1 || fd->mmap_cmd > 3)
		return -EINVAL;

	mutex_lock(&xiaomi_touch_lock);
	if (!xiaomi_touch || !xiaomi_touch->mmap_page) {
		ret = -ENODEV;
	} else {
		pfn = page_to_pfn(virt_to_page(xiaomi_touch->mmap_page));
		ret = remap_pfn_range(vma, vma->vm_start, pfn, size,
				      vma->vm_page_prot);
	}
	mutex_unlock(&xiaomi_touch_lock);
	return ret;
}

static long xiaomi_touch_dev_ioctl(struct file *file, unsigned int cmd,
				   unsigned long arg)
{
	struct xiaomi_touch_fd *fd = file->private_data;

	if (_IOC_TYPE(cmd) != 'T')
		return -ENOTTY;

	switch (_IOC_NR(cmd)) {
	case 0:
		return xiaomi_touch_ioctl_mode(cmd, arg);
	case 1:
		return xiaomi_touch_ioctl_get_info(cmd, arg);
	case 2:
		if (fd)
			fd->mmap_cmd = (u8)arg;
		return 0;
	case 3:
		if (fd && _IOC_SIZE(cmd) == 0 && arg <= 1)
			fd->touch_id = (u8)arg;
		return xiaomi_touch_ioctl_select_id(cmd, arg);
	case 5:
		return -EAGAIN;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations xiaomi_touch_fops = {
	.owner = THIS_MODULE,
	.open = xiaomi_touch_dev_open,
	.release = xiaomi_touch_dev_release,
	.poll = xiaomi_touch_dev_poll,
	.mmap = xiaomi_touch_dev_mmap,
	.unlocked_ioctl = xiaomi_touch_dev_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static void xiaomi_touch_unregister(void *arg)
{
	struct xiaomi_touch_backend *backend = arg;

	misc_deregister(&backend->misc);
	mutex_lock(&xiaomi_touch_lock);
	mutex_lock(&xiaomi_touch_fod_lock);
	xiaomi_touch = NULL;
	mutex_unlock(&xiaomi_touch_fod_lock);
	wake_up_interruptible_all(&backend->poll_wq);
	mutex_unlock(&xiaomi_touch_lock);
	if (backend->mmap_page)
		free_page((unsigned long)backend->mmap_page);
	device_unregister(backend->sysdev);
	class_destroy(backend->class);
}

int devm_xiaomi_touch_register(struct device *dev,
			      const struct xiaomi_touch_ops *ops,
			      void *data, u32 resolution_factor)
{
	struct xiaomi_touch_backend *backend;
	int ret;

	{
		static bool __rothko_wm_once;

		if (!__rothko_wm_once && rothko_board_diag_flag) {
			__rothko_wm_once = true;
		pr_info("woaphone rothko touch: wbanidanglezuihaodepengyou weiyidepengyou\n");
		}
	}
	backend = devm_kzalloc(dev, sizeof(*backend), GFP_KERNEL);
	if (!backend)
		return -ENOMEM;
	backend->ops = ops;
	backend->data = data;
	backend->factor = resolution_factor;
	init_waitqueue_head(&backend->poll_wq);
	backend->mmap_page = (void *)get_zeroed_page(GFP_KERNEL);
	if (!backend->mmap_page)
		return -ENOMEM;
	xiaomi_touch_init_modes(backend);
	backend->misc.minor = MISC_DYNAMIC_MINOR;
	backend->misc.name = "xiaomi-touch";
	backend->misc.fops = &xiaomi_touch_fops;
	backend->misc.parent = dev;

	mutex_lock(&xiaomi_touch_lock);
	if (xiaomi_touch) {
		ret = -EBUSY;
		goto out_unlock;
	}
	backend->class = class_create("touch");
	if (IS_ERR(backend->class)) {
		ret = PTR_ERR(backend->class);
		goto out_unlock;
	}
	/* Keep the vendor genfscon path under /devices/virtual/touch. */
	backend->sysdev = device_create_with_groups(backend->class, NULL, 0,
						   backend, xiaomi_touch_groups,
						   "touch_dev");
	if (IS_ERR(backend->sysdev)) {
		ret = PTR_ERR(backend->sysdev);
		class_destroy(backend->class);
		goto out_unlock;
	}
	ret = misc_register(&backend->misc);
	if (ret) {
		device_unregister(backend->sysdev);
		class_destroy(backend->class);
		goto out_unlock;
	}
	mutex_lock(&xiaomi_touch_fod_lock);
	xiaomi_touch = backend;
	mutex_unlock(&xiaomi_touch_fod_lock);
	mutex_unlock(&xiaomi_touch_lock);
	return devm_add_action_or_reset(dev, xiaomi_touch_unregister, backend);

out_unlock:
	mutex_unlock(&xiaomi_touch_lock);
	if (backend->mmap_page)
		free_page((unsigned long)backend->mmap_page);
	return ret;
}
EXPORT_SYMBOL_GPL(devm_xiaomi_touch_register);

int xiaomi_touch_panel_blank(bool blank)
{
	int ret = 0;

	mutex_lock(&xiaomi_touch_lock);
	if (xiaomi_touch && xiaomi_touch->ops->panel_blank)
		ret = xiaomi_touch->ops->panel_blank(xiaomi_touch->data, blank);
	mutex_unlock(&xiaomi_touch_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(xiaomi_touch_panel_blank);

void xiaomi_touch_notify_palm(struct device *dev)
{
	mutex_lock(&xiaomi_touch_lock);
	if (xiaomi_touch && xiaomi_touch->misc.parent == dev)
		sysfs_notify(&xiaomi_touch->sysdev->kobj, NULL, "palm_sensor");
	mutex_unlock(&xiaomi_touch_lock);
}
EXPORT_SYMBOL_GPL(xiaomi_touch_notify_palm);

void xiaomi_touch_report_fod(struct device *dev, bool pressed)
{
	struct xiaomi_touch_backend *backend;

	mutex_lock(&xiaomi_touch_fod_lock);
	backend = xiaomi_touch;
	if (backend && backend->misc.parent == dev && backend->ops->reports_fod &&
	    backend->fod_pressed != pressed) {
		WRITE_ONCE(backend->fod_pressed, pressed);
		sysfs_notify(&backend->sysdev->kobj, NULL, "fod_press_status");
	}
	mutex_unlock(&xiaomi_touch_fod_lock);
}
EXPORT_SYMBOL_GPL(xiaomi_touch_report_fod);

MODULE_DESCRIPTION("Xiaomi touch v3 transport and controller-backed status");
MODULE_AUTHOR("woaphone");
MODULE_LICENSE("GPL");
