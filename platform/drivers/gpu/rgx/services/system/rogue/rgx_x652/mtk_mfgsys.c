/*
 * Copyright (C) 2015 MediaTek Inc.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 */

/*
 * X652 6.12 MFG system glue for DDK 1.10@5130912 (MT6765, GE8320).
 *
 * Replaces the 4.9 rgx_mtk/mt6765/mtk_mfgsys.c ("mfgsys.c"), which drove the
 * GPU power through the MTK gpufreq driver (mt_gpufreq_enable_MTCMOS,
 * mt_gpufreq_voltage_enable_set) and reported to GED. Neither exists on the
 * X652 6.12 kernel, so the power sequence is done here, exactly as
 * platform/drivers/gpu/x652-gpu-probe.c does it (validated on the phone, run 22:
 * MFG on, BVNC 22.87.104.18 read, MFG off). That file cites every 4.9 source
 * line (clk-mt6765-pg.c "pg.c", mtk_gpufreq_core.c "gpufreq.c", mfgsys.c);
 * the citations are repeated here where the step is done.
 *
 * Kept from 4.9: the call structure (MTKRGXDeviceInit, MTKDevPre/PostPowerState,
 * MTKInitHWAPM with MTK_USE_HW_APM, core0 left to the hardware APM), the HWAPM
 * register table, MTKFWDump, MTKSystemPre/PostPowerState (no-ops in 4.9).
 * Not ported (no 6.12 provider; PORTING.md "MTK glue"): GED logs and DVFS
 * hooks, gpufreq DVFS/OPP table/input boost/power limit, SSPM fdvfs, MET,
 * hibernation restore, PBM notify. The GPU runs at one clock for the life
 * of the driver (see x652_mfg_pick_clock).
 * "ours" marks what 4.9 does not do (poll bounds, status checks, clock choice).
 */

#include <linux/bits.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>

#include "mtk_mfgsys.h"
#include "pvrsrv.h"
#include "rgxdevice.h"
#include "device.h"
#include "pvr_debug.h"
#include "pvr_notifier.h"
#include "process_stats.h"

/* SPM (stock DT scpsys@10001000 reg 1; pg.c:2966): pg.c:139-145, 154-155, 167-168, 173 */
#define SPM_BASE		0x10006000
#define SPM_PWR_STATUS		0x180
#define SPM_PWR_STATUS_2ND	0x184
#define SPM_MFG_ASYNC_PWR_CON	0x334
#define SPM_MFG_PWR_CON		0x338
#define PWR_RST_B		BIT(0)
#define PWR_ISO			BIT(1)
#define PWR_ON			BIT(2)
#define PWR_ON_2ND		BIT(3)
#define PWR_CLK_DIS		BIT(4)
#define SRAM_PDN		BIT(8)		/* MFG_SRAM_PDN: pg.c:341 */
#define SRAM_PDN_ACK		BIT(12)		/* pg.c:342-343 */
#define STA_MFG			BIT(4)		/* pg.c:318 */
#define STA_MFG_CORE0		BIT(7)		/* pg.c:321 */
#define STA_MFG_ASYNC		BIT(23)		/* pg.c:322 */
/* INFRACFG_AO (stock scpsys@10001000 reg 0; pg.c:2965): pg.c:181-188, MFG masks :293-298 */
#define IFR_BASE		0x10001000
#define IFR_PROTECTEN_STA1	0x228
#define IFR_PROTECTEN_SET	0x2a0
#define IFR_PROTECTEN_CLR	0x2a4
#define MFG_PROT_STEP1		BIT(25)
#define MFG_PROT_STEP2		(BIT(21) | BIT(22))
#define MFG_PROT_ALL		(MFG_PROT_STEP1 | MFG_PROT_STEP2)
/* MFG_CFG = RGX base + 0xffe000, 0x1000 mapped (mfgsys.c:308-309, 1460-1461; stock DT mfg_cfg@13ffe000) */
#define MFG_CFG_OFFSET		0xffe000
#define MFG_CFG_SIZE		0x1000
/* 4.9 first power-on runs at OPP 0 (__mt_gpufreq_set_initial, gpufreq.c:2342-2351); segment 2: 650000 kHz, 0.8 V */
#define MFG_OPP0_HZ		650000000UL
/* VCORE_OPP_0 = 800000 uV (4.9 helio-dvfsrc-opp-mt6765.c:94); 6.12 dvfsrc-vcore table [3] */
#define VCORE_OPP0_UV		800000
#define VCORE_MIN_UV		650000		/* table [0]: no request, as 4.9 VCORE_OPP_UNREQ */
#define POLL_US			10000		/* ours: 4.9 polls without a bound */

