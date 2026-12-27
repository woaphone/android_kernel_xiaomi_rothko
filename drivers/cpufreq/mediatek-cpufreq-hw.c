// SPDX-License-Identifier: GPL-2.0
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 adaptation)
 * MT6989 CPUFreq HW driver adapted for rothko 6.18 by woaphone.
 * Personal note: woaphone only twice real heart; 2026.9.19-????.??.?? I just want 99.
 * buyaoqipianwowbanidanglezuihaodepengyouweiyidepengyou
 * suiranwozhidaowobushidiyiyebushiweiyi
 * danshiwozhendeshishikekedouzaixiangni
 * xiwangnibuyaoqipianwowoxiangxinnide
 */
/*
 * Copyright (c) 2020 MediaTek Inc.
 */

#include <linux/bitfield.h>
#include <linux/cpufreq.h>
#include <linux/energy_model.h>
#include <linux/init.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/regulator/consumer.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>

#define LUT_MAX_ENTRIES			32U
#define LUT_FREQ			GENMASK(11, 0)
#define LUT_ROW_SIZE			0x4
#define CPUFREQ_HW_STATUS		BIT(0)
#define SVS_HW_STATUS			BIT(1)
#define POLL_USEC			1000
#define TIMEOUT_USEC			300000

#define FDVFS_FDIV_HZ (26 * 1000)
#define MT6989_CPUFREQ_FW_MAGIC	0x55aa55aa
#define MT6989_CPUFREQ_FW_STATE	0x9c
#define MT6989_CPUFREQ_SCALING	0x4cc
#define MT6989_FDVFS_MAGIC	0xabcd0001
#define MT6989_MAX_DOMAINS	8U
#define ANDROID_AID_SYSTEM	1000
#define MT6989_DSU_FREQ_OFFSET		0x370
#define MT6989_CCI_MIN_KHZ		500000U
#define MT6989_CCI_MAX_KHZ		1950000U
#define MT6989_CCI_SINGLE_RATIO_PCT	57U
#define MT6989_CCI_MULTI_RATIO_PCT	57U
#define MT6989_CCI_MULTI_THRESH_KHZ	1600000U

enum {
	REG_FREQ_LUT_TABLE,
	REG_FREQ_ENABLE,
	REG_FREQ_PERF_STATE,
	REG_FREQ_HW_STATE,
	REG_EM_POWER_TBL,
	REG_FREQ_LATENCY,

	REG_ARRAY_SIZE,
};

struct mtk_cpufreq_priv {
	struct device *dev;
	const struct mtk_cpufreq_variant *variant;
	void __iomem *fdvfs;
	void __iomem *fdvfs_cci;
	raw_spinlock_t fdvfs_cci_lock;
	unsigned int domain_freq[MT6989_MAX_DOMAINS];
	unsigned int cci_min_khz;
	unsigned int cci_max_khz;
	u32 last_cci_code;
	u8 cci_init_mask;
	bool perf_state_in_khz;
};

struct mtk_cpufreq_domain {
	struct mtk_cpufreq_priv *parent;
	struct cpufreq_frequency_table *table;
	void __iomem *reg_bases[REG_ARRAY_SIZE];
	struct resource *res;
	void __iomem *base;
	int nr_opp;
	unsigned int domain_idx;
	unsigned int last_index;
};

struct mtk_cpufreq_variant {
	int (*init)(struct mtk_cpufreq_priv *priv);
	const u16 reg_offsets[REG_ARRAY_SIZE];
	const bool is_hybrid_dvfs;
};

static const struct mtk_cpufreq_variant cpufreq_mtk_base_variant = {
	.reg_offsets = {
		[REG_FREQ_LUT_TABLE]	= 0x0,
		[REG_FREQ_ENABLE]	= 0x84,
		[REG_FREQ_PERF_STATE]	= 0x88,
		[REG_FREQ_HW_STATE]	= 0x8c,
		[REG_EM_POWER_TBL]	= 0x90,
		[REG_FREQ_LATENCY]	= 0x110,
	},
};

