// SPDX-License-Identifier: GPL-2.0
/*
 * X652 (MT6765) CONNSYS stage-1 probe.
 *
 * Stage 1a (default, the only thing done at probe): no power change and no
 * access to any CONNSYS (0x18xxxxxx) register. Reads only always-on AP-side
 * registers (SPM, INFRACFG_AO bus protection, TOPRGU) and looks up the
 * resources the stock WMT driver uses, then logs them and offers them in
 * sysfs "snapshot". It also records whether CONN was off at boot.
 *
 * Stage 1b (manual, root shell only, once per boot): writing 1 to sysfs
 * "chipid_test" runs the 4.9 power-on order up to the CONNSYS chip-ID read,
 * with the CONNSYS CPU held in reset the whole time, then the 4.9 power-off
 * order. "chipid" reads back one line: status, chip id, hw ver, fw ver.
 * Writing 2 instead (stage 1c) runs the same sequence, but the HIF_ON clock
 * check is only logged: 4.9 polls the chip ID right after power-on with the
 * CPU reset still asserted and has no such check (mt6765.c:699-733,
 * mtk_wcn_consys_hw.c:637-645). Run 22 stopped at that check (read 0).
 * Both modes also log, read only, the MT6357 XO_WCN clock buffer, the PMIC
 * wrapper CONN co-clock setup and the LDO output bits before power-on, with
 * CONN on and after the poll ("chipid: xo ..."), so a chip ID of 0 can be told
 * apart from a missing 26 MHz clock or a rail that did not come up.
 * The CONN MTCMOS is switched here with the 4.9 clk-mt6765-pg.c sequence and
 * bus-protection masks, not through genpd: the donor scpsys CONN table uses
 * different bus-protection bits, so the node keeps no power-domains and the
 * test refuses if one is attached.
 *
 * Sources (file:line at each step below):
 *  - 4.9 X652 tree drivers/clk/mediatek/clk-mt6765-pg.c (CONN MTCMOS);
 *  - WMT platform layer mtk_wcn_consys_hw.c / mt6765.c (pristine-reference)
 *    and platform/include/mt6765.h (kuroneko_r_mt6765), the third-party
 *    MT6765 copy; mt-plat/mt6765 upmu_hw.h (MT6357 fields);
 *  - the stock X652 wmt_drv.ko (sha256 2387c0a0...), as reported in
 *    recovered_connectivity/wmt_power_reset_emi_report.md ("stock report").
 * "ours" marks what none of them does: poll bounds, refusals, restoring the
 * PMIC mode bits, and checks before the first CONNSYS access.
 * Nothing here loads firmware or a ROM patch, deasserts the CPU reset,
 * programs the EMI remap/MPU, or touches BTIF.
 */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>

/* Stock DT reg indices; stock of_iomap order at wmt_drv.ko .text+0x43ec. */
enum { R_MCU, R_RGU, R_INFRA_AO, R_SPM, R_HIF_ON, R_TOP_MISC_OFF, R_NUM };