/*
 * DVFS (X652 6.12): the DDK's devfreq DVFS (SUPPORT_LINUX_DVFS, pvr_dvfs_device.c,
 * simple_ondemand) over the 4.9 operating points instead of GED DVFS. This phone is
 * segment 2: stock dmesg "g_efuse_id = 0x00000001, g_segment_id = 2" (MT6762_SEGMENT,
 * gpufreq.c:2460-2470), table segment 2 (mtk_gpufreq_core.h:29-35, gpufreq.c:136-139,
 * 2520-2523): 650/500/400 MHz at 0.80/0.70/0.65 V. 4.9 reaches the voltage through a Vcore
 * OPP request (__mt_gpufreq_vcore_volt_switch, gpufreq.c:1350-1364: > 0.70 V -> VCORE_OPP_0,
 * > 0.65 V -> VCORE_OPP_1, else VCORE_OPP_3), here the dvfsrc-vcore levels 800000, 700000
 * and 650000 uV (mtk-dvfsrc-regulator.c mt6765_voltages).
 */
static const IMG_OPP x652_opp[] = {
	{ 650000, 400000000 },
	{ 700000, 500000000 },
	{ 800000, 650000000 },
};
#define X652_DVFS_POLL_MS	50	/* ours */
#define X652_DVFS_UP		85	/* ours: simple_ondemand thresholds */
#define X652_DVFS_DOWN		10
#define X652_HZ_SLACK		1000000	/* PLL PCW rounding (LK leaves 459999970 Hz) */

/* MTKInitHWAPM, mfgsys.c:315-327 */
static const struct { u16 off; u32 val; } hwapm_init[] = {
	{ 0x504, 0x01a80000 }, { 0x508, 0x00080010 }, { 0x50c, 0x00100008 },
	{ 0x510, 0x00b800c8 }, { 0x514, 0x00b000c0 }, { 0x518, 0x00c000c8 },
	{ 0x51c, 0x00b000b8 }, { 0x520, 0x00d000d0 }, { 0x524, 0x00d000d0 },
	{ 0x528, 0x00d00000 }, { 0x024, 0x9004001b }, { 0x024, 0x8004001b },
};

static bool main_clk = true;
module_param(main_clk, bool, 0444);
MODULE_PARM_DESC(main_clk, "Run on MFGPLL as 4.9 (needs the Vcore OPP0 request and MFGPLL <= 650 MHz), else clk26m");

static bool dvfs = true;
module_param(dvfs, bool, 0444);
MODULE_PARM_DESC(dvfs, "GPU DVFS over the 4.9 segment-2 OPPs (400/500/650 MHz); 0: keep the clock found at probe");

static unsigned int gpu_debug_enable;
module_param(gpu_debug_enable, uint, 0644);	/* 4.9 mfgsys.c:1535 */

/*
 * 4.9 defines these in drivers/misc/mediatek/gpu/hal/mtk_gpu_utility.c:24,452
 * for MTK memory reporters; process_stats.c assigns them. The X652 6.12
 * kernel has no GPU HAL and no consumer, so the storage lives here, with the
 * types process_stats.h declares (the 4.9 HAL has void for the dump hook).
 */
unsigned int (*mtk_get_gpu_memory_usage_fp)(void);
bool (*mtk_dump_gpu_memory_usage_fp)(void);

struct x652_mfg {
	struct device *dev;
	void __iomem *spm, *ifr, *mfgcfg;
	struct clk *mux, *main_parent, *sub_parent, *src;
	struct regulator *vcore;	/* dvfsrc-vcore; NULL: no Vcore request, clk26m only */
	bool vcore_req;
	bool powered;
	bool ready;
	struct clk *pll;		/* mfgpll (mfgpll_ck is a 1:1 factor without CLK_SET_RATE_PARENT) */
	unsigned int opp_uv;		/* Vcore level asked for while powered */
	bool dvfs;
	IMG_OPP fixed_opp;		/* DVFS off: the probe clock as the only OPP */
};

static struct x652_mfg gsMfg;

struct x652_mtcmos {
	const char *name;
	u32 con, sta;
};

/* pg.c:1766-1845 (async), :1369-1430 (mfg); core0 is left to the HW APM */
static const struct x652_mtcmos d_async = { "mfg_async", SPM_MFG_ASYNC_PWR_CON, STA_MFG_ASYNC };
static const struct x652_mtcmos d_mfg = { "mfg", SPM_MFG_PWR_CON, STA_MFG };

/* spm_write = mt_reg_sync_writel: write, then mb() (pg.c:57-64) */
static void x652_wr(void __iomem *a, u32 v)
{
	writel(v, a);
	mb();	/* as the 4.9 macro */
}

static void x652_pwr_con(struct x652_mfg *p, u32 reg, u32 set, u32 clr)
{
	void __iomem *a = p->spm + reg;

	x652_wr(a, (readl(a) & ~clr) | set);
}

