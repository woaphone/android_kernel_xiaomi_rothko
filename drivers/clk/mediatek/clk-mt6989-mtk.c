// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2014 MediaTek Inc.
 * Author: James Liao <jamesjj.liao@mediatek.com>
 */

#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <linux/delay.h>
#include <linux/clkdev.h>
#include <linux/module.h>
#include <linux/mfd/syscon.h>
#include <linux/device.h>
#include <linux/property.h>
#include <linux/module.h>
#include <linux/of_device.h>
#include <linux/spinlock.h>

#include "clk-mt6989-mtk.h"
#include "clk-mt6989-gate.h"

#define MTK_POLL_HWV_VOTE_CNT		250
#define MTK_POLL_HWV_VOTE_US		2
#define MTK_POLL_DELAY_US		10
#define MTK_HWV_ATOMIC_ACK_US		(5 * USEC_PER_MSEC)
#define MTK_HWV_ACK_TIMEOUT_US		(300 * USEC_PER_MSEC)
#define MTK_VCP_READY_TIMEOUT_US	(5 * USEC_PER_SEC)

#define MMINFRA_DONE_STA		BIT(0)
#define VCP_READY_STA			BIT(1)
#define MMINFRA_DURING_OFF_STA		BIT(2)
#define VCP_VOTE_READY_STA		BIT(3)

static DEFINE_SPINLOCK(mminfra_vote_lock);
static unsigned int mminfra_clk_users[32];
static u32 mminfra_added_votes;
static ATOMIC_NOTIFIER_HEAD(mtk_clk_notifier_list);
static struct ipi_callbacks *g_clk_cb;
static struct mtk_hwv_domain mminfra_hwv_domain;

static const struct sp_clk_ops *sp_clk_ops;

static bool mmproc_sspm_vote_sync_bits_support;

void mt6989_set_sp_clk_ops(const struct sp_clk_ops *ops)
{
	sp_clk_ops = ops;
}
EXPORT_SYMBOL_GPL(mt6989_set_sp_clk_ops);

int mt6989_sp_merge_clk_control(struct mtk_clk_mux *mux, u8 index, u32 mask)
{
	if (sp_clk_ops == NULL || sp_clk_ops->sp_clk_control == NULL)
		return 1;

	return sp_clk_ops->sp_clk_control(mux, index, mask);
}
EXPORT_SYMBOL_GPL(mt6989_sp_merge_clk_control);

int mt6989_register_mtk_clk_notifier(struct notifier_block *nb)
{
	return atomic_notifier_chain_register(&mtk_clk_notifier_list, nb);
}
EXPORT_SYMBOL_GPL(mt6989_register_mtk_clk_notifier);

int mt6989_unregister_mtk_clk_notifier(struct notifier_block *nb)
{
	return atomic_notifier_chain_unregister(&mtk_clk_notifier_list, nb);
}
EXPORT_SYMBOL_GPL(mt6989_unregister_mtk_clk_notifier);

int mt6989_clk_notify(struct regmap *regmap, struct regmap *hwv_regmap,
		const char *name, u32 ofs, u32 id, u32 shift, int event_type)
{
	struct clk_event_data clke;

	clke.event_type = event_type;
	clke.regmap = regmap;
	clke.hwv_regmap = hwv_regmap;
	clke.name = name;
	clke.ofs = ofs;
	clke.id = id;
	clke.shift = shift;

	atomic_notifier_call_chain(&mtk_clk_notifier_list, 0, &clke);

	return 0;
}
EXPORT_SYMBOL_GPL(mt6989_clk_notify);

void mt6989_clk_register_ipi_callback(struct ipi_callbacks *clk_cb)
{
	g_clk_cb = clk_cb;
}
EXPORT_SYMBOL_GPL(mt6989_clk_register_ipi_callback);

struct ipi_callbacks *mt6989_clk_get_ipi_cb(void)
{
	return g_clk_cb;
}
EXPORT_SYMBOL_GPL(mt6989_clk_get_ipi_cb);

static int mtk_vcp_is_ready(struct mtk_hwv_domain *hwvd)
{
	u32 val = 0, mask = 0;

	if (mmproc_sspm_vote_sync_bits_support)
		mask = VCP_READY_STA | VCP_VOTE_READY_STA;
	else
		mask = VCP_READY_STA;

	regmap_read(hwvd->regmap, hwvd->data->done_ofs, &val);

	if ((val & mask) == mask)
		return 1;

	return 0;
}

