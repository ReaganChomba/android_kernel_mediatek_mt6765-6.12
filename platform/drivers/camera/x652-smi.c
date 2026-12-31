// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 SMI: power, clocks and the 4.9 golden settings of SMI common, LARB2 (IMGSYS) and LARB3
 * (CAMSYS), plus the 4.9 /dev/MTK_SMI bandwidth-scenario device that libbwc.so opens.
 *
 * 4.9 = the working X652 4.9 tree:
 *   drivers/memory/mtk-smi.c            CONFIG_MTK_SMI_EXT clock handling (:82-318)
 *   drivers/misc/mediatek/smi/smi_legacy.c   bus enable, golden config, BWC ioctls
 *   drivers/misc/mediatek/smi/smi_config_mt6765.h   the MT6765 values below
 *   drivers/misc/mediatek/smi/smi_reg.h  register offsets
 *   drivers/misc/mediatek/include/mt-plat/mtk_smi.h   ioctl ABI
 *
 * Power. 4.9 turns a larb on with its MTCMOS pseudo clock (clks[0], "mtcmos-isp" /
 * "mtcmos-cam") and then clks[1..] (mtk-smi.c:100-130); after every MTCMOS on it writes the
 * basic and scenario pairs and the NON_SEC_CON command-group / throttle bits
 * (smi_legacy.c:372-393). 6.12 has the MTCMOS as scpsys power domains, so here a larb is a
 * runtime-PM device in its domain (ISP / CAM, pinned mt6765.dts smi_larb2/3) and its runtime
 * resume does the clocks and the same register writes. The pinned isp_4_c driver links imgsys
 * to both larbs with DL_FLAG_PM_RUNTIME (camera_isp_4_c.c ISP_add_device_link), so its
 * pm_runtime_get_sync() powers them through this driver, the 4.9 order: common, larb, ISP.
 *
 * Clocks, in the 4.9 order (stock DT smi_larb2/3, smi_common clock-names, skipping mtcmos):
 *   common  CLK_MM_SMI_COMM0, CLK_MM_SMI_COMM1, CLK_MM_SMI_COMMON  (mtk-smi.c:176-180: 4 clks)
 *           = 6.12 names "apb", "smi", "gals0"
 *   larb2   CLK_MM_SMI_IMG, CLK_IMG_LARB2  = "apb", "smi"
 *   larb3   CLK_MM_SMI_CAM, CLK_CAM_LARB3  = "apb", "smi"
 *
 * The common is in the DIS domain, which also feeds the running display (x652-display holds
 * no power domain). The common is therefore resumed at probe and kept active while this module
 * is loaded, so that this driver never lets genpd consider DIS idle.
 *
 * M4U: none. NON_SEC_CON bit 0 is the per-port MMU enable (4.9 m4u/mt6765/m4u_reg.h
 * F_SMI_MMU_EN), written only by the M4U driver (_m4u_config_port, m4u_hw.c:1082). The
 * hardware comes out of power-on with it set on every port, so after each power-on this
 * driver clears it, as 4.9 _m4u_config_port(virt = 0) would, and logs the result.
 * Larb registers are read only inside runtime resume or with the larb held active.
 *
 * MMDVFS: 4.9 notifies mmdvfs on each scenario and serves MTK_IOC_MMDVFS_CMD through the
 * legacy mmdvfs_mgr_v3 (smi/Makefile mt6765: -DMMDVFS_HOOK; SMI_PARAM_DISABLE_MMDVFS is 0 in
 * mmdvfs_mgr.h:21, so smi_legacy.c:842-862 calls mmdvfs_handle_cmd()). That legacy manager is
 * not reproduced: the command returns -EACCES (the smi_legacy.c:847-849 answer for a disabled
 * mmdvfs) and libbwc only logs it ("MTK_IOC_MMDVFS_CMD failed", the HAL goes on to configure
 * P1). Scenarios only switch the SMI register settings. The camera clock steps that the ISP and
 * seninf ask for (4.9 mmdvfs_pmqos PM_QOS_CAM_FREQ) are below (x652_mmdvfs_*), exported to
 * x652-isp and x652-imgsensor.
 */
#include <linux/cdev.h>
#include <linux/clk.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

/* smi_reg.h */
#define SMI_LARB_STAT			0x0
#define SMI_LARB_CMD_THRT_CON		0x24
#define SMI_LARB_SW_FLAG		0x40
#define SMI_LARB_SPM_ULTRA_MASK		0x80
#define SMI_LARB_OSTDL_PORT(p)		(0x200 + ((p) << 2))
#define SMI_LARB_NON_SEC_CON(p)		(0x380 + ((p) << 2))
#define SMI_L1LEN			0x100
#define SMI_L1ARB(m)			(0x104 + ((m) << 2))
#define SMI_BUS_SEL			0x220
#define SMI_WRR_REG0			0x228
#define SMI_DCM				0x300
#define SMI_Mx_RWULTRA_WRRy(x, rw, y)	(0x308 + (((x) - 1) << 4) + ((rw) << 3) + ((y) << 2))
#define SMI_DUMMY			0x444

/* mtk_smi.h */
enum { SMI_BWC_SCEN_NORMAL, SMI_BWC_SCEN_CNT = 19 };