static int mtk_cpufreq_hw_mt8196_init(struct mtk_cpufreq_priv *priv)
{
	priv->fdvfs = devm_of_iomap(priv->dev, priv->dev->of_node, 0, NULL);
	if (IS_ERR(priv->fdvfs))
		return dev_err_probe(priv->dev, PTR_ERR(priv->fdvfs),
				     "failed to get fdvfs iomem\n");

	return 0;
}

static const struct mtk_cpufreq_variant cpufreq_mtk_mt8196_variant = {
	.init = mtk_cpufreq_hw_mt8196_init,
	.reg_offsets = {
		[REG_FREQ_LUT_TABLE]	= 0x0,
		[REG_FREQ_ENABLE]	= 0x84,
		[REG_FREQ_PERF_STATE]	= 0x88,
		[REG_FREQ_HW_STATE]	= 0x8c,
		[REG_EM_POWER_TBL]	= 0x90,
		[REG_FREQ_LATENCY]	= 0x114,
	},
	.is_hybrid_dvfs = true,
};

static int mtk_cpufreq_hw_mt6989_init(struct mtk_cpufreq_priv *priv)
{
	struct device_node *hvfs, *sysram, *fdvfs;
	void __iomem *base;
	u32 magic, state;
	int index;

	hvfs = of_find_compatible_node(NULL, NULL, "mediatek,cpufreq-hybrid");
	if (!hvfs)
		return dev_err_probe(priv->dev, -ENODEV, "Missing MT6989 CPU DVFS SRAM\n");

	sysram = of_parse_phandle(hvfs, "csram-sys-base", 0);
	if (!sysram) {
		of_node_put(hvfs);
		return dev_err_probe(priv->dev, -ENODEV, "Missing CPU DVFS firmware status\n");
	}

	base = of_iomap(sysram, 0);
	of_node_put(sysram);
	if (!base) {
		of_node_put(hvfs);
		return -ENOMEM;
	}

	magic = readl_relaxed(base);
	state = readl_relaxed(base + MT6989_CPUFREQ_FW_STATE);
	iounmap(base);
	if (magic != MT6989_CPUFREQ_FW_MAGIC || !state) {
		of_node_put(hvfs);
		return dev_err_probe(priv->dev, -ENODEV, "CPU DVFS firmware is not enabled\n");
	}

	index = of_property_match_string(hvfs, "reg-names", "CSRAM");
	if (index < 0) {
		of_node_put(hvfs);
		return index;
	}

	/* Read the mode without reserving the overlapping performance domains. */
	base = of_iomap(hvfs, index);
	of_node_put(hvfs);
	if (!base)
		return -ENOMEM;

	priv->perf_state_in_khz = !!readl_relaxed(base + MT6989_CPUFREQ_SCALING);
	priv->cci_min_khz = MT6989_CCI_MIN_KHZ;
	priv->cci_max_khz = MT6989_CCI_MAX_KHZ;
	{
		u32 opp, raw, freq, prev_freq = 0;
		unsigned int dsu_max = 0, dsu_min = UINT_MAX;
		unsigned int nr_dsu = 0;

		for (opp = 0; opp < LUT_MAX_ENTRIES; opp++) {
			raw = readl_relaxed(base + MT6989_DSU_FREQ_OFFSET + opp * LUT_ROW_SIZE);
			freq = FIELD_GET(LUT_FREQ, raw) * 1000;
			if (!freq || freq == prev_freq)
				break;
			if (freq > dsu_max)
				dsu_max = freq;
			if (freq < dsu_min)
				dsu_min = freq;
			prev_freq = freq;
			nr_dsu++;
		}
		if (nr_dsu > 0 && dsu_min >= 300000U && dsu_max <= 3000000U &&
		    dsu_min <= dsu_max) {
			priv->cci_min_khz = dsu_min;
			priv->cci_max_khz = dsu_max;
			dev_info(priv->dev, "MT6989 DSU OPP range: %u-%u kHz (%u OPPs)\n",
				 dsu_min, dsu_max, nr_dsu);
		}
	}
	iounmap(base);

	fdvfs = of_find_compatible_node(NULL, NULL, "mediatek,fdvfs");
	if (!fdvfs)
		return dev_err_probe(priv->dev, -ENODEV, "Missing MT6989 FDVFS resources\n");

	base = of_iomap(fdvfs, 2);
	if (!base) {
		of_node_put(fdvfs);
		return -ENOMEM;
	}

	magic = readl_relaxed(base);
	iounmap(base);
	if (magic == MT6989_FDVFS_MAGIC) {
		priv->fdvfs = devm_of_iomap(priv->dev, fdvfs, 0, NULL);
		if (!IS_ERR(priv->fdvfs)) {
			priv->fdvfs_cci = devm_of_iomap(priv->dev, fdvfs, 1, NULL);
			if (IS_ERR(priv->fdvfs_cci)) {
				dev_warn(priv->dev,
					 "Failed to map MT6989 FDVFS CCI register: %ld\n",
					 PTR_ERR(priv->fdvfs_cci));
				priv->fdvfs_cci = NULL;
			}
		}
	}
	of_node_put(fdvfs);
	if (IS_ERR(priv->fdvfs))
		return dev_err_probe(priv->dev, PTR_ERR(priv->fdvfs),
				     "Failed to map MT6989 FDVFS requests\n");

	return 0;
}