/* SPM (index 3): clk-mt6765-pg.c:140-144,154,155,165,315; mtk-scpsys-mt6765.c:85-86 */
#define SPM_PWR_STATUS		0x180
#define SPM_PWR_STATUS_2ND	0x184
#define SPM_CONN_PWR_CON	0x32c
#define PWR_RST_B		BIT(0)
#define PWR_ISO			BIT(1)
#define PWR_ON			BIT(2)
#define PWR_ON_2ND		BIT(3)
#define PWR_CLK_DIS		BIT(4)
#define CONN_PWR_STA		BIT(1)
/* INFRACFG_AO (index 2): clk-mt6765-pg.c:181-193, CONN masks :229-236 */
#define IFR_PROTECTEN		0x220
#define IFR_PROTECTEN_STA1	0x228
#define IFR_PROTECTEN_1		0x250
#define IFR_PROTECTEN_STA1_1	0x258
#define IFR_PROTECTEN_SET	0x2a0
#define IFR_PROTECTEN_CLR	0x2a4
#define IFR_PROTECTEN_1_SET	0x2a8
#define IFR_PROTECTEN_1_CLR	0x2ac
#define CONN_PROT_STEP1_0	BIT(13)
#define CONN_PROT_STEP1_1	BIT(18)
#define CONN_PROT_STEP2_0	(BIT(14) | BIT(16))
#define CONN_PROT_0		(CONN_PROT_STEP1_0 | CONN_PROT_STEP2_0)
#define CONN_PROT_1		CONN_PROT_STEP1_1
/* TOPRGU (index 1): mt6765.c:497-501, mt6765.h:61,127-128; stock .text+0x3418 */
#define RGU_SWSYSRST		0x18
#define CONN_CPU_SW_RST		BIT(12)
#define RGU_KEY			(0x88u << 24)
/* CONNSYS: mt6765.h:72-75 (TOP_MISC_OFF index 5, MCU index 0), :89-92 (HIF_ON index 4) */
#define TOP_MISC_IP_VER		0x10
#define TOP_MISC_CONF_ID	0x1c
#define MCU_HW_ID		0x00
#define MCU_FW_ID		0x04
#define HIF_ON_DBG		0x00
#define HIF_ON_CLK_SEL		0x30000		/* CONSYS_CLOCK_CHECK_VALUE */
#define HIF_ON_CLK_MASK		0x70000		/* HCLK b16, OSCCLK b17, SLEEP b18 */
#define IP_VER_MT6765		0x10020300	/* mt6765.c:711 */
/* MT6357: upmu_hw.h:1145,1243,1271,1274; HW0_OP_EN/HW0_OP_CFG bit 1 :15134-15137,15158-15161 */
#define PMIC_VCN18_OP_EN	0x1a5a
#define PMIC_VCN33_OP_EN	0x1b1e
#define PMIC_VCN28_OP_EN	0x1b8a
#define PMIC_VCN28_OP_CFG	0x1b90
#define PMIC_HW0		BIT(1)
/*
 * Read only (stage 1d): the 26 MHz path to CONNSYS and the LDO output status.
 * MT6357 mt-plat/mt6765 upmu_hw.h:225 TOP_SPI_CON1 (bit 0 RG_SRCLKEN_IN3_EN, :3682-3685),
 * :317 DCXO_CW00 (XO_EXTBUF2 = XO_WCN: mode [4:3], EN_M [5], :4658-4665), :330 DCXO_CW11,
 * :1151/:1250/:1277 LDO_VCN18/VCN33/VCN28_CON1 (DA_*_EN bit 15, :14126-14129,
 * :14966-14969, :15194-15197). PMIC wrapper (4.9 mt6765.dts:785-787 pwrap@1000d000):
 * DCXO_ENABLE and the CONN co-clock writes, clkbuf_v1/mt6765/mtk_clkbuf_hw.c:29-33,64.
 */
#define PMIC_TOP_SPI_CON1	0x44a
#define PMIC_DCXO_CW00		0x788
#define PMIC_DCXO_CW11		0x7a2
#define PMIC_VCN18_CON1		0x1a66
#define PMIC_VCN33_CON1		0x1b2c
#define PMIC_VCN28_CON1		0x1b96
#define PMIC_DA_EN		BIT(15)
#define PWRAP_BASE		0x1000d000
#define PWRAP_DCXO_ENABLE	0x188
#define PWRAP_DCXO_CONN_ADR0	0x18c
#define PWRAP_DCXO_CONN_WDATA0	0x190
#define PWRAP_DCXO_CONN_ADR1	0x194
#define PWRAP_DCXO_CONN_WDATA1	0x198
#define PWRAP_DCXO_CONN_EN	BIT(1)
/* Pin mux, GPIO113..121 (pio reg "gpio"): mt6765.h:46-52, mt6765.c:461-490 */
#define IF_PINMUX_BASE		0x10005000
#define IF_PINMUX_01		0x3f0
#define IF_PINMUX_01_MASK	0xffffff88
#define IF_PINMUX_01_VALUE	0x00000011
#define IF_PINMUX_02		0x3e0
#define IF_PINMUX_02_MASK	0x8888888f
#define IF_PINMUX_02_VALUE	0x11111110
/* ours: bound for every poll that 4.9 runs without one */
#define POLL_US			10000

struct consys {
	struct device *dev;
	void __iomem *ao[R_NUM];	/* only RGU, INFRA_AO, SPM at probe */
	struct regulator *vcn18, *vcn28, *vcn33_bt, *vcn33_wifi;
	struct regmap *pmic;
	struct resource gpio_res;	/* GPIO mode bank, mapped only during the test */
	bool gpio_ok;
	phys_addr_t emi_base;
	size_t emi_size;
	struct mutex lock;
	u32 ip_ver;
	u32 boot_sta, boot_sta2;
	bool ran;
	char result[200];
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
		!!c->pmic, c->gpio_ok, !!c->dev->pm_domain);
}