struct MTK_SMI_BWC_CONFIG {
	int scenario;
	int b_on_off;
};

struct MTK_SMI_BWC_INFO_SET {
	int property;
	int value1;
	int value2;
};

struct MTK_SMI_BWC_MM_INFO {
	unsigned int flag;
	int concurrent_profile;
	int sensor_size[2];
	int video_record_size[2];
	int display_size[2];
	int tv_out_size[2];
	int fps;
	int video_encode_codec;
	int video_decode_codec;
	int hw_ovl_limit;
};

struct MTK_MMDVFS_CMD {
	unsigned int type;
	int scen;
	unsigned int sensor_size, sensor_fps, camera_mode, boost_disable, ddr_type, step;
	unsigned int venc_size, preview_size, ret;
};

/* Every member is an int, so the 32-bit layouts and ioctl numbers are the same. */
#define MTK_IOC_SMI_BWC_CONFIG		_IOW('O', 24, struct MTK_SMI_BWC_CONFIG)
#define MTK_IOC_SMI_BWC_INFO_SET	_IOWR('O', 28, struct MTK_SMI_BWC_INFO_SET)
#define MTK_IOC_SMI_BWC_INFO_GET	_IOWR('O', 29, struct MTK_SMI_BWC_MM_INFO)
#define MTK_IOC_SMI_DUMP_LARB		_IOWR('O', 66, unsigned int)
#define MTK_IOC_SMI_DUMP_COMMON		_IOWR('O', 67, unsigned int)
#define MTK_IOC_MMDVFS_CMD		_IOW('O', 88, struct MTK_MMDVFS_CMD)

/* smi_config_mt6765.h */
#define SMI_SCEN_NUM	2	/* init, icfp */
#define SMI_ESL_INIT	0
#define SMI_ESL_ICFP	1

static const u8 smi_scen_map[SMI_BWC_SCEN_CNT] = {
	SMI_ESL_INIT, SMI_ESL_INIT, SMI_ESL_INIT, SMI_ESL_INIT, SMI_ESL_INIT,
	SMI_ESL_INIT, SMI_ESL_INIT, SMI_ESL_INIT, SMI_ESL_INIT, SMI_ESL_INIT,
	SMI_ESL_INIT, SMI_ESL_INIT, SMI_ESL_INIT, SMI_ESL_INIT, SMI_ESL_INIT,
	SMI_ESL_ICFP, SMI_ESL_ICFP, SMI_ESL_ICFP, SMI_ESL_INIT
};

struct x652_smi_pair {
	u16 offset;
	u32 value;
};

static const struct x652_smi_pair comm_config[] = {
	{ SMI_L1LEN, 0xb }, { SMI_WRR_REG0, 0x30c30c }, { SMI_DCM, 0x4fd },
	{ SMI_Mx_RWULTRA_WRRy(1, 0, 0), 0x30c30c }, { SMI_Mx_RWULTRA_WRRy(1, 1, 0), 0x30c30c },
	{ SMI_Mx_RWULTRA_WRRy(2, 0, 0), 0x30c30c }, { SMI_Mx_RWULTRA_WRRy(2, 1, 0), 0x30c30c },
	{ SMI_DUMMY, 0x1 },
};
static const struct x652_smi_pair comm_scen[SMI_SCEN_NUM][5] = {
	{ { SMI_L1ARB(0), 0x1ba5 }, { SMI_L1ARB(1), 0x1000 }, { SMI_L1ARB(2), 0x15d3 },
	  { SMI_L1ARB(3), 0x1000 }, { SMI_BUS_SEL, 0x4 } },
	{ { SMI_L1ARB(0), 0x1327 }, { SMI_L1ARB(1), 0x119e }, { SMI_L1ARB(2), 0x1241 },
	  { SMI_L1ARB(3), 0x12e6 }, { SMI_BUS_SEL, 0x44 } },
};

static const struct x652_smi_pair larb2_config[] = {
	{ SMI_LARB_CMD_THRT_CON, 0x370223 }, { SMI_LARB_SW_FLAG, 0x1 },
	{ SMI_LARB_SPM_ULTRA_MASK, 0xffffc000 },
};
static const struct x652_smi_pair larb3_config[] = {
	{ SMI_LARB_CMD_THRT_CON, 0x370223 }, { SMI_LARB_SW_FLAG, 0x1 },
};

/* OSTDL per port: [scenario][port] */
static const u8 larb2_ostdl[SMI_SCEN_NUM][12] = {
	{ 0xc, 0x1, 0x4, 0x4, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1 },
	{ 0x6, 0x1, 0x2, 0x3, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1 },
};
static const u8 larb3_ostdl[SMI_SCEN_NUM][21] = {
	{ 0x16, 0x14, 0x2, 0x2, 0x2, 0x2, 0x4, 0x2, 0x2, 0x2, 0x2, 0x2, 0x4, 0x4, 0x4, 0x2,
	  0x2, 0x2, 0x2, 0x2, 0x2 },
	{ 0x14, 0x6, 0x2, 0x2, 0x2, 0x2, 0x4, 0x2, 0x2, 0x2, 0x2, 0x2, 0x4, 0x4, 0x4, 0x2,
	  0x2, 0x2, 0x2, 0x2, 0x2 },
};

