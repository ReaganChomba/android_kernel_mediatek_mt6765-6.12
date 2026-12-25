// SPDX-License-Identifier: GPL-2.0
/*
 * X652 (MT6765) sensors stage 1: a read-only report. Nothing runs at probe; writing 1 to the
 * sysfs file "identify" runs the steps below once and logs one "sensors:" line per finding.
 * "result" reads the same lines back.
 *
 * On stock 4.9 the accelerometer (MC3416), light/proximity (STK3337) and magnetometer
 * (MMC5603) have no AP driver: they are driven by the SCP (CM4 tinysys) firmware, and the
 * AP talks to it through IPI_SENSOR (running config CONFIG_MTK_ACCELHUB/ALSPSHUB/MAGHUB,
 * CONFIG_CUSTOM_KERNEL_SENSORHUB, CONFIG_MTK_TINYSYS_SCP_SUPPORT; 4.9 sensorHub/SCP_nanoHub.c
 * scp_ipi_send(IPI_SENSOR, ...)). The firmware (partition scp1, MTK header
 * "tinysys-scp-CM4_A" at file offset 0x14b0, body at 0x16b0) puts all three on its own I2C
 * controller "I2C0" (i2c_num 0 in the cust tables at file 0x22c00, 0x22d10, 0x22d24;
 * controller table at file 0x2232c: 1, 0, SCP address 0x405c5000, DMA 0x405cd100). No AP
 * DT node describes that controller.
 * In recovery LK does not load the SCP: it compares g_boot_mode with RECOVERY_BOOT (2) and
 * calls its "DISABLE SCP" routine instead of load_scp (lk.img 0x48027fee-0x48027ff2 ->
 * 0x480280ca -> 0x4801c360), and platform_fdt_scp() sets the scp node status to
 * "disabled" unless load_scp succeeded (lk.img 0x4801bcd6-0x4801bd12).
 *
 * Steps, in order of risk (all reads):
 *  1. DT only, no MMIO: status, core_1 and scp_sramSize of the mediatek,scp node as LK left
 *     them, and the SCP reserved memory (LK mblock "SCP-reserved", scp_share). Nothing is
 *     mapped.
 *  2. AP I2C, read-only: on each adapter in "x652,ap-i2c-buses" (stock i2c0 and i2c1), the
 *     chip-ID reads of the SCP firmware drivers at their cust addresses. The register
 *     pointer byte of a register read is the only byte sent; no register is written. This
 *     tests whether the sensors also answer on an AP bus; stock has no AP client for them.
 *       MC3416  0x4c (retry 0x6c): reg 0x18 (HWID), accepted if (v & 0x7f) is 0x40 or
 *               0x20; then reg 0x3b (PCODE). scp1 file 0x80fbe-0x81002, 0x81460-0x81472,
 *               0x81148. No chip write precedes the reads (only the bus speed, 400 kHz).
 *       STK3337 0x47: reg 0x3e; the firmware accepts any value that is read
 *               (scp1 file 0x83f9d-0x83fe5). No chip write precedes the read.
 *       MMC5603 0x30: reg 0x39, accepted if 0x10 (scp1 file 0x829ba-0x829f8). No chip write
 *               precedes the read.
 *     Addresses: cust tables (accel 0x22d10 +0xc, alsps 0x22c00 +0x10, mag 0x22d24 +0xc).
 *  3. SCP clock control (stock scp reg index 2, 0x105c4000), with scp_sel held on as 4.9
 *     scp_init() does in every boot mode (scp_pll_ctrl_set(PLL_ENABLE, ...) before its
 *     core-enable gate; stock Image 0xffffff800925ed80, 4.9 mt6765/scp_dvfs.c:316-332). Only
 *     the five registers that LK's DISABLE SCP routine writes after it has turned the SCP
 *     clock off (lk.img 0x4801c360-0x4801c3ae), so they are reachable in that state.
 *  4. SCP cfg and SRAM, only if the scp node is "okay" and step 3 shows the SCP clock on and
 *     its SRAM not powered down: the region info LK writes at SRAM+0x400 (read by 4.9
 *     scp_region_info_init(), scp_helper.c:1458-1465), the IPI share-buffer headers at
 *     SRAM+0x5c0/0x6e0 (scp_ipi.c:103-104, scp_helper.h:27-29) and the cfg registers 4.9
 *     reads (scp_reg.h). In recovery this step is skipped by construction.
 * Never: an SCP reset release, an IPI, a clock-parent change, a reserved-memory mapping, an
 * SCP I2C controller access, a regulator, or a sensor register write.
 */