static ssize_t snapshot_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return snapshot(dev_get_drvdata(dev), buf, PAGE_SIZE);
}
static DEVICE_ATTR_RO(snapshot);

/* 4.9 spm_write (clk-mt6765-pg.c:57-64) and CONSYS_REG_WRITE (mtk_wcn_consys_hw.h:56-59) */
static void wr_sync(void __iomem *a, u32 v)
{
	writel(v, a);
	mb();	/* as the 4.9 write macros: barrier after every write */
}

static void pwr_con(struct consys *c, u32 set, u32 clr)
{
	void __iomem *r = c->ao[R_SPM] + SPM_CONN_PWR_CON;

	wr_sync(r, (readl(r) & ~clr) | set);
}

/* bit 0: PWR_STATUS[1], bit 1: PWR_STATUS_2ND[1] (sys_get_state_op, clk-mt6765-pg.c:2324-2330) */
static u32 conn_sta(struct consys *c)
{
	return (!!(rd(c, R_SPM, SPM_PWR_STATUS) & CONN_PWR_STA)) |
	       (!!(rd(c, R_SPM, SPM_PWR_STATUS_2ND) & CONN_PWR_STA) << 1);
}

/*
 * CONN MTCMOS on as the 4.9 clock "conn" (mt6765.h:32, mt6765.c:539): pg_prepare runs the
 * power part, then the bus-protect part (clk-mt6765-pg.c:2657, 2684).
 */
static int conn_mtcmos_on(struct consys *c)
{
	void __iomem *ifr = c->ao[R_INFRA_AO];
	u32 v;
	int ret;

	/* spm_mtcmos_ctrl_conn_pwr(STA_POWER_ON), clk-mt6765-pg.c:920-948 */
	pwr_con(c, PWR_ON, 0);				/* :923 */
	pwr_con(c, PWR_ON_2ND, 0);			/* :925-926 */
	ret = read_poll_timeout_atomic(conn_sta, v, v == 3, 1, POLL_US, false, c); /* :929-939 */
	dev_info(c->dev, "chipid: mtcmos ON/ON_2ND: status %#x/%#x: %s\n",
		 rd(c, R_SPM, SPM_PWR_STATUS), rd(c, R_SPM, SPM_PWR_STATUS_2ND),
		 ret ? "TIMEOUT" : "acked");
	if (ret)
		return ret;
	pwr_con(c, 0, PWR_CLK_DIS);			/* :942-943 */
	pwr_con(c, 0, PWR_ISO);				/* :945 */
	pwr_con(c, PWR_RST_B, 0);			/* :947 */
	dev_info(c->dev, "chipid: mtcmos CLK_DIS=0 ISO=0 RST_B=1: pwr_con %#x\n",
		 rd(c, R_SPM, SPM_CONN_PWR_CON));

	/* spm_mtcmos_ctrl_conn_bus_prot(STA_POWER_ON), clk-mt6765-pg.c:851-876 */
	wr_sync(ifr + IFR_PROTECTEN_CLR, CONN_PROT_STEP2_0);	/* :853-854 */
	wr_sync(ifr + IFR_PROTECTEN_CLR, CONN_PROT_STEP1_0);	/* :861-862 */
	wr_sync(ifr + IFR_PROTECTEN_1_CLR, CONN_PROT_STEP1_1);	/* :869-870 */
	/* 4.9 does not wait for the release (:855-858); ours: no CONNSYS access until STA shows it */
	ret = readl_poll_timeout_atomic(ifr + IFR_PROTECTEN_STA1, v, !(v & CONN_PROT_0), 1, POLL_US);
	if (!ret)
		ret = readl_poll_timeout_atomic(ifr + IFR_PROTECTEN_STA1_1, v,
						!(v & CONN_PROT_1), 1, POLL_US);
	dev_info(c->dev, "chipid: bus protect released: sta1 %#x sta1_1 %#x: %s\n",
		 rd(c, R_INFRA_AO, IFR_PROTECTEN_STA1), rd(c, R_INFRA_AO, IFR_PROTECTEN_STA1_1),
		 ret ? "TIMEOUT (ours)" : "clear");
	return ret;
}

/*
 * CONN MTCMOS off as the 4.9 clock "conn" (mt6765.c:640): pg_unprepare runs the bus-protect
 * part, then the power part (clk-mt6765-pg.c:2708, 2731). A protect-ack timeout is logged
 * and the power-off goes on (ours; 4.9 polls forever, except the step1_1 wait, which it can
 * leave, :834-840).
 */
