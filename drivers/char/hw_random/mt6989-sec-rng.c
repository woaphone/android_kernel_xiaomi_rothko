// SPDX-License-Identifier: GPL-2.0-only
/* MT6989 firmware RNG. This SiP service is not the Arm DEN0098 TRNG. */
#include <linux/arm-smccc.h>
#include <linux/hw_random.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#define MT6989_TRNG_FID		0x26a
#define MT6989_TRNG_MAGIC	0x74726e67 /* "trng" */
#define MT6989_TRNG_CALL	ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL, ARM_SMCCC_SMC_32, \
					   ARM_SMCCC_OWNER_SIP, MT6989_TRNG_FID)

static int mt6989_sec_rng_read(struct hwrng *rng, void *buf, size_t max, bool wait)
{
	struct arm_smccc_res res;
	u32 words[4];
	size_t done = 0;

	while (max - done >= sizeof(words)) {
		arm_smccc_smc(MT6989_TRNG_CALL, MT6989_TRNG_MAGIC, 0, 0, 0, 0, 0, 0, &res);
		/* The four low words are payload, not a status and three words. */
		words[0] = res.a0;
		words[1] = res.a1;
		words[2] = res.a2;
		words[3] = res.a3;
		/* An unsupported call may leave the input magic in w1. */
		if ((!words[2] && !words[3] && (!words[1] || words[1] == MT6989_TRNG_MAGIC)) ||
		    (words[0] == words[1] && words[1] == words[2] && words[2] == words[3]))
			break;
		if (done && !memcmp(buf + done - sizeof(words), words, sizeof(words))) {
			/* Do not credit a batch containing a repeated firmware block. */
			memzero_explicit(buf, done);
			done = 0;
			break;
		}
		memcpy(buf + done, words, sizeof(words));
		done += sizeof(words);
	}
	memzero_explicit(words, sizeof(words));
	memzero_explicit(&res, sizeof(res));
	if (!done && max >= sizeof(words))
		return -EIO;
	return done;
}

static int mt6989_sec_rng_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	const char *method;
	struct hwrng *rng;
	u16 fid, quality;

	/* Only this board's SMC32 ABI is known. Never use an arbitrary DT FID. */
	if (!of_machine_is_compatible("mediatek,MT6989") ||
	    of_property_read_string(np, "methods", &method) || strcmp(method, "smc") ||
	    of_property_read_u16(np, "method-fid", &fid) || fid != MT6989_TRNG_FID ||
	    of_property_read_u16(np, "quality", &quality) || !quality || quality > 900)
		return -ENODEV;

	rng = devm_kzalloc(dev, sizeof(*rng), GFP_KERNEL);
	if (!rng)
		return -ENOMEM;
	rng->name = dev_name(dev);
	rng->read = mt6989_sec_rng_read;
	rng->quality = quality;
	return devm_hwrng_register(dev, rng);
}

static const struct of_device_id mt6989_sec_rng_match[] = {
	{ .compatible = "arm,sec-rng" },
	{ }
};

static struct platform_driver mt6989_sec_rng_driver = {
	.probe = mt6989_sec_rng_probe,
	.driver = {
		.name = "mt6989-sec-rng",
		.of_match_table = mt6989_sec_rng_match,
	},
};
builtin_platform_driver(mt6989_sec_rng_driver);

MODULE_DESCRIPTION("MediaTek MT6989 firmware hardware random number generator");
MODULE_LICENSE("GPL");