#include <linux/clk.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/sysfs.h>

/* scp@10500000 reg indices: stock DT and 4.9 scp_helper.c:1510-1537 */
#define SCP_REG_SRAM		0
#define SCP_REG_CFG		1
#define SCP_REG_CLKCTRL		2

/* clkctrl offsets, 4.9 scp/mt6765/scp_reg.h (SCP_CLK_CTRL_BASE block) */
#define SCP_CLK_SW_SEL			0x00
#define SCP_CLK_ENABLE			0x04
#define SCP_SRAM_PDN			0x2c
#define SCP_CLK_CTRL_L1_SRAM_PD		0x80
#define SCP_CLK_CTRL_TCM_TAIL_SRAM_PD	0x94
/* values LK's DISABLE SCP routine writes there (lk.img 0x4801c36a-0x4801c3ae) */
#define LK_OFF_SW_SEL		0x1
#define LK_OFF_CLK_ENABLE	0x0
#define LK_OFF_PD		0xffffffffu

/* cfg offsets, 4.9 scp/mt6765/scp_reg.h */
#define SCP_A_TO_HOST_REG	0x1c
#define SCP_GIPC_IN_REG		0x28
#define SCP_GPR_CM4_A_REBOOT	0x64
#define SCP_A_DEBUG_PC_REG	0xb4
#define SCP_SLEEP_STATUS_REG	0x114
#define SCP_CFG_READ_END	(SCP_SLEEP_STATUS_REG + 4)

/* SRAM: scp_helper.h:26-29 (region info, RTOS start, share buffers), scp_ipi.h:15 */
#define SCP_REGION_INFO_OFFSET	0x400
#define SCP_REGION_INFO_WORDS	7	/* ap_loader_start .. ap_dram_backup_start */
#define SCP_RTOS_START		0x800
#define SHARE_BUF_SIZE		288
#define SCP_RCV_OBJ		(SCP_RTOS_START - SHARE_BUF_SIZE * 2)	/* 0x5c0 */
#define SCP_SEND_OBJ		(SCP_RCV_OBJ + SHARE_BUF_SIZE)		/* 0x6e0 */
#define SCP_SRAM_READ_END	(SCP_SEND_OBJ + 8)	/* id, len of the send object */

/* SCP firmware sensor drivers (scp1 file offsets in the header above) */
#define MC34_ADDR		0x4c
#define MC34_ADDR_ALT		0x6c
#define MC34_REG_HWID		0x18
#define MC34_REG_PCODE		0x3b
#define MC34_HWID_MASK		0x7f
#define STK_ADDR		0x47
#define STK_REG_ID		0x3e
#define MMC_ADDR		0x30
#define MMC_REG_ID		0x39
#define MMC_ID			0x10

#define X652_MAX_BUSES		4

/* Off switch for steps 3 and 4 (the only MMIO), e.g. if a first run hangs there. */
static bool scp_regs = true;
module_param(scp_regs, bool, 0644);
MODULE_PARM_DESC(scp_regs, "read SCP clkctrl (step 3) and, if loaded, cfg/SRAM (step 4)");

struct x652_sensors {
	struct device *dev;
	struct clk *scp_sel;		/* NULL: SCP registers are never read */
	struct mutex lock;
	size_t len;
	char result[4096];
};

static __printf(2, 3) void say(struct x652_sensors *s, const char *fmt, ...)
{
	char line[192];
	va_list ap;

	va_start(ap, fmt);
	vscnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	dev_info(s->dev, "sensors: %s\n", line);
	if (s->len < sizeof(s->result))
		s->len += scnprintf(s->result + s->len, sizeof(s->result) - s->len, "%s\n", line);
}

