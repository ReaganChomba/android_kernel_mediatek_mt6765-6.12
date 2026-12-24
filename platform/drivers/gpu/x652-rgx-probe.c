// SPDX-License-Identifier: GPL-2.0
/*
 * X652 stage-1 GPU probe for the GE8320 (DDK 1.10@5130912, BVNC 22.87.104.18).
 * Not the GPU driver; never load it together with pvrsrvkm.
 *
 * It binds the GPU node (mediatek,doma, 0x13000000) and does nothing at load.
 * Writing 1 to /sys/module/x652_rgx_probe/parameters/run does, once:
 *  1. MFG mux (CLK_TOP_MFG_SEL) on, parent clk26m (main_clk=1: MFGPLL, as 4.9)
 *  2. power domains on in the 4.9 order mfg_async, mfg, mfg_core0: the 4.9
 *     software path mt_gpufreq_enable_MTCMOS(false) (mtk_gpufreq_core.c:341-366)
 *  3. checks SPM PWR_STATUS and PWR_STATUS_2ND (bits 23, 4, 7) and that the
 *     infra bus protection for MFG is released; the RGX is read only if so
 *  4. reads RGX_CR_CORE_ID__PBVNC (0x20, high word first, as the DDK's
 *     OSReadHWReg64, osfunc.h:1089-1097) and RGX_CR_CORE_ID (0x18)
 *  5. powers down in reverse order and turns the mux off again
 * No GPU register write, no interrupt, no firmware, no Vcore request.
 */
#include <linux/bits.h>
#include <linux/clk.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/kstrtox.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>

/* DDK 1.10@5130912 hwdefs/km/rgx_cr_defs_km.h */
#define RGX_CR_CORE_ID			0x0018	/* :441 */
#define RGX_CR_CORE_ID__PBVNC		0x0020	/* :426-435: B 63:48, V 47:32, N 31:16, C 15:0 */
#define EXPECT_PBVNC			0x0016005700680012ULL	/* 22.87.104.18, 4.9 dmesg */

/* SPM status: 4.9 clk-mt6765-pg.c:154-155, 318-322; 6.12 mtk-scpsys-mt6765.c:236-237 */
#define SPM_PWR_STATUS			0x0180
#define SPM_PWR_STATUS_2ND		0x0184
#define MFG_STA_BITS			(BIT(4) | BIT(7) | BIT(23))	/* mfg, core0, async */

/* INFRA_TOPAXI_PROTECTEN_STA1: 4.9 clk-mt6765-pg.c:187, MFG bits :293-298 */
#define INFRA_PROTECTEN_STA1		0x0228
#define MFG_PROT_BITS			(BIT(21) | BIT(22) | BIT(25))

static const char *const pd_names[] = { "pd_mfg_async", "pd_mfg", "pd_mfg_core0" };

struct rgxp {
	struct device *dev;
	void __iomem *regs;
	struct clk *mux, *main_parent, *sub_parent;
	struct device *pd[ARRAY_SIZE(pd_names)];
	struct regmap *spm, *infra;
};

static DEFINE_MUTEX(rgxp_lock);
static struct rgxp *rgxp_dev;

static bool main_clk;
module_param(main_clk, bool, 0644);
MODULE_PARM_DESC(main_clk, "Run on MFGPLL as 4.9 does (default: clk26m, needs no Vcore request)");

static int rgxp_status(struct rgxp *p, const char *when)
{
	u32 sta = 0, sta2 = 0, prot = 0;
	int ret;

	ret = regmap_read(p->spm, SPM_PWR_STATUS, &sta);
	if (!ret)
		ret = regmap_read(p->spm, SPM_PWR_STATUS_2ND, &sta2);
	if (!ret)
		ret = regmap_read(p->infra, INFRA_PROTECTEN_STA1, &prot);
	if (ret)
		return ret;
	dev_info(p->dev, "%s: PWR_STATUS 0x%08x PWR_STATUS_2ND 0x%08x PROTECTEN_STA1 0x%08x\n",
		 when, sta, sta2, prot);
	if ((sta & MFG_STA_BITS) != MFG_STA_BITS || (sta2 & MFG_STA_BITS) != MFG_STA_BITS)
		return -ENXIO;		/* not all three MFG domains on */
	if (prot & MFG_PROT_BITS)
		return -EBUSY;		/* MFG bus still protected */
	return 0;
}