int mt6989_clk_hwv_prepare(struct clk_hw *hw)
{
	struct mtk_hwv_domain *hwvd = &mminfra_hwv_domain;
	int ready, ret;

	if (!(clk_hw_get_flags(hw) & CLK_EN_MM_INFRA_PWR))
		return 0;
	if (!hwvd->data)
		return -EPROBE_DEFER;

	/* VCP boot may take seconds. Only .prepare can sleep here. */
	ret = readx_poll_timeout(mtk_vcp_is_ready, hwvd, ready, ready,
				 USEC_PER_MSEC, MTK_VCP_READY_TIMEOUT_US);
	if (ret)
		dev_warn(hwvd->dev, "%s: VCP ready timeout\n", clk_hw_get_name(hw));
	return ret;
}

static int mtk_mminfra_hwv_is_enable_done(struct mtk_hwv_domain *hwvd)
{
	u32 val = 0, mask = 0;

	if (mmproc_sspm_vote_sync_bits_support)
		mask = MMINFRA_DONE_STA | VCP_READY_STA | VCP_VOTE_READY_STA;
	else
		mask = MMINFRA_DONE_STA | VCP_READY_STA;

	regmap_read(hwvd->regmap, hwvd->data->done_ofs, &val);
	if (val == mask)
		return 1;

	return 0;
}

static int mtk_mminfra_write_vote(struct mtk_hwv_domain *hwvd, u32 mask, bool on)
{
	u32 ofs = on ? hwvd->data->set_ofs : hwvd->data->clr_ofs;
	u32 val;
	int i, ret;

	/* Write twice to prevent clock idle. Keep readback bounded under the lock. */
	regmap_write(hwvd->regmap, ofs, mask);
	for (i = 0; i <= MTK_POLL_HWV_VOTE_CNT; i++) {
		ret = regmap_write(hwvd->regmap, ofs, mask);
		if (ret)
			return ret;
		ret = regmap_read(hwvd->regmap, hwvd->data->en_ofs, &val);
		if (ret)
			return ret;
		if (!!(val & mask) == on)
			return 0;
		udelay(MTK_POLL_HWV_VOTE_US);
	}
	return -ETIMEDOUT;
}

static int __mminfra_hwv_power_ctrl(struct mtk_hwv_domain *hwvd,
			unsigned int vote_msk, bool onoff)
{
	unsigned int *users = &mminfra_clk_users[__ffs(vote_msk)];
	bool sleepable = !irqs_disabled() && !in_atomic();
	unsigned long flags;
	u32 val;
	int ready, ret = 0;

	spin_lock_irqsave(&mminfra_vote_lock, flags);
	if (!onoff) {
		if (WARN_ON_ONCE(!*users)) {
			spin_unlock_irqrestore(&mminfra_vote_lock, flags);
			return -EINVAL;
		}
		if (--*users)
			goto out;
		mminfra_added_votes &= ~vote_msk;
		ret = mtk_mminfra_write_vote(hwvd, vote_msk, false);
		goto out;
	}

	/* VCP may have reset since prepare, even with existing voters. */
	if (!mtk_vcp_is_ready(hwvd)) {
		ret = -ETIMEDOUT;
		goto out;
	}
	ret = regmap_read(hwvd->regmap, hwvd->data->en_ofs, &val);
	if (ret)
		goto out;
	if (!(val & vote_msk)) {
		mminfra_added_votes |= vote_msk;
		ret = mtk_mminfra_write_vote(hwvd, vote_msk, true);
		if (ret)
			goto rollback;
	}

	/* Pin the vote across the unlocked ACK wait, including concurrent gets. */
	(*users)++;
	spin_unlock_irqrestore(&mminfra_vote_lock, flags);
	if (sleepable)
		ret = readx_poll_timeout(mtk_mminfra_hwv_is_enable_done, hwvd, ready,
					 ready, MTK_POLL_DELAY_US, MTK_HWV_ACK_TIMEOUT_US);
	else
		ret = readx_poll_timeout_atomic(mtk_mminfra_hwv_is_enable_done, hwvd, ready,
						ready, MTK_POLL_DELAY_US, MTK_HWV_ATOMIC_ACK_US);
	if (!ret)
		return 0;

	spin_lock_irqsave(&mminfra_vote_lock, flags);
	--*users;
rollback:
	if (!*users && (mminfra_added_votes & vote_msk)) {
		mminfra_added_votes &= ~vote_msk;
		if (mtk_mminfra_write_vote(hwvd, vote_msk, false))
			dev_err_ratelimited(hwvd->dev, "Failed to undo MMINFRA vote %#x\n", vote_msk);
	}
out:
	spin_unlock_irqrestore(&mminfra_vote_lock, flags);
	if (ret) {
		dev_err_ratelimited(hwvd->dev, "%s vote %#x %s failed: %d\n",
				    hwvd->data->name, vote_msk, onoff ? "on" : "off", ret);
		mt6989_clk_notify(NULL, hwvd->regmap, hwvd->data->name,
				hwvd->data->en_ofs, 0, onoff, CLK_EVT_MMINFRA_HWV_TIMEOUT);
	}
	return ret;
}

