// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2023 MediaTek Inc.
 * Author: Owen Chen <owen.chen@mediatek.com>
 */

#include <linux/clk-provider.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#include "clk-mt6989-mtk.h"
#include "clk-mt6989-gate.h"

#include <dt-bindings/clock/mt6989-clk.h>

#define MT_CCF_BRINGUP		1

/* Regular Number Definition */
#define INV_OFS			-1
#define INV_BIT			-1

static const struct mtk_gate_regs mdp10_cg_regs = {
	.set_ofs = 0x104,
	.clr_ofs = 0x108,
	.sta_ofs = 0x100,
};

static const struct mtk_gate_regs mdp11_cg_regs = {
	.set_ofs = 0x114,
	.clr_ofs = 0x118,
	.sta_ofs = 0x110,
};

static const struct mtk_gate_regs mdp12_cg_regs = {
	.set_ofs = 0x124,
	.clr_ofs = 0x128,
	.sta_ofs = 0x120,
};

#define GATE_MDP10(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &mdp10_cg_regs,			\
		.shift = _shift,			\
		.ops = &mt6989_clk_gate_ops_setclr,	\
	}

#define GATE_MDP11(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &mdp11_cg_regs,			\
		.shift = _shift,			\
		.ops = &mt6989_clk_gate_ops_setclr,	\
	}

#define GATE_MDP12(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &mdp12_cg_regs,			\
		.shift = _shift,			\
		.ops = &mt6989_clk_gate_ops_setclr,	\
	}

#define GATE_MDP10_DUMMY(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &mdp10_cg_regs,			\
		.shift = _shift,			\
		.ops = &mt6989_clk_gate_ops_setclr_dummy,	\
	}