struct x652_larb_desc {
	unsigned int id, ports;
	const struct x652_smi_pair *config;
	unsigned int nr_config;
	const u8 *ostdl;		/* [SMI_SCEN_NUM][ports] */
	unsigned int bw_thrt[2];	/* smi_larb_bw_thrt_en_port: ports [a, b) get bit 3 */
};

static const struct x652_larb_desc larb2_desc = {
	2, 12, larb2_config, ARRAY_SIZE(larb2_config), &larb2_ostdl[0][0], { 0, 12 },
};
static const struct x652_larb_desc larb3_desc = {
	3, 21, larb3_config, ARRAY_SIZE(larb3_config), &larb3_ostdl[0][0], { 0, 0 },
};

static bool common_golden = true;
module_param(common_golden, bool, 0444);
MODULE_PARM_DESC(common_golden, "write the 4.9 SMI common settings at probe (4.9 does at boot)");

struct x652_larb {
	struct device *dev;
	const struct x652_larb_desc *desc;
	void __iomem *base;
	struct clk_bulk_data clks[2];
	struct device_link *link;
};

static struct {
	struct mutex lock;		/* scenario table, register writes */
	struct device *common;
	void __iomem *common_base;
	struct clk_bulk_data common_clks[3];
	struct x652_larb *larb[4];
	int table[SMI_BWC_SCEN_CNT];
	int scen;
	struct MTK_SMI_BWC_MM_INFO info;
	dev_t devno;
	struct cdev cdev;
	struct class *class;
} smi = {
	.lock = __MUTEX_INITIALIZER(smi.lock),
	.info = { .hw_ovl_limit = 1920 * 1080 * 7 },	/* SF_HWC_PIXEL_MAX_NORMAL */
};

static void x652_write_pairs(void __iomem *base, const struct x652_smi_pair *p, unsigned int n)
{
	while (n--) {
		writel(p->value, base + p->offset);
		p++;
	}
}

static void x652_common_scen(int scen)
{
	x652_write_pairs(smi.common_base, comm_scen[scen], ARRAY_SIZE(comm_scen[scen]));
}

static void x652_larb_scen(struct x652_larb *l, int scen)
{
	const struct x652_larb_desc *d = l->desc;
	unsigned int p;

	for (p = 0; p < d->ports; p++)
		writel(d->ostdl[scen * d->ports + p], l->base + SMI_LARB_OSTDL_PORT(p));
}

/* smi_clk_subsys_after_on() for one larb, with its clocks on. */
static void x652_larb_golden(struct x652_larb *l)
{
	const struct x652_larb_desc *d = l->desc;
	unsigned int p, mmu = 0;

	x652_write_pairs(l->base, d->config, d->nr_config);
	x652_larb_scen(l, smi_scen_map[smi.scen]);
	for (p = d->bw_thrt[0]; p < d->bw_thrt[1]; p++)
		writel(readl(l->base + SMI_LARB_NON_SEC_CON(p)) | 0x8, l->base + SMI_LARB_NON_SEC_CON(p));
	/*
	 * Physical mode: 4.9 _m4u_config_port(virt = 0) clears F_SMI_MMU_EN (NON_SEC_CON bit 0,
	 * m4u/mt6765/m4u_reg.h) per port. The larbs come out of power-on with it set (device
	 * run 2026-12-31 20:01: larb2 0xfff, larb3 0x1fffff), and with no M4U every camera DMA
	 * then fails (CQ_CODE/CQ_APB/DMA_ERR, LSCI DMA error, no P1 done, seninf overrun).
	 */
	for (p = 0; p < d->ports; p++) {
		u32 v = readl(l->base + SMI_LARB_NON_SEC_CON(p));

		if (v & BIT(0)) {
			mmu |= BIT(p);
			writel(v & ~BIT(0), l->base + SMI_LARB_NON_SEC_CON(p));
		}
	}
	if (mmu)
		dev_info(l->dev, "larb%u on: MMU bit was set on ports %#x, cleared\n", d->id, mmu);
	for (p = 0, mmu = 0; p < d->ports; p++)
		if (readl(l->base + SMI_LARB_NON_SEC_CON(p)) & BIT(0))
			mmu |= BIT(p);
	if (mmu)
		dev_warn(l->dev, "larb%u on: MMU bit still set on ports %#x\n", d->id, mmu);
	else
		dev_info(l->dev, "larb%u on: all %u ports physical (NON_SEC_CON bit0 = 0), stat %#x\n",
			 d->id, d->ports, readl(l->base + SMI_LARB_STAT));
}

static int x652_larb_resume(struct device *dev)
{
	struct x652_larb *l = dev_get_drvdata(dev);
	int ret = clk_bulk_prepare_enable(ARRAY_SIZE(l->clks), l->clks);

	if (ret)
		return ret;
	mutex_lock(&smi.lock);
	x652_larb_golden(l);
	mutex_unlock(&smi.lock);
	return 0;
}

static int x652_larb_suspend(struct device *dev)
{
	struct x652_larb *l = dev_get_drvdata(dev);
	u32 stat = readl(l->base + SMI_LARB_STAT);

	if (stat)	/* smi_bus_disable_unprepare(): warn, then turn off anyway */
		dev_warn(dev, "larb%u off while busy %#x\n", l->desc->id, stat);
	clk_bulk_disable_unprepare(ARRAY_SIZE(l->clks), l->clks);
	return 0;
}

