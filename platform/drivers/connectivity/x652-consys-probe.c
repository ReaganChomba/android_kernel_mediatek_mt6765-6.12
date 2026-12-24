// SPDX-License-Identifier: GPL-2.0
/*
 * X652 (MT6765) CONNSYS stage-1 probe.
 *
 * Stage 1a (default, the only thing done at probe): no power change and no
 * access to any CONNSYS (0x18xxxxxx) register. Reads only always-on AP-side
 * registers (SPM, INFRACFG_AO bus protection, TOPRGU) and looks up the
 * resources the stock WMT driver uses, then logs them and offers them in
 * sysfs "snapshot".
 *
 * Stage 1b (manual, root shell only): writing 1 to sysfs "chipid_test" runs the
 * stock X652 power-on order up to the CONNSYS IP version read, with the
 * CONNSYS CPU held in reset the whole time, then the stock power-off order.
 * It refuses unless the node has a PM domain (stage-1b DT), the four supplies,
 * the PMIC regmap and the conn_if_on/conn_if_off pinctrl states.
 *
 * Every register, value and order below comes from the stock X652 wmt_drv.ko
 * (sha256 2387c0a0...; offsets are .text-relative) or the X652 4.9 tree; see
 * research/connectivity.md. Nothing here loads firmware, deasserts the CPU
 * reset, programs the EMI remap/MPU, or touches BTIF.
 */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/of_reserved_mem.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>

/* Stock DT reg indices; stock of_iomap order at wmt_drv.ko .text+0x43ec. */
enum { R_MCU, R_RGU, R_INFRA_AO, R_SPM, R_HIF_ON, R_TOP_MISC_OFF, R_NUM };

/* SPM (index 3): clk-mt6765-pg.c:154,155,165; mtk-scpsys-mt6765.c:85-86 */
#define SPM_PWR_STATUS		0x180
#define SPM_PWR_STATUS_2ND	0x184
#define SPM_CONN_PWR_CON	0x32c
#define CONN_PWR_STA		BIT(1)
/* INFRACFG_AO (index 2): clk-mt6765-pg.c:181-195, CONN masks :229-236 */
#define IFR_PROTECTEN		0x220
#define IFR_PROTECTEN_STA1	0x228
#define IFR_PROTECTEN_1		0x250
#define IFR_PROTECTEN_STA1_1	0x258
#define CONN_PROT_0		(BIT(13) | BIT(14) | BIT(16))
#define CONN_PROT_1		BIT(18)
/* TOPRGU (index 1): stock reset callback .text+0x3418, mt6765.h:61,127-128 */
#define RGU_SWSYSRST		0x18
#define CONN_CPU_SW_RST		BIT(12)
#define RGU_KEY			(0x88u << 24)
/* CONNSYS: stock .text+0x36b0 (IP ver), +0x3934..0x39bc, +0x4924 (readable) */
#define TOP_MISC_IP_VER		0x10
#define TOP_MISC_CONF_ID	0x1c
#define MCU_HW_ID		0x00
#define MCU_FW_ID		0x04
#define HIF_ON_DBG		0x00
#define HIF_ON_CLK_SEL		0x30000
#define HIF_ON_CLK_MASK		0x70000
#define IP_VER_MT6765		0x10020300
/* MT6357 (upmu_hw.h:1145,1243,1271,1274; bit 1 = HW0_OP_EN / HW0_OP_CFG) */
#define PMIC_VCN18_OP_EN	0x1a5a
#define PMIC_VCN33_OP_EN	0x1b1e
#define PMIC_VCN28_OP_EN	0x1b8a
#define PMIC_VCN28_OP_CFG	0x1b90

struct consys {
	struct device *dev;
	void __iomem *ao[R_NUM];	/* only RGU, INFRA_AO, SPM at probe */
	struct regulator *vcn18, *vcn28, *vcn33_bt, *vcn33_wifi;
	struct regmap *pmic;
	struct pinctrl *pins;
	struct pinctrl_state *if_on, *if_off;
	phys_addr_t emi_base;
	size_t emi_size;
	struct mutex lock;
	u32 ip_ver;
};

static u32 rd(struct consys *c, int i, u32 off) { return readl(c->ao[i] + off); }