static const struct mtk_gate mdp1_clks[] = {
	/* MDP10 */
	GATE_MDP10(CLK_MDP1_MDP_MUTEX0, "mdp1_mdp_mutex0",
			"mdp_ck"/* parent */, 0),
	GATE_MDP10(CLK_MDP1_APB_BUS, "mdp1_apb_bus",
			"mdp_ck"/* parent */, 1),
	GATE_MDP10_DUMMY(CLK_MDP1_SMI0, "mdp1_smi0",
			"mdp_ck"/* parent */, 2),
	GATE_MDP10(CLK_MDP1_SMI0_PDCK, "mdp1_smi0_pdck",
			"mdp_ck"/* parent */, 2),
	GATE_MDP10(CLK_MDP1_MDP_RDMA0, "mdp1_mdp_rdma0",
			"mdp_ck"/* parent */, 3),
	GATE_MDP10(CLK_MDP1_MDP_RDMA2, "mdp1_mdp_rdma2",
			"mdp_ck"/* parent */, 4),
	GATE_MDP10(CLK_MDP1_MDP_HDR0, "mdp1_mdp_hdr0",
			"mdp_ck"/* parent */, 5),
	GATE_MDP10(CLK_MDP1_MDP_AAL0, "mdp1_mdp_aal0",
			"mdp_ck"/* parent */, 6),
	GATE_MDP10(CLK_MDP1_MDP_RSZ0, "mdp1_mdp_rsz0",
			"mdp_ck"/* parent */, 7),
	GATE_MDP10(CLK_MDP1_MDP_TDSHP0, "mdp1_mdp_tdshp0",
			"mdp_ck"/* parent */, 8),
	GATE_MDP10(CLK_MDP1_MDP_COLOR0, "mdp1_mdp_color0",
			"mdp_ck"/* parent */, 9),
	GATE_MDP10(CLK_MDP1_MDP_WROT0, "mdp1_mdp_wrot0",
			"mdp_ck"/* parent */, 10),
	GATE_MDP10(CLK_MDP1_MDP_FAKE_ENG0, "mdp1_mdp_fake_eng0",
			"mdp_ck"/* parent */, 11),
	GATE_MDP10(CLK_MDP1_MDP_DLI_ASYNC0, "mdp1_mdp_dli_async0",
			"mdp_ck"/* parent */, 12),
	GATE_MDP10(CLK_MDP1_MDP_DLI_ASYNC1, "mdp1_mdp_dli_async1",
			"mdp_ck"/* parent */, 13),
	GATE_MDP10(CLK_MDP1_APB_DB, "mdp1_apb_db",
			"mdp_ck"/* parent */, 14),
	GATE_MDP10(CLK_MDP1_MDP_RDMA1, "mdp1_mdp_rdma1",
			"mdp_ck"/* parent */, 15),
	GATE_MDP10(CLK_MDP1_MDP_RDMA3, "mdp1_mdp_rdma3",
			"mdp_ck"/* parent */, 16),
	GATE_MDP10(CLK_MDP1_MDP_HDR1, "mdp1_mdp_hdr1",
			"mdp_ck"/* parent */, 17),
	GATE_MDP10(CLK_MDP1_MDP_AAL1, "mdp1_mdp_aal1",
			"mdp_ck"/* parent */, 18),
	GATE_MDP10(CLK_MDP1_MDP_RSZ1, "mdp1_mdp_rsz1",
			"mdp_ck"/* parent */, 19),
	GATE_MDP10(CLK_MDP1_MDP_TDSHP1, "mdp1_mdp_tdshp1",
			"mdp_ck"/* parent */, 20),
	GATE_MDP10(CLK_MDP1_MDP_COLOR1, "mdp1_mdp_color1",
			"mdp_ck"/* parent */, 21),
	GATE_MDP10(CLK_MDP1_MDP_WROT1, "mdp1_mdp_wrot1",
			"mdp_ck"/* parent */, 22),
	GATE_MDP10(CLK_MDP1_MDP_RSZ2, "mdp1_mdp_rsz2",
			"mdp_ck"/* parent */, 24),
	GATE_MDP10(CLK_MDP1_MDP_WROT2, "mdp1_mdp_wrot2",
			"mdp_ck"/* parent */, 25),
	GATE_MDP10(CLK_MDP1_MDP_DLO_ASYNC0, "mdp1_mdp_dlo_async0",
			"mdp_ck"/* parent */, 26),
	GATE_MDP10(CLK_MDP1_MDP_RSZ3, "mdp1_mdp_rsz3",
			"mdp_ck"/* parent */, 28),
	GATE_MDP10(CLK_MDP1_MDP_WROT3, "mdp1_mdp_wrot3",
			"mdp_ck"/* parent */, 29),
	GATE_MDP10(CLK_MDP1_MDP_DLO_ASYNC1, "mdp1_mdp_dlo_async1",
			"mdp_ck"/* parent */, 30),
	GATE_MDP10(CLK_MDP1_MDP_DLI_ASYNC2, "mdp1_mdp_dli_async2",
			"mdp_ck"/* parent */, 31),
	/* MDP11 */
	GATE_MDP11(CLK_MDP1_MDP_DLI_ASYNC3, "mdp1_mdp_dli_async3",
			"mdp_ck"/* parent */, 0),
	GATE_MDP11(CLK_MDP1_MDP_DLO_ASYNC2, "mdp1_mdp_dlo_async2",
			"mdp_ck"/* parent */, 1),
	GATE_MDP11(CLK_MDP1_MDP_DLO_ASYNC3, "mdp1_mdp_dlo_async3",
			"mdp_ck"/* parent */, 2),
	GATE_MDP11(CLK_MDP1_MDP_BIRSZ0, "mdp1_mdp_birsz0",
			"mdp_ck"/* parent */, 3),
	GATE_MDP11(CLK_MDP1_MDP_BIRSZ1, "mdp1_mdp_birsz1",
			"mdp_ck"/* parent */, 4),
	GATE_MDP11(CLK_MDP1_IMG_DL_ASYNC0, "mdp1_img_dl_async0",
			"mdp_ck"/* parent */, 5),
	GATE_MDP11(CLK_MDP1_IMG_DL_ASYNC1, "mdp1_img_dl_async1",
			"mdp_ck"/* parent */, 6),
	GATE_MDP11(CLK_MDP1_HRE_TOP_MDPSYS, "mdp1_hre_mdpsys",
			"mdp_ck"/* parent */, 7),
	GATE_MDP11(CLK_MDP1_MDP_RROT0, "mdp1_mdp_rrot0",
			"mdp_ck"/* parent */, 8),
	GATE_MDP11(CLK_MDP1_MDP_RROT0_2ND, "mdp1_mdp_rrot0_2nd",
			"mdp_ck"/* parent */, 9),
	GATE_MDP11(CLK_MDP1_MDP_MERGE0, "mdp1_mdp_merge0",
			"mdp_ck"/* parent */, 10),
	GATE_MDP11(CLK_MDP1_MDP_C3D0, "mdp1_mdp_c3d0",
			"mdp_ck"/* parent */, 11),
	GATE_MDP11(CLK_MDP1_MDP_FG0, "mdp1_mdp_fg0",
			"mdp_ck"/* parent */, 12),
	/* MDP12 */
	GATE_MDP12(CLK_MDP1_IMG_DL_RELAY0, "mdp1_img_dl_relay0",
			"mdp_ck"/* parent */, 0),
	GATE_MDP12(CLK_MDP1_F26M_SLOW, "mdp1_f26m_slow_ck",
			"mdp_ck"/* parent */, 5),
	GATE_MDP12(CLK_MDP1_F32K_SLOW, "mdp1_f32k_slow_ck",
			"mdp_ck"/* parent */, 6),
	GATE_MDP12(CLK_MDP1_IMG_DL_RELAY1, "mdp1_img_dl_relay1",
			"mdp_ck"/* parent */, 8),
};