static const struct dev_pm_ops x652_larb_pm = {
	SET_RUNTIME_PM_OPS(x652_larb_suspend, x652_larb_resume, NULL)
};

static int x652_larb_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	const struct x652_larb_desc *desc = device_get_match_data(dev);
	struct x652_larb *l;
	u32 id;
	int ret;

	if (of_property_read_u32(dev->of_node, "mediatek,larb-id", &id) || id != desc->id)
		return dev_err_probe(dev, -EINVAL, "mediatek,larb-id is not %u\n", desc->id);
	if (!smi.common)
		return dev_err_probe(dev, -EPROBE_DEFER, "SMI common not bound yet\n");
	l = devm_kzalloc(dev, sizeof(*l), GFP_KERNEL);
	if (!l)
		return -ENOMEM;
	l->dev = dev;
	l->desc = desc;
	l->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(l->base))
		return PTR_ERR(l->base);
	l->clks[0].id = "apb";
	l->clks[1].id = "smi";
	ret = devm_clk_bulk_get(dev, ARRAY_SIZE(l->clks), l->clks);
	if (ret)
		return dev_err_probe(dev, ret, "clocks\n");
	l->link = device_link_add(dev, smi.common, DL_FLAG_PM_RUNTIME | DL_FLAG_STATELESS);
	if (!l->link)
		return dev_err_probe(dev, -EINVAL, "no link to the SMI common\n");
	platform_set_drvdata(pdev, l);
	pm_runtime_enable(dev);
	mutex_lock(&smi.lock);
	smi.larb[desc->id] = l;
	mutex_unlock(&smi.lock);
	dev_info(dev, "larb%u ready (runtime PM; powered by its users)\n", desc->id);
	return 0;
}

static void x652_larb_remove(struct platform_device *pdev)
{
	struct x652_larb *l = platform_get_drvdata(pdev);

	mutex_lock(&smi.lock);
	smi.larb[l->desc->id] = NULL;
	mutex_unlock(&smi.lock);
	pm_runtime_disable(&pdev->dev);
	device_link_del(l->link);
}

static const struct of_device_id x652_larb_of_match[] = {
	{ .compatible = "mediatek,smi_larb2", .data = &larb2_desc },
	{ .compatible = "mediatek,smi_larb3", .data = &larb3_desc },
	{ }
};

static struct platform_driver x652_larb_driver = {
	.driver = {
		.name = "x652-smi-larb",
		.of_match_table = x652_larb_of_match,
		.pm = &x652_larb_pm,
	},
	.probe = x652_larb_probe,
	.remove = x652_larb_remove,
};

static int x652_common_resume(struct device *dev)
{
	return clk_bulk_prepare_enable(ARRAY_SIZE(smi.common_clks), smi.common_clks);
}

static int x652_common_suspend(struct device *dev)
{
	clk_bulk_disable_unprepare(ARRAY_SIZE(smi.common_clks), smi.common_clks);
	return 0;
}

static const struct dev_pm_ops x652_common_pm = {
	SET_RUNTIME_PM_OPS(x652_common_suspend, x652_common_resume, NULL)
};

/* smi_bwc_config(), without the mmdvfs notifications. */
static int x652_bwc_config(const struct MTK_SMI_BWC_CONFIG *cfg)
{
	int i, prev;

	if (cfg->scenario < 0 || cfg->scenario >= SMI_BWC_SCEN_CNT)
		return -EINVAL;
	mutex_lock(&smi.lock);
	if (!cfg->b_on_off) {
		if (smi.table[cfg->scenario] > 0)
			smi.table[cfg->scenario]--;
	} else {
		smi.table[cfg->scenario]++;
	}
	for (i = SMI_BWC_SCEN_CNT - 1; i >= 0; i--)
		if (smi.table[i])
			break;
	prev = smi.scen;
	smi.scen = i > 0 ? i : 0;
	if (smi_scen_map[smi.scen] != smi_scen_map[prev]) {
		int scen = smi_scen_map[smi.scen];

		x652_common_scen(scen);
		for (i = 0; i < ARRAY_SIZE(smi.larb); i++) {
			struct x652_larb *l = smi.larb[i];

			/* mtk_smi_config_set() skips a larb without power */
			if (l && pm_runtime_get_if_active(l->dev) > 0) {
				x652_larb_scen(l, scen);
				pm_runtime_put(l->dev);
			}
		}
		pr_info("x652-smi: scenario %d %s, now %d (settings %s)\n", cfg->scenario,
			cfg->b_on_off ? "on" : "off", smi.scen, scen ? "icfp" : "init");
	}
	mutex_unlock(&smi.lock);
	return 0;
}

/* smi_bwc_info_set() */
static void x652_bwc_info_set(const struct MTK_SMI_BWC_INFO_SET *s)
{
	struct MTK_SMI_BWC_MM_INFO *m = &smi.info;

	mutex_lock(&smi.lock);
	switch (s->property) {
	case 0: m->concurrent_profile = s->value1; break;
	case 1: m->sensor_size[0] = s->value1; m->sensor_size[1] = s->value2; break;
	case 2: m->video_record_size[0] = s->value1; m->video_record_size[1] = s->value2; break;
	case 3: m->display_size[0] = s->value1; m->display_size[1] = s->value2; break;
	case 4: m->tv_out_size[0] = s->value1; m->tv_out_size[1] = s->value2; break;
	case 5: m->fps = s->value1; break;
	case 6: m->video_encode_codec = s->value1; break;
	case 7: m->video_decode_codec = s->value1; break;
	default: break;
	}
	mutex_unlock(&smi.lock);
}