static int conn_mtcmos_off(struct consys *c)
{
	void __iomem *ifr = c->ao[R_INFRA_AO];
	int ret, err = 0;
	u32 v;

	/* spm_mtcmos_ctrl_conn_bus_prot(STA_POWER_DOWN), clk-mt6765-pg.c:819-850 */
	wr_sync(ifr + IFR_PROTECTEN_SET, CONN_PROT_STEP1_0);			/* :822 */
	ret = readl_poll_timeout_atomic(ifr + IFR_PROTECTEN_STA1, v,		/* :824-827 */
		(v & CONN_PROT_STEP1_0) == CONN_PROT_STEP1_0, 1, POLL_US);
	dev_info(c->dev, "chipid: off: protect step1_0 sta1 %#x: %s\n", v, ret ? "TIMEOUT" : "acked");
	err = err ?: ret;
	wr_sync(ifr + IFR_PROTECTEN_1_SET, CONN_PROT_STEP1_1);		/* :831-832 */
	ret = readl_poll_timeout_atomic(ifr + IFR_PROTECTEN_STA1_1, v,	/* :834-840 */
		(v & CONN_PROT_STEP1_1) == CONN_PROT_STEP1_1, 1, POLL_US);
	dev_info(c->dev, "chipid: off: protect step1_1 sta1_1 %#x: %s\n", v, ret ? "TIMEOUT" : "acked");
	err = err ?: ret;
	wr_sync(ifr + IFR_PROTECTEN_SET, CONN_PROT_STEP2_0);			/* :844 */
	ret = readl_poll_timeout_atomic(ifr + IFR_PROTECTEN_STA1, v,		/* :846-849 */
		(v & CONN_PROT_STEP2_0) == CONN_PROT_STEP2_0, 1, POLL_US);
	dev_info(c->dev, "chipid: off: protect step2_0 sta1 %#x: %s\n", v, ret ? "TIMEOUT" : "acked");
	err = err ?: ret;

	/* spm_mtcmos_ctrl_conn_pwr(STA_POWER_DOWN), clk-mt6765-pg.c:893-919 */
	pwr_con(c, PWR_ISO, 0);				/* :895 */
	pwr_con(c, PWR_CLK_DIS, 0);			/* :897-898 */
	pwr_con(c, 0, PWR_RST_B);			/* :900-901 */
	pwr_con(c, 0, PWR_ON);				/* :903-904 */
	pwr_con(c, 0, PWR_ON_2ND);			/* :906-907 */
	ret = read_poll_timeout_atomic(conn_sta, v, v == 0, 1, POLL_US, false, c); /* :910-917 */
	dev_info(c->dev, "chipid: off: mtcmos pwr_con %#x status %#x/%#x: %s\n",
		 rd(c, R_SPM, SPM_CONN_PWR_CON), rd(c, R_SPM, SPM_PWR_STATUS),
		 rd(c, R_SPM, SPM_PWR_STATUS_2ND), ret ? "TIMEOUT" : "off");
	return err ?: ret;
}

/* consys_set_if_pinmux, mt6765.c:461-490 (0x3f0 first, then 0x3e0; off keeps only the mask) */
static void if_pinmux(struct consys *c, void __iomem *gpio, bool on)
{
	u32 v;

	v = readl(gpio + IF_PINMUX_01) & IF_PINMUX_01_MASK;
	wr_sync(gpio + IF_PINMUX_01, on ? v | IF_PINMUX_01_VALUE : v);
	v = readl(gpio + IF_PINMUX_02) & IF_PINMUX_02_MASK;
	wr_sync(gpio + IF_PINMUX_02, on ? v | IF_PINMUX_02_VALUE : v);
	dev_info(c->dev, "chipid: pinmux GPIO113..121 %s: mode 0x3e0=%#x 0x3f0=%#x\n",
		 on ? "CONN" : "GPIO", readl(gpio + IF_PINMUX_02), readl(gpio + IF_PINMUX_01));
}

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

/*
 * ours, read only: 4.9 never logs these during the power-on. Values to compare with, all
 * from 4.9 boots: preloader clk_buf_init_pmic_wrap "DCXO_CONN_ADR0/WDATA0/ADR1/WDATA1=
 * 0x44A/0/44A/1", EN=3 (smoke612_device_20261220/pl_lk-twrp-after.txt:100-101; the 4.9
 * kernel then clears the NFC bit: DCXO_ENABLE=0x2), kernel clk_buf_dump_clkbuf_log
 * DCXO_CW00=0x4e1d, CW11=0x8000, top_spi_con1=0 with CONN off
 * (android_module_bootloop_20261210/capture-153534/dmesg.txt:596-598).
 */
