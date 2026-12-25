// SPDX-License-Identifier: GPL-2.0
/*
 * X652 (MT6765, PowerVR GE8320, DDK 1.10@5130912) GPU stage-1 probe.
 * Not the GPU driver: it binds the RGX node instead of pvrsrvkm and must be dropped
 * when the DDK 1.10@5130912 port binds it. It replaces x652-rgx-probe (same node).
 *
 * At probe: nothing is powered and no MFG or RGX register is touched. Only the
 * always-on SPM and INFRACFG_AO registers are read (sysfs "snapshot").
 *
 * Writing 1 to sysfs "id_test" (once per boot; refused if MFG is or was on) runs the
 * 4.9 first GPU power-on, reads the RGX ID registers and runs the 4.9 power-off:
 *  4.9 MTKRGXDeviceInit (rgx_mtk/mt6765/mtk_mfgsys.c:1434-1477, stock binary
 *  0xffffff8008653430) = BUCK_ON, MTKEnableMfgClock, MTKInitHWAPM, MTKDisableMfgClock;
 *  the DDK BVNC read (rgxbvnc.c:395-450) uses the same MTKDevPostPowerState path
 *  (mtk_mfgsys.c:972-1006): MTKEnableMfgClock + MTKInitHWAPM, OSReadHWReg64(0x20).
 *  MTKEnableMfgClock calls mt_gpufreq_enable_MTCMOS(true) because MTK_USE_HW_APM is
 *  set (config_kernel_user_mt6765.h:136; mtk_mfgsys.c:260-266; stock binary
 *  0xffffff8008652d74 passes 1): MFG_ASYNC and MFG by software, MFG_CORE0 left to the
 *  MFG hardware APM. hwapm=0 selects the other 4.9 sequence instead,
 *  mt_gpufreq_enable_MTCMOS(false) (the PTPOD path, mtk_gpufreq_core.c:456-466): all
 *  three domains by software and no HWAPM write.
 *
 * The MTCMOS domains are switched here with the 4.9 clk-mt6765-pg.c sequences, not
 * through genpd. The donor scpsys MFG table has the 4.9 status bits, control offsets,
 * SRAM bits and the same bus-protect masks in the same order, but its generic
 * sequence is not the 4.9 one (power-on: PWR_ON, wait, 50 us, PWR_ON_2ND, wait;
 * power-off: RST_B=0 before CLK_DIS=1), mtk-scpsys.c:610-686, 792-918.
 *
 * Sources: 4.9 X652 tree drivers/clk/mediatek/clk-mt6765-pg.c ("pg.c"),
 * drivers/misc/mediatek/base/power/mt6765/mtk_gpufreq_core.c ("gpufreq.c"),
 * gpu_rgx/m1.10ED5130912 services/system/rgx_mtk/mt6765/mtk_mfgsys.c ("mfgsys.c") and
 * hwdefs/km/rgx_cr_defs_km.h. "ours" marks what 4.9 does not do: poll bounds,
 * refusals, status checks before the first MFG access, and the clock fallback.
 * No firmware, interrupt, RGX register write, or GED.
 */
#include <linux/bits.h>
#include <linux/clk.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/string.h>
#include <linux/sysfs.h>