static long x652_smi_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	void __user *up = (void __user *)arg;

	switch (cmd) {
	case MTK_IOC_SMI_BWC_CONFIG: {
		struct MTK_SMI_BWC_CONFIG cfg;

		if (copy_from_user(&cfg, up, sizeof(cfg)))
			return -EFAULT;
		return x652_bwc_config(&cfg);
	}
	case MTK_IOC_SMI_BWC_INFO_SET: {
		struct MTK_SMI_BWC_INFO_SET set;

		if (copy_from_user(&set, up, sizeof(set)))
			return -EFAULT;
		x652_bwc_info_set(&set);
		return 0;
	}
	case MTK_IOC_SMI_BWC_INFO_GET: {
		struct MTK_SMI_BWC_MM_INFO info;

		mutex_lock(&smi.lock);
		info = smi.info;
		mutex_unlock(&smi.lock);
		return copy_to_user(up, &info, sizeof(info)) ? -EFAULT : 0;
	}
	case MTK_IOC_SMI_DUMP_COMMON:
	case MTK_IOC_SMI_DUMP_LARB:
		return 0;
	case MTK_IOC_MMDVFS_CMD:
		return -EACCES;
	default:
		return -ENOIOCTLCMD;
	}
}

static const struct file_operations x652_smi_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = x652_smi_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static int x652_common_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device *node;
	int ret;

	smi.common_base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(smi.common_base))
		return PTR_ERR(smi.common_base);
	smi.common_clks[0].id = "apb";
	smi.common_clks[1].id = "smi";
	smi.common_clks[2].id = "gals0";
	ret = devm_clk_bulk_get(dev, ARRAY_SIZE(smi.common_clks), smi.common_clks);
	if (ret)
		return dev_err_probe(dev, ret, "clocks\n");
	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;
	ret = pm_runtime_resume_and_get(dev);	/* held until remove: DIS feeds the display */
	if (ret)
		return dev_err_probe(dev, ret, "power on\n");
	if (common_golden) {	/* smi_register(): COMMON is in smi_mm_clk_first */
		x652_write_pairs(smi.common_base, comm_config, ARRAY_SIZE(comm_config));
		x652_common_scen(smi_scen_map[smi.scen]);
	}

	ret = alloc_chrdev_region(&smi.devno, 0, 1, "MTK_SMI");
	if (ret)
		goto put;
	cdev_init(&smi.cdev, &x652_smi_fops);
	ret = cdev_add(&smi.cdev, smi.devno, 1);
	if (ret)
		goto region;
	smi.class = class_create("MTK_SMI");
	if (IS_ERR(smi.class)) {
		ret = PTR_ERR(smi.class);
		goto cdev;
	}
	node = device_create(smi.class, NULL, smi.devno, NULL, "MTK_SMI");
	if (IS_ERR(node)) {
		ret = PTR_ERR(node);
		goto class;
	}
	mutex_lock(&smi.lock);
	smi.common = dev;
	mutex_unlock(&smi.lock);
	dev_info(dev, "SMI common on (golden %s, L1ARB0 %#x, BUS_SEL %#x); /dev/MTK_SMI ready\n",
		 common_golden ? "written" : "left", readl(smi.common_base + SMI_L1ARB(0)),
		 readl(smi.common_base + SMI_BUS_SEL));
	return 0;
class:
	class_destroy(smi.class);
cdev:
	cdev_del(&smi.cdev);
region:
	unregister_chrdev_region(smi.devno, 1);
put:
	pm_runtime_put_sync(dev);
	return ret;
}

static void x652_common_remove(struct platform_device *pdev)
{
	device_destroy(smi.class, smi.devno);
	class_destroy(smi.class);
	cdev_del(&smi.cdev);
	unregister_chrdev_region(smi.devno, 1);
	mutex_lock(&smi.lock);
	smi.common = NULL;
	mutex_unlock(&smi.lock);
	pm_runtime_put_sync(&pdev->dev);
}

static const struct of_device_id x652_common_of_match[] = {
	{ .compatible = "mediatek,mt6765-smi-common" },
	{ }
};

static struct platform_driver x652_common_driver = {
	.driver = {
		.name = "x652-smi-common",
		.of_match_table = x652_common_of_match,
		.pm = &x652_common_pm,
		.suppress_bind_attrs = true,
	},
	.probe = x652_common_probe,
	.remove = x652_common_remove,
};