/* "0x12" or "error -6" */
static const char *val(char *buf, size_t size, int v)
{
	if (v < 0)
		snprintf(buf, size, "error %d", v);
	else
		snprintf(buf, size, "0x%02x", v);
	return buf;
}

/* ------------------------------------------------------------------ step 1: DT */
static void x652_sensors_dt(struct x652_sensors *s, struct device_node *scp)
{
	const char *status = "(none)", *core = "(none)";
	struct reserved_mem *rmem;
	struct device_node *np;
	struct resource res;
	u32 sram = 0;

	of_property_read_string(scp, "status", &status);
	of_property_read_string(scp, "core_1", &core);
	of_property_read_u32(scp, "scp_sramSize", &sram);
	say(s, "dt: scp status %s (%s), core_1 %s, scp_sramSize 0x%x", status,
	    of_device_is_available(scp) ? "available: LK loaded the SCP" :
	    "disabled: LK did not load the SCP", core, sram);

	np = of_find_compatible_node(NULL, NULL, "mediatek,SCP-reserved");
	if (np && !of_address_to_resource(np, 0, &res))
		say(s, "dt: LK mblock SCP-reserved %pR (not mapped)", &res);
	else
		say(s, "dt: no LK mblock SCP-reserved (LK reserves it in load_scp)");
	of_node_put(np);

	np = of_find_compatible_node(NULL, NULL, "mediatek,reserve-memory-scp_share");
	rmem = np ? of_reserved_mem_lookup(np) : NULL;
	if (rmem)
		say(s, "dt: scp_share base %pa size %pa (not mapped)", &rmem->base, &rmem->size);
	else
		say(s, "dt: scp_share %s", np ? "node present, not reserved" : "node absent");
	of_node_put(np);
}

/* ------------------------------------------------------------------ step 2: AP I2C */
static int x652_rd(struct i2c_adapter *adap, u16 addr, u8 reg)
{
	union i2c_smbus_data data;
	int ret;

	ret = i2c_smbus_xfer(adap, addr, 0, I2C_SMBUS_READ, reg, I2C_SMBUS_BYTE_DATA, &data);
	return ret < 0 ? ret : data.byte;
}

static void x652_sensors_bus(struct x652_sensors *s, struct i2c_adapter *adap)
{
	char a[16], b[16];
	u16 addr = MC34_ADDR;
	int hwid, pcode = -ENODEV, id;

	if (!i2c_check_functionality(adap, I2C_FUNC_SMBUS_READ_BYTE_DATA)) {
		say(s, "i2c-%d: no SMBus byte-data read, skipped", adap->nr);
		return;
	}
	hwid = x652_rd(adap, MC34_ADDR, MC34_REG_HWID);
	if (hwid < 0) {
		int alt = x652_rd(adap, MC34_ADDR_ALT, MC34_REG_HWID);

		if (alt >= 0) {
			hwid = alt;
			addr = MC34_ADDR_ALT;
		}
	}
	if (hwid >= 0)
		pcode = x652_rd(adap, addr, MC34_REG_PCODE);
	say(s, "i2c-%d mc3416 0x%02x: reg 0x18 %s%s, reg 0x3b %s", adap->nr, addr,
	    val(a, sizeof(a), hwid),
	    hwid < 0 ? "" : ((hwid & MC34_HWID_MASK) == 0x40 || (hwid & MC34_HWID_MASK) == 0x20) ?
	    " (firmware accepts)" : " (firmware rejects)",
	    hwid < 0 ? "not read" : val(b, sizeof(b), pcode));

	id = x652_rd(adap, STK_ADDR, STK_REG_ID);
	say(s, "i2c-%d stk3337 0x%02x: reg 0x3e %s%s", adap->nr, STK_ADDR, val(a, sizeof(a), id),
	    id < 0 ? "" : " (answers; the firmware checks no value)");

	id = x652_rd(adap, MMC_ADDR, MMC_REG_ID);
	say(s, "i2c-%d mmc5603 0x%02x: reg 0x39 %s%s", adap->nr, MMC_ADDR, val(a, sizeof(a), id),
	    id < 0 ? "" : id == MMC_ID ? " (firmware accepts)" : " (firmware rejects)");
}