/* bit 0: PWR_STATUS & mask, bit 1: PWR_STATUS_2ND & mask (sys_get_state_op, pg.c:2324-2330) */
static u32 x652_sta(struct x652_mfg *p, u32 mask)
{
	u32 s1 = readl(p->spm + SPM_PWR_STATUS) & mask;
	u32 s2 = readl(p->spm + SPM_PWR_STATUS_2ND) & mask;

	return (s1 ? 1U : 0U) | (s2 ? 2U : 0U);
}

/* power part of spm_mtcmos_ctrl_mfg{_async,}_pwr(STA_POWER_ON): async :1812-1839, mfg :1405-1427 */
static int x652_mtcmos_on(struct x652_mfg *p, const struct x652_mtcmos *d)
{
	u32 v;
	int ret;

	x652_pwr_con(p, d->con, PWR_ON, 0);
	x652_pwr_con(p, d->con, PWR_ON_2ND, 0);
	ret = read_poll_timeout_atomic(x652_sta, v, v == 3, 1, POLL_US, false, p, d->sta);
	if (ret) {
		dev_err(p->dev, "rgx: %s on: PWR_ACK timeout, status %#x/%#x pwr_con %#x\n",
			d->name, readl(p->spm + SPM_PWR_STATUS),
			readl(p->spm + SPM_PWR_STATUS_2ND), readl(p->spm + d->con));
		return ret;
	}
	x652_pwr_con(p, d->con, 0, PWR_CLK_DIS);
	x652_pwr_con(p, d->con, 0, PWR_ISO);
	x652_pwr_con(p, d->con, PWR_RST_B, 0);
	return 0;
}

/* power part of ..._pwr(STA_POWER_DOWN): async :1782-1805, mfg :1381-1399 */
static int x652_mtcmos_off(struct x652_mfg *p, const struct x652_mtcmos *d)
{
	u32 v;
	int ret;

	x652_pwr_con(p, d->con, PWR_ISO, 0);
	x652_pwr_con(p, d->con, PWR_CLK_DIS, 0);
	x652_pwr_con(p, d->con, 0, PWR_RST_B);
	x652_pwr_con(p, d->con, 0, PWR_ON);
	x652_pwr_con(p, d->con, 0, PWR_ON_2ND);
	ret = read_poll_timeout_atomic(x652_sta, v, v == 0, 1, POLL_US, false, p, d->sta);
	if (ret)
		dev_err(p->dev, "rgx: %s off: PWR_ACK timeout, pwr_con %#x\n",
			d->name, readl(p->spm + d->con));
	return ret;
}

/* spm_mtcmos_ctrl_mfg_bus_prot(STA_POWER_ON), run by pg_prepare after the power part (pg.c:2684) */
static int x652_bus_prot_on(struct x652_mfg *p)
{
	u32 v;
	int ret;

	x652_pwr_con(p, SPM_MFG_PWR_CON, 0, SRAM_PDN);				/* :1340 */
	ret = readl_poll_timeout_atomic(p->spm + SPM_MFG_PWR_CON, v,		/* :1343-1344 */
					!(v & SRAM_PDN_ACK), 1, POLL_US);
	if (ret) {
		dev_err(p->dev, "rgx: mfg SRAM_PDN_ACK timeout: pwr_con %#x\n", v);
		return ret;	/* ours: protect is not released with the SRAM down */
	}
	x652_wr(p->ifr + IFR_PROTECTEN_CLR, MFG_PROT_STEP2);			/* :1349 */
	x652_wr(p->ifr + IFR_PROTECTEN_CLR, MFG_PROT_STEP1);			/* :1356 */
	/* ours: no MFG access until STA1 shows the release (4.9 does not wait, :1350-1360) */
	ret = readl_poll_timeout_atomic(p->ifr + IFR_PROTECTEN_STA1, v,
					!(v & MFG_PROT_ALL), 1, POLL_US);
	if (ret)
		dev_err(p->dev, "rgx: mfg bus protect release timeout: sta1 %#x\n", v);
	return ret;
}

