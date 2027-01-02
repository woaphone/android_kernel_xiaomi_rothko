#include <linux/init.h>
#include <linux/mm.h>
#include <linux/of.h>
#include <soc/mediatek/emi.h>

static u32 rank_count __ro_after_init;
static u64 rank_sizes[2] __ro_after_init;

unsigned int mtk_emicen_get_rk_cnt(void)
{
	return smp_load_acquire(&rank_count);
}

unsigned long long mtk_emicen_get_rk_size(unsigned int rk_id)
{
	return rk_id < smp_load_acquire(&rank_count) ? rank_sizes[rk_id] : 0;
}

static int __init mt6989_emicen_init(void)
{
	struct device_node *node;
	u32 count, rank;
	int ret;

	for_each_compatible_node(node, NULL, "mediatek,mt6877-emicen") {
		if (of_device_is_available(node))
			break;
	}
	if (!node)
		return -ENODEV;

	ret = of_property_read_u32(node, "rk_cnt", &count);
	if (ret)
		goto out;
	if (!count || count > ARRAY_SIZE(rank_sizes) ||
	    of_property_count_u64_elems(node, "rk_size") != count) {
		ret = -EINVAL;
		goto out;
	}
	ret = of_property_read_u64_array(node, "rk_size", rank_sizes, count);
	if (ret)
		goto out;
	for (rank = 0; rank < count; rank++) {
		if (!rank_sizes[rank] ||
		    rank_sizes[rank] & (PAGE_SIZE - 1)) {
			ret = -EINVAL;
			goto out;
		}
	}
	smp_store_release(&rank_count, count);
out:
	of_node_put(node);
	return ret;
}
subsys_initcall(mt6989_emicen_init);