static void xo_dump(struct consys *c, void __iomem *pwrap, const char *when)
{
	unsigned int cw00 = 0, cw11 = 0, spi1 = 0, l18 = 0, l33 = 0, l28 = 0;
	u32 en = 0, a0 = 0, d0 = 0, a1 = 0, d1 = 0;

	regmap_read(c->pmic, PMIC_DCXO_CW00, &cw00);
	regmap_read(c->pmic, PMIC_DCXO_CW11, &cw11);
	regmap_read(c->pmic, PMIC_TOP_SPI_CON1, &spi1);
	regmap_read(c->pmic, PMIC_VCN18_CON1, &l18);
	regmap_read(c->pmic, PMIC_VCN33_CON1, &l33);
	regmap_read(c->pmic, PMIC_VCN28_CON1, &l28);
	if (pwrap) {
		en = readl(pwrap + PWRAP_DCXO_ENABLE);
		a0 = readl(pwrap + PWRAP_DCXO_CONN_ADR0);
		d0 = readl(pwrap + PWRAP_DCXO_CONN_WDATA0);
		a1 = readl(pwrap + PWRAP_DCXO_CONN_ADR1);
		d1 = readl(pwrap + PWRAP_DCXO_CONN_WDATA1);
	}
	dev_info(c->dev,
		 "chipid: xo %s: DCXO_CW00 %#x (xo_wcn mode %u en_m %u) CW11 %#x TOP_SPI_CON1 %#x; pwrap %s DCXO_EN %#x (conn %u) CONN %#x/%#x/%#x/%#x; LDO on vcn18 %u vcn33 %u vcn28 %u\n",
		 when, cw00, (cw00 >> 3) & 3, (cw00 >> 5) & 1, cw11, spi1,
		 pwrap ? "ok" : "unmapped", en, !!(en & PWRAP_DCXO_CONN_EN), a0, d0, a1, d1,
		 !!(l18 & PMIC_DA_EN), !!(l33 & PMIC_DA_EN), !!(l28 & PMIC_DA_EN));
}

/* PMIC wrapper registers: parent of the "pmic" phandle, reg 0 must be the 4.9 base */
static void __iomem *pwrap_map(struct device *dev)
{
	struct device_node *np = of_parse_phandle(dev->of_node, "pmic", 0);
	struct device_node *wrap = np ? of_get_parent(np) : NULL;
	struct resource res;
	void __iomem *base = NULL;

	of_node_put(np);
	/* ioremap without request: mtk-pmic-wrap owns the region; reads only */
	if (wrap && !of_address_to_resource(wrap, 0, &res) && res.start == PWRAP_BASE &&
	    resource_size(&res) > PWRAP_DCXO_CONN_WDATA1)
		base = ioremap(res.start, PWRAP_DCXO_CONN_WDATA1 + 4);
	of_node_put(wrap);
	return base;
}

/* ours: everything that must hold before the first write */
static const char *chipid_refusal(struct consys *c)
{
	if (c->ran)
		return "already run this boot";
	if (c->dev->pm_domain)
		return "power-domains attached: genpd owns CONN";
	if ((c->boot_sta & CONN_PWR_STA) || (c->boot_sta2 & CONN_PWR_STA))
		return "CONN was on at boot";
	if (conn_sta(c))
		return "CONN is on now";
	if (IS_ERR_OR_NULL(c->vcn18) || IS_ERR_OR_NULL(c->vcn28) || IS_ERR_OR_NULL(c->vcn33_bt))
		return "supply missing";
	if (!c->pmic)
		c->pmic = pmic_regmap(c->dev);
	if (!c->pmic)
		return "no PMIC regmap";
	if (!c->gpio_ok)
		return "no GPIO mode bank at 0x10005000";
	return NULL;
}

/*
 * WMT power-on, co_clock_flag=1 (stock WMT_SOC.cfg): mtk_wcn_consys_hw_reg_ctrl(1),
 * mtk_wcn_consys_hw.c:589-647 (stock report:17-20), stopped at the chip-ID poll; then the
 * power-off half, :682-704 (stock report:21). Every rail and the pin mux go back off.
 */