/* SPM (stock DT scpsys@10001000 reg 1; pg.c:2966): pg.c:139-145, 154-155, 167-168, 173 */
#define SPM_BASE		0x10006000
#define SPM_PWR_STATUS		0x180
#define SPM_PWR_STATUS_2ND	0x184
#define SPM_MFG_ASYNC_PWR_CON	0x334
#define SPM_MFG_PWR_CON		0x338
#define SPM_MFG_CORE0_PWR_CON	0x34c
#define PWR_RST_B		BIT(0)
#define PWR_ISO			BIT(1)
#define PWR_ON			BIT(2)
#define PWR_ON_2ND		BIT(3)
#define PWR_CLK_DIS		BIT(4)
#define SRAM_PDN		BIT(8)		/* MFG_SRAM_PDN, MFG_CORE0_SRAM_PDN: pg.c:341, 350 */
#define SRAM_PDN_ACK		BIT(12)		/* pg.c:342-343, 351-352 */
#define STA_MFG			BIT(4)		/* pg.c:318 */
#define STA_MFG_CORE0		BIT(7)		/* pg.c:321 */
#define STA_MFG_ASYNC		BIT(23)		/* pg.c:322 */
#define STA_MFG_ALL		(STA_MFG | STA_MFG_CORE0 | STA_MFG_ASYNC)
/* INFRACFG_AO (stock scpsys@10001000 reg 0; pg.c:2965): pg.c:181-188, MFG masks :293-298 */
#define IFR_BASE		0x10001000
#define IFR_PROTECTEN		0x220
#define IFR_PROTECTEN_STA1	0x228
#define IFR_PROTECTEN_SET	0x2a0
#define IFR_PROTECTEN_CLR	0x2a4
#define MFG_PROT_STEP1		BIT(25)
#define MFG_PROT_STEP2		(BIT(21) | BIT(22))
#define MFG_PROT_ALL		(MFG_PROT_STEP1 | MFG_PROT_STEP2)
/* MFG_CFG = RGX base + 0xffe000, 0x1000 mapped (mfgsys.c:308-309, 1460-1461; stock DT mfg_cfg@13ffe000) */
#define MFG_CFG_OFFSET		0xffe000
#define MFG_CFG_SIZE		0x1000
/* RGX: rgx_cr_defs_km.h:426-435 (PBVNC), :441 (CORE_ID), :452-461 (CORE_REVISION) */
#define RGX_BASE		0x13000000	/* stock DT mfg_doma@13000000, reg size 0x80000 */
#define RGX_CR_CORE_ID		0x0018
#define RGX_CR_CORE_ID__PBVNC	0x0020
#define RGX_CR_CORE_REVISION	0x0020
/* 4.9 first power-on runs at OPP 0 (__mt_gpufreq_set_initial, gpufreq.c:2342-2351); segment 2: 650000 kHz, 0.8 V (core.h:29,33) */
#define MFG_OPP0_HZ		650000000UL
/* VCORE_OPP_0 = 800000 uV (4.9 helio-dvfsrc-opp-mt6765.c:94); 6.12 dvfsrc-vcore table [3] (mtk-dvfsrc-regulator.c:354-359) */
#define VCORE_OPP0_UV		800000
#define VCORE_MIN_UV		650000		/* table [0]: no request, as 4.9 VCORE_OPP_UNREQ */
#define POLL_US			10000		/* ours: 4.9 polls without a bound */

/* MTKInitHWAPM, mfgsys.c:315-327 (stock binary: the same stores, e.g. +0x504 = 0x1a80000 at 0xffffff8008652e54) */
static const struct { u16 off; u32 val; } hwapm_init[] = {
	{ 0x504, 0x01a80000 }, { 0x508, 0x00080010 }, { 0x50c, 0x00100008 },
	{ 0x510, 0x00b800c8 }, { 0x514, 0x00b000c0 }, { 0x518, 0x00c000c8 },
	{ 0x51c, 0x00b000b8 }, { 0x520, 0x00d000d0 }, { 0x524, 0x00d000d0 },
	{ 0x528, 0x00d00000 }, { 0x024, 0x9004001b }, { 0x024, 0x8004001b },
};

static bool main_clk = true;
module_param(main_clk, bool, 0644);
MODULE_PARM_DESC(main_clk, "Run on MFGPLL as 4.9 (needs the Vcore OPP0 request and MFGPLL <= 650 MHz), else clk26m");
static bool hwapm = true;
module_param(hwapm, bool, 0644);
MODULE_PARM_DESC(hwapm, "1: 4.9 MTKEnableMfgClock path (HWAPM, core0 by hardware); 0: 4.9 PTPOD path (core0 by software)");

struct gpup {
	struct device *dev;
	void __iomem *rgx, *spm, *ifr, *mfgcfg;
	struct clk *mux, *main_parent, *sub_parent;
	struct regulator *vcore;	/* dvfsrc-vcore; NULL: no Vcore request, clk26m only */
	struct mutex lock;
	u32 boot_sta, boot_sta2;
	bool ran;
	char result[256];
};

struct mtcmos {
	const char *name;
	u32 con, sta;
	bool sram;	/* core0: SRAM_PDN in the power part (pg.c:1680-1689, 1751-1757) */
};

/* pg.c:1766-1845 (async), :1369-1430 (mfg), :1666-1764 (core0) */
static const struct mtcmos d_async = { "mfg_async", SPM_MFG_ASYNC_PWR_CON, STA_MFG_ASYNC, false };
static const struct mtcmos d_mfg = { "mfg", SPM_MFG_PWR_CON, STA_MFG, false };
static const struct mtcmos d_core0 = { "mfg_core0", SPM_MFG_CORE0_PWR_CON, STA_MFG_CORE0, true };