static const struct mtk_cpufreq_variant cpufreq_mtk_mt6989_variant = {
	.init = mtk_cpufreq_hw_mt6989_init,
	.reg_offsets = {
		[REG_FREQ_LUT_TABLE]	= 0x0,
		[REG_FREQ_ENABLE]	= 0x84,
		[REG_FREQ_PERF_STATE]	= 0x88,
		[REG_FREQ_HW_STATE]	= 0x8c,
		[REG_EM_POWER_TBL]	= 0x90,
		[REG_FREQ_LATENCY]	= 0x114,
	},
};

static int __maybe_unused
mtk_cpufreq_get_cpu_power(struct device *cpu_dev, unsigned long *uW,
			  unsigned long *KHz)
{
	struct mtk_cpufreq_domain *data;
	struct cpufreq_policy *policy;
	int i;

	policy = cpufreq_cpu_get_raw(cpu_dev->id);
	if (!policy)
		return -EINVAL;

	data = policy->driver_data;

	for (i = 0; i < data->nr_opp; i++) {
		if (data->table[i].frequency < *KHz)
			break;
	}
	i--;

	*KHz = data->table[i].frequency;
	/* Provide micro-Watts value to the Energy Model */
	*uW = readl_relaxed(data->reg_bases[REG_EM_POWER_TBL] +
			    i * LUT_ROW_SIZE);
	/* Match the power-table conversion used by MT6989 CPU DVFS firmware. */
	if (data->parent->variant == &cpufreq_mtk_mt6989_variant)
		*uW /= 1000;

	return 0;
}