int mt6989_clk_mminfra_hwv_power_ctrl(bool onoff)
{
	if (!mminfra_hwv_domain.data)
		return -EPROBE_DEFER;

	return __mminfra_hwv_power_ctrl(&mminfra_hwv_domain,
		BIT(mminfra_hwv_domain.data->en_shift), onoff);
}
EXPORT_SYMBOL_GPL(mt6989_clk_mminfra_hwv_power_ctrl);


int mt6989_clk_mminfra_hwv_power_ctrl_optional(bool onoff, u8 bit)
{
	if (!mminfra_hwv_domain.data)
		return -EPROBE_DEFER;
	if (bit > 31)
		return -EINVAL;

	return __mminfra_hwv_power_ctrl(&mminfra_hwv_domain, BIT(bit), onoff);
}
EXPORT_SYMBOL_GPL(mt6989_clk_mminfra_hwv_power_ctrl_optional);

int mt6989_clk_register_mminfra_hwv_data(const struct mtk_hwv_data *data,
			struct regmap *regmap, struct device *dev)
{
	mminfra_hwv_domain.data = data;
	mminfra_hwv_domain.regmap = regmap;
	mminfra_hwv_domain.dev = dev;

	return 0;
}
EXPORT_SYMBOL_GPL(mt6989_clk_register_mminfra_hwv_data);

struct clk_onecell_data *mt6989_alloc_clk_data(unsigned int clk_num)
{
	int i;
	struct clk_onecell_data *clk_data;

	clk_data = kzalloc(sizeof(*clk_data), GFP_KERNEL);
	if (!clk_data)
		return NULL;

	clk_data->clks = kcalloc(clk_num, sizeof(*clk_data->clks), GFP_KERNEL);
	if (!clk_data->clks)
		goto err_out;

	clk_data->clk_num = clk_num;

	for (i = 0; i < clk_num; i++)
		clk_data->clks[i] = ERR_PTR(-ENOENT);

	return clk_data;
err_out:
	kfree(clk_data);

	return NULL;
}
EXPORT_SYMBOL_GPL(mt6989_alloc_clk_data);

void mt6989_free_clk_data(struct clk_onecell_data *clk_data)
{
	if (!clk_data)
		return;

	kfree(clk_data->clks);
	kfree(clk_data);
}
EXPORT_SYMBOL_GPL(mt6989_free_clk_data);

void mt6989_clk_register_fixed_clks(const struct mtk_fixed_clk *clks,
		int num, struct clk_onecell_data *clk_data)
{
	int i;
	struct clk *clk;

	for (i = 0; i < num; i++) {
		const struct mtk_fixed_clk *rc = &clks[i];

		if (clk_data && !IS_ERR_OR_NULL(clk_data->clks[rc->id]))
			continue;

		clk = clk_register_fixed_rate(NULL, rc->name, rc->parent, 0,
					      rc->rate);

		if (IS_ERR(clk)) {
			pr_err("Failed to register clk %s: %ld\n",
					rc->name, PTR_ERR(clk));
			continue;
		}

		if (clk_data)
			clk_data->clks[rc->id] = clk;
	}
}
EXPORT_SYMBOL_GPL(mt6989_clk_register_fixed_clks);

int mt6989_clk_register_factors(const struct mtk_fixed_factor *clks,
		int num, struct clk_onecell_data *clk_data)
{
	int i;
	struct clk *clk;

	for (i = 0; i < num; i++) {
		const struct mtk_fixed_factor *ff = &clks[i];

		if (clk_data && !IS_ERR_OR_NULL(clk_data->clks[ff->id]))
			continue;

		clk = clk_register_fixed_factor(NULL, ff->name, ff->parent_name,
				0, ff->mult, ff->div);

		if (IS_ERR(clk)) {
			pr_err("Failed to register clk %s: %ld\n",
					ff->name, PTR_ERR(clk));
			return PTR_ERR(clk);
		}

		if (clk_data)
			clk_data->clks[ff->id] = clk;
	}

	return 0;
}
EXPORT_SYMBOL_GPL(mt6989_clk_register_factors);