/*
 * ---- Camera MMDVFS: the 4.9 PM_QOS_CAM_FREQ class --------------------------------------------
 *
 * 4.9 (drivers/misc/mediatek/smi/mmdvfs_pmqos.c) reads the mm clock steps from the DT node
 * mmdvfs_pmqos (stock mt6765.dts: mm_step0 457 MHz mux source mmpll_ck, mm_step1 312
 * univpll1_d2, mm_step2 228 mmpll_d2, vopp_steps <0 1 3>; cam_freq = mm_step0..2). The camera
 * ISP (camera_isp.c ISP_DFS_CTRL/UPDATE, isp:8081-8121) and seninf (imgsensor_clk.c
 * DFS_CTRL_ENABLE/UPDATE/RELEASE, 4.9:70-98) each hold one PM_QOS_CAM_FREQ request (PM_QOS_MAX,
 * default 0, kernel/power/qos.c:204-212). On a change, mm_freq_notify() picks the lowest step
 * whose frequency is >= the request (mmdvfs_pmqos.c:329-355), update_step() takes the highest
 * step of all classes, raises vcore before the clock and lowers it after (:274-322), and the
 * clock change is clk_set_parent(mm_sel, source) with the mux enabled (:153-183).
 * ISP_GET_SUPPORTED_ISP_CLOCKS and DFS_SUPPORTED_ISP_CLOCKS report the steps in step order,
 * highest first, count = step_size (mmdvfs_qos_get_freq_steps, :357-382): "clklevelcnt:3" in
 * the stock 4.9 seninf log of this phone.
 *
 * 6.12: the pinned mt6765.dts has the same steps as node mediatek,mmdvfs: operating-points-v2
 * opp_table_mm (228/312/457 MHz at 650/700/800 mV), mediatek,mux-mm = TOP_MMPLL_D2,
 * TOP_UNIVPLL1_D2, TOP_MMPLL in the same order, clocks "mm" (mm_sel) and those three,
 * dvfsrc-vcore-supply. There is no 6.12 mmdvfs driver for it in the X652 closure, so this
 * module implements the camera class with those values: step i = opp (n-1-i). The display has
 * no vote on 6.12 and runs on the boot parent of mm_sel (syspll1_d2, 273 MHz); without any
 * camera request the boot parent and an unconstrained vcore vote are restored, which is the
 * state before the first request (4.9 would go to its lowest step instead; the 4.9 display
 * kept a request of its own). The voltage is requested from dvfsrc-vcore before the clock is
 * raised. Without the regulator, the clocks or the table nothing is switched and
 * x652_mmdvfs_cam_steps() fails, so the callers keep their previous single-rate answer.
 */
#define X652_MMDVFS_MAX_STEP	6	/* 4.9 MAX_FREQ_STEP */

enum { X652_MMDVFS_CAM_ISP, X652_MMDVFS_CAM_SENINF, X652_MMDVFS_CAM_USERS };

/* exported to x652-isp and x652-imgsensor, which declare the same prototypes */
int x652_mmdvfs_cam_request(unsigned int user, bool on);
int x652_mmdvfs_cam_update(unsigned int user, u32 mhz);
int x652_mmdvfs_cam_steps(u64 *mhz, u32 max, u32 *count);
u32 x652_mmdvfs_cam_freq(void);

static struct {
	struct mutex lock;
	bool ready;
	u32 steps;			/* 4.9 step_size */
	u64 mhz[X652_MMDVFS_MAX_STEP];	/* step 0 = highest */
	int uv[X652_MMDVFS_MAX_STEP];
	struct clk *src[X652_MMDVFS_MAX_STEP];
	struct clk *mux, *boot_parent;
	struct regulator *vcore;
	struct device *dev;		/* the unbound mediatek,mmdvfs platform device */
	bool active[X652_MMDVFS_CAM_USERS];
	u32 req[X652_MMDVFS_CAM_USERS];	/* MHz, 0 = PM_QOS_MM_FREQ_DEFAULT_VALUE */
	int step;			/* applied step, -1 = none (boot state) */
	bool mux_held;
} mmdvfs = {
	.lock = __MUTEX_INITIALIZER(mmdvfs.lock),
	.step = -1,
};

/* mm_freq_notify(): the lowest step that still covers the request */
static int x652_mmdvfs_step_of(u32 mhz)
{
	int step = mmdvfs.steps - 1;

	if (!mhz)
		return -1;
	for (; step >= 1; step--)
		if (mhz <= mmdvfs.mhz[step])
			break;
	return step;
}