/* spm_mtcmos_ctrl_mfg_bus_prot(STA_POWER_DOWN), run by pg_unprepare first (pg.c:2708) */
static int x652_bus_prot_off(struct x652_mfg *p)
{
	int ret, err = 0;
	u32 v;

	x652_wr(p->ifr + IFR_PROTECTEN_SET, MFG_PROT_STEP1);			/* :1311 */
	ret = readl_poll_timeout_atomic(p->ifr + IFR_PROTECTEN_STA1, v,	/* :1313-1316 */
		(v & MFG_PROT_STEP1) == MFG_PROT_STEP1, 1, POLL_US);
	err = err ?: ret;
	x652_wr(p->ifr + IFR_PROTECTEN_SET, MFG_PROT_STEP2);			/* :1321 */
	ret = readl_poll_timeout_atomic(p->ifr + IFR_PROTECTEN_STA1, v,	/* :1323-1326 */
		(v & MFG_PROT_STEP2) == MFG_PROT_STEP2, 1, POLL_US);
	err = err ?: ret;
	x652_pwr_con(p, SPM_MFG_PWR_CON, SRAM_PDN, 0);				/* :1331 */
	ret = readl_poll_timeout_atomic(p->spm + SPM_MFG_PWR_CON, v,		/* :1334-1336 */
		v & SRAM_PDN_ACK, 1, POLL_US);
	err = err ?: ret;
	if (err)
		dev_err(p->dev, "rgx: mfg bus protect/SRAM down: an ack timed out\n");
	return err;
}

/* __mt_gpufreq_switch_to_clksrc, gpufreq.c:1490-1515 */
static int x652_switch_to_clksrc(struct x652_mfg *p, struct clk *src)
{
	int ret = clk_prepare_enable(p->mux);

	if (ret)
		return ret;
	ret = clk_set_parent(p->mux, src);
	clk_disable_unprepare(p->mux);
	return ret;
}

/* BUCK_ON: mt_gpufreq_voltage_enable_set(1) -> PM_QOS_VCORE_OPP = VCORE_OPP_0 (gpufreq.c:391-428, 1350-1364, 1653-1684) */
static void x652_vcore_on(struct x652_mfg *p)
{
	if (p->vcore && !p->vcore_req)
		p->vcore_req = !regulator_set_voltage(p->vcore, p->opp_uv, VCORE_OPP0_UV);
}

/* BUCK_OFF: bucks_disable (gpufreq.c:1686) -> VCORE_OPP_UNREQ (:1361-1362) */
static void x652_vcore_off(struct x652_mfg *p)
{
	if (p->vcore_req && !regulator_set_voltage(p->vcore, VCORE_MIN_UV, VCORE_OPP0_UV))
		p->vcore_req = false;
}

/*
 * MTKDisableMfgClock (mfgsys.c:277-299) -> mt_gpufreq_disable_MTCMOS(true)
 * (gpufreq.c:371-384): mfg (bus protect, power), mfg_async, mux back to the
 * sub parent; then BUCK_OFF. Every step runs even if one fails (ours).
 */
static int x652_mfg_power_off(struct x652_mfg *p)
{
	int err = 0;

	err = x652_bus_prot_off(p) ?: err;					/* pg.c:2708 */
	err = x652_mtcmos_off(p, &d_mfg) ?: err;				/* pg.c:2731 */
	err = x652_mtcmos_off(p, &d_async) ?: err;				/* :377 */
	clk_disable_unprepare(p->mux);		/* pre_clk1 "mfg_sel" of mtcmos_mfg_async, pg.c:2733-2746 */
	err = x652_switch_to_clksrc(p, p->sub_parent) ?: err;			/* :380 */
	clk_disable_unprepare(p->mux);						/* :381 */
	x652_vcore_off(p);
	p->powered = false;
	if (gpu_debug_enable)
		dev_info(p->dev, "rgx: MFG off (%d), status %#x/%#x\n", err,
			 readl(p->spm + SPM_PWR_STATUS), readl(p->spm + SPM_PWR_STATUS_2ND));
	return err;
}

/*
 * MTKEnableMfgClock (mfgsys.c:253-275) -> BUCK_ON, mt_gpufreq_enable_MTCMOS(true)
 * (gpufreq.c:341-366, MTK_USE_HW_APM: core0 is not switched by software), then
 * MTKInitHWAPM (mfgsys.c:302-327) as MTKDevPostPowerState (:972-1006) does.
 */