int mt6989_clk_register_gates_with_dev(struct device_node *node,
		const struct mtk_gate *clks,
		int num, struct clk_onecell_data *clk_data,
		struct device *dev)
{
	int i;
	struct clk *clk;
	struct regmap *regmap, *hw_voter_regmap, *hwv_mult_regmap = NULL, *default_hwv_regmap;

	if (!clk_data)
		return -ENOMEM;

	regmap = syscon_node_to_regmap(node);
	if (IS_ERR(regmap)) {
		pr_err("Cannot find regmap for %pOF: %ld\n", node,
				PTR_ERR(regmap));
		return PTR_ERR(regmap);
	}

	hw_voter_regmap = syscon_regmap_lookup_by_phandle(node, "hw-voter-regmap");
	default_hwv_regmap = hw_voter_regmap;

	for (i = 0; i < num; i++) {
		const struct mtk_gate *gate = &clks[i];

		if (!IS_ERR_OR_NULL(clk_data->clks[gate->id]))
			continue;

		hw_voter_regmap = default_hwv_regmap;

		if (gate->hwv_comp) {
			hwv_mult_regmap = syscon_regmap_lookup_by_phandle(node,
					gate->hwv_comp);
			hw_voter_regmap = hwv_mult_regmap;
		}

		if ((gate->flags & CLK_USE_HW_VOTER) && IS_ERR(hw_voter_regmap))
			return PTR_ERR(hw_voter_regmap);
		if (IS_ERR(hw_voter_regmap))
			hw_voter_regmap = NULL;

		if (hw_voter_regmap && gate->flags & CLK_USE_HW_VOTER)
			clk = mt6989_clk_register_gate_hwv(gate,
					regmap,
					hw_voter_regmap,
					dev);
		else
			clk = mt6989_clk_register_gate(gate, regmap, dev);

		if (IS_ERR(clk)) {
			pr_err("Failed to register clk %s: %ld\n",
					gate->name, PTR_ERR(clk));
			return PTR_ERR(clk);
		}

		clk_data->clks[gate->id] = clk;
	}

	return 0;
}
EXPORT_SYMBOL(mt6989_clk_register_gates_with_dev);

int mt6989_clk_register_gates(struct device_node *node,
		const struct mtk_gate *clks,
		int num, struct clk_onecell_data *clk_data)
{
	return mt6989_clk_register_gates_with_dev(node,
		clks, num, clk_data, NULL);
}
EXPORT_SYMBOL_GPL(mt6989_clk_register_gates);

struct clk *mt6989_clk_register_composite(const struct mtk_composite *mc,
		void __iomem *base, spinlock_t *lock)
{
	struct clk *clk;
	struct clk_mux *mux = NULL;
	struct clk_gate *gate = NULL;
	struct clk_divider *div = NULL;
	struct clk_hw *mux_hw = NULL, *gate_hw = NULL, *div_hw = NULL;
	const struct clk_ops *mux_ops = NULL, *gate_ops = NULL, *div_ops = NULL;
	const char * const *parent_names;
	const char *parent;
	int num_parents;
	int ret;

	if (mc->mux_shift >= 0) {
		mux = kzalloc(sizeof(*mux), GFP_KERNEL);
		if (!mux)
			return ERR_PTR(-ENOMEM);

		mux->reg = base + mc->mux_reg;
		mux->mask = BIT(mc->mux_width) - 1;
		mux->shift = mc->mux_shift;
		mux->lock = lock;
		mux->flags = mc->mux_flags;
		mux_hw = &mux->hw;
		mux_ops = &clk_mux_ops;

		parent_names = mc->parent_names;
		num_parents = mc->num_parents;
	} else {
		parent = mc->parent;
		parent_names = &parent;
		num_parents = 1;
	}

	if (mc->gate_shift >= 0) {
		gate = kzalloc(sizeof(*gate), GFP_KERNEL);
		if (!gate) {
			ret = -ENOMEM;
			goto err_out;
		}

		gate->reg = base + mc->gate_reg;
		gate->bit_idx = mc->gate_shift;
		gate->flags = CLK_GATE_SET_TO_DISABLE;
		gate->lock = lock;

		gate_hw = &gate->hw;
		gate_ops = &clk_gate_ops;
	}

	if (mc->divider_shift >= 0) {
		div = kzalloc(sizeof(*div), GFP_KERNEL);
		if (!div) {
			ret = -ENOMEM;
			goto err_out;
		}

		div->reg = base + mc->divider_reg;
		div->shift = mc->divider_shift;
		div->width = mc->divider_width;
		div->lock = lock;

		div_hw = &div->hw;
		div_ops = &clk_divider_ops;
	}

	clk = clk_register_composite(NULL, mc->name, parent_names, num_parents,
		mux_hw, mux_ops,
		div_hw, div_ops,
		gate_hw, gate_ops,
		mc->flags);

	if (IS_ERR(clk)) {
		ret = PTR_ERR(clk);
		goto err_out;
	}

	return clk;
err_out:
	kfree(div);
	kfree(gate);
	kfree(mux);

	return ERR_PTR(ret);
}
EXPORT_SYMBOL(mt6989_clk_register_composite);

