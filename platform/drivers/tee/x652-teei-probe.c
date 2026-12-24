// SPDX-License-Identifier: GPL-2.0
/*
 * X652 stage-1 Microtrust TEE (teei 280 / Soter 280) probe.
 * It makes NO secure monitor call and creates no device node.
 *
 * The 4.9 driver itself makes no SMC until teei_daemon issues
 * TEEI_CONFIG_IOCTL_INIT_TEEI; its first SMC (N_INIT_T_BOOT_STAGE1) starts the
 * secure OS, and the 280 driver has no version or feature query
 * (teei_client_main.c:817-912, 2016-2164). So this module only checks, read-only,
 * the normal-world contract that driver depends on:
 *  - node microtrust,utos and its two interrupts; index 0 = ut_irq,
 *    1 = soter_irq (4.9 teei_probe, teei_client_main.c:1947-1984)
 *  - reservation microtrust,shared_mem, at least 2 pages
 *    (4.9 soter/core.c:169-182, 278-284), no-map, inside its alloc-ranges
 *  - the loader's mediatek,teei-reserved region (secure OS RAM; never mapped)
 *  - SMCCC conduit and version cached by the kernel at PSCI init
 * It counts the two interrupts (the secure OS is not running, so 0 is expected)
 * without acknowledging them: the 4.9 handler's N_GET_NON_IRQ_NUM SMC
 * (irq_register.c:268) is deliberately absent.
 */
#include <linux/arm-smccc.h>
#include <linux/atomic.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>

#define SOTER_SHM_MIN		(2 * SZ_4K)	/* soter/core.c:38,179 (2 x 1 page) */
/* alloc-ranges = <0 0x40000000 0 0x50000000> is (base, size): mt6765-x652-soc.dtsi:180 */
#define SOTER_SHM_LO		0x40000000ULL
#define SOTER_SHM_HI		(SOTER_SHM_LO + 0x50000000ULL)
#define TEEI_RES_BASE		0x70000000ULL	/* loader-dt-contract.json:102 */
#define TEEI_RES_SIZE		0x01a40000ULL	/* loader-reservations.json:110-120 */

static const char *const irq_names[] = { "ut_irq", "soter_irq" };

struct teeip {
	atomic_t count[2];
	int irq[2];
};

static irqreturn_t teeip_irq(int irq, void *data)
{
	atomic_inc(data);
	return IRQ_HANDLED;
}

static int teeip_rmem(struct device *dev, const char *compat, struct reserved_mem **out)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, compat);
	struct reserved_mem *rmem;
	bool nomap;

	if (!np) {
		dev_err(dev, "%s: no node\n", compat);
		return -ENODEV;
	}
	nomap = of_property_read_bool(np, "no-map");
	rmem = of_reserved_mem_lookup(np);
	of_node_put(np);
	if (!rmem) {
		dev_err(dev, "%s: not reserved by the kernel\n", compat);
		return -ENOENT;
	}
	dev_info(dev, "%s: %s base %pa size %pa%s\n", compat, rmem->name,
		 &rmem->base, &rmem->size, nomap ? " no-map" : " MAPPED");
	*out = rmem;
	return nomap ? 0 : -EINVAL;
}

static int teeip_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct reserved_mem *shm = NULL, *tos = NULL;
	struct teeip *t;
	int i, ret, bad = 0;

	t = devm_kzalloc(dev, sizeof(*t), GFP_KERNEL);
	if (!t)
		return -ENOMEM;

	dev_info(dev, "SMCCC conduit %s, version 0x%x (cached; no SMC issued here)\n",
		 arm_smccc_1_1_get_conduit() == SMCCC_CONDUIT_SMC ? "SMC" : "NOT SMC",
		 arm_smccc_get_version());

	for (i = 0; i < 2; i++) {
		t->irq[i] = platform_get_irq(pdev, i);
		if (t->irq[i] <= 0) {
			dev_err(dev, "%s: %d\n", irq_names[i], t->irq[i]);
			bad++;
			continue;
		}
		ret = devm_request_irq(dev, t->irq[i], teeip_irq, 0, irq_names[i],
				       &t->count[i]);
		dev_info(dev, "%s = virq %d (hwirq %lu), request %d\n", irq_names[i], t->irq[i],
			 irqd_to_hwirq(irq_get_irq_data(t->irq[i])), ret);
		if (ret)
			bad++;
	}

	if (teeip_rmem(dev, "microtrust,shared_mem", &shm))
		bad++;
	else if (shm->size < SOTER_SHM_MIN || shm->base < SOTER_SHM_LO ||
		 shm->base + shm->size > SOTER_SHM_HI) {
		dev_err(dev, "soter shared memory outside its 4.9 constraints\n");
		bad++;
	}
	if (teeip_rmem(dev, "mediatek,teei-reserved", &tos))
		bad++;
	else if (tos->base != TEEI_RES_BASE || tos->size != TEEI_RES_SIZE) {
		dev_err(dev, "teei-reserved differs from the loader contract\n");
		bad++;
	}

	platform_set_drvdata(pdev, t);
	dev_info(dev, "%s: %d problem(s); secure OS not started, no SMC made\n",
		 bad ? "FAIL" : "PASS", bad);
	return 0;	/* stay bound so the counts can be read at remove */
}

static void teeip_remove(struct platform_device *pdev)
{
	struct teeip *t = platform_get_drvdata(pdev);

	dev_info(&pdev->dev, "interrupts seen: ut_irq %d, soter_irq %d\n",
		 atomic_read(&t->count[0]), atomic_read(&t->count[1]));
}

static const struct of_device_id teeip_of_match[] = {
	{ .compatible = "microtrust,utos" },	/* teei_client_main.c:1992-1995 */
	{ }
};
MODULE_DEVICE_TABLE(of, teeip_of_match);

static struct platform_driver teeip_driver = {
	.probe = teeip_probe,
	.remove = teeip_remove,
	.driver = {
		.name = "x652-teei-probe",
		.of_match_table = teeip_of_match,
	},
};
module_platform_driver(teeip_driver);

MODULE_DESCRIPTION("X652 stage-1 Microtrust TEE contract check (no SMC)");
MODULE_LICENSE("GPL");