static int chipid_test(struct consys *c, bool clock_gate)
{
	void __iomem *mcu, *hif, *misc, *gpio, *pwrap;
	unsigned int op18, op33, op28_en, op28_cfg;
	bool on18 = false, on33 = false, on28 = false, pins = false, mtcmos = false;
	u32 v = 0, hw = 0, fw = 0, conf = 0, hifv = 0, r;
	const char *status = "error", *why;
	int i, reads = 0, ret, err;

	why = chipid_refusal(c);
	if (why) {
		dev_info(c->dev, "chipid: refused: %s\n", why);
		if (!c->ran)
			scnprintf(c->result, sizeof(c->result), "status=refused (%s)", why);
		return c->ran ? -EALREADY : -EBUSY;
	}
	/* ours: keep the boot PMIC mode bits to put back at the end */
	if (regmap_read(c->pmic, PMIC_VCN18_OP_EN, &op18) ||
	    regmap_read(c->pmic, PMIC_VCN33_OP_EN, &op33) ||
	    regmap_read(c->pmic, PMIC_VCN28_OP_EN, &op28_en) ||
	    regmap_read(c->pmic, PMIC_VCN28_OP_CFG, &op28_cfg)) {
		scnprintf(c->result, sizeof(c->result), "status=refused (PMIC read failed)");
		return -EIO;
	}
	mcu = of_iomap(c->dev->of_node, R_MCU);
	hif = of_iomap(c->dev->of_node, R_HIF_ON);
	misc = of_iomap(c->dev->of_node, R_TOP_MISC_OFF);
	/* ioremap without request: the pinctrl driver owns this bank (as of_iomap above) */
	gpio = ioremap(c->gpio_res.start, resource_size(&c->gpio_res));
	pwrap = pwrap_map(c->dev);	/* optional: only for the stage-1d log */
	if (!mcu || !hif || !misc || !gpio) {
		scnprintf(c->result, sizeof(c->result), "status=refused (ioremap failed)");
		ret = -ENOMEM;
		goto unmap;
	}
	c->ran = true;
	dev_info(c->dev, "chipid: start: pmic op vcn18 %#x vcn33 %#x vcn28 en %#x cfg %#x, rgu %#x\n",
		 op18, op33, op28_en, op28_cfg, rd(c, R_RGU, RGU_SWSYSRST));
	xo_dump(c, pwrap, "before");

	/*
	 * 1. consys_hw_vcn18_ctrl(1), mtk_wcn_consys_hw.c:601 -> mt6765.c:799-814: VCN18 1.8 V,
	 * then (ext_ldo 0) VCN33_BT 3.3 V. Raw OP_EN=1 before each (SW_OP_EN only, upmu_hw.h:
	 * 14070-14077, 14906-14913): stock report:25. 4.9 ignores enable errors; we stop (ours).
	 */
	regmap_write(c->pmic, PMIC_VCN18_OP_EN, 1);
	ret = regulator_set_voltage(c->vcn18, 1800000, 1800000);
	err = regulator_enable(c->vcn18);
	dev_info(c->dev, "chipid: vcn18 1.8 V: set %d enable %d\n", ret, err);
	ret = err;
	if (ret) {
		status = "error: vcn18";
		goto off;
	}
	on18 = true;
	regmap_write(c->pmic, PMIC_VCN33_OP_EN, 1);
	ret = regulator_set_voltage(c->vcn33_bt, 3300000, 3300000);
	err = regulator_enable(c->vcn33_bt);
	dev_info(c->dev, "chipid: vcn33_bt 3.3 V: set %d enable %d\n", ret, err);
	ret = err;
	if (ret) {
		status = "error: vcn33_bt";
		goto off;
	}
	on33 = true;

	/* 2. consys_set_if_pinmux(1), mtk_wcn_consys_hw.c:604 */
	if_pinmux(c, gpio, true);
	pins = true;
	udelay(150);					/* mtk_wcn_consys_hw.c:606 */

	/*
	 * 3. co-clock: clock buffer on (mtk_wcn_consys_hw.c:609-611, mt6765.c:451-454). In 4.9
	 * mt6765 clk_buf_ctrl(CLK_BUF_CONN) only records the request and writes no register
	 * (clkbuf_v1/mt6765/mtk_clkbuf_hw.c:408-425), so there is nothing to do here.
	 */
	dev_info(c->dev, "chipid: clock buffer CONN: no register write in 4.9, skipped\n");

	/* 4. VCN28 HW0 mode off, mtk_wcn_consys_hw.c:614-618 -> mt6765.c:853-855 */
	regmap_update_bits(c->pmic, PMIC_VCN28_OP_EN, PMIC_HW0, 0);
	regmap_update_bits(c->pmic, PMIC_VCN28_OP_CFG, PMIC_HW0, 0);
	/* 5. VCN28 2.8 V for efuse, mtk_wcn_consys_hw.c:630,725-734 -> mt6765.c:861-869 */
	ret = regulator_set_voltage(c->vcn28, 2800000, 2800000);
	err = regulator_enable(c->vcn28);
	dev_info(c->dev, "chipid: vcn28 hw mode off, 2.8 V: set %d enable %d\n", ret, err);
	ret = err;
	if (ret) {
		status = "error: vcn28";
		goto off;
	}
	on28 = true;

	/* 6. CONNSYS CPU reset assert, mtk_wcn_consys_hw.c:633 -> mt6765.c:497-501; never released */
	r = rd(c, R_RGU, RGU_SWSYSRST);
	wr_sync(c->ao[R_RGU] + RGU_SWSYSRST, r | CONN_CPU_SW_RST | RGU_KEY);
	dev_info(c->dev, "chipid: cpu reset asserted: swsysrst %#x -> %#x\n",
		 r, rd(c, R_RGU, RGU_SWSYSRST));
	/* 7. SPM clock gating hook is empty (mt6765.c:524-526); power on, mtk_wcn_consys_hw.c:637 */
	mtcmos = true;
	ret = conn_mtcmos_on(c);
	if (ret) {
		status = "error: mtcmos on";
		goto off;
	}
	udelay(10);					/* mtk_wcn_consys_hw.c:639 */
	/* 8. AHB clock hook returns 0 (mt6765.c:694-697) */
	xo_dump(c, pwrap, "conn on");

	/*
	 * ours: WMT's readable check (mt6765.c:1222-1242; WMT calls it only on its dump and
	 * debug paths: stp_dbg.c:2196, wmt_core.c:3798, wmt_step.c:1948) before the first
	 * CONNSYS read. Stage 1c (clock_gate false) logs it and reads the chip ID anyway,
	 * as the power-on does (mtk_wcn_consys_hw.c:637-645).
	 */
	wr_sync(hif + HIF_ON_DBG, HIF_ON_CLK_SEL);
	udelay(1000);
	hifv = readl(hif + HIF_ON_DBG);
	dev_info(c->dev, "chipid: clock check 0x18007000 = %#x\n", hifv);
	if (clock_gate && (hifv & HIF_ON_CLK_MASK) != HIF_ON_CLK_SEL) {
		status = "error: clock check";
		ret = -EIO;
		goto off;
	}
	/* 9. polling_consys_chipid, mt6765.c:699-733: 10 reads 20 ms apart; no ROM patch here */
	for (i = 0; i < 10; i++) {
		v = readl(misc + TOP_MISC_IP_VER);
		reads++;
		if (v == IP_VER_MT6765)
			break;
		msleep(20);
	}
	conf = readl(misc + TOP_MISC_CONF_ID) & 0xf;
	hw = readl(mcu + MCU_HW_ID) & 0xffff;
	fw = readl(mcu + MCU_FW_ID) & 0xffff;
	c->ip_ver = v;
	status = v == IP_VER_MT6765 ? "ok" : "id-mismatch";
	ret = 0;	/* a mismatch is reported, not an error */
	dev_info(c->dev, "chipid: ip_ver=%#x (%s, read %d) conf=%#x hw=%#x fw=%#x\n",
		 v, status, reads, conf, hw, fw);
	xo_dump(c, pwrap, "after poll");

off:
	/* mtk_wcn_consys_hw_reg_ctrl(0): AHB(0) is empty, power off, mtk_wcn_consys_hw.c:683-685 */
	err = mtcmos ? conn_mtcmos_off(c) : 0;
	/* co-clock: clock buffer off has no register write (as step 3), :686-689 */
	/*
	 * VCN28: with co-clock reg_ctrl(0) leaves it (:691-697); 4.9 drops it after the efuse
	 * read (wmt_ic_soc.c:1502-1505), which this test never reaches, so it goes off here.
	 */
	if (on28)
		dev_info(c->dev, "chipid: vcn28 off: %d\n", regulator_disable(c->vcn28));
	if (pins)
		if_pinmux(c, gpio, false);		/* :700 */
	/* consys_hw_vcn18_ctrl(0), :703 -> mt6765.c:818-828: VCN33_BT, then VCN18 */
	if (on33)
		dev_info(c->dev, "chipid: vcn33_bt off: %d\n", regulator_disable(c->vcn33_bt));
	if (on18)
		dev_info(c->dev, "chipid: vcn18 off: %d\n", regulator_disable(c->vcn18));
	/* ours: boot PMIC mode bits back (stock leaves OP_EN=1 and VCN28 HW0 mode off) */
	regmap_update_bits(c->pmic, PMIC_VCN28_OP_CFG, PMIC_HW0, op28_cfg & PMIC_HW0);
	regmap_update_bits(c->pmic, PMIC_VCN28_OP_EN, PMIC_HW0, op28_en & PMIC_HW0);
	regmap_write(c->pmic, PMIC_VCN33_OP_EN, op33);
	regmap_write(c->pmic, PMIC_VCN18_OP_EN, op18);
	if (err && !ret) {
		status = "error: mtcmos off";
		ret = err;
	}
	scnprintf(c->result, sizeof(c->result),
		  "status=%s chip_id=0x%08x hw_ver=0x%04x fw_ver=0x%04x conf_id=0x%x reads=%d hif=0x%x ret=%d off=%d",
		  status, v, hw, fw, conf, reads, hifv, ret, err);
	dev_info(c->dev, "chipid: done: %s\n", c->result);
unmap:
	if (pwrap)
		iounmap(pwrap);
	if (gpio)
		iounmap(gpio);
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
	bool gate = sysfs_streq(buf, "1");
	int ret;

	if (!gate && !sysfs_streq(buf, "2"))
		return -EINVAL;
	mutex_lock(&c->lock);
	ret = chipid_test(c, gate);
	mutex_unlock(&c->lock);
	return ret ? ret : n;
}