static void x652_sensors_i2c(struct x652_sensors *s)
{
	struct device_node *np = s->dev->of_node;
	int i, n = of_count_phandle_with_args(np, "x652,ap-i2c-buses", NULL);

	if (n <= 0) {
		say(s, "i2c: no x652,ap-i2c-buses");
		return;
	}
	for (i = 0; i < n && i < X652_MAX_BUSES; i++) {
		struct device_node *bus = of_parse_phandle(np, "x652,ap-i2c-buses", i);
		struct i2c_adapter *adap = bus ? of_get_i2c_adapter_by_node(bus) : NULL;

		if (adap) {
			x652_sensors_bus(s, adap);
			i2c_put_adapter(adap);
		} else {
			say(s, "i2c: %pOF has no adapter", bus);
		}
		of_node_put(bus);
	}
}

/* ------------------------------------------------------------------ steps 3 and 4: SCP */
static void x652_sensors_scp_loaded(struct x652_sensors *s, struct device_node *scp)
{
	struct resource res;
	void __iomem *cfg, *sram = NULL;
	u32 ri[SCP_REGION_INFO_WORDS];
	int i;

	if (of_address_to_resource(scp, SCP_REG_CFG, &res) || resource_size(&res) < SCP_CFG_READ_END) {
		say(s, "scp cfg: no reg %d", SCP_REG_CFG);
		return;
	}
	cfg = ioremap(res.start, SCP_CFG_READ_END);
	if (of_address_to_resource(scp, SCP_REG_SRAM, &res) || resource_size(&res) < SCP_SRAM_READ_END) {
		say(s, "scp sram: no reg %d", SCP_REG_SRAM);
		goto out_cfg;
	}
	sram = ioremap(res.start, SCP_SRAM_READ_END);
	if (!cfg || !sram) {
		say(s, "scp cfg/sram: ioremap failed");
		goto out_sram;
	}
	say(s, "scp cfg: to_host 0x%08x gipc_in 0x%08x reboot 0x%08x pc 0x%08x sleep 0x%08x",
	    readl(cfg + SCP_A_TO_HOST_REG), readl(cfg + SCP_GIPC_IN_REG),
	    readl(cfg + SCP_GPR_CM4_A_REBOOT), readl(cfg + SCP_A_DEBUG_PC_REG),
	    readl(cfg + SCP_SLEEP_STATUS_REG));
	for (i = 0; i < SCP_REGION_INFO_WORDS; i++)
		ri[i] = readl(sram + SCP_REGION_INFO_OFFSET + 4 * i);
	say(s, "scp region info: loader 0x%08x+0x%x firmware 0x%08x+0x%x dram 0x%08x+0x%x backup 0x%08x",
	    ri[0], ri[1], ri[2], ri[3], ri[4], ri[5], ri[6]);
	say(s, "scp ipi: rcv id %u len %u, send id %u len %u",
	    readl(sram + SCP_RCV_OBJ), readl(sram + SCP_RCV_OBJ + 4),
	    readl(sram + SCP_SEND_OBJ), readl(sram + SCP_SEND_OBJ + 4));
out_sram:
	if (sram)
		iounmap(sram);
out_cfg:
	if (cfg)
		iounmap(cfg);
}