/* spm_write = mt_reg_sync_writel: write, then mb() (pg.c:57-64) */
static void wr(void __iomem *a, u32 v)
{
	writel(v, a);
	mb();	/* as the 4.9 macro */
}

static void pwr_con(struct gpup *p, u32 reg, u32 set, u32 clr)
{
	void __iomem *a = p->spm + reg;

	wr(a, (readl(a) & ~clr) | set);
}

/* bit 0: PWR_STATUS & mask, bit 1: PWR_STATUS_2ND & mask (sys_get_state_op, pg.c:2324-2330) */
static u32 sta(struct gpup *p, u32 mask)
{
	u32 s1 = readl(p->spm + SPM_PWR_STATUS) & mask;
	u32 s2 = readl(p->spm + SPM_PWR_STATUS_2ND) & mask;

	return (s1 ? 1U : 0U) | (s2 ? 2U : 0U);
}

static const char *mfg_state(u32 s1, u32 s2)
{
	if (!(s1 & STA_MFG_ALL) && !(s2 & STA_MFG_ALL))
		return "off";
	if ((s1 & STA_MFG_ALL) == STA_MFG_ALL && (s2 & STA_MFG_ALL) == STA_MFG_ALL)
		return "on";
	return "partial";
}

static bool pwr_con_on(struct gpup *p)
{
	return (readl(p->spm + SPM_MFG_ASYNC_PWR_CON) | readl(p->spm + SPM_MFG_PWR_CON) |
		readl(p->spm + SPM_MFG_CORE0_PWR_CON)) & (PWR_ON | PWR_ON_2ND);
}

/* Always-on registers only; the first line is the summary the smoke test prints. */
static int snapshot(struct gpup *p, char *buf, size_t n)
{
	u32 s1 = readl(p->spm + SPM_PWR_STATUS), s2 = readl(p->spm + SPM_PWR_STATUS_2ND);
	u32 prot = readl(p->ifr + IFR_PROTECTEN_STA1);

	return scnprintf(buf, n,
		"mfg=%s pwr_status=%#x pwr_status_2nd=%#x protecten=%#x sta1=%#x mfg_prot=%s\n"
		"pwr_con async=%#x mfg=%#x core0=%#x\n"
		"mfg_sel=%lu Hz mfgpll=%lu Hz vcore_req=%d uV main_clk=%d hwapm=%d\n"
		"boot mfg=%s ran=%d\n",
		mfg_state(s1, s2), s1, s2, readl(p->ifr + IFR_PROTECTEN), prot,
		(prot & MFG_PROT_ALL) == MFG_PROT_ALL ? "set" : (prot & MFG_PROT_ALL) ? "partly-set" : "released",
		readl(p->spm + SPM_MFG_ASYNC_PWR_CON), readl(p->spm + SPM_MFG_PWR_CON),
		readl(p->spm + SPM_MFG_CORE0_PWR_CON),
		clk_get_rate(p->mux), clk_get_rate(p->main_parent),
		p->vcore ? regulator_get_voltage(p->vcore) : -ENODEV, main_clk, hwapm,
		mfg_state(p->boot_sta, p->boot_sta2), p->ran);
}

static ssize_t snapshot_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return snapshot(dev_get_drvdata(dev), buf, PAGE_SIZE);
}
static DEVICE_ATTR_RO(snapshot);

/*
 * Power part of spm_mtcmos_ctrl_mfg{_async,,_core0}_pwr(STA_POWER_ON), run by pg_prepare
 * (pg.c:2657): async :1812-1839, mfg :1405-1427, core0 :1722-1757.
 */
static int mtcmos_on(struct gpup *p, const struct mtcmos *d)
{
	u32 v;
	int ret;

	pwr_con(p, d->con, PWR_ON, 0);
	pwr_con(p, d->con, PWR_ON_2ND, 0);
	/* both status bits (async :1819-1828, mfg :1410-1420, core0 :1729-1740) */
	ret = read_poll_timeout_atomic(sta, v, v == 3, 1, POLL_US, false, p, d->sta);
	if (ret) {
		dev_err(p->dev, "gpu: %s on: PWR_ACK timeout, status %#x/%#x pwr_con %#x\n", d->name,
			readl(p->spm + SPM_PWR_STATUS), readl(p->spm + SPM_PWR_STATUS_2ND),
			readl(p->spm + d->con));
		return ret;
	}
	pwr_con(p, d->con, 0, PWR_CLK_DIS);
	pwr_con(p, d->con, 0, PWR_ISO);
	pwr_con(p, d->con, PWR_RST_B, 0);
	if (d->sram) {
		pwr_con(p, d->con, 0, SRAM_PDN);
		ret = readl_poll_timeout_atomic(p->spm + d->con, v, !(v & SRAM_PDN_ACK), 1, POLL_US);
	}
	dev_info(p->dev, "gpu: %s on: pwr_con %#x%s\n", d->name, readl(p->spm + d->con),
		 ret ? " SRAM_PDN_ACK timeout" : "");
	return ret;
}