static int snapshot(struct consys *c, char *buf, size_t n)
{
	return scnprintf(buf, n,
		"pwr_status=%#x pwr_status_2nd=%#x conn_pwr_con=%#x conn=%s\n"
		"protecten=%#x sta1=%#x protecten_1=%#x sta1_1=%#x conn_prot=%s\n"
		"rgu_swsysrst=%#x conn_cpu_reset=%s\n"
		"emi base=%pa size=%#zx\n"
		"supplies vcn18=%d vcn28=%d vcn33_bt=%d vcn33_wifi=%d pmic=%d pins=%d pd=%d\n",
		rd(c, R_SPM, SPM_PWR_STATUS), rd(c, R_SPM, SPM_PWR_STATUS_2ND),
		rd(c, R_SPM, SPM_CONN_PWR_CON),
		(rd(c, R_SPM, SPM_PWR_STATUS) & CONN_PWR_STA) ? "on" : "off",
		rd(c, R_INFRA_AO, IFR_PROTECTEN), rd(c, R_INFRA_AO, IFR_PROTECTEN_STA1),
		rd(c, R_INFRA_AO, IFR_PROTECTEN_1), rd(c, R_INFRA_AO, IFR_PROTECTEN_STA1_1),
		((rd(c, R_INFRA_AO, IFR_PROTECTEN_STA1) & CONN_PROT_0) == CONN_PROT_0 &&
		 (rd(c, R_INFRA_AO, IFR_PROTECTEN_STA1_1) & CONN_PROT_1)) ? "set" : "partly-or-not-set",
		rd(c, R_RGU, RGU_SWSYSRST),
		(rd(c, R_RGU, RGU_SWSYSRST) & CONN_CPU_SW_RST) ? "asserted" : "released",
		&c->emi_base, c->emi_size,
		!IS_ERR_OR_NULL(c->vcn18), !IS_ERR_OR_NULL(c->vcn28),
		!IS_ERR_OR_NULL(c->vcn33_bt), !IS_ERR_OR_NULL(c->vcn33_wifi),
		!!c->pmic, !IS_ERR_OR_NULL(c->if_on) && !IS_ERR_OR_NULL(c->if_off),
		!!c->dev->pm_domain);
}

static ssize_t snapshot_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return snapshot(dev_get_drvdata(dev), buf, PAGE_SIZE);
}
static DEVICE_ATTR_RO(snapshot);

/* Stock CPU reset callback .text+0x3418 (assert half only). */
static void cpu_reset_assert(struct consys *c)
{
	void __iomem *r = c->ao[R_RGU] + RGU_SWSYSRST;

	writel(readl(r) | CONN_CPU_SW_RST | RGU_KEY, r);
}