static const struct mtk_clk_desc mdp1_mcd = {
	.clks = mdp1_clks,
	.num_clks = CLK_MDP1_NR_CLK,
};

static const struct mtk_gate_regs mdp0_cg_regs = {
	.set_ofs = 0x104,
	.clr_ofs = 0x108,
	.sta_ofs = 0x100,
};

static const struct mtk_gate_regs mdp0_hwv_regs = {
	.set_ofs = 0x0048,
	.clr_ofs = 0x004C,
	.sta_ofs = 0x1C24,
};

static const struct mtk_gate_regs mdp1_cg_regs = {
	.set_ofs = 0x114,
	.clr_ofs = 0x118,
	.sta_ofs = 0x110,
};

static const struct mtk_gate_regs mdp2_cg_regs = {
	.set_ofs = 0x124,
	.clr_ofs = 0x128,
	.sta_ofs = 0x120,
};

#define GATE_MDP0(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &mdp0_cg_regs,			\
		.shift = _shift,			\
		.ops = &mt6989_clk_gate_ops_setclr,	\
	}

#define GATE_HWV_MDP0(_id, _name, _parent, _shift) {	\
		.id = _id,						\
		.name = _name,						\
		.parent_name = _parent,					\
		.hwv_comp = "mm-hw-ccf-regmap",				\
		.regs = &mdp0_cg_regs,			\
		.hwv_regs = &mdp0_hwv_regs,		\
		.shift = _shift,					\
		.ops = &mt6989_clk_gate_ops_hwv,				\
		.dma_ops = &mt6989_clk_gate_ops_setclr,			\
		.flags = CLK_USE_HW_VOTER | CLK_EN_MM_INFRA_PWR,	\
	}

#define GATE_MDP1(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &mdp1_cg_regs,			\
		.shift = _shift,			\
		.ops = &mt6989_clk_gate_ops_setclr,	\
	}

#define GATE_MDP2(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &mdp2_cg_regs,			\
		.shift = _shift,			\
		.ops = &mt6989_clk_gate_ops_setclr,	\
	}