/*
 * Power part of ..._pwr(STA_POWER_DOWN), run by pg_unprepare (pg.c:2731): async :1782-1805,
 * mfg :1381-1399, core0 :1680-1716. A timeout is logged and the power-off goes on (ours).
 */
static int mtcmos_off(struct gpup *p, const struct mtcmos *d)
{
	int ret = 0, err;
	u32 v;

	if (d->sram) {
		pwr_con(p, d->con, SRAM_PDN, 0);
		ret = readl_poll_timeout_atomic(p->spm + d->con, v, v & SRAM_PDN_ACK, 1, POLL_US);
	}
	pwr_con(p, d->con, PWR_ISO, 0);
	pwr_con(p, d->con, PWR_CLK_DIS, 0);
	pwr_con(p, d->con, 0, PWR_RST_B);
	pwr_con(p, d->con, 0, PWR_ON);
	pwr_con(p, d->con, 0, PWR_ON_2ND);
	err = read_poll_timeout_atomic(sta, v, v == 0, 1, POLL_US, false, p, d->sta);
	dev_info(p->dev, "gpu: %s off: pwr_con %#x status %#x/%#x%s%s\n", d->name,
		 readl(p->spm + d->con), readl(p->spm + SPM_PWR_STATUS),
		 readl(p->spm + SPM_PWR_STATUS_2ND), ret ? " SRAM_PDN_ACK timeout" : "",
		 err ? " PWR_ACK timeout" : "");
	return ret ?: err;
}

/* spm_mtcmos_ctrl_mfg_bus_prot(STA_POWER_ON), run by pg_prepare after the power part (pg.c:2684) */
static int mfg_bus_prot_on(struct gpup *p)
{
	u32 v;
	int ret;

	pwr_con(p, SPM_MFG_PWR_CON, 0, SRAM_PDN);				/* :1340 */
	ret = readl_poll_timeout_atomic(p->spm + SPM_MFG_PWR_CON, v,		/* :1343-1344 */
					!(v & SRAM_PDN_ACK), 1, POLL_US);
	if (ret) {
		dev_err(p->dev, "gpu: mfg SRAM_PDN_ACK timeout: pwr_con %#x\n", v);
		return ret;	/* ours: protect is not released with the SRAM down */
	}
	wr(p->ifr + IFR_PROTECTEN_CLR, MFG_PROT_STEP2);			/* :1349 */
	wr(p->ifr + IFR_PROTECTEN_CLR, MFG_PROT_STEP1);			/* :1356 */
	/* 4.9 does not wait for the release (:1350-1360); ours: no MFG access until STA1 shows it */
	ret = readl_poll_timeout_atomic(p->ifr + IFR_PROTECTEN_STA1, v, !(v & MFG_PROT_ALL), 1, POLL_US);
	dev_info(p->dev, "gpu: mfg SRAM on, bus protect released: sta1 %#x%s\n", v,
		 ret ? " TIMEOUT (ours)" : "");
	return ret;
}

/* spm_mtcmos_ctrl_mfg_bus_prot(STA_POWER_DOWN), run by pg_unprepare first (pg.c:2708) */
static int mfg_bus_prot_off(struct gpup *p)
{
	int ret, err = 0;
	u32 v;

	wr(p->ifr + IFR_PROTECTEN_SET, MFG_PROT_STEP1);			/* :1311 */
	ret = readl_poll_timeout_atomic(p->ifr + IFR_PROTECTEN_STA1, v,	/* :1313-1316 */
		(v & MFG_PROT_STEP1) == MFG_PROT_STEP1, 1, POLL_US);
	err = err ?: ret;
	wr(p->ifr + IFR_PROTECTEN_SET, MFG_PROT_STEP2);			/* :1321 */
	ret = readl_poll_timeout_atomic(p->ifr + IFR_PROTECTEN_STA1, v,	/* :1323-1326 */
		(v & MFG_PROT_STEP2) == MFG_PROT_STEP2, 1, POLL_US);
	err = err ?: ret;
	pwr_con(p, SPM_MFG_PWR_CON, SRAM_PDN, 0);				/* :1331 */
	ret = readl_poll_timeout_atomic(p->spm + SPM_MFG_PWR_CON, v,		/* :1334-1336 */
		v & SRAM_PDN_ACK, 1, POLL_US);
	err = err ?: ret;
	dev_info(p->dev, "gpu: mfg bus protect set, SRAM down: sta1 %#x pwr_con %#x%s\n",
		 readl(p->ifr + IFR_PROTECTEN_STA1), readl(p->spm + SPM_MFG_PWR_CON),
		 err ? " (an ack timed out)" : "");
	return err;
}