/* Stock order with co_clock_flag=1 (WMT_SOC.cfg), wmt_drv.ko reg-control +0x8e3c. */
static int chipid_test(struct consys *c)
{
	void __iomem *mcu = NULL, *hif = NULL, *misc = NULL;
	u32 b0, b1, hw = 0, fw = 0, conf = 0, v = 0;
	unsigned int op18, op33;
	int i, ret;

	if (!c->dev->pm_domain || IS_ERR_OR_NULL(c->vcn18) || IS_ERR_OR_NULL(c->vcn28) ||
	    IS_ERR_OR_NULL(c->vcn33_bt) || !c->pmic || IS_ERR_OR_NULL(c->if_on) ||
	    IS_ERR_OR_NULL(c->if_off))
		return -ENODEV;
	if (regmap_read(c->pmic, PMIC_VCN18_OP_EN, &op18) ||
	    regmap_read(c->pmic, PMIC_VCN33_OP_EN, &op33))
		return -EIO;
	mcu = of_iomap(c->dev->of_node, R_MCU);
	hif = of_iomap(c->dev->of_node, R_HIF_ON);
	misc = of_iomap(c->dev->of_node, R_TOP_MISC_OFF);
	if (!mcu || !hif || !misc) {
		ret = -ENOMEM;
		goto unmap;
	}

	/* VCN18 callback .text+0x3b30: raw 0x1a5a=1, 1.8 V; raw 0x1b1e=1, vcn33_bt 3.3 V */
	regmap_write(c->pmic, PMIC_VCN18_OP_EN, 1);
	regulator_set_voltage(c->vcn18, 1800000, 1800000);
	ret = regulator_enable(c->vcn18);
	if (ret)
		goto restore_op;
	regmap_write(c->pmic, PMIC_VCN33_OP_EN, 1);
	regulator_set_voltage(c->vcn33_bt, 3300000, 3300000);
	ret = regulator_enable(c->vcn33_bt);
	if (ret)
		goto off18;
	/* Pinmux GPIO113..121 to CONN (stock .text+0x46c4) only after the A-die rails. */
	ret = pinctrl_select_state(c->pins, c->if_on);
	if (ret)
		goto off33;
	udelay(150);
	/* co-clock: VCN28 HW0 mode off (flags 0xd3b/0xd41 -> 0x1b8a/0x1b90 bit 1), 2.8 V on */
	regmap_update_bits(c->pmic, PMIC_VCN28_OP_EN, BIT(1), 0);
	regmap_update_bits(c->pmic, PMIC_VCN28_OP_CFG, BIT(1), 0);
	regulator_set_voltage(c->vcn28, 2800000, 2800000);
	ret = regulator_enable(c->vcn28);
	if (ret)
		goto pins_off;

	cpu_reset_assert(c);		/* before MTCMOS, as stock; never released here */
	ret = pm_runtime_resume_and_get(c->dev);	/* stock: clk "conn" = SCP_SYS_CONN */
	if (ret)
		goto off28;
	udelay(10);

	/* No CONNSYS access unless the MTCMOS acks and every 4.9 CONN protect bit is clear. */
	b0 = rd(c, R_INFRA_AO, IFR_PROTECTEN_STA1);
	b1 = rd(c, R_INFRA_AO, IFR_PROTECTEN_STA1_1);
	if (!(rd(c, R_SPM, SPM_PWR_STATUS) & CONN_PWR_STA) ||
	    !(rd(c, R_SPM, SPM_PWR_STATUS_2ND) & CONN_PWR_STA) ||
	    (b0 & CONN_PROT_0) || (b1 & CONN_PROT_1)) {
		dev_err(c->dev, "chipid: not reachable: sta %#x/%#x prot %#x/%#x\n",
			rd(c, R_SPM, SPM_PWR_STATUS), rd(c, R_SPM, SPM_PWR_STATUS_2ND), b0, b1);
		ret = -EIO;
		goto put;
	}
	/* Stock readable check .text+0x4924 */
	writel(HIF_ON_CLK_SEL, hif + HIF_ON_DBG);
	udelay(1000);
	v = readl(hif + HIF_ON_DBG);
	if ((v & HIF_ON_CLK_MASK) != HIF_ON_CLK_SEL) {
		dev_err(c->dev, "chipid: clock check %#x\n", v);
		ret = -EIO;
		goto put;
	}
	/* Stock poll .text+0x36b0: 10 reads, 20 ms apart */
	for (i = 0; i < 10; i++) {
		v = readl(misc + TOP_MISC_IP_VER);
		if (v == IP_VER_MT6765)
			break;
		msleep(20);
	}
	conf = readl(misc + TOP_MISC_CONF_ID) & 0xf;
	hw = readl(mcu + MCU_HW_ID) & 0xffff;
	fw = readl(mcu + MCU_FW_ID) & 0xffff;
	c->ip_ver = v;
	ret = v == IP_VER_MT6765 ? 0 : -ENODEV;
	dev_info(c->dev, "chipid: ip_ver=%#x (%s, tries %d) conf=%#x hw=%#x fw=%#x\n",
		 v, ret ? "unexpected" : "mt6765", i + 1, conf, hw, fw);
put:
	pm_runtime_put_sync(c->dev);	/* stock off: AHB(0) no-op, power(0) */
off28:
	regulator_disable(c->vcn28);	/* deviation: stock keeps VCN28 on with co-clock */
pins_off:
	pinctrl_select_state(c->pins, c->if_off);
off33:
	regulator_disable(c->vcn33_bt);
off18:
	regulator_disable(c->vcn18);
restore_op:
	regmap_write(c->pmic, PMIC_VCN33_OP_EN, op33);	/* deviation: stock leaves 1 */
	regmap_write(c->pmic, PMIC_VCN18_OP_EN, op18);
unmap:
	if (misc)
		iounmap(misc);
	if (hif)
		iounmap(hif);
	if (mcu)
		iounmap(mcu);
	return ret;
}

static ssize_t chipid_test_store(struct device *dev, struct device_attribute *a,
				 const char *buf, size_t n)
{
	struct consys *c = dev_get_drvdata(dev);
	int ret;

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&c->lock);
	ret = chipid_test(c);
	mutex_unlock(&c->lock);
	return ret ? ret : n;
}