static void mtk_cpufreq_hw_mt6989_update_cci(struct mtk_cpufreq_priv *priv,
					     unsigned int domain_idx,
					     unsigned int target_freq)
{
	unsigned long flags;
	unsigned int i, max_freq = 0, active_high = 0, ratio_pct, cci_freq;
	u32 cci_code;

	if (!priv->fdvfs_cci || domain_idx >= ARRAY_SIZE(priv->domain_freq))
		return;

	raw_spin_lock_irqsave(&priv->fdvfs_cci_lock, flags);
	priv->domain_freq[domain_idx] = target_freq;
	for (i = 0; i < ARRAY_SIZE(priv->domain_freq); i++) {
		if (priv->domain_freq[i] > max_freq)
			max_freq = priv->domain_freq[i];
		if (priv->domain_freq[i] >= MT6989_CCI_MULTI_THRESH_KHZ)
			active_high++;
	}
	/*
	 * Match stock MT6989 6.1 per-OPP DSU table scaling (~57%, up to 1950 MHz)
	 * and v12 smoothness baseline (dropping single-cluster ratio to 50% in v11
	 * caused UI jank regression). Deduplicate writes via last_cci_code and use
	 * writel_relaxed() matching stock cpufreq_fdvfs_cci_switch().
	 */
	ratio_pct = active_high >= 2 ? MT6989_CCI_MULTI_RATIO_PCT
				     : MT6989_CCI_SINGLE_RATIO_PCT;
	cci_freq = clamp((unsigned int)div_u64((u64)max_freq * ratio_pct, 100),
			 priv->cci_min_khz ?: MT6989_CCI_MIN_KHZ,
			 priv->cci_max_khz ?: MT6989_CCI_MAX_KHZ);
	cci_code = DIV_ROUND_UP(cci_freq, FDVFS_FDIV_HZ);
	if (cci_code != priv->last_cci_code) {
		priv->last_cci_code = cci_code;
		writel_relaxed(cci_code, priv->fdvfs_cci);
	}
	raw_spin_unlock_irqrestore(&priv->fdvfs_cci_lock, flags);
}

static void mtk_cpufreq_hw_fdvfs_switch(unsigned int target_freq,
					struct cpufreq_policy *policy)
{
	struct mtk_cpufreq_domain *data = policy->driver_data;
	struct mtk_cpufreq_priv *priv = data->parent;
	unsigned int cpu;

	mtk_cpufreq_hw_mt6989_update_cci(priv, data->domain_idx, target_freq);
	target_freq = DIV_ROUND_UP(target_freq, FDVFS_FDIV_HZ);
	for_each_cpu(cpu, policy->real_cpus) {
		writel_relaxed(target_freq, priv->fdvfs + cpu * 4);
	}
}

static int mtk_cpufreq_hw_target_index(struct cpufreq_policy *policy,
				       unsigned int index)
{
	struct mtk_cpufreq_domain *data = policy->driver_data;
	struct mtk_cpufreq_priv *priv = data->parent;
	unsigned int target_freq;

	target_freq = policy->freq_table[index].frequency;
	/* MT6989's indexed slow path takes precedence over FDVFS support. */
	if (priv->fdvfs && (priv->variant != &cpufreq_mtk_mt6989_variant ||
			   priv->perf_state_in_khz)) {
		mtk_cpufreq_hw_fdvfs_switch(target_freq, policy);
	} else if (priv->perf_state_in_khz) {
		mtk_cpufreq_hw_mt6989_update_cci(priv, data->domain_idx, target_freq);
		writel_relaxed(target_freq, data->reg_bases[REG_FREQ_PERF_STATE]);
	} else {
		mtk_cpufreq_hw_mt6989_update_cci(priv, data->domain_idx, target_freq);
		writel_relaxed(index, data->reg_bases[REG_FREQ_PERF_STATE]);
	}
	data->last_index = index;

	return 0;
}

static unsigned int mtk_cpufreq_hw_get(unsigned int cpu)
{
	struct mtk_cpufreq_domain *data;
	struct cpufreq_policy *policy;
	unsigned int index;

	policy = cpufreq_cpu_get_raw(cpu);
	if (!policy)
		return 0;

	data = policy->driver_data;

	index = readl_relaxed(data->reg_bases[REG_FREQ_PERF_STATE]);
	if (data->parent->variant == &cpufreq_mtk_mt6989_variant) {
		if (index < data->nr_opp)
			return data->table[index].frequency;
		if (index >= data->table[data->nr_opp - 1].frequency &&
		    index <= data->table[0].frequency)
			return index;

		/* Zero reports an unknown frequency to the cpufreq core. */
		dev_err_ratelimited(data->parent->dev,
				    "Invalid CPU%u performance state: %u\n", cpu, index);
		return 0;
	}
	index = min(index, LUT_MAX_ENTRIES - 1);

	return data->table[index].frequency;
}