/* __mt_gpufreq_switch_to_clksrc, gpufreq.c:1490-1515 */
static int switch_to_clksrc(struct gpup *p, struct clk *src)
{
	int ret = clk_prepare_enable(p->mux);

	if (ret)
		return ret;
	ret = clk_set_parent(p->mux, src);
	clk_disable_unprepare(p->mux);
	return ret;
}

/* ours: everything that must hold before the first write */
static const char *refusal(struct gpup *p)
{
	if (p->ran)
		return "already run this boot";
	if (p->dev->pm_domain)
		return "a power domain is attached: genpd owns MFG";
	if ((p->boot_sta | p->boot_sta2) & STA_MFG_ALL)
		return "MFG was on at boot";
	if (sta(p, STA_MFG_ALL) || pwr_con_on(p))
		return "MFG is on now";
	return NULL;
}

static int id_test(struct gpup *p)
{
	bool vcore_req = false, mux_on = false, async_clk = false;
	bool async_on = false, mfg_on = false, core0_on = false;
	const bool apm = hwapm;
	const char *status = "error", *why, *clk_note = "main_clk=0";
	struct clk *src = p->sub_parent;
	u32 hi = 0, lo = 0, core_id = 0, s1, s2, prot, need, b = 0, v = 0, n = 0, c = 0;
	unsigned long rate;
	unsigned int i;
	int ret, err = 0, uv = -ENODEV;

	why = refusal(p);
	if (why) {
		dev_info(p->dev, "gpu: id_test refused: %s\n", why);
		if (!p->ran)
			scnprintf(p->result, sizeof(p->result), "status=refused (%s)", why);
		return p->ran ? -EALREADY : -EBUSY;
	}
	p->ran = true;
	dev_info(p->dev, "gpu: id_test start: hwapm=%d main_clk=%d, status %#x/%#x sta1 %#x\n",
		 apm, main_clk, readl(p->spm + SPM_PWR_STATUS), readl(p->spm + SPM_PWR_STATUS_2ND),
		 readl(p->ifr + IFR_PROTECTEN_STA1));

	/*
	 * 1. BUCK_ON: MTKRGXDeviceInit :1449 and MTKEnableMfgClock :257, both under MTK_GPU_DVFS,
	 * which the stock build has (binary 0xffffff80086534bc, 0xffffff8008652d6c) ->
	 * mt_gpufreq_voltage_enable_set(1) (gpufreq.c:391-428) -> __mt_gpufreq_bucks_enable
	 * (:1653-1684, no USE_STAND_ALONE_VGPU) -> __mt_gpufreq_vcore_volt_switch(80000)
	 * (:1350-1364): PM_QOS_VCORE_OPP = VCORE_OPP_0. 6.12: the DVFSRC vcore request.
	 * The PBM notification (kicker_pbm_by_gpu) has no 6.12 counterpart and is skipped.
	 */
	if (p->vcore) {
		ret = regulator_set_voltage(p->vcore, VCORE_OPP0_UV, VCORE_OPP0_UV);
		uv = regulator_get_voltage(p->vcore);
		vcore_req = !ret;
		dev_info(p->dev, "gpu: vcore OPP0 request: %d, requested level now %d uV\n", ret, uv);
	}

	/* 2. mt_gpufreq_enable_MTCMOS (gpufreq.c:341-366): clk_mux on, then main parent */
	if (main_clk) {
		rate = clk_get_rate(p->main_parent);
		if (!vcore_req || uv != VCORE_OPP0_UV)
			clk_note = "clk26m: no Vcore OPP0 request (ours)";
		else if (!rate || rate > MFG_OPP0_HZ)
			clk_note = "clk26m: MFGPLL outside the 4.9 OPP0 (ours)";
		else {
			src = p->main_parent;
			clk_note = "MFGPLL (4.9)";
		}
		dev_info(p->dev, "gpu: mfgpll %lu Hz: %s\n", rate, clk_note);
	}
	ret = clk_prepare_enable(p->mux);					/* :344 */
	if (ret) {
		status = "error: clk_mux";
		goto off;
	}
	mux_on = true;
	ret = switch_to_clksrc(p, src);						/* :348 */
	dev_info(p->dev, "gpu: mfg_sel %lu Hz (%d)\n", clk_get_rate(p->mux), ret);
	if (ret) {
		status = "error: clk_mux parent";
		goto off;
	}

	/* 3. mtcmos_mfg_async: pg_prepare enables its pre_clk1 "mfg_sel" first (pg.c:2816, 2872, 2634-2655) */
	ret = clk_prepare_enable(p->mux);
	if (ret) {
		status = "error: mfg_sel for mfg_async";
		goto off;
	}
	async_clk = true;
	async_on = true;	/* PWR_ON is written from here on */
	ret = mtcmos_on(p, &d_async);						/* :350 */
	if (ret) {
		status = "error: mfg_async on";
		goto off;
	}
	/* 4. mtcmos_mfg (parent pg_mfg_async, pg.c:2867): power part, then bus protect */
	mfg_on = true;
	ret = mtcmos_on(p, &d_mfg);						/* :354 */
	if (!ret)
		ret = mfg_bus_prot_on(p);
	if (ret) {
		status = "error: mfg on";
		goto off;
	}
	/* 5. core0 by software only on the PTPOD path (bEnableHWAPM false, :358-363) */
	if (!apm) {
		core0_on = true;
		ret = mtcmos_on(p, &d_core0);
		if (ret) {
			status = "error: mfg_core0 on";
			goto off;
		}
	}

	/* 6. ours: the domains are on and MFG is not bus-protected before the first MFG access */
	need = STA_MFG_ASYNC | STA_MFG | (apm ? 0 : STA_MFG_CORE0);
	s1 = readl(p->spm + SPM_PWR_STATUS);
	s2 = readl(p->spm + SPM_PWR_STATUS_2ND);
	prot = readl(p->ifr + IFR_PROTECTEN_STA1);
	dev_info(p->dev, "gpu: on: status %#x/%#x sta1 %#x, core0 %s\n", s1, s2, prot,
		 (s1 & s2 & STA_MFG_CORE0) ? "on" : "off");
	if ((s1 & need) != need || (s2 & need) != need || (prot & MFG_PROT_ALL)) {
		status = "error: MFG not ready, nothing read";
		ret = -EIO;
		goto off;
	}

	/* 7. MTKInitHWAPM (mfgsys.c:302-365): mfg_writel = writel + wmb (:60-62) */
	if (apm) {
		for (i = 0; i < ARRAY_SIZE(hwapm_init); i++) {
			writel(hwapm_init[i].val, p->mfgcfg + hwapm_init[i].off);
			wmb();	/* as mfg_writel */
		}
		/* the 4.9 debug branch reads these back (:329-361) */
		dev_info(p->dev, "gpu: hwapm: 0x24=%#x 0x504=%#x 0x528=%#x 0x1c=%#x\n",
			 readl(p->mfgcfg + 0x24), readl(p->mfgcfg + 0x504),
			 readl(p->mfgcfg + 0x528), readl(p->mfgcfg + 0x1c));
	}

	/* 8. RGXBvncInitialiseConfiguration (rgxbvnc.c:416-444); OSReadHWReg64 reads +4 first (osfunc.h:1089-1097) */
	hi = readl(p->rgx + RGX_CR_CORE_ID__PBVNC + 4);
	lo = readl(p->rgx + RGX_CR_CORE_ID__PBVNC);
	core_id = readl(p->rgx + RGX_CR_CORE_ID);
	if (hi >> 16) {			/* GET_B(PBVNC) set: new scheme */
		b = hi >> 16;
		v = hi & 0xffff;
		n = lo >> 16;
		c = lo & 0xffff;
	} else {			/* CORE_REVISION / CORE_ID: rgx_cr_defs_km.h:456-459, rgxdefs_km.h:112-116 */
		b = (lo >> 16) & 0xff;
		v = (lo >> 8) & 0xff;
		n = (core_id >> 8) & 0xff;
		c = core_id & 0xff;
	}
	status = (b == 22 && v == 87 && n == 104 && c == 18) ? "ok" : "bvnc-mismatch";
	dev_info(p->dev, "gpu: PBVNC 0x%08x%08x CORE_ID 0x%08x (%s) -> BVNC %u.%u.%u.%u: %s\n",
		 hi, lo, core_id, (hi >> 16) ? "PBVNC" : "CORE_REVISION", b, v, n, c,
		 !strcmp(status, "ok") ? "matches 22.87.104.18" : "DIFFERS from 22.87.104.18");
	ret = 0;	/* a mismatch is reported, not an error */

off:
	/* MTKDisableMfgClock (mfgsys.c:277-299, binary 0xffffff8008652c78) -> mt_gpufreq_disable_MTCMOS (gpufreq.c:371-384) */
	if (core0_on)
		err = mtcmos_off(p, &d_core0) ?: err;				/* :373-374 */
	if (mfg_on) {
		err = mfg_bus_prot_off(p) ?: err;				/* :376, pg.c:2708 */
		err = mtcmos_off(p, &d_mfg) ?: err;				/* pg.c:2731 */
	}
	if (async_on)
		err = mtcmos_off(p, &d_async) ?: err;				/* :377 */
	if (async_clk)
		clk_disable_unprepare(p->mux);	/* pre_clk1 "mfg_sel", pg.c:2733-2746 */
	if (mux_on) {
		err = switch_to_clksrc(p, p->sub_parent) ?: err;		/* :380 */
		clk_disable_unprepare(p->mux);					/* :381 */
	}
	/* BUCK_OFF (:293, binary 0xffffff8008652c80): bucks_disable (gpufreq.c:1686) -> VCORE_OPP_UNREQ (:1361-1362) */
	if (vcore_req)
		dev_info(p->dev, "gpu: vcore request dropped: %d\n",
			 regulator_set_voltage(p->vcore, VCORE_MIN_UV, VCORE_OPP0_UV));
	s1 = readl(p->spm + SPM_PWR_STATUS);
	s2 = readl(p->spm + SPM_PWR_STATUS_2ND);
	prot = readl(p->ifr + IFR_PROTECTEN_STA1);
	if (((s1 | s2) & STA_MFG_ALL) || (prot & MFG_PROT_ALL) != MFG_PROT_ALL) {
		dev_err(p->dev, "gpu: after: MFG not fully off: status %#x/%#x sta1 %#x\n", s1, s2, prot);
		err = err ?: -EIO;
	}
	if (err && !ret) {
		ret = err;
		if (!strcmp(status, "ok") || !strcmp(status, "bvnc-mismatch"))
			status = "read done, power-off incomplete";
	}
	scnprintf(p->result, sizeof(p->result),
		  "status=%s bvnc=%u.%u.%u.%u pbvnc=0x%08x%08x core_id=0x%08x clk=%s hwapm=%d vcore_req=%d after=%s/%#x ret=%d off=%d",
		  status, b, v, n, c, hi, lo, core_id, clk_note, apm, uv, mfg_state(s1, s2), prot,
		  ret, err);
	dev_info(p->dev, "gpu: id_test done: %s\n", p->result);
	return ret;
}

