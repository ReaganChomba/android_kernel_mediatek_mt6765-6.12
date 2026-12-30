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
 * M4U: none. 4.9 sets NON_SEC_CON bit 0 (MMU enable) only from the M4U driver
 * (mtk-smi.c mtk_smi_larb_config_port, m4u/mt6765/m4u_hw.c); this driver never sets it, and
 * logs every port's bit 0 after power-on so a test can show the larbs are in physical mode.
 * Larb registers are read only inside runtime resume or with the larb held active.
 *
 * MMDVFS: 4.9 notifies mmdvfs on each scenario and serves MTK_IOC_MMDVFS_CMD. There is no
 * mmdvfs here; the command returns -EACCES as 4.9 does with SMI_PARAM_DISABLE_MMDVFS
 * (smi_legacy.c:847-849), and scenarios only switch the SMI register settings.
 */
#include <linux/cdev.h>
#include <linux/clk.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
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
	for (p = 0; p < d->ports; p++)
		if (readl(l->base + SMI_LARB_NON_SEC_CON(p)) & BIT(0))
			mmu |= BIT(p);
	if (mmu)
		dev_warn(l->dev, "larb%u on: MMU bit set on ports %#x\n", d->id, mmu);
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

/* No MODULE_DEVICE_TABLE: loaded by hand for the camera tests, never at boot. */
static int __init x652_smi_init(void)
{
	int ret = platform_driver_register(&x652_common_driver);

	if (ret)
		return ret;
	ret = platform_driver_register(&x652_larb_driver);
	if (ret)
		platform_driver_unregister(&x652_common_driver);
	return ret;
}
module_init(x652_smi_init);

static void __exit x652_smi_exit(void)
{
	platform_driver_unregister(&x652_larb_driver);
	platform_driver_unregister(&x652_common_driver);
}
module_exit(x652_smi_exit);

MODULE_DESCRIPTION("X652 SMI common/larb2/larb3 power and 4.9 settings, /dev/MTK_SMI");
MODULE_LICENSE("GPL");