static void x652_mmdvfs_apply_locked(void)
{
	int i, s, step = -1, old = mmdvfs.step, ret;

	for (i = 0; i < X652_MMDVFS_CAM_USERS; i++) {
		if (!mmdvfs.active[i])
			continue;
		s = x652_mmdvfs_step_of(mmdvfs.req[i]);
		if (s >= 0 && (step < 0 || s < step))
			step = s;
	}
	if (step == old)
		return;

	if (step >= 0 && (old < 0 || step < old)) {
		/* higher frequency: voltage first */
		ret = regulator_set_voltage(mmdvfs.vcore, mmdvfs.uv[step], INT_MAX);
		if (ret) {
			pr_err("x652-mmdvfs: vcore %d uV for step %d failed (%d), clock kept\n",
			       mmdvfs.uv[step], step, ret);
			return;
		}
	}
	if (step >= 0 && !mmdvfs.mux_held) {
		ret = clk_prepare_enable(mmdvfs.mux);
		if (ret) {
			pr_err("x652-mmdvfs: enable mm_sel failed (%d)\n", ret);
			return;
		}
		mmdvfs.mux_held = true;
	}
	ret = clk_set_parent(mmdvfs.mux, step >= 0 ? mmdvfs.src[step] : mmdvfs.boot_parent);
	if (ret) {
		/* clock unchanged: keep the old step (a raised vcore vote stays, which is safe) */
		pr_err("x652-mmdvfs: mm_sel parent for step %d failed (%d)\n", step, ret);
		if (old < 0 && mmdvfs.mux_held) {
			clk_disable_unprepare(mmdvfs.mux);
			mmdvfs.mux_held = false;
		}
		return;
	}
	if (step < 0 && mmdvfs.mux_held) {
		clk_disable_unprepare(mmdvfs.mux);
		mmdvfs.mux_held = false;
	}
	if (step < 0 || (old >= 0 && step > old)) {
		/* lower frequency: voltage after the clock; no step = the lowest, i.e. no constraint */
		regulator_set_voltage(mmdvfs.vcore,
				      step >= 0 ? mmdvfs.uv[step] : mmdvfs.uv[mmdvfs.steps - 1],
				      INT_MAX);
	}
	mmdvfs.step = step;
	pr_info("x652-mmdvfs: cam step %d -> %d, mm_sel %lu Hz (isp %u%s, seninf %u%s MHz)\n",
		old, step, clk_get_rate(mmdvfs.mux),
		mmdvfs.req[X652_MMDVFS_CAM_ISP], mmdvfs.active[X652_MMDVFS_CAM_ISP] ? "" : " off",
		mmdvfs.req[X652_MMDVFS_CAM_SENINF],
		mmdvfs.active[X652_MMDVFS_CAM_SENINF] ? "" : " off");
}

/* pm_qos_add_request(..., PM_QOS_CAM_FREQ, 0) / pm_qos_remove_request() */
int x652_mmdvfs_cam_request(unsigned int user, bool on)
{
	if (user >= X652_MMDVFS_CAM_USERS)
		return -EINVAL;
	mutex_lock(&mmdvfs.lock);
	mmdvfs.active[user] = on;
	mmdvfs.req[user] = 0;
	if (mmdvfs.ready)
		x652_mmdvfs_apply_locked();
	mutex_unlock(&mmdvfs.lock);
	return 0;
}
EXPORT_SYMBOL_GPL(x652_mmdvfs_cam_request);

/* pm_qos_update_request(): ignored for a request that is not added, as 4.9 does (WARN there) */
int x652_mmdvfs_cam_update(unsigned int user, u32 mhz)
{
	if (user >= X652_MMDVFS_CAM_USERS)
		return -EINVAL;
	mutex_lock(&mmdvfs.lock);
	if (!mmdvfs.active[user]) {
		mutex_unlock(&mmdvfs.lock);
		pr_warn_ratelimited("x652-mmdvfs: update %u MHz from user %u without a request\n",
				    mhz, user);
		return 0;
	}
	mmdvfs.req[user] = mhz;
	if (mmdvfs.ready)
		x652_mmdvfs_apply_locked();
	mutex_unlock(&mmdvfs.lock);
	return 0;
}
EXPORT_SYMBOL_GPL(x652_mmdvfs_cam_update);

/* mmdvfs_qos_get_freq_steps(PM_QOS_CAM_FREQ): MHz, step 0 (highest) first */
int x652_mmdvfs_cam_steps(u64 *mhz, u32 max, u32 *count)
{
	u32 i;

	mutex_lock(&mmdvfs.lock);
	if (!mmdvfs.ready) {
		mutex_unlock(&mmdvfs.lock);
		return -ENXIO;
	}
	*count = mmdvfs.steps;
	for (i = 0; i < mmdvfs.steps && i < max; i++)
		mhz[i] = mmdvfs.mhz[i];
	mutex_unlock(&mmdvfs.lock);
	return 0;
}
EXPORT_SYMBOL_GPL(x652_mmdvfs_cam_steps);

/*
 * mmdvfs_qos_get_freq(PM_QOS_CAM_FREQ): the frequency of the applied step. With no step 4.9
 * returns 0; on 4.9 the display always held a step, so here the running mm_sel rate is given.
 */
u32 x652_mmdvfs_cam_freq(void)
{
	u32 mhz = 0;

	mutex_lock(&mmdvfs.lock);
	if (mmdvfs.ready)
		mhz = mmdvfs.step >= 0 ? (u32)mmdvfs.mhz[mmdvfs.step] :
			(u32)(clk_get_rate(mmdvfs.mux) / 1000000);
	mutex_unlock(&mmdvfs.lock);
	return mhz;
}
EXPORT_SYMBOL_GPL(x652_mmdvfs_cam_freq);

static void x652_mmdvfs_put(void)
{
	int i;

	for (i = 0; i < X652_MMDVFS_MAX_STEP; i++) {
		if (!IS_ERR_OR_NULL(mmdvfs.src[i]))
			clk_put(mmdvfs.src[i]);
		mmdvfs.src[i] = NULL;
	}
	if (!IS_ERR_OR_NULL(mmdvfs.mux))
		clk_put(mmdvfs.mux);
	mmdvfs.mux = NULL;
	if (!IS_ERR_OR_NULL(mmdvfs.vcore))
		regulator_put(mmdvfs.vcore);
	mmdvfs.vcore = NULL;
	if (mmdvfs.dev)
		put_device(mmdvfs.dev);
	mmdvfs.dev = NULL;
}