static ssize_t chipid_test_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%#x\n", ((struct consys *)dev_get_drvdata(dev))->ip_ver);
}
static DEVICE_ATTR_RW(chipid_test);

static struct attribute *consys_attrs[] = {
	&dev_attr_snapshot.attr, &dev_attr_chipid_test.attr, NULL,
};
ATTRIBUTE_GROUPS(consys);

static struct regmap *pmic_regmap(struct device *dev)
{
	struct device_node *np = of_parse_phandle(dev->of_node, "pmic", 0);
	struct platform_device *pdev = np ? of_find_device_by_node(np) : NULL;
	struct regmap *map = NULL;

	of_node_put(np);
	if (pdev) {
		/* main_pmic is a pwrap child; mt6397-core.c:791 takes the parent's regmap */
		map = pdev->dev.parent ? dev_get_regmap(pdev->dev.parent, NULL) : NULL;
		put_device(&pdev->dev);
	}
	return map;
}

static int consys_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *mem;
	struct reserved_mem *rmem;
	struct consys *c;
	char *buf;
	int i;

	c = devm_kzalloc(dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	c->dev = dev;
	mutex_init(&c->lock);
	/* of_iomap, not devm_ioremap_resource: mtk_wdt, scpsys and clocks own these regions. */
	for (i = R_RGU; i <= R_SPM; i++) {
		c->ao[i] = of_iomap(dev->of_node, i);
		if (!c->ao[i])
			goto err_map;
	}
	mem = of_parse_phandle(dev->of_node, "memory-region", 0);
	rmem = mem ? of_reserved_mem_lookup(mem) : NULL;
	of_node_put(mem);
	if (rmem) {
		c->emi_base = rmem->base;
		c->emi_size = rmem->size;
	}
	c->vcn18 = devm_regulator_get_optional(dev, "vcn18");
	c->vcn28 = devm_regulator_get_optional(dev, "vcn28");
	c->vcn33_bt = devm_regulator_get_optional(dev, "vcn33_bt");
	c->vcn33_wifi = devm_regulator_get_optional(dev, "vcn33_wifi");
	if (PTR_ERR(c->vcn18) == -EPROBE_DEFER || PTR_ERR(c->vcn28) == -EPROBE_DEFER ||
	    PTR_ERR(c->vcn33_bt) == -EPROBE_DEFER || PTR_ERR(c->vcn33_wifi) == -EPROBE_DEFER)
		return -EPROBE_DEFER;
	c->pmic = pmic_regmap(dev);
	c->pins = devm_pinctrl_get(dev);
	if (!IS_ERR(c->pins)) {
		c->if_on = pinctrl_lookup_state(c->pins, "conn_if_on");
		c->if_off = pinctrl_lookup_state(c->pins, "conn_if_off");
	}
	/* Domain stays off after probe: genpd powers off once the device is runtime-suspended. */
	devm_pm_runtime_enable(dev);
	platform_set_drvdata(pdev, c);

	buf = kmalloc(PAGE_SIZE, GFP_KERNEL);
	if (buf) {
		snapshot(c, buf, PAGE_SIZE);
		dev_info(dev, "stage-1a snapshot:\n%s", buf);
		kfree(buf);
	}
	return 0;
err_map:
	for (i = R_RGU; i <= R_SPM; i++)
		if (c->ao[i])
			iounmap(c->ao[i]);
	return -ENOMEM;
}

static void consys_remove(struct platform_device *pdev)
{
	struct consys *c = platform_get_drvdata(pdev);
	int i;

	for (i = R_RGU; i <= R_SPM; i++)
		iounmap(c->ao[i]);
}

static const struct of_device_id consys_ids[] = {
	{ .compatible = "mediatek,mt6765-consys" },
	{ }
};
MODULE_DEVICE_TABLE(of, consys_ids);

static struct platform_driver consys_driver = {
	.probe = consys_probe,
	.remove = consys_remove,
	.driver = {
		.name = "x652-consys-probe",
		.of_match_table = consys_ids,
		.dev_groups = consys_groups,
	},
};
module_platform_driver(consys_driver);
MODULE_DESCRIPTION("X652 MT6765 CONNSYS stage-1 probe (no firmware)");
MODULE_LICENSE("GPL");
