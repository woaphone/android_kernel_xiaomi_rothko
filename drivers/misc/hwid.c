// SPDX-License-Identifier: GPL-2.0-only
/*
 * Hardware identity supplied by the rothko bootloader.
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 port)
 * Aligned with stock hwid.ko module params, /sys/hwid/ sysfs attributes, and symbols.
 */
#include <linux/init.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/rothko_hwid.h>
#include <linux/sysfs.h>

bool rothko_board_diag_flag;
EXPORT_SYMBOL_GPL(rothko_board_diag_flag);

static unsigned int hwid_value;
static unsigned int project;
static char *project_name;
static unsigned int build_adc;
static unsigned int project_adc;

/* Preserve the stock hwid.* bootloader arguments. */
module_param(hwid_value, uint, 0444);
MODULE_PARM_DESC(hwid_value, "xiaomi hwid value correspondingly different build");

module_param(project, uint, 0444);
MODULE_PARM_DESC(project, "xiaomi project serial num predefine");

module_param(project_name, charp, 0444);
MODULE_PARM_DESC(project_name, "xiaomi project name predefine");

module_param(build_adc, uint, 0444);
MODULE_PARM_DESC(build_adc, "xiaomi adc value of build resistance");

module_param(project_adc, uint, 0444);
MODULE_PARM_DESC(project_adc, "xiaomi adc value of project resistance");

uint32_t get_hw_version_platform(void);
uint32_t get_hw_id_value(void);
uint32_t get_hw_version_major(void);
uint32_t get_hw_version_minor(void);
uint32_t get_hw_version_build(void);

uint32_t get_hw_version_platform(void)
{
	return project;
}
EXPORT_SYMBOL_GPL(get_hw_version_platform);

const char *product_name_get(void)
{
	return project_name;
}
EXPORT_SYMBOL_GPL(product_name_get);

uint32_t get_hw_id_value(void)
{
	return hwid_value;
}
EXPORT_SYMBOL_GPL(get_hw_id_value);

int get_hw_country_version(void)
{
	return (int)(hwid_value >> 20);
}
EXPORT_SYMBOL_GPL(get_hw_country_version);

uint32_t get_hw_version_major(void)
{
	return (hwid_value >> 16) & 0xffff;
}
EXPORT_SYMBOL_GPL(get_hw_version_major);

uint32_t get_hw_version_minor(void)
{
	return hwid_value & 0xffff;
}
EXPORT_SYMBOL_GPL(get_hw_version_minor);

uint32_t get_hw_version_build(void)
{
	return (hwid_value >> 16) & 0xf;
}
EXPORT_SYMBOL_GPL(get_hw_version_build);

static ssize_t hwid_project_show(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "0x%x\n", project);
}

static ssize_t hwid_value_show(struct kobject *kobj,
			       struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "0x%x\n", hwid_value);
}

static ssize_t hwid_project_adc_show(struct kobject *kobj,
				     struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", project_adc);
}

static ssize_t hwid_build_adc_show(struct kobject *kobj,
				   struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", build_adc);
}

static struct kobj_attribute hwid_project_attr = __ATTR_RO(hwid_project);
static struct kobj_attribute hwid_value_attr = __ATTR_RO(hwid_value);
static struct kobj_attribute hwid_project_adc_attr = __ATTR_RO(hwid_project_adc);
static struct kobj_attribute hwid_build_adc_attr = __ATTR_RO(hwid_build_adc);

static struct attribute *hwid_attrs[] = {
	&hwid_project_attr.attr,
	&hwid_value_attr.attr,
	&hwid_project_adc_attr.attr,
	&hwid_build_adc_attr.attr,
	NULL,
};

static const struct attribute_group hwid_attr_group = {
	.attrs = hwid_attrs,
};

static struct kobject *hwid_kobj;

static int __init hwid_init(void)
{
	int ret;

	hwid_kobj = kobject_create_and_add("hwid", NULL);
	if (!hwid_kobj) {
		pr_err("hwid: hwid module init failed\n");
		return -ENOMEM;
	}

	ret = sysfs_create_group(hwid_kobj, &hwid_attr_group);
	if (ret) {
		pr_err("hwid: sysfs register failed\n");
		kobject_put(hwid_kobj);
		hwid_kobj = NULL;
		return ret;
	}

	pr_info("[xiaomi hwid]: product_name=%s hwid_value=%u hw_country=%d hwv_major=%u hwv_minor=%u hwv_build=%u\n",
		project_name ?: "unknown", hwid_value,
		get_hw_country_version(), get_hw_version_major(),
		get_hw_version_minor(), get_hw_version_build());
	return 0;
}

static void __exit hwid_exit(void)
{
	if (hwid_kobj) {
		sysfs_remove_group(hwid_kobj, &hwid_attr_group);
		kobject_put(hwid_kobj);
		hwid_kobj = NULL;
	}
	pr_info("hwid: hwid module exit success\n");
}

module_init(hwid_init);
module_exit(hwid_exit);

MODULE_AUTHOR("woaphone");
MODULE_DESCRIPTION("Xiaomi hardware identity driver");
MODULE_LICENSE("GPL");