static int rgxp_run(struct rgxp *p)
{
	int on = 0, ret, ready;
	u32 hi, lo, id;
	u64 pbvnc;

	rgxp_status(p, "before");
	ret = clk_prepare_enable(p->mux);
	if (ret) {
		dev_err(p->dev, "clk_mux on: %d\n", ret);
		return ret;
	}
	ret = clk_set_parent(p->mux, main_clk ? p->main_parent : p->sub_parent);
	if (ret) {
		dev_err(p->dev, "clk_mux parent: %d\n", ret);
		goto mux_off;
	}
	dev_info(p->dev, "mfg_sel %lu Hz\n", clk_get_rate(p->mux));

	for (on = 0; on < (int)ARRAY_SIZE(pd_names); on++) {
		ret = pm_runtime_resume_and_get(p->pd[on]);
		if (ret < 0) {
			dev_err(p->dev, "%s on: %d\n", pd_names[on], ret);
			goto pd_off;
		}
	}

	ready = rgxp_status(p, "on");
	if (ready) {
		dev_err(p->dev, "MFG not ready (%d), RGX registers not read\n", ready);
		ret = ready;
		goto pd_off;
	}
	hi = readl(p->regs + RGX_CR_CORE_ID__PBVNC + 4);
	lo = readl(p->regs + RGX_CR_CORE_ID__PBVNC);
	id = readl(p->regs + RGX_CR_CORE_ID);
	pbvnc = (u64)hi << 32 | lo;
	dev_info(p->dev, "PBVNC 0x%016llx = BVNC %llu.%llu.%llu.%llu, CORE_ID 0x%08x: %s\n",
		 pbvnc, pbvnc >> 48, (pbvnc >> 32) & 0xffff, (pbvnc >> 16) & 0xffff,
		 pbvnc & 0xffff, id,
		 pbvnc == EXPECT_PBVNC ? "matches 22.87.104.18" : "DIFFERS from 22.87.104.18");
	ret = pbvnc == EXPECT_PBVNC ? 0 : -EIO;

pd_off:
	while (on-- > 0)
		pm_runtime_put_sync(p->pd[on]);
	clk_set_parent(p->mux, p->sub_parent);
mux_off:
	clk_disable_unprepare(p->mux);
	rgxp_status(p, "after");	/* expect the three MFG bits clear again */
	return ret;
}

static int run_set(const char *val, const struct kernel_param *kp)
{
	bool go;
	int ret = kstrtobool(val, &go);

	if (ret || !go)
		return ret;
	mutex_lock(&rgxp_lock);
	ret = rgxp_dev ? rgxp_run(rgxp_dev) : -ENODEV;
	mutex_unlock(&rgxp_lock);
	return ret;
}

static const struct kernel_param_ops run_ops = { .set = run_set };
module_param_cb(run, &run_ops, NULL, 0200);
MODULE_PARM_DESC(run, "Write 1 to power the GPU, read its BVNC and power it off");

static int rgxp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *scp;
	struct rgxp *p;
	int i, ret;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->dev = dev;
	p->regs = devm_platform_ioremap_resource(pdev, 0);	/* mapping only, no access */
	if (IS_ERR(p->regs))
		return PTR_ERR(p->regs);
	p->mux = devm_clk_get(dev, "clk_mux");
	if (IS_ERR(p->mux))
		return dev_err_probe(dev, PTR_ERR(p->mux), "clk_mux\n");
	p->main_parent = devm_clk_get(dev, "clk_main_parent");
	if (IS_ERR(p->main_parent))
		return dev_err_probe(dev, PTR_ERR(p->main_parent), "clk_main_parent\n");
	p->sub_parent = devm_clk_get(dev, "clk_sub_parent");
	if (IS_ERR(p->sub_parent))
		return dev_err_probe(dev, PTR_ERR(p->sub_parent), "clk_sub_parent\n");

	scp = of_find_compatible_node(NULL, NULL, "mediatek,mt6765-scpsys");
	if (!scp)
		return dev_err_probe(dev, -ENODEV, "no scpsys node\n");
	p->spm = syscon_node_to_regmap(scp);
	p->infra = syscon_regmap_lookup_by_phandle(scp, "infracfg");
	of_node_put(scp);
	if (IS_ERR(p->spm))
		return dev_err_probe(dev, PTR_ERR(p->spm), "spm regmap\n");
	if (IS_ERR(p->infra))
		return dev_err_probe(dev, PTR_ERR(p->infra), "infracfg regmap\n");

	for (i = 0; i < (int)ARRAY_SIZE(pd_names); i++) {
		p->pd[i] = dev_pm_domain_attach_by_name(dev, pd_names[i]);
		if (IS_ERR_OR_NULL(p->pd[i])) {
			ret = p->pd[i] ? PTR_ERR(p->pd[i]) : -ENODEV;
			dev_err(dev, "%s: %d\n", pd_names[i], ret);
			goto detach;
		}
	}
	platform_set_drvdata(pdev, p);
	mutex_lock(&rgxp_lock);
	rgxp_dev = p;
	mutex_unlock(&rgxp_lock);
	dev_info(dev, "ready, GPU left off; write 1 to /sys/module/x652_rgx_probe/parameters/run\n");
	return 0;

detach:
	while (i-- > 0)
		dev_pm_domain_detach(p->pd[i], true);
	return ret;
}

static void rgxp_remove(struct platform_device *pdev)
{
	struct rgxp *p = platform_get_drvdata(pdev);
	int i;

	mutex_lock(&rgxp_lock);
	rgxp_dev = NULL;
	mutex_unlock(&rgxp_lock);
	for (i = ARRAY_SIZE(pd_names) - 1; i >= 0; i--)
		dev_pm_domain_detach(p->pd[i], true);
}

static const struct of_device_id rgxp_of_match[] = {
	{ .compatible = "mediatek,doma" },	/* 4.9 sysinfo.h:72-73, mt6765.dts:2604-2610 */
	{ }
};
MODULE_DEVICE_TABLE(of, rgxp_of_match);

static struct platform_driver rgxp_driver = {
	.probe = rgxp_probe,
	.remove = rgxp_remove,
	.driver = {
		.name = "x652-rgx-probe",
		.of_match_table = rgxp_of_match,
	},
};
module_platform_driver(rgxp_driver);

MODULE_DESCRIPTION("X652 stage-1 GE8320 power and BVNC probe (not the GPU driver)");
MODULE_LICENSE("GPL");