static ssize_t chipid_test_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%#x\n", ((struct consys *)dev_get_drvdata(dev))->ip_ver);
}
static DEVICE_ATTR_RW(chipid_test);

static ssize_t chipid_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct consys *c = dev_get_drvdata(dev);
	ssize_t n;

	mutex_lock(&c->lock);
	n = sysfs_emit(buf, "%s\n", c->result);
	mutex_unlock(&c->lock);
	return n;
}
static DEVICE_ATTR_RO(chipid);

static struct attribute *consys_attrs[] = {
	&dev_attr_snapshot.attr, &dev_attr_chipid_test.attr, &dev_attr_chipid.attr, NULL,
};
ATTRIBUTE_GROUPS(consys);

/* GPIO mode bank of the 6.12 pin controller (donor mt6765.dts:1284-1294, reg-names "gpio") */
static bool gpio_bank(struct resource *res)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "mediatek,mt6765-pinctrl");
	bool ok = false;
	int i;

	if (!np)
		return false;
	i = of_property_match_string(np, "reg-names", "gpio");
	if (i >= 0 && !of_address_to_resource(np, i, res))
		ok = res->start == IF_PINMUX_BASE && resource_size(res) >= IF_PINMUX_01 + 4;
	of_node_put(np);
	return ok;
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
	    PTR_ERR(c->vcn33_bt) == -EPROBE_DEFER || PTR_ERR(c->vcn33_wifi) == -EPROBE_DEFER) {
		for (i = R_RGU; i <= R_SPM; i++)
			iounmap(c->ao[i]);
		return -EPROBE_DEFER;
	}
	c->pmic = pmic_regmap(dev);
	c->gpio_ok = gpio_bank(&c->gpio_res);
	/* Boot state for the stage-1b refusal (ours). */
	c->boot_sta = rd(c, R_SPM, SPM_PWR_STATUS);
	c->boot_sta2 = rd(c, R_SPM, SPM_PWR_STATUS_2ND);
	scnprintf(c->result, sizeof(c->result), "status=not-run boot_conn=%s",
		  ((c->boot_sta | c->boot_sta2) & CONN_PWR_STA) ? "on" : "off");
	/* Domain stays off after probe: genpd powers off once the device is runtime-suspended. */
	devm_pm_runtime_enable(dev);
	platform_set_drvdata(pdev, c);

	buf = kmalloc(PAGE_SIZE, GFP_KERNEL);
	if (buf) {
		snapshot(c, buf, PAGE_SIZE);
		dev_info(dev, "stage-1a snapshot:\n%s", buf);
		kfree(buf);
	}
	dev_info(dev, "stage-1b: %s; write 1 to chipid_test to run\n", c->result);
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