static unsigned int mtk_cpufreq_hw_fast_switch(struct cpufreq_policy *policy,
					       unsigned int target_freq)
{
	struct mtk_cpufreq_domain *data = policy->driver_data;
	unsigned int index, resolved_freq;

	/*
	 * The governor normally just resolved this OPP. Limits or a vendor
	 * hook can change the request, so validate the index against the LUT.
	 */
	index = READ_ONCE(policy->cached_resolved_idx);
	if (index >= data->nr_opp ||
	    policy->freq_table[index].frequency != target_freq)
		index = cpufreq_table_find_index_dl(policy, target_freq, false);

	resolved_freq = policy->freq_table[index].frequency;

	/* Fast requests use FDVFS whenever its request interface is live. */
	if (data->parent->fdvfs) {
		mtk_cpufreq_hw_fdvfs_switch(resolved_freq, policy);
	} else if (data->parent->perf_state_in_khz) {
		mtk_cpufreq_hw_mt6989_update_cci(data->parent, data->domain_idx,
						 resolved_freq);
		writel_relaxed(resolved_freq, data->reg_bases[REG_FREQ_PERF_STATE]);
	} else {
		mtk_cpufreq_hw_mt6989_update_cci(data->parent, data->domain_idx,
						 resolved_freq);
		writel_relaxed(index, data->reg_bases[REG_FREQ_PERF_STATE]);
	}

	data->last_index = index;
	return resolved_freq;
}

static int mtk_cpu_create_freq_table(struct platform_device *pdev,
				     struct mtk_cpufreq_domain *data)
{
	struct device *dev = &pdev->dev;
	u32 temp, i, freq, prev_freq = 0;
	void __iomem *base_table;

	data->table = devm_kcalloc(dev, LUT_MAX_ENTRIES + 1,
				   sizeof(*data->table), GFP_KERNEL);
	if (!data->table)
		return -ENOMEM;

	base_table = data->reg_bases[REG_FREQ_LUT_TABLE];

	for (i = 0; i < LUT_MAX_ENTRIES; i++) {
		temp = readl_relaxed(base_table + (i * LUT_ROW_SIZE));
		freq = FIELD_GET(LUT_FREQ, temp) * 1000;

		if (freq == prev_freq)
			break;

		data->table[i].frequency = freq;

		dev_dbg(dev, "index=%d freq=%d\n", i, data->table[i].frequency);

		prev_freq = freq;
	}

	data->table[i].frequency = CPUFREQ_TABLE_END;
	data->nr_opp = i;

	return 0;
}

static int mtk_cpu_resources_init(struct platform_device *pdev,
				  struct cpufreq_policy *policy,
				  struct mtk_cpufreq_priv *priv)
{
	struct mtk_cpufreq_domain *data;
	struct device *dev = &pdev->dev;
	struct resource *res;
	struct of_phandle_args args;
	void __iomem *base;
	int ret, i;
	int index;