static ssize_t id_test_store(struct device *dev, struct device_attribute *a,
			     const char *buf, size_t count)
{
	struct gpup *p = dev_get_drvdata(dev);
	int ret;

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&p->lock);
	ret = id_test(p);
	mutex_unlock(&p->lock);
	return ret ? ret : (ssize_t)count;
}

static ssize_t id_test_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct gpup *p = dev_get_drvdata(dev);
	ssize_t len;

	mutex_lock(&p->lock);
	len = sysfs_emit(buf, "%s\n", p->result);
	mutex_unlock(&p->lock);
	return len;
}
static DEVICE_ATTR_RW(id_test);

static struct attribute *gpup_attrs[] = {
	&dev_attr_snapshot.attr, &dev_attr_id_test.attr, NULL,
};
ATTRIBUTE_GROUPS(gpup);

static void gpup_unmap(void *addr)
{
	iounmap((void __iomem *)addr);
}

/* of_iomap of reg 0 of np, only if it starts at base (ours); mapping only, no access */
static void __iomem *map_checked(struct device *dev, struct device_node *np, phys_addr_t base,
				 const char *what)
{
	struct resource r;
	void __iomem *a;

	if (!np || of_address_to_resource(np, 0, &r) || r.start != base) {
		dev_err(dev, "gpu: %s is not at %pa\n", what, &base);
		return NULL;
	}
	a = of_iomap(np, 0);
	if (a && devm_add_action_or_reset(dev, gpup_unmap, (void __force *)a))
		return NULL;
	return a;
}