int mt6989_clk_register_composites(const struct mtk_composite *mcs,
		int num, void __iomem *base, spinlock_t *lock,
		struct clk_onecell_data *clk_data)
{
	struct clk *clk;
	int i;

	for (i = 0; i < num; i++) {
		const struct mtk_composite *mc = &mcs[i];

		if (clk_data && !IS_ERR_OR_NULL(clk_data->clks[mc->id]))
			continue;

		clk = mt6989_clk_register_composite(mc, base, lock);

		if (IS_ERR(clk)) {
			pr_err("Failed to register clk %s: %ld\n",
					mc->name, PTR_ERR(clk));
			return PTR_ERR(clk);
		}

		if (clk_data)
			clk_data->clks[mc->id] = clk;
	}

	return 0;
}
EXPORT_SYMBOL_GPL(mt6989_clk_register_composites);

void mt6989_clk_register_dividers(const struct mtk_clk_divider *mcds,
			int num, void __iomem *base, spinlock_t *lock,
				struct clk_onecell_data *clk_data)
{
	struct clk *clk;
	int i;

	for (i = 0; i <  num; i++) {
		const struct mtk_clk_divider *mcd = &mcds[i];

		if (clk_data && !IS_ERR_OR_NULL(clk_data->clks[mcd->id]))
			continue;

		clk = clk_register_divider(NULL, mcd->name, mcd->parent_name,
			mcd->flags, base +  mcd->div_reg, mcd->div_shift,
			mcd->div_width, mcd->clk_divider_flags, lock);

		if (IS_ERR(clk)) {
			pr_err("Failed to register clk %s: %ld\n",
				mcd->name, PTR_ERR(clk));
			continue;
		}

		if (clk_data)
			clk_data->clks[mcd->id] = clk;
	}
}
EXPORT_SYMBOL(mt6989_clk_register_dividers);

int mt6989_clk_simple_probe(struct platform_device *pdev)
{
	const struct mtk_clk_desc *mcd;
	struct clk_onecell_data *clk_data;
	struct device_node *node = pdev->dev.of_node;
	struct device_node *vcp_node;
	int support = 0;
	int r;

	vcp_node = of_find_node_by_name(NULL, "vcp");
	if (vcp_node == NULL)
		pr_info("failed to find vcp_node @ %s\n", __func__);
	else {
		r = of_property_read_u32(vcp_node, "warmboot-support", &support);

		if (r || support == 0) {
			pr_info("%s mmproc_sspm_vote_sync_bits_support is disabled: %d\n",
				__func__, r);
			mmproc_sspm_vote_sync_bits_support = false;
		} else
			mmproc_sspm_vote_sync_bits_support = true;
	}

	mcd = device_get_match_data(&pdev->dev);
	if (!mcd)
		return -EINVAL;

	clk_data = mt6989_alloc_clk_data(mcd->num_clks);
	if (!clk_data)
		return -ENOMEM;

	r = mt6989_clk_register_gates(node, mcd->clks, mcd->num_clks, clk_data);
	if (r)
		return r;

	return of_clk_add_provider(node, of_clk_src_onecell_get, clk_data);
}
EXPORT_SYMBOL(mt6989_clk_simple_probe);

MODULE_LICENSE("GPL");