static const struct mtk_gate mdp_clks[] = {
	/* MDP0 */
	GATE_MDP0(CLK_MDP_MUTEX0, "mdp_mutex0",
			"mdp_ck"/* parent */, 0),
	GATE_MDP0(CLK_MDP_APB_BUS, "mdp_apb_bus",
			"mdp_ck"/* parent */, 1),
	GATE_HWV_MDP0(CLK_MDP_SMI0, "mdp_smi0",
			"mdp_ck"/* parent */, 2),
	GATE_MDP0(CLK_MDP_RDMA0, "mdp_rdma0",
			"mdp_ck"/* parent */, 3),
	GATE_MDP0(CLK_MDP_RDMA2, "mdp_rdma2",
			"mdp_ck"/* parent */, 4),
	GATE_MDP0(CLK_MDP_HDR0, "mdp_hdr0",
			"mdp_ck"/* parent */, 5),
	GATE_MDP0(CLK_MDP_AAL0, "mdp_aal0",
			"mdp_ck"/* parent */, 6),
	GATE_MDP0(CLK_MDP_RSZ0, "mdp_rsz0",
			"mdp_ck"/* parent */, 7),
	GATE_MDP0(CLK_MDP_TDSHP0, "mdp_tdshp0",
			"mdp_ck"/* parent */, 8),
	GATE_MDP0(CLK_MDP_COLOR0, "mdp_color0",
			"mdp_ck"/* parent */, 9),
	GATE_MDP0(CLK_MDP_WROT0, "mdp_wrot0",
			"mdp_ck"/* parent */, 10),
	GATE_MDP0(CLK_MDP_FAKE_ENG0, "mdp_fake_eng0",
			"mdp_ck"/* parent */, 11),
	GATE_MDP0(CLK_MDP_DLI_ASYNC0, "mdp_dli_async0",
			"mdp_ck"/* parent */, 12),
	GATE_MDP0(CLK_MDP_DLI_ASYNC1, "mdp_dli_async1",
			"mdp_ck"/* parent */, 13),
	GATE_MDP0(CLK_MDP_APB_DB, "mdp_apb_db",
			"mdp_ck"/* parent */, 14),
	GATE_MDP0(CLK_MDP_RDMA1, "mdp_rdma1",
			"mdp_ck"/* parent */, 15),
	GATE_MDP0(CLK_MDP_RDMA3, "mdp_rdma3",
			"mdp_ck"/* parent */, 16),
	GATE_MDP0(CLK_MDP_HDR1, "mdp_hdr1",
			"mdp_ck"/* parent */, 17),
	GATE_MDP0(CLK_MDP_AAL1, "mdp_aal1",
			"mdp_ck"/* parent */, 18),
	GATE_MDP0(CLK_MDP_RSZ1, "mdp_rsz1",
			"mdp_ck"/* parent */, 19),
	GATE_MDP0(CLK_MDP_TDSHP1, "mdp_tdshp1",
			"mdp_ck"/* parent */, 20),
	GATE_MDP0(CLK_MDP_COLOR1, "mdp_color1",
			"mdp_ck"/* parent */, 21),
	GATE_MDP0(CLK_MDP_WROT1, "mdp_wrot1",
			"mdp_ck"/* parent */, 22),
	GATE_MDP0(CLK_MDP_RSZ2, "mdp_rsz2",
			"mdp_ck"/* parent */, 24),
	GATE_MDP0(CLK_MDP_WROT2, "mdp_wrot2",
			"mdp_ck"/* parent */, 25),
	GATE_MDP0(CLK_MDP_DLO_ASYNC0, "mdp_dlo_async0",
			"mdp_ck"/* parent */, 26),
	GATE_MDP0(CLK_MDP_RSZ3, "mdp_rsz3",
			"mdp_ck"/* parent */, 28),
	GATE_MDP0(CLK_MDP_WROT3, "mdp_wrot3",
			"mdp_ck"/* parent */, 29),
	GATE_MDP0(CLK_MDP_DLO_ASYNC1, "mdp_dlo_async1",
			"mdp_ck"/* parent */, 30),
	GATE_MDP0(CLK_MDP_DLI_ASYNC2, "mdp_dli_async2",
			"mdp_ck"/* parent */, 31),
	/* MDP1 */
	GATE_MDP1(CLK_MDP_DLI_ASYNC3, "mdp_dli_async3",
			"mdp_ck"/* parent */, 0),
	GATE_MDP1(CLK_MDP_DLO_ASYNC2, "mdp_dlo_async2",
			"mdp_ck"/* parent */, 1),
	GATE_MDP1(CLK_MDP_DLO_ASYNC3, "mdp_dlo_async3",
			"mdp_ck"/* parent */, 2),
	GATE_MDP1(CLK_MDP_BIRSZ0, "mdp_birsz0",
			"mdp_ck"/* parent */, 3),
	GATE_MDP1(CLK_MDP_BIRSZ1, "mdp_birsz1",
			"mdp_ck"/* parent */, 4),
	GATE_MDP1(CLK_MDP_IMG_DL_ASYNC0, "mdp_img_dl_async0",
			"mdp_ck"/* parent */, 5),
	GATE_MDP1(CLK_MDP_IMG_DL_ASYNC1, "mdp_img_dl_async1",
			"mdp_ck"/* parent */, 6),
	GATE_MDP1(CLK_MDP_HRE_TOP_MDPSYS, "mdp_hre_mdpsys",
			"mdp_ck"/* parent */, 7),
	GATE_MDP1(CLK_MDP_RROT0, "mdp_rrot0",
			"mdp_ck"/* parent */, 8),
	GATE_MDP1(CLK_MDP_RROT0_2ND, "mdp_rrot0_2nd",
			"mdp_ck"/* parent */, 9),
	GATE_MDP1(CLK_MDP_MERGE0, "mdp_merge0",
			"mdp_ck"/* parent */, 10),
	GATE_MDP1(CLK_MDP_C3D0, "mdp_c3d0",
			"mdp_ck"/* parent */, 11),
	GATE_MDP1(CLK_MDP_FG0, "mdp_fg0",
			"mdp_ck"/* parent */, 12),
	/* MDP2 */
	GATE_MDP2(CLK_MDP_IMG_DL_RELAY0, "mdp_img_dl_relay0",
			"mdp_ck"/* parent */, 0),
	GATE_MDP2(CLK_MDP_F26M_SLOW, "mdp_f26m_slow_ck",
			"mdp_ck"/* parent */, 5),
	GATE_MDP2(CLK_MDP_F32K_SLOW, "mdp_f32k_slow_ck",
			"mdp_ck"/* parent */, 6),
	GATE_MDP2(CLK_MDP_IMG_DL_RELAY1, "mdp_img_dl_relay1",
			"mdp_ck"/* parent */, 8),
};