static int gpup_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *scp, *ifr, *cfg;
	phys_addr_t cfg_pa;
	struct resource *res, r;
	struct gpup *p;
	char *buf;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->dev = dev;
	mutex_init(&p->lock);
	/* SysDevInit takes reg 0 (rgx_mtk/sysconfig.c:266-271) */
	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res || res->start != RGX_BASE)
		return dev_err_probe(dev, -ENODEV, "gpu: RGX reg is not the stock 0x13000000\n");
	p->rgx = devm_ioremap_resource(dev, res);
	if (IS_ERR(p->rgx))
		return PTR_ERR(p->rgx);
	/* MFG_CFG as 4.9 computes it; it must be the stock mfg_cfg node (ours) */
	cfg_pa = res->start + MFG_CFG_OFFSET;
	cfg = of_find_compatible_node(NULL, NULL, "mediatek,mfgcfg");
	if (!cfg || of_address_to_resource(cfg, 0, &r) || r.start != cfg_pa) {
		of_node_put(cfg);
		return dev_err_probe(dev, -ENODEV, "gpu: mfg_cfg node is not at RGX + 0xffe000\n");
	}
	of_node_put(cfg);
	p->mfgcfg = devm_ioremap(dev, cfg_pa, MFG_CFG_SIZE);
	if (!p->mfgcfg)
		return -ENOMEM;

	p->mux = devm_clk_get(dev, "clk_mux");
	if (IS_ERR(p->mux))
		return dev_err_probe(dev, PTR_ERR(p->mux), "gpu: clk_mux\n");
	p->main_parent = devm_clk_get(dev, "clk_main_parent");
	if (IS_ERR(p->main_parent))
		return dev_err_probe(dev, PTR_ERR(p->main_parent), "gpu: clk_main_parent\n");
	p->sub_parent = devm_clk_get(dev, "clk_sub_parent");
	if (IS_ERR(p->sub_parent))
		return dev_err_probe(dev, PTR_ERR(p->sub_parent), "gpu: clk_sub_parent\n");
	p->vcore = devm_regulator_get_optional(dev, "dvfsrc-vcore");
	if (IS_ERR(p->vcore)) {
		if (PTR_ERR(p->vcore) == -EPROBE_DEFER)
			return -EPROBE_DEFER;
		dev_info(dev, "gpu: no dvfsrc-vcore supply (%ld): clk26m only\n", PTR_ERR(p->vcore));
		p->vcore = NULL;
	}

	/* SPM and INFRACFG_AO: of_iomap without request, scpsys owns them */
	scp = of_find_compatible_node(NULL, NULL, "mediatek,mt6765-scpsys");
	ifr = scp ? of_parse_phandle(scp, "infracfg", 0) : NULL;
	p->spm = map_checked(dev, scp, SPM_BASE, "SPM (scpsys reg 0)");
	p->ifr = map_checked(dev, ifr, IFR_BASE, "INFRACFG_AO (scpsys infracfg)");
	of_node_put(ifr);
	of_node_put(scp);
	if (!p->spm || !p->ifr)
		return -ENODEV;

	p->boot_sta = readl(p->spm + SPM_PWR_STATUS);
	p->boot_sta2 = readl(p->spm + SPM_PWR_STATUS_2ND);
	scnprintf(p->result, sizeof(p->result), "status=not-run boot_mfg=%s",
		  mfg_state(p->boot_sta, p->boot_sta2));
	platform_set_drvdata(pdev, p);

	buf = kmalloc(PAGE_SIZE, GFP_KERNEL);
	if (buf) {
		snapshot(p, buf, PAGE_SIZE);
		dev_info(dev, "gpu: stage-1 snapshot:\n%s", buf);
		kfree(buf);
	}
	dev_info(dev, "gpu: %s; GPU left off, write 1 to id_test to run\n", p->result);
	return 0;
}

static const struct of_device_id gpup_ids[] = {
	{ .compatible = "mediatek,doma" },	/* 4.9 sysinfo.h:73, pvr_platform_drv.c:243-244 */
	{ }
};
MODULE_DEVICE_TABLE(of, gpup_ids);

static struct platform_driver gpup_driver = {
	.probe = gpup_probe,
	.driver = {
		.name = "x652-gpu-probe",
		.of_match_table = gpup_ids,
		.dev_groups = gpup_groups,
	},
};
module_platform_driver(gpup_driver);
MODULE_DESCRIPTION("X652 GE8320 stage-1 power and ID probe (not the GPU driver)");
MODULE_LICENSE("GPL");