	data = devm_kzalloc(dev, sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	ret = of_perf_domain_get_sharing_cpumask(policy->cpu, "performance-domains",
						 "#performance-domain-cells",
						 policy->cpus, &args);
	if (ret < 0)
		return ret;

	index = args.args[0];
	of_node_put(args.np);

	data->domain_idx = index;

	/*
	 * In a cpufreq with hybrid DVFS, such as the MT8196, the first declared
	 * register range is for FDVFS, followed by the frequency domain MMIOs.
	 */
	if (priv->variant->is_hybrid_dvfs)
		index++;

	data->parent = priv;

	res = platform_get_resource(pdev, IORESOURCE_MEM, index);
	if (!res) {
		dev_err(dev, "failed to get mem resource %d\n", index);
		return -ENODEV;
	}

	if (!request_mem_region(res->start, resource_size(res), res->name)) {
		dev_err(dev, "failed to request resource %pR\n", res);
		return -EBUSY;
	}

	base = ioremap(res->start, resource_size(res));
	if (!base) {
		dev_err(dev, "failed to map resource %pR\n", res);
		ret = -ENOMEM;
		goto release_region;
	}

	data->base = base;
	data->res = res;

	for (i = REG_FREQ_LUT_TABLE; i < REG_ARRAY_SIZE; i++)
		data->reg_bases[i] = base + priv->variant->reg_offsets[i];

	ret = mtk_cpu_create_freq_table(pdev, data);
	if (ret) {
		dev_info(dev, "Domain-%d failed to create freq table\n", index);
		return ret;
	}

	policy->freq_table = data->table;
	policy->driver_data = data;

	return 0;
release_region:
	release_mem_region(res->start, resource_size(res));
	return ret;
}

static int mtk_cpufreq_hw_cpu_init(struct cpufreq_policy *policy)
{
	struct platform_device *pdev = cpufreq_get_driver_data();
	int sig, pwr_hw = CPUFREQ_HW_STATUS | SVS_HW_STATUS;
	struct mtk_cpufreq_domain *data;
	unsigned int latency;
	int ret;

	/* Get the bases of cpufreq for domains */
	ret = mtk_cpu_resources_init(pdev, policy, platform_get_drvdata(pdev));
	if (ret) {
		dev_info(&pdev->dev, "CPUFreq resource init failed\n");
		return ret;
	}

	data = policy->driver_data;
	data->last_index = UINT_MAX;

	latency = readl_relaxed(data->reg_bases[REG_FREQ_LATENCY]) * 1000;
	if (!latency)
		latency = CPUFREQ_DEFAULT_TRANSITION_LATENCY_NS;

	policy->cpuinfo.transition_latency = latency;
	policy->fast_switch_possible = true;

	/* HW should be in enabled state to proceed now */
	writel_relaxed(0x1, data->reg_bases[REG_FREQ_ENABLE]);
	if (readl_poll_timeout(data->reg_bases[REG_FREQ_HW_STATE], sig,
			       (sig & pwr_hw) == pwr_hw, POLL_USEC,
			       TIMEOUT_USEC)) {
		if (!(sig & CPUFREQ_HW_STATUS)) {
			pr_info("cpufreq hardware of CPU%d is not enabled\n",
				policy->cpu);
			return -ENODEV;
		}

		pr_info("SVS of CPU%d is not enabled\n", policy->cpu);
	}

	if (data->parent->fdvfs_cci &&
	    data->domain_idx < ARRAY_SIZE(data->parent->domain_freq)) {
		struct mtk_cpufreq_priv *priv = data->parent;
		unsigned int cur_freq = mtk_cpufreq_hw_get(policy->cpu);
		unsigned long flags;
		bool all_ready;

		if (!cur_freq && data->nr_opp > 0)
			cur_freq = data->table[0].frequency;
		raw_spin_lock_irqsave(&priv->fdvfs_cci_lock, flags);
		priv->domain_freq[data->domain_idx] = cur_freq;
		if (data->domain_idx < 8)
			priv->cci_init_mask |= BIT(data->domain_idx);
		all_ready = (priv->cci_init_mask & 0x7) == 0x7;
		raw_spin_unlock_irqrestore(&priv->fdvfs_cci_lock, flags);
		if (all_ready)
			mtk_cpufreq_hw_mt6989_update_cci(priv, data->domain_idx,
							 cur_freq);
	}

	return 0;
}

static void mtk_cpufreq_hw_cpu_exit(struct cpufreq_policy *policy)
{
	struct mtk_cpufreq_domain *data = policy->driver_data;
	struct resource *res = data->res;
	void __iomem *base = data->base;

	mtk_cpufreq_hw_mt6989_update_cci(data->parent, data->domain_idx, 0);

	/* HW should be in paused state now */
	writel_relaxed(0x0, data->reg_bases[REG_FREQ_ENABLE]);
	iounmap(base);
	release_mem_region(res->start, resource_size(res));
}

static void mtk_cpufreq_register_em(struct cpufreq_policy *policy)
{
	struct em_data_callback em_cb = EM_DATA_CB(mtk_cpufreq_get_cpu_power);
	struct mtk_cpufreq_domain *data = policy->driver_data;

	em_dev_register_perf_domain(get_cpu_device(policy->cpu), data->nr_opp,
				    &em_cb, policy->cpus, true);
}

static void mtk_cpufreq_hw_ready(struct cpufreq_policy *policy)
{
	static const struct attribute scaling_attrs[] = {
		{ .name = "scaling_min_freq" },
		{ .name = "scaling_max_freq" },
	};
	struct mtk_cpufreq_domain *data = policy->driver_data;
	unsigned int i;
	int ret;

	if (data->parent->variant != &cpufreq_mtk_mt6989_variant)
		return;

	/* Match the vendor PowerHAL account and mode used by init. */
	for (i = 0; i < ARRAY_SIZE(scaling_attrs); i++) {
		ret = sysfs_file_change_owner(&policy->kobj, scaling_attrs[i].name,
					      KUIDT_INIT(ANDROID_AID_SYSTEM),
					      KGIDT_INIT(ANDROID_AID_SYSTEM));
		if (!ret)
			ret = sysfs_chmod_file(&policy->kobj, &scaling_attrs[i], 0660);
		if (ret)
			dev_warn(data->parent->dev, "policy%u %s permissions: %d\n",
				 policy->cpu, scaling_attrs[i].name, ret);
	}
}

static struct cpufreq_driver cpufreq_mtk_hw_driver = {
	.flags		= CPUFREQ_NEED_INITIAL_FREQ_CHECK |
			  CPUFREQ_HAVE_GOVERNOR_PER_POLICY |
			  CPUFREQ_IS_COOLING_DEV,
	.verify		= cpufreq_generic_frequency_table_verify,
	.target_index	= mtk_cpufreq_hw_target_index,
	.get		= mtk_cpufreq_hw_get,
	.init		= mtk_cpufreq_hw_cpu_init,
	.exit		= mtk_cpufreq_hw_cpu_exit,
	.register_em	= mtk_cpufreq_register_em,
	.ready		= mtk_cpufreq_hw_ready,
	.fast_switch	= mtk_cpufreq_hw_fast_switch,
	.name		= "mtk-cpufreq-hw",
};

static int mt6989_cpu_supply_voltage_show(struct seq_file *m, void *unused)
{
	static const char * const supplies[] = { "proc1", "proc2", "proc3", "proc4" };
	struct platform_device *hvfs;
	struct device_node *np;
	struct regulator *rail;
	int i, uv;

	np = of_find_compatible_node(NULL, NULL, "mediatek,cpufreq-hybrid");
	if (!np)
		return -ENODEV;
	hvfs = of_find_device_by_node(np);
	of_node_put(np);
	if (!hvfs)
		return -ENODEV;

	for (i = 0; i < ARRAY_SIZE(supplies); i++) {
		rail = regulator_get_optional(&hvfs->dev, supplies[i]);
		if (IS_ERR(rail)) {
			seq_printf(m, "%s: error %ld\n", supplies[i], PTR_ERR(rail));
			continue;
		}
		uv = regulator_get_voltage(rail);
		regulator_put(rail);
		if (uv < 0)
			seq_printf(m, "%s: error %d\n", supplies[i], uv);
		else
			seq_printf(m, "%s: %d uV\n", supplies[i], uv);
	}

	put_device(&hvfs->dev);
	return 0;
}

static void mt6989_cpudvfs_proc_remove(void *entry)
{
	proc_remove(entry);
}

static int mt6989_cpudvfs_proc_init(struct device *dev)
{
	struct proc_dir_entry *dir;
	int ret;

	dir = proc_mkdir("cpudvfs", NULL);
	if (!dir)
		return -ENOMEM;

	ret = devm_add_action_or_reset(dev, mt6989_cpudvfs_proc_remove, dir);
	if (ret)
		return ret;

	if (!proc_create_single("voltage", 0444, dir, mt6989_cpu_supply_voltage_show)) {
		devm_release_action(dev, mt6989_cpudvfs_proc_remove, dir);
		return -ENOMEM;
	}

	return 0;
}

static int mtk_cpufreq_hw_driver_probe(struct platform_device *pdev)
{
	struct mtk_cpufreq_priv *priv;
	const void *data;
	int ret, cpu;
	struct device *cpu_dev;
	struct regulator *cpu_reg;

	data = of_device_get_match_data(&pdev->dev);
	if (!data)
		return -EINVAL;

	/* Stock MT6989 keeps the generic compatible and delegates rails to firmware. */
	if (data == &cpufreq_mtk_base_variant &&
	    of_machine_is_compatible("mediatek,MT6989"))
		data = &cpufreq_mtk_mt6989_variant;

	if (data != &cpufreq_mtk_mt6989_variant) {
		/* Make sure that all CPU supplies are available before proceeding. */
		for_each_present_cpu(cpu) {
			cpu_dev = get_cpu_device(cpu);
			if (!cpu_dev)
				return dev_err_probe(&pdev->dev, -EPROBE_DEFER,
						     "Failed to get cpu%d device\n", cpu);

			cpu_reg = devm_regulator_get(cpu_dev, "cpu");
			if (IS_ERR(cpu_reg))
				return dev_err_probe(&pdev->dev, PTR_ERR(cpu_reg),
						     "CPU%d regulator get failed\n", cpu);
		}
	}

	priv = devm_kzalloc(&pdev->dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->variant = data;
	priv->dev = &pdev->dev;
	raw_spin_lock_init(&priv->fdvfs_cci_lock);

	if (priv->variant->init) {
		ret = priv->variant->init(priv);
		if (ret)
			return ret;
	}

	platform_set_drvdata(pdev, priv);
	cpufreq_mtk_hw_driver.driver_data = pdev;

	ret = cpufreq_register_driver(&cpufreq_mtk_hw_driver);
	if (ret)
		dev_err(&pdev->dev, "CPUFreq HW driver failed to register\n");
	else if (priv->variant == &cpufreq_mtk_mt6989_variant &&
		 mt6989_cpudvfs_proc_init(&pdev->dev))
		dev_warn(&pdev->dev, "cannot expose CPU regulator voltage diagnostics\n");

	return ret;
}

static void mtk_cpufreq_hw_driver_remove(struct platform_device *pdev)
{
	cpufreq_unregister_driver(&cpufreq_mtk_hw_driver);
}

static const struct of_device_id mtk_cpufreq_hw_match[] = {
	{ .compatible = "mediatek,cpufreq-hw", .data = &cpufreq_mtk_base_variant },
	{ .compatible = "mediatek,mt8196-cpufreq-hw", .data = &cpufreq_mtk_mt8196_variant },
	{}
};
MODULE_DEVICE_TABLE(of, mtk_cpufreq_hw_match);

static struct platform_driver mtk_cpufreq_hw_driver = {
	.probe = mtk_cpufreq_hw_driver_probe,
	.remove = mtk_cpufreq_hw_driver_remove,
	.driver = {
		.name = "mtk-cpufreq-hw",
		.of_match_table = mtk_cpufreq_hw_match,
	},
};
module_platform_driver(mtk_cpufreq_hw_driver);

MODULE_AUTHOR("Hector Yuan <hector.yuan@mediatek.com>");
MODULE_DESCRIPTION("Mediatek cpufreq-hw driver");
MODULE_AUTHOR("woaphone");
MODULE_LICENSE("GPL v2");