static const struct mtk_clk_desc mdp_mcd = {
	.clks = mdp_clks,
	.num_clks = CLK_MDP_NR_CLK,
};

static const struct of_device_id of_match_clk_mt6989_mdpsys[] = {
	{
		.compatible = "mediatek,mt6989-mdpsys1",
		.data = &mdp1_mcd,
	}, {
		.compatible = "mediatek,mt6989-mdpsys",
		.data = &mdp_mcd,
	}, {
		/* sentinel */
	}
};

/* The software SCPSYS variant, unlike HWV, drives mdp1-0 itself. */
static bool mdp1_smi_owned_by_vcp(struct device_node *node)
{
	struct device_node *scpsys __free(device_node) =
		of_find_compatible_node(NULL, NULL, "mediatek,mt6989-scpsys-hwv");
	struct of_phandle_args spec;
	bool match;
	int index;

	if (!scpsys || !of_device_is_available(scpsys))
		return false;

	index = of_property_match_string(scpsys, "clock-names", "mdp1-0");
	if (index < 0 || of_parse_phandle_with_args(scpsys, "clocks",
						   "#clock-cells", index, &spec))
		return false;

	match = spec.np == node && spec.args_count == 1 &&
		spec.args[0] == CLK_MDP1_SMI0_PDCK;
	of_node_put(spec.np);
	return match;
}

static int mdp1_register_hwv_clks(struct device *dev)
{
	struct clk_onecell_data *data;
	struct clk *pdck;
	int i, ret;

	data = mt6989_alloc_clk_data(CLK_MDP1_NR_CLK);
	if (!data)
		return -ENOMEM;

	/*
	 * Both IDs address CG0 bit 2. VCP owns its shutdown via pdsck_mml1.
	 * Keep the PDCK name and DT ID, but route its users through the SMI
	 * clock so CCF cannot gate a live firmware clock via a second core.
	 * mt6989_clk_register_gates() skips slots already populated here.
	 */
	pdck = clk_register_fixed_factor(NULL, "mdp1_smi0_pdck", "mdp1_smi0",
					 CLK_SET_RATE_PARENT, 1, 1);
	if (IS_ERR(pdck)) {
		ret = PTR_ERR(pdck);
		goto free_data;
	}
	data->clks[CLK_MDP1_SMI0_PDCK] = pdck;

	ret = mt6989_clk_register_gates(dev->of_node, mdp1_clks,
					ARRAY_SIZE(mdp1_clks), data);
	if (!ret)
		ret = of_clk_add_provider(dev->of_node, of_clk_src_onecell_get, data);
	if (!ret) {
		dev_info(dev, "MML1 HWV: SMI0 PDCK follows mdp1_smi0\n");
		return 0;
	}

	clk_unregister_fixed_factor(pdck);
	for (i = data->clk_num - 1; i >= 0; i--) {
		struct mtk_clk_gate *cg;

		if (i == CLK_MDP1_SMI0_PDCK || IS_ERR_OR_NULL(data->clks[i]))
			continue;
		cg = to_mtk_clk_gate(__clk_get_hw(data->clks[i]));
		clk_unregister(data->clks[i]);
		kfree(cg);
	}
free_data:
	mt6989_free_clk_data(data);
	return ret;
}

static int clk_mt6989_mdpsys_grp_probe(struct platform_device *pdev)
{
	int r;

#if MT_CCF_BRINGUP
	pr_notice("%s: %s init begin\n", __func__, pdev->name);
#endif

	if (device_get_match_data(&pdev->dev) == &mdp1_mcd &&
	    mdp1_smi_owned_by_vcp(pdev->dev.of_node))
		r = mdp1_register_hwv_clks(&pdev->dev);
	else
		r = mt6989_clk_simple_probe(pdev);
	if (r)
		dev_err(&pdev->dev,
			"could not register clock provider: %s: %d\n",
			pdev->name, r);

#if MT_CCF_BRINGUP
	pr_notice("%s: %s init end\n", __func__, pdev->name);
#endif

	return r;
}

static struct platform_driver clk_mt6989_mdpsys_drv = {
	.probe = clk_mt6989_mdpsys_grp_probe,
	.driver = {
		.name = "clk-mt6989-mdpsys",
		.of_match_table = of_match_clk_mt6989_mdpsys,
	},
};

module_platform_driver(clk_mt6989_mdpsys_drv);
MODULE_LICENSE("GPL");