static void x652_mmdvfs_init(void)
{
	struct device_node *np, *opp_np, *child;
	struct platform_device *pdev;
	u64 hz[X652_MMDVFS_MAX_STEP];
	u32 uv[X652_MMDVFS_MAX_STEP];
	const char *name;
	int n = 0, i, nmux;

	np = of_find_compatible_node(NULL, NULL, "mediatek,mmdvfs");
	if (!np) {
		pr_info("x652-mmdvfs: no mediatek,mmdvfs node, camera DFS off\n");
		return;
	}
	opp_np = of_parse_phandle(np, "operating-points-v2", 0);
	if (opp_np) {
		for_each_available_child_of_node(opp_np, child) {
			if (n >= X652_MMDVFS_MAX_STEP ||
			    of_property_read_u64(child, "opp-hz", &hz[n]) ||
			    of_property_read_u32_index(child, "opp-microvolt", 0, &uv[n])) {
				of_node_put(child);
				n = -1;
				break;
			}
			n++;
		}
		of_node_put(opp_np);
	}
	nmux = of_property_count_strings(np, "mediatek,mux-mm");
	if (n <= 0 || nmux != n) {
		pr_err("x652-mmdvfs: opp table (%d) and mediatek,mux-mm (%d) do not match\n",
		       n, nmux);
		goto out;
	}
	/* opp table and mux-mm list are lowest first; 4.9 steps are highest first */
	for (i = 0; i < n; i++) {
		if (i && hz[i] <= hz[i - 1]) {
			pr_err("x652-mmdvfs: opp table not ascending\n");
			goto out;
		}
		of_property_read_string_index(np, "mediatek,mux-mm", i, &name);
		mmdvfs.src[n - 1 - i] = of_clk_get_by_name(np, name);
		if (IS_ERR(mmdvfs.src[n - 1 - i])) {
			pr_err("x652-mmdvfs: clock %s: %ld\n", name, PTR_ERR(mmdvfs.src[n - 1 - i]));
			goto out;
		}
		mmdvfs.mhz[n - 1 - i] = div_u64(hz[i], 1000000);
		mmdvfs.uv[n - 1 - i] = uv[i];
	}
	mmdvfs.mux = of_clk_get_by_name(np, "mm");
	if (IS_ERR(mmdvfs.mux)) {
		pr_err("x652-mmdvfs: clock mm: %ld\n", PTR_ERR(mmdvfs.mux));
		goto out;
	}
	mmdvfs.boot_parent = clk_get_parent(mmdvfs.mux);
	if (!mmdvfs.boot_parent) {
		pr_err("x652-mmdvfs: mm_sel has no parent\n");
		goto out;
	}
	pdev = of_find_device_by_node(np);
	if (!pdev) {
		pr_err("x652-mmdvfs: no platform device for the mmdvfs node\n");
		goto out;
	}
	mmdvfs.dev = &pdev->dev;
	mmdvfs.vcore = regulator_get_optional(mmdvfs.dev, "dvfsrc-vcore");
	if (IS_ERR(mmdvfs.vcore)) {
		pr_err("x652-mmdvfs: dvfsrc-vcore: %ld\n", PTR_ERR(mmdvfs.vcore));
		goto out;
	}
	mmdvfs.steps = n;
	for (i = 0; i < n; i++)
		pr_info("x652-mmdvfs: cam step %d: %llu MHz (source %lu Hz), %d uV\n", i,
			mmdvfs.mhz[i], clk_get_rate(mmdvfs.src[i]), mmdvfs.uv[i]);
	pr_info("x652-mmdvfs: mm_sel boot rate %lu Hz\n", clk_get_rate(mmdvfs.mux));
	mutex_lock(&mmdvfs.lock);
	mmdvfs.ready = true;
	x652_mmdvfs_apply_locked();	/* a request added before init */
	mutex_unlock(&mmdvfs.lock);
	of_node_put(np);
	return;
out:
	x652_mmdvfs_put();
	of_node_put(np);
}

static void x652_mmdvfs_exit(void)
{
	int i;

	mutex_lock(&mmdvfs.lock);
	if (mmdvfs.ready) {
		for (i = 0; i < X652_MMDVFS_CAM_USERS; i++)
			mmdvfs.active[i] = false;
		x652_mmdvfs_apply_locked();
		mmdvfs.ready = false;
	}
	mutex_unlock(&mmdvfs.lock);
	x652_mmdvfs_put();
}

/* No MODULE_DEVICE_TABLE: loaded by hand for the camera tests, never at boot. */
static int __init x652_smi_init(void)
{
	int ret = platform_driver_register(&x652_common_driver);

	if (ret)
		return ret;
	ret = platform_driver_register(&x652_larb_driver);
	if (ret) {
		platform_driver_unregister(&x652_common_driver);
		return ret;
	}
	x652_mmdvfs_init();
	return 0;
}
module_init(x652_smi_init);

static void __exit x652_smi_exit(void)
{
	x652_mmdvfs_exit();
	platform_driver_unregister(&x652_larb_driver);
	platform_driver_unregister(&x652_common_driver);
}
module_exit(x652_smi_exit);

MODULE_DESCRIPTION("X652 SMI common/larb2/larb3 power and 4.9 settings, /dev/MTK_SMI");
MODULE_LICENSE("GPL");