static int x652_mfg_power_on(struct x652_mfg *p)
{
	bool mux_on = false, async_clk = false, async_on = false, mfg_on = false;
	u32 s1, s2, prot, need = STA_MFG_ASYNC | STA_MFG;
	unsigned int i;
	int ret;

	x652_vcore_on(p);
	ret = clk_prepare_enable(p->mux);					/* :344 */
	if (ret)
		goto fail;
	mux_on = true;
	ret = x652_switch_to_clksrc(p, p->src);					/* :348 */
	if (ret)
		goto fail;
	ret = clk_prepare_enable(p->mux);	/* pre_clk1 of mtcmos_mfg_async (pg.c:2816, 2872, 2634-2655) */
	if (ret)
		goto fail;
	async_clk = true;
	async_on = true;
	ret = x652_mtcmos_on(p, &d_async);					/* :350 */
	if (ret)
		goto fail;
	mfg_on = true;
	ret = x652_mtcmos_on(p, &d_mfg);					/* :354 */
	if (!ret)
		ret = x652_bus_prot_on(p);
	if (ret)
		goto fail;

	/* ours: both domains on and MFG not bus-protected before the first MFG access */
	s1 = readl(p->spm + SPM_PWR_STATUS);
	s2 = readl(p->spm + SPM_PWR_STATUS_2ND);
	prot = readl(p->ifr + IFR_PROTECTEN_STA1);
	if ((s1 & need) != need || (s2 & need) != need || (prot & MFG_PROT_ALL)) {
		dev_err(p->dev, "rgx: MFG not ready: status %#x/%#x sta1 %#x\n", s1, s2, prot);
		ret = -EIO;
		goto fail;
	}

#if defined(MTK_USE_HW_APM)
	/* MTKInitHWAPM: mfg_writel = writel + wmb (mfgsys.c:60-62) */
	for (i = 0; i < ARRAY_SIZE(hwapm_init); i++) {
		writel(hwapm_init[i].val, p->mfgcfg + hwapm_init[i].off);
		wmb();	/* as mfg_writel */
	}
#else
	PVR_UNREFERENCED_PARAMETER(i);
#endif
	p->powered = true;
	if (gpu_debug_enable)
		dev_info(p->dev, "rgx: MFG on at %lu Hz, status %#x/%#x, hwapm 0x24=%#x\n",
			 clk_get_rate(p->mux), s1, s2, readl(p->mfgcfg + 0x24));
	return 0;

fail:
	dev_err(p->dev, "rgx: MFG power-on failed (%d)\n", ret);
	if (mfg_on) {
		x652_bus_prot_off(p);
		x652_mtcmos_off(p, &d_mfg);
	}
	if (async_on)
		x652_mtcmos_off(p, &d_async);
	if (async_clk)
		clk_disable_unprepare(p->mux);
	if (mux_on) {
		x652_switch_to_clksrc(p, p->sub_parent);
		clk_disable_unprepare(p->mux);
	}
	x652_vcore_off(p);
	return ret;
}

/* lowest table voltage that covers hz; above the table: more than any level */
static unsigned int x652_need_uv(unsigned long hz)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(x652_opp); i++)
		if (hz <= x652_opp[i].ui32Freq + X652_HZ_SLACK)
			return x652_opp[i].ui32Volt;
	return VCORE_OPP0_UV + 1;
}

/*
 * DDK DVFS callbacks (pvr_dvfs_device.c devfreq_target: voltage first when going up,
 * frequency first when going down; GPU idled, DDK power lock held). Invariant (ours):
 * the Vcore request never drops below what the PLL's actual rate needs, and the
 * clock is never raised above what the requested level covers.
 */
static void x652_dvfs_set_voltage(IMG_UINT32 uv)
{
	struct x652_mfg *p = &gsMfg;
	unsigned int need;

	if (!p->dvfs)
		return;
	need = x652_need_uv(clk_get_rate(p->main_parent));
	if (uv < need)
		uv = need;
	if (uv < VCORE_MIN_UV || uv > VCORE_OPP0_UV)
		return;
	if (p->vcore_req && regulator_set_voltage(p->vcore, uv, VCORE_OPP0_UV)) {
		dev_err(p->dev, "rgx: Vcore request %u uV failed, keeping %u uV\n", uv, p->opp_uv);
		return;
	}
	p->opp_uv = uv;
}

static void x652_dvfs_set_frequency(IMG_UINT32 hz)
{
	struct x652_mfg *p = &gsMfg;
	unsigned long cur, got;
	int ret;

	if (!p->dvfs)
		return;
	cur = clk_get_rate(p->main_parent);
	if (hz + X652_HZ_SLACK >= cur && hz <= cur + X652_HZ_SLACK)
		return;
	if (hz > MFG_OPP0_HZ || x652_need_uv(hz) > p->opp_uv) {
		dev_err(p->dev, "rgx: %u Hz refused at Vcore %u uV\n", hz, p->opp_uv);
		return;
	}
	/* gpufreq.c:1466-1476 (no FHCTL): park on clk26m, new PCW/post divider, back to MFGPLL */
	if (p->powered && x652_switch_to_clksrc(p, p->sub_parent))
		return;
	ret = clk_set_rate(p->pll, hz);
	udelay(20);	/* gpufreq.c:1473 */
	if (p->powered && x652_switch_to_clksrc(p, p->main_parent))
		dev_err(p->dev, "rgx: back to MFGPLL failed\n");
	got = clk_get_rate(p->main_parent);
	if (ret || got + X652_HZ_SLACK < hz || got > hz + X652_HZ_SLACK)
		dev_err(p->dev, "rgx: MFGPLL %u Hz requested, %lu Hz set (%d)\n", hz, got, ret);
	else if (gpu_debug_enable)
		dev_info(p->dev, "rgx: MFGPLL %lu -> %lu Hz, Vcore %u uV\n", cur, got, p->opp_uv);
}