static void x652_sensors_scp(struct x652_sensors *s, struct device_node *scp)
{
	struct resource res;
	void __iomem *clk;
	u32 sw, en, pdn, l1, tail;
	bool lk_off;
	int ret;

	if (!scp_regs) {
		say(s, "scp: registers not read (scp_regs=0)");
		return;
	}
	if (!s->scp_sel) {
		say(s, "scp: no scp_sel clock, SCP registers not read");
		return;
	}
	if (of_address_to_resource(scp, SCP_REG_CLKCTRL, &res) ||
	    resource_size(&res) < SCP_CLK_CTRL_TCM_TAIL_SRAM_PD + 4) {
		say(s, "scp: no clkctrl reg %d", SCP_REG_CLKCTRL);
		return;
	}
	clk = ioremap(res.start, SCP_CLK_CTRL_TCM_TAIL_SRAM_PD + 4);
	if (!clk) {
		say(s, "scp: clkctrl ioremap failed");
		return;
	}
	ret = clk_prepare_enable(s->scp_sel);
	if (ret) {
		say(s, "scp: scp_sel enable %d, SCP registers not read", ret);
		iounmap(clk);
		return;
	}
	sw = readl(clk + SCP_CLK_SW_SEL);
	en = readl(clk + SCP_CLK_ENABLE);
	pdn = readl(clk + SCP_SRAM_PDN);
	l1 = readl(clk + SCP_CLK_CTRL_L1_SRAM_PD);
	tail = readl(clk + SCP_CLK_CTRL_TCM_TAIL_SRAM_PD);
	lk_off = sw == LK_OFF_SW_SEL && en == LK_OFF_CLK_ENABLE && pdn == LK_OFF_PD &&
		 l1 == LK_OFF_PD && tail == LK_OFF_PD;
	say(s, "scp clkctrl %pa: sw_sel 0x%x enable 0x%x sram_pdn 0x%08x l1_pd 0x%08x tail_pd 0x%08x (%s)",
	    &res.start, sw, en, pdn, l1, tail,
	    lk_off ? "the LK DISABLE SCP values" : "not the LK DISABLE SCP values");

	if (of_device_is_available(scp) && en != LK_OFF_CLK_ENABLE && pdn != LK_OFF_PD)
		x652_sensors_scp_loaded(s, scp);
	else
		say(s, "scp cfg/sram: not read (SCP not loaded, clock off or SRAM powered down)");
	clk_disable_unprepare(s->scp_sel);
	iounmap(clk);
}

static void x652_sensors_identify(struct x652_sensors *s)
{
	struct device_node *scp = of_find_compatible_node(NULL, NULL, "mediatek,scp");

	s->len = 0;
	s->result[0] = '\0';
	if (!scp) {
		say(s, "dt: no mediatek,scp node");
		x652_sensors_i2c(s);
		return;
	}
	x652_sensors_dt(s, scp);
	x652_sensors_i2c(s);
	x652_sensors_scp(s, scp);
	of_node_put(scp);
}

static ssize_t identify_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t n)
{
	struct x652_sensors *s = dev_get_drvdata(dev);

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&s->lock);
	x652_sensors_identify(s);
	mutex_unlock(&s->lock);
	return n;
}
static DEVICE_ATTR_WO(identify);

static ssize_t result_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct x652_sensors *s = dev_get_drvdata(dev);
	ssize_t n;

	mutex_lock(&s->lock);
	n = sysfs_emit(buf, "%s", s->len ? s->result : "not run\n");
	mutex_unlock(&s->lock);
	return n;
}
static DEVICE_ATTR_RO(result);

static struct attribute *x652_sensors_attrs[] = {
	&dev_attr_identify.attr,
	&dev_attr_result.attr,
	NULL
};
ATTRIBUTE_GROUPS(x652_sensors);

static int x652_sensors_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct x652_sensors *s;
	struct clk *clk;

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->dev = dev;
	mutex_init(&s->lock);
	/* Looked up only; enabled during step 3 and disabled again. */
	clk = devm_clk_get(dev, "scp_sel");
	if (IS_ERR(clk)) {
		if (PTR_ERR(clk) == -EPROBE_DEFER)
			return -EPROBE_DEFER;
		dev_warn(dev, "sensors: no scp_sel clock (%ld): SCP registers will not be read\n",
			 PTR_ERR(clk));
		clk = NULL;
	}
	s->scp_sel = clk;
	platform_set_drvdata(pdev, s);
	dev_info(dev, "sensors: ready; write 1 to identify (read-only SCP and sensor report)\n");
	return 0;
}

static const struct of_device_id x652_sensors_match[] = {
	{ .compatible = "x652,sensor-probe" },
	{ }
};
MODULE_DEVICE_TABLE(of, x652_sensors_match);

static struct platform_driver x652_sensors_driver = {
	.driver = {
		.name = "x652-sensor-probe",
		.of_match_table = x652_sensors_match,
		.dev_groups = x652_sensors_groups,
	},
	.probe = x652_sensors_probe,
};
module_platform_driver(x652_sensors_driver);

MODULE_DESCRIPTION("X652 sensors stage 1: read-only SCP state and sensor chip-ID report");
MODULE_LICENSE("GPL");
