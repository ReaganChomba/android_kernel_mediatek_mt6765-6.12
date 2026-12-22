// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 display: read-only probe of the state LK leaves behind.
 *
 * Before an X652 display driver takes over from LK, this logs the registers it would
 * build on, so that their meaning is checked on the phone and not assumed. It writes
 * nothing. The blocks are read while the first screen (simple-framebuffer) holds
 * their clocks, so the reads cannot hit a gated block.
 *
 * Offsets are the 4.9 MT6765 ones (drivers/misc/mediatek/video/mt6765/dispsys):
 * ddp_reg_ovl.h, ddp_reg_dma.h, ddp_reg_mutex.h, ddp_reg_dsi.h, ddp_reg_pq.h, and
 * m4u/mt6765/m4u_reg.h for SMI_LARB_NON_SEC_CONx (bit 0: the port uses the IOMMU).
 */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

struct probe_reg {
	const char *block;
	unsigned int offset;
	const char *name;
};

static const struct probe_reg probe_regs[] = {
	{ "larb0", 0x380, "OVL0 port NON_SEC_CON" },
	{ "larb0", 0x384, "OVL0_2L port NON_SEC_CON" },
	{ "larb0", 0x388, "RDMA0 port NON_SEC_CON" },
	{ "larb0", 0x38c, "WDMA0 port NON_SEC_CON" },
	{ "ovl0", 0x00c, "EN" },
	{ "ovl0", 0x020, "ROI_SIZE" },
	{ "ovl0", 0x02c, "SRC_CON" },
	{ "ovl0", 0x030, "L0_CON" },
	{ "ovl0", 0xf40, "L0_ADDR" },
	{ "ovl0", 0x050, "L1_CON" },
	{ "ovl0", 0xf60, "L1_ADDR" },
	{ "ovl0", 0x070, "L2_CON" },
	{ "ovl0", 0xf80, "L2_ADDR" },
	{ "ovl0", 0x090, "L3_CON" },
	{ "ovl0", 0x098, "L3_SRC_SIZE" },
	{ "ovl0", 0x09c, "L3_OFFSET" },
	{ "ovl0", 0x0a4, "L3_PITCH" },
	{ "ovl0", 0xfa0, "L3_ADDR" },
	{ "ovl0_2l", 0x00c, "EN" },
	{ "ovl0_2l", 0x02c, "SRC_CON" },
	{ "rdma0", 0x000, "INT_ENABLE" },
	{ "rdma0", 0x004, "INT_STATUS" },
	{ "rdma0", 0x010, "GLOBAL_CON" },
	{ "rdma0", 0x014, "SIZE_CON_0" },
	{ "rdma0", 0x018, "SIZE_CON_1" },
	{ "rdma0", 0x024, "MEM_CON" },
	{ "mutex", 0x000, "INTEN" },
	{ "mutex", 0x004, "INTSTA" },
	{ "mutex", 0x020, "MUTEX0_EN" },
	{ "mutex", 0x02c, "MUTEX0_SOF" },
	{ "mutex", 0x030, "MUTEX0_MOD0" },
	{ "dsi0", 0x010, "COM_CTRL" },
	{ "dsi0", 0x014, "MODE_CTRL" },
	{ "dsi0", 0x018, "TXRX_CTRL" },
	{ "dsi0", 0x01c, "PSCTRL" },
	{ "dsi0", 0x020, "VSA_NL" },
	{ "dsi0", 0x024, "VBP_NL" },
	{ "dsi0", 0x028, "VFP_NL" },
	{ "dsi0", 0x02c, "VACT_NL" },
	{ "dsi0", 0x050, "HSA_WC" },
	{ "dsi0", 0x054, "HBP_WC" },
	{ "dsi0", 0x058, "HFP_WC" },
	{ "pwm", 0x000, "EN" },
	{ "pwm", 0x018, "CON_0" },
	{ "pwm", 0x01c, "CON_1" },
};

static int display_probe_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	const char *last = NULL;
	void __iomem *base = NULL;
	struct resource *res;
	int i;

	for (i = 0; i < ARRAY_SIZE(probe_regs); i++) {
		const struct probe_reg *r = &probe_regs[i];

		if (!last || strcmp(last, r->block)) {
			res = platform_get_resource_byname(pdev, IORESOURCE_MEM, r->block);
			if (!res || r->offset + 4 > resource_size(res))
				return dev_err_probe(dev, -EINVAL, "no %s registers\n", r->block);
			/* Not requested: the blocks belong to drivers that come later. */
			base = devm_ioremap(dev, res->start, resource_size(res));
			if (!base)
				return -ENOMEM;
			last = r->block;
		}
		dev_info(dev, "%s+0x%03x %s = 0x%08x\n", r->block, r->offset, r->name,
			 readl(base + r->offset));
	}
	dev_info(dev, "%d registers read, nothing written\n", i);
	return 0;
}

static const struct of_device_id display_probe_of_match[] = {
	{ .compatible = "x652,display-probe" },
	{ }
};
MODULE_DEVICE_TABLE(of, display_probe_of_match);

static struct platform_driver display_probe_driver = {
	.probe = display_probe_probe,
	.driver = {
		.name = "x652-display-probe",
		.of_match_table = display_probe_of_match,
	},
};
module_platform_driver(display_probe_driver);

MODULE_DESCRIPTION("X652 read-only probe of the display state left by LK");
MODULE_LICENSE("GPL");