/* the DDK reads this before InitDVFS (pvrsrv.c PVRSRVCommonDeviceCreate) */
static void x652_mfg_dvfs_setup(struct x652_mfg *p, PVRSRV_DEVICE_CONFIG *cfg, unsigned long rate)
{
	IMG_DVFS_DEVICE_CFG *d = &cfg->sDVFS.sDVFSDeviceCfg;
	struct clk *pll = clk_get_parent(p->main_parent);

	p->dvfs = dvfs && p->src == p->main_parent && p->vcore && pll &&
		  !strcmp(__clk_get_name(pll), "mfgpll");
	if (p->dvfs) {
		p->pll = pll;
		d->pasOPPTable = x652_opp;
		d->ui32OPPTableSize = ARRAY_SIZE(x652_opp);
		dev_info(p->dev, "rgx: DVFS 400/500/650 MHz (4.9 segment 2)\n");
	} else {
		p->fixed_opp.ui32Volt = VCORE_OPP0_UV;
		p->fixed_opp.ui32Freq = rate;
		d->pasOPPTable = &p->fixed_opp;
		d->ui32OPPTableSize = 1;
		dev_info(p->dev, "rgx: DVFS off, fixed %lu Hz\n", rate);
	}
	d->ui32PollMs = X652_DVFS_POLL_MS;
	d->bIdleReq = IMG_TRUE;
	d->pfnSetFrequency = x652_dvfs_set_frequency;
	d->pfnSetVoltage = x652_dvfs_set_voltage;
	cfg->sDVFS.sDVFSGovernorCfg.ui32UpThreshold = X652_DVFS_UP;
	cfg->sDVFS.sDVFSGovernorCfg.ui32DownDifferential = X652_DVFS_DOWN;
}

/*
 * ours: one GPU clock for the life of the driver. 4.9 starts at OPP 0 (MFGPLL,
 * 650 MHz, Vcore 0.8 V) and lets GED DVFS move it, telling the DDK each time
 * (MTKWriteBackFreqToRGX). Without DVFS the 4.9 OPP 0 conditions are checked
 * once, as x652-gpu-probe does: Vcore OPP0 granted and MFGPLL in (0, 650 MHz];
 * otherwise clk26m.
 */
static void x652_mfg_pick_clock(struct x652_mfg *p)
{
	unsigned long rate = clk_get_rate(p->main_parent);
	int uv = -ENODEV;

	p->src = p->sub_parent;
	if (!main_clk) {
		dev_info(p->dev, "rgx: main_clk=0: clk26m\n");
		return;
	}
	if (p->vcore) {
		x652_vcore_on(p);
		uv = regulator_get_voltage(p->vcore);
		x652_vcore_off(p);
	}
	if (uv != VCORE_OPP0_UV)
		dev_warn(p->dev, "rgx: no Vcore OPP0 (%d uV): clk26m\n", uv);
	else if (!rate || rate > MFG_OPP0_HZ)
		dev_warn(p->dev, "rgx: MFGPLL %lu Hz outside the 4.9 OPP0: clk26m\n", rate);
	else {
		p->src = p->main_parent;
		dev_info(p->dev, "rgx: MFGPLL %lu Hz (4.9 OPP0 path)\n", rate);
	}
}

/* of_iomap of reg 0 of np, only if it starts at base (ours); mapping only, no access */
static void __iomem *x652_map_checked(struct device *dev, struct device_node *np,
				      phys_addr_t base, const char *what)
{
	struct resource r;

	if (!np || of_address_to_resource(np, 0, &r) || r.start != base) {
		dev_err(dev, "rgx: %s is not at %pa\n", what, &base);
		return NULL;
	}
	return of_iomap(np, 0);
}

static void x652_mfg_release(struct x652_mfg *p)
{
	if (p->spm)
		iounmap(p->spm);
	if (p->ifr)
		iounmap(p->ifr);
	if (p->mfgcfg)
		iounmap(p->mfgcfg);
	if (p->vcore)
		regulator_put(p->vcore);
	if (!IS_ERR_OR_NULL(p->mux))
		clk_put(p->mux);
	if (!IS_ERR_OR_NULL(p->main_parent))
		clk_put(p->main_parent);
	if (!IS_ERR_OR_NULL(p->sub_parent))
		clk_put(p->sub_parent);
	memset(p, 0, sizeof(*p));
}

/* ours: resources of the mfg_doma node (board/x652/mt6765-x652-gpu.dtsi), as x652-gpu-probe takes them */
static int x652_mfg_acquire(struct x652_mfg *p, struct device *dev, phys_addr_t rgx_base)
{
	struct device_node *scp, *ifr, *cfg;
	struct resource r;
	phys_addr_t cfg_pa = rgx_base + MFG_CFG_OFFSET;
	int ret;

	p->dev = dev;
	p->opp_uv = VCORE_OPP0_UV;	/* 4.9 first power-on at OPP 0 (gpufreq.c:2342-2351) */
	if (dev->pm_domain)	/* genpd must not own MFG while it is switched here (ours) */
		return -EBUSY;

	cfg = of_find_compatible_node(NULL, NULL, "mediatek,mfgcfg");
	ret = (!cfg || of_address_to_resource(cfg, 0, &r) || r.start != cfg_pa) ? -ENODEV : 0;
	of_node_put(cfg);
	if (ret) {
		dev_err(dev, "rgx: mfg_cfg node is not at RGX + 0xffe000\n");
		return ret;
	}
	p->mfgcfg = ioremap(cfg_pa, MFG_CFG_SIZE);	/* 4.9 OSMapPhysToLin(gsRegsPBase, 0x1000, 0) */
	if (!p->mfgcfg)
		return -ENOMEM;

	p->mux = clk_get(dev, "clk_mux");
	if (IS_ERR(p->mux))
		return PTR_ERR(p->mux);
	p->main_parent = clk_get(dev, "clk_main_parent");
	if (IS_ERR(p->main_parent))
		return PTR_ERR(p->main_parent);
	p->sub_parent = clk_get(dev, "clk_sub_parent");
	if (IS_ERR(p->sub_parent))
		return PTR_ERR(p->sub_parent);
	p->vcore = regulator_get_optional(dev, "dvfsrc-vcore");
	if (IS_ERR(p->vcore)) {
		ret = PTR_ERR(p->vcore);
		p->vcore = NULL;
		if (ret == -EPROBE_DEFER)
			return ret;
		dev_info(dev, "rgx: no dvfsrc-vcore supply (%d): clk26m only\n", ret);
	}

	/* SPM and INFRACFG_AO: of_iomap without request, scpsys owns them */
	scp = of_find_compatible_node(NULL, NULL, "mediatek,mt6765-scpsys");
	ifr = scp ? of_parse_phandle(scp, "infracfg", 0) : NULL;
	p->spm = x652_map_checked(dev, scp, SPM_BASE, "SPM (scpsys reg 0)");
	p->ifr = x652_map_checked(dev, ifr, IFR_BASE, "INFRACFG_AO (scpsys infracfg)");
	of_node_put(ifr);
	of_node_put(scp);
	if (!p->spm || !p->ifr)
		return -ENODEV;
	return 0;
}

static PVRSRV_DEVICE_NODE *MTKGetRGXDevNode(void)
{
	PVRSRV_DATA *psPVRSRVData = PVRSRVGetPVRSRVData();
	PVRSRV_DEVICE_NODE *psDeviceNode;

	if (!psPVRSRVData)
		return NULL;

	/* Native Services owns a linked list, not the stock helper's array. */
	for (psDeviceNode = psPVRSRVData->psDeviceNodeList;
	     psDeviceNode; psDeviceNode = psDeviceNode->psNext) {
		if (psDeviceNode->psDevConfig)
			return psDeviceNode;
	}
	return NULL;
}

void MTKDisablePowerDomain(void)
{
}

PVRSRV_ERROR MTKDevPrePowerState(IMG_HANDLE hSysData,
	PVRSRV_DEV_POWER_STATE eNewPowerState,
	PVRSRV_DEV_POWER_STATE eCurrentPowerState,
	IMG_BOOL bForced)
{
	PVR_UNREFERENCED_PARAMETER(hSysData);
	PVR_UNREFERENCED_PARAMETER(bForced);

	/* mfgsys.c:934-970: ON -> OFF: MTKDeInitHWAPM (no register access in 4.9), MTKDisableMfgClock */
	if (eNewPowerState == PVRSRV_DEV_POWER_STATE_OFF &&
	    eCurrentPowerState == PVRSRV_DEV_POWER_STATE_ON &&
	    gsMfg.ready && gsMfg.powered)
		x652_mfg_power_off(&gsMfg);
	return PVRSRV_OK;
}

PVRSRV_ERROR MTKDevPostPowerState(IMG_HANDLE hSysData,
	PVRSRV_DEV_POWER_STATE eNewPowerState,
	PVRSRV_DEV_POWER_STATE eCurrentPowerState,
	IMG_BOOL bForced)
{
	PVR_UNREFERENCED_PARAMETER(hSysData);
	PVR_UNREFERENCED_PARAMETER(bForced);

	/* mfgsys.c:972-1006: OFF -> ON: MTKEnableMfgClock, MTKInitHWAPM */
	if (eCurrentPowerState == PVRSRV_DEV_POWER_STATE_OFF &&
	    eNewPowerState == PVRSRV_DEV_POWER_STATE_ON) {
		if (!gsMfg.ready)
			return PVRSRV_ERROR_INIT_FAILURE;	/* ours */
		if (!gsMfg.powered && x652_mfg_power_on(&gsMfg))
			return PVRSRV_ERROR_DEVICE_POWER_CHANGE_FAILURE;	/* ours: 4.9 returns OK */
	}
	return PVRSRV_OK;
}

/* 4.9 mfgsys.c:1008-1022: no-ops */
PVRSRV_ERROR MTKSystemPrePowerState(PVRSRV_SYS_POWER_STATE eNewPowerState)
{
	return PVRSRV_OK;
}

PVRSRV_ERROR MTKSystemPostPowerState(PVRSRV_SYS_POWER_STATE eNewPowerState)
{
	return PVRSRV_OK;
}

/* 4.9 mfgsys.c:1255-1386: only GED/gpufreq/hibernation hooks and the HWAPM mapping (done in MTKRGXDeviceInit) */
PVRSRV_ERROR MTKMFGSystemInit(void)
{
	return PVRSRV_OK;
}

void MTKMFGSystemDeInit(void)
{
}

/*
 * 4.9 mfgsys.c:1434-1477: GED log buffers, BUCK_ON, MTKEnableMfgClock,
 * MTKInitHWAPM, SORgxGpuUtilStatsRegister (for GED DVFS loading), then
 * MTKDisableMfgClock. Here: resources, clock choice, the same power-on/off
 * once (so a broken power path fails the probe, ours), and the core clock the
 * DDK hands to the firmware.
 */
int MTKRGXDeviceInit(PVRSRV_DEVICE_CONFIG *psDevConfig)
{
	struct x652_mfg *p = &gsMfg;
	RGX_DATA *psRGXData;
	unsigned long rate;
	int ret;

	if (!psDevConfig || !psDevConfig->pvOSDevice || p->ready)
		return -EINVAL;
	ret = x652_mfg_acquire(p, psDevConfig->pvOSDevice, psDevConfig->sRegsCpuPBase.uiAddr);
	if (ret)
		goto err;
	if ((readl(p->spm + SPM_PWR_STATUS) | readl(p->spm + SPM_PWR_STATUS_2ND)) &
	    (STA_MFG | STA_MFG_ASYNC | STA_MFG_CORE0))
		dev_warn(p->dev, "rgx: MFG already (partly) on at probe\n");

	x652_mfg_pick_clock(p);
	ret = x652_mfg_power_on(p);
	if (ret)
		goto err;
	rate = clk_get_rate(p->mux);
	ret = x652_mfg_power_off(p);
	if (ret)
		dev_warn(p->dev, "rgx: init power-off incomplete (%d)\n", ret);

	/* MTKWriteBackFreqToRGX (mfgsys.c:169-177): the DDK core clock is the running clock */
	psRGXData = (RGX_DATA *)psDevConfig->hDevData;
	if (rate && psRGXData && psRGXData->psRGXTimingInfo)
		psRGXData->psRGXTimingInfo->ui32CoreClockSpeed = rate;
	dev_info(p->dev, "rgx: MFG power path ok, core clock %lu Hz\n", rate);
	x652_mfg_dvfs_setup(p, psDevConfig, rate);
	p->ready = true;
	return 0;

err:
	if (ret != -EPROBE_DEFER)
		dev_err(psDevConfig->pvOSDevice, "rgx: MFG init failed (%d)\n", ret);
	x652_mfg_release(p);
	return ret;
}

int MTKRGXDeviceDeInit(PVRSRV_DEVICE_CONFIG *psDevConfig)
{
	PVR_UNREFERENCED_PARAMETER(psDevConfig);

	if (gsMfg.powered)
		x652_mfg_power_off(&gsMfg);
	x652_mfg_release(&gsMfg);
	return 0;
}

/* 4.9 mfgsys.c:1490-1498 */
void MTKFWDump(void)
{
	PVRSRV_DEVICE_NODE *psDevNode = MTKGetRGXDevNode();

	if (!psDevNode)
		return;
	MTK_PVRSRVDebugRequestSetSilence(IMG_TRUE);
	PVRSRVDebugRequest(psDevNode, DEBUG_REQUEST_VERBOSITY_MAX, NULL, NULL);
	MTK_PVRSRVDebugRequestSetSilence(IMG_FALSE);
}

#if defined(MODULE)
/* 4.9 mfgsys.c:1500-1518: both return 0 */
int mtk_mfg_async_init(void)
{
	return 0;
}

int mtk_mfg_2d_init(void)
{
	return 0;
}
#endif
