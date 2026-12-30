/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * X652 CPU DVFS planning: pure functions shared by x652-cpufreq.c and the userspace test
 * tools/cpufreq_plan_test.c. No kernel headers, no register access: every function turns
 * register values and table indices into the 4.9 sequence of writes.
 *
 * Root of truth: the X652 4.9 tree, drivers/misc/mediatek/base/power/cpufreq_v1/
 *   main   = src/mtk_cpufreq_main.c          (common 4.9 DVFS sequence)
 *   plat   = src/mach/mt6765/mtk_cpufreq_platform.c
 *   plat.h = src/mach/mt6765/mtk_cpufreq_platform.h
 *   pv     = src/mach/mt6765/mtk_cpufreq_opp_pv_table.h
 *   tbl    = src/mach/mt6765/mtk_cpufreq_opp_table.h
 *   dcm    = drivers/misc/mediatek/base/power/dcm_v1/mt6765/mtk_dcm_internal.c,
 *            include/dcm_v1/mt6765/mtk_dcm_internal.h, mtk_dcm_autogen.h
 *
 * Which 4.9 path this is: X652 4.9 builds with CONFIG_MTK_TINYSYS_SSPM_SUPPORT=y, so
 * plat.h:19-21 selects CONFIG_HYBRID_CPU_DVFS and the AP only writes OPP indices to the
 * SSPM CSRAM (src/mtk_cpufreq_hybrid.c:693-705); SSPM firmware programs PLLs and bucks.
 * Without SSPM, plat.h:25-26 defines CPU_DVFS_NOT_READY and the driver does nothing
 * (main:1734-1736). The sequence below is the 4.9 AP-side path (#ifndef
 * CONFIG_HYBRID_CPU_DVFS: main:169-813 with the mt6765 PLL/buck ops, plat:90-475). It is
 * MediaTek's own MT6765 code, but no shipped 4.9 configuration ran it on this SoC, so the
 * phone has to prove it (see x652-cpufreq.c for the gate).
 *
 * Voltages here are in 10 uV, as in 4.9 (x652-c62ly-table.h keeps uV).
 */
#ifndef X652_CPUFREQ_PLAN_H
#define X652_CPUFREQ_PLAN_H

#include "x652-c62ly-table.h"

enum { X652_L, X652_LL, X652_CCI, X652_NR_CLUSTER };

/*
 * Stage 1 exposes only OPP9..OPP15 of the 16-step C62LY table: at most 812.5 mV, the
 * voltage the 4.9 table gives LK's boot clocks (L 1499.5 MHz, CCI 599.75 MHz both need
 * OPP9) and that the monitor's raise already set on the phone (run log: vproc 812500,
 * vsram 912500). Left out on purpose:
 *   OPP0..OPP8 (L 1750..2001 MHz, LL 1050..1500 MHz, 850..1118.75 mV): 4.9 runs them only
 *   under PPM/thermal limits (main:1272-1326) and EEM-trimmed voltages; 6.12 has neither
 *   CPU cooling nor EEM yet, and those voltages were never set on 6.12.
 * Raising X652_OPP_FIRST is a later stage with its own phone test.
 */
#define X652_OPP_FIRST	9
#define X652_OPP_LAST	(X652_NR_OPP - 1)
#define X652_NR_EXPOSED	(X652_OPP_LAST - X652_OPP_FIRST + 1)

/* 4.9 buck rules, plat.h:35-43 (10 uV) */
#define X652_NORMAL_DIFF	10000	/* NORMAL_DIFF_VRSAM_VPROC */
#define X652_MAX_DIFF		35000	/* MAX_DIFF_VSRAM_VPROC */
#define X652_MIN_VSRAM		85000	/* MIN_VSRAM_VOLT */
#define X652_MAX_VSRAM		112000	/* MAX_VSRAM_VOLT */
#define X652_MIN_VPROC		60000	/* MIN_VPROC_VOLT */
#define X652_MAX_VPROC		112000	/* MAX_VPROC_VOLT */
#define X652_REG_MAX_10UV	(X652_MAX_VPROC + 625)	/* plat:93, 132: set_voltage upper bound */
#define X652_PMIC_CMD_DELAY	5	/* PMIC_CMD_DELAY_TIME */
#define X652_MIN_SETTLE		5	/* MIN_PMIC_SETTLE_TIME */
#define X652_PLL_SETTLE		20	/* PLL_SETTLE_TIME, plat.h:45 */
#define X652_POS_SETTLE		1	/* POS_SETTLE_TIME, plat.h:46 */
#define X652_VOLT_ST		833	/* UP/DOWN_VPROC_ST, UP/DOWN_VSRAM_ST, plat:47-50 */
#define X652_TRANSITION_NS	1000	/* policy->cpuinfo.transition_latency, main:1385 */

/*
 * pv:289-341 c62lyTbl (CPU_LEVEL_5, pv:349): MHz, VPROC PMIC code, post_div, clk_div.
 * The 4.9 cpufreq method tables (tbl:1075-1134) give the same post/clk dividers; the test
 * checks both against each other and against x652-c62ly-table.h.
 */
struct x652_pv {
	unsigned short mhz;
	unsigned char vcode, pos, clk;
};

static const struct x652_pv x652_pv_tbl[X652_NR_CLUSTER][X652_NR_OPP] = {
	{	/* L, pv:291-306 */
		{ 2001, 96, 1, 1 }, { 1961, 90, 1, 1 }, { 1927, 84, 1, 1 }, { 1897, 79, 1, 1 },
		{ 1868, 74, 1, 1 }, { 1838, 69, 1, 1 }, { 1809, 64, 1, 1 }, { 1779, 59, 1, 1 },
		{ 1750, 53, 1, 1 }, { 1617, 47, 1, 1 }, { 1484, 45, 2, 1 }, { 1351, 35, 2, 1 },
		{ 1218, 28, 2, 1 }, { 1085, 22, 2, 1 }, {  979, 17, 2, 1 }, {  900, 13, 2, 1 },
	},
	{	/* LL, pv:308-323 */
		{ 1500, 96, 2, 1 }, { 1429, 90, 2, 1 }, { 1367, 84, 2, 1 }, { 1314, 79, 2, 1 },
		{ 1261, 74, 2, 1 }, { 1208, 69, 2, 1 }, { 1155, 64, 2, 1 }, { 1102, 59, 2, 1 },
		{ 1050, 53, 2, 1 }, {  948, 47, 2, 1 }, {  846, 45, 2, 1 }, {  745, 35, 4, 1 },
		{  643, 28, 4, 1 }, {  542, 22, 4, 1 }, {  460, 17, 4, 2 }, {  400, 13, 4, 2 },
	},
	{	/* CCI, pv:325-340 */
		{ 1048, 96, 2, 1 }, {  997, 90, 2, 1 }, {  953, 84, 2, 1 }, {  915, 79, 2, 1 },
		{  877, 74, 2, 1 }, {  839, 69, 2, 1 }, {  801, 64, 2, 1 }, {  763, 59, 2, 1 },
		{  724, 53, 4, 1 }, {  658, 47, 4, 1 }, {  592, 45, 4, 1 }, {  525, 35, 4, 1 },
		{  459, 28, 4, 2 }, {  392, 22, 4, 2 }, {  339, 17, 4, 2 }, {  300, 13, 4, 2 },
	},
};

static const struct x652_opp *const x652_opp_tbl[X652_NR_CLUSTER] = {
	x652_opp_l, x652_opp_ll, x652_opp_cci,
};

/* mt6357_transfer2volt(), plat:112-115: PMIC code -> 10 uV */
static inline unsigned int x652_vcode_to_10uv(unsigned int code)
{
	return code * 625 + 51875;
}

/* 4.9 _mt_cpufreq_get_cpu_level(), plat:560-591, from devinfo 30 (seg) and 132 bit 1 (ly). */
static inline int x652_cpu_level(unsigned int seg, unsigned int ly)
{
	int lv = (seg == 0x2 || seg == 0x5) ? 2 :
		 (seg == 0x4 || seg == 0x3) ? 3 :
		 (seg == 0x1 || seg == 0x7 || seg == 0x8 || seg == 0xf) ? 4 : 3;

	return ((ly >> 1) & 1) ? 5 : lv;
}

/* ---- Voltage: set_cur_volt_wrapper(), main:360-541 (no SUPPORT_VOLT_HW_AUTO_TRACK) ---- */

/* mt6357_vproc/vsram_settletime(), plat:117-157: 8.33 mV/us both ways, + 5 us */
static inline unsigned int x652_settle(unsigned int old_v, unsigned int new_v)
{
	unsigned int d = new_v > old_v ? new_v - old_v : old_v - new_v;

	return (d + X652_VOLT_ST - 1) / X652_VOLT_ST + X652_PMIC_CMD_DELAY;
}

/* _calc_pmic_settle_time(), main:327-345 */
static inline unsigned int x652_pmic_settle(unsigned int old_vproc, unsigned int old_vsram,
					    unsigned int new_vproc, unsigned int new_vsram)
{
	unsigned int a, b;

	if (new_vproc == old_vproc && new_vsram == old_vsram)
		return 0;
	a = x652_settle(old_vsram, new_vsram);
	b = x652_settle(old_vproc, new_vproc);
	a = a > b ? a : b;
	return a < X652_MIN_SETTLE ? X652_MIN_SETTLE : a;
}

/* 4.9 assert_volt_valid(), main:347-358 */
static inline int x652_volt_valid(unsigned int vsram, unsigned int vproc)
{
	return vsram >= vproc && vsram - vproc <= X652_MAX_DIFF;
}

struct x652_vstep {
	unsigned int vsram, vproc;	/* 10 uV */
	unsigned int delay_us;
	int sram_first;			/* UP: VSRAM then VPROC; DOWN: VPROC then VSRAM */
};

#define X652_MAX_VSTEPS	8

/*
 * Steps from (vproc, vsram) to VPROC = volt, exactly as main:425-524. Returns the number
 * of steps, 0 if VPROC already equals volt, -1 if the start is outside the 4.9 rule
 * (main:388), a step would break it, or more than max steps would be needed.
 */
static inline int x652_volt_plan(unsigned int cur_vproc, unsigned int cur_vsram,
				 unsigned int volt, struct x652_vstep *s, int max)
{
	unsigned int old_vproc, old_vsram, next_vsram, next_vproc, target_vsram;
	int n = 0;

	if (!cur_vproc || !x652_volt_valid(cur_vsram, cur_vproc))
		return -1;
	if (volt > cur_vproc) {			/* UP, main:426-478 */
		target_vsram = volt + X652_NORMAL_DIFF;
		do {
			if (n >= max)
				return -1;
			old_vproc = cur_vproc;
			old_vsram = cur_vsram;
			next_vsram = (X652_MAX_DIFF - 2500) + cur_vproc;
			if (next_vsram > target_vsram)
				next_vsram = target_vsram;
			cur_vsram = next_vsram > X652_MIN_VSRAM ? next_vsram : X652_MIN_VSRAM;
			if (cur_vsram > X652_MAX_VSRAM) {
				cur_vsram = X652_MAX_VSRAM;
				target_vsram = X652_MAX_VSRAM;
			}
			if (!x652_volt_valid(cur_vsram, old_vproc))
				return -1;
			cur_vproc = next_vsram > X652_MAX_VSRAM ? volt : next_vsram - X652_NORMAL_DIFF;
			if (!x652_volt_valid(cur_vsram, cur_vproc))
				return -1;
			s[n].vsram = cur_vsram;
			s[n].vproc = cur_vproc;
			s[n].sram_first = 1;
			s[n].delay_us = x652_pmic_settle(old_vproc, old_vsram, cur_vproc, cur_vsram);
			n++;
		} while (cur_vsram < target_vsram);
	} else if (volt < cur_vproc) {		/* DOWN, main:480-524 */
		next_vsram = cur_vproc + X652_NORMAL_DIFF;
		do {
			if (n >= max)
				return -1;
			old_vproc = cur_vproc;
			old_vsram = cur_vsram;
			next_vproc = next_vsram - (X652_MAX_DIFF - 2500);
			if (next_vproc < volt)
				next_vproc = volt;
			cur_vproc = next_vproc;
			if (!x652_volt_valid(old_vsram, cur_vproc))
				return -1;
			next_vsram = cur_vproc + X652_NORMAL_DIFF;
			cur_vsram = next_vsram > X652_MIN_VSRAM ? next_vsram : X652_MIN_VSRAM;
			if (cur_vsram > X652_MAX_VSRAM)
				cur_vsram = X652_MAX_VSRAM;
			if (!x652_volt_valid(cur_vsram, cur_vproc))
				return -1;
			s[n].vsram = cur_vsram;
			s[n].vproc = cur_vproc;
			s[n].sram_first = 0;
			s[n].delay_us = x652_pmic_settle(old_vproc, old_vsram, cur_vproc, cur_vsram);
			n++;
		} while (cur_vproc > volt);
	}
	return n;
}

/* ---- OPP index rules ---- */

/* _sync_opp_tbl_idx(), main:1135-1156: slowest OPP at least as fast as khz; above OPP0 -> 0. */
static inline int x652_idx_for_khz(const struct x652_opp *t, unsigned int khz)
{
	int i;

	for (i = X652_NR_OPP - 1; i >= 0; i--)
		if (khz <= t[i].khz)
			return i;
	return 0;
}

/*
 * Fastest OPP not faster than khz (4.9 _search_available_freq_idx() with RELATION_H,
 * main:89-96); below the slowest OPP -> the slowest. Used once at enable to put an unlisted
 * boot clock on a table point by slowing down, never up.
 */
static inline int x652_idx_at_most(const struct x652_opp *t, unsigned int khz)
{
	int i;

	for (i = 0; i < X652_NR_OPP; i++)
		if (t[i].khz <= khz)
			return i;
	return X652_NR_OPP - 1;
}

/* _search_available_freq_idx_under_v(), main:60-74: fastest OPP whose voltage <= uv; -1 if none. */
static inline int x652_idx_under_uv(const struct x652_opp *t, unsigned int uv)
{
	int i;

	for (i = 0; i < X652_NR_OPP; i++)
		if (uv >= t[i].uv)
			return i;
	return -1;
}

/*
 * _calc_new_cci_opp_idx(), main:192-222: the shared VPROC must cover every CPU cluster
 * that is on or not parked at its lowest OPP (the changing one at its new OPP), and CCI
 * runs at the fastest CCI OPP under that voltage. VPROC = that voltage (main:697-699, CCI on
 * the same buck). idx[] holds the 4.9 OPP index of L and LL, on[] the 4.9
 * armpll_is_available flags. Returns the voltage in uV, *cci the CCI index.
 */
static inline unsigned int x652_shared_uv(const int idx[2], const int on[2], int c, int new_idx,
					  int *cci)
{
	unsigned int uv = 0, v;
	int k;

	for (k = X652_L; k <= X652_LL; k++) {
		if (!on[k] && idx[k] == X652_NR_OPP - 1 && k != c)
			continue;
		v = x652_opp_tbl[k][k == c ? new_idx : idx[k]].uv;
		uv = v > uv ? v : uv;
	}
	*cci = x652_idx_under_uv(x652_opp_cci, uv);
	return uv;
}

/* ---- PLL: set_cur_freq_wrapper(), main:225-325, with the mt6765 ops, plat:237-297 ---- */

#define X652_CON1_DDS_MASK	0x3fffffu	/* CON1[21:0] */
#define X652_CON1_CHG		(1u << 31)	/* plat:248 */
#define X652_CON1_POS_SHIFT	24		/* CON1[26:24], plat:260 */
#define X652_CKDIV_SHIFT	17		/* CKDIV1[21:17], plat:272 */
#define X652_MUX_SHIFT		9		/* CKDIV1[10:9], plat:412 */
#define X652_MUX_ARMPLL		1		/* TOP_CKMUXSEL_ARMPLL, mtk_cpufreq_config.h:62 */

/* get_posdiv()/get_clkdiv(), plat:275-297 */
static inline unsigned int x652_posdiv_get(unsigned int con1)
{
	unsigned int sel = (con1 >> X652_CON1_POS_SHIFT) & 7;

	return sel == 0 ? 1 : sel == 1 ? 2 : sel == 2 ? 4 : 1;
}

static inline unsigned int x652_clkdiv_get(unsigned int ckdiv1)
{
	unsigned int sel = (ckdiv1 >> X652_CKDIV_SHIFT) & 0x1f;

	return sel == 8 ? 1 : sel == 10 ? 2 : sel == 11 ? 4 : 1;
}

/* adjust_posdiv()/adjust_clkdiv(), plat:252-273: divider -> register code */
static inline unsigned int x652_posdiv_sel(unsigned int pos)
{
	return pos == 1 ? 0 : pos == 2 ? 1 : pos == 4 ? 2 : 0;
}

static inline unsigned int x652_clkdiv_sel(unsigned int clk)
{
	return clk == 1 ? 8 : clk == 2 ? 10 : clk == 4 ? 11 : 8;
}

/*
 * CKDIV1[21:17] as LK leaves it: 0 on L, LL and CCI (phone run 30, x652-cpufreq "state":
 * ckdiv1 0x10a00 / 0xaff / 0x10a00). 4.9 get_clkdiv() (plat:289-297) has no case for 0 and
 * decodes it as /1 (its default), so the 4.9 path reads it as /1 and, for a /1 OPP, never
 * rewrites it (main:252-321 only writes a divider that differs). The phone must still
 * confirm /1 by measuring the clock (cycle counter) before enable is used.
 */
#define X652_CLKDIV_LK		0

/* Register codes the dividers above understand; anything else is refused, not guessed. */
static inline int x652_divs_known(unsigned int con1, unsigned int ckdiv1)
{
	unsigned int pos = (con1 >> X652_CON1_POS_SHIFT) & 7, clk = (ckdiv1 >> X652_CKDIV_SHIFT) & 0x1f;

	return pos <= 2 && (clk == X652_CLKDIV_LK || clk == 8 || clk == 10 || clk == 11);
}

/* _cpu_dds_calc(), plat:228-235: VCO kHz -> DDS (26 MHz * DDS / 2^14), masked as plat:243 */
static inline unsigned int x652_dds(unsigned int vco_khz)
{
	return ((((vco_khz / 1000) << 14) / 26) & X652_CON1_DDS_MASK);
}

/* _search_for_vco_dds(), main:169-173: VCO = OPP frequency * post_div * clk_div */
static inline unsigned int x652_vco_khz(int c, int i)
{
	return x652_opp_tbl[c][i].khz * x652_pv_tbl[c][i].pos * x652_pv_tbl[c][i].clk;
}

/*
 * Sync DCM (main:26 DCM_ENABLE; main:263-267, 318-321): divider 0 before a frequency drop,
 * the divider for the new frequency after. sync_dcm_convert_freq2div(), dcm:194-209,
 * SYNC_DCM_CLK_MIN_FREQ 312, SYNC_DCM_MAX_DIV_VAL 4 (dcm .h:185-186).
 */
static inline unsigned int x652_sync_dcm_div(unsigned int mhz)
{
	unsigned int div;

	if (mhz < 312)
		return 0;
	div = mhz / 312 - 1;
	return div > 4 ? 4 : div;
}

enum { X652_OP_DCM, X652_OP_POSDIV, X652_OP_CLKDIV, X652_OP_DDS };

struct x652_pll_op {
	unsigned int kind;
	unsigned int val;	/* DCM divider, POSDIV code, CLKDIV code or DDS */
	unsigned int delay_us;
};

#define X652_MAX_PLL_OPS	6

/* The register values OPP i of cluster c ends with (CON1 DDS/posdiv, CKDIV1 code). */
static inline unsigned int x652_target_con1(unsigned int con1, int c, int i)
{
	return (con1 & ~(X652_CON1_DDS_MASK | (7u << X652_CON1_POS_SHIFT))) |
	       (x652_posdiv_sel(x652_pv_tbl[c][i].pos) << X652_CON1_POS_SHIFT) |
	       x652_dds(x652_vco_khz(c, i));
}

static inline int x652_at_target(unsigned int con1, unsigned int ckdiv1, int c, int i)
{
	unsigned int code = (ckdiv1 >> X652_CKDIV_SHIFT) & 0x1f, clk = x652_pv_tbl[c][i].clk;

	return ((con1 ^ x652_target_con1(con1, c, i)) & (X652_CON1_DDS_MASK | (7u << X652_CON1_POS_SHIFT))) == 0 &&
	       (code == x652_clkdiv_sel(clk) || (code == X652_CLKDIV_LK && clk == 1));
}

/*
 * Writes that take cluster c from (con1, ckdiv1) to OPP i, in the order of main:252-321:
 * DCM 0 (if slower), post divider up, clock divider up, DDS (+20 us), clock divider down,
 * post divider down, DCM for the new frequency. 4.9 returns early when the decoded
 * frequency already equals the OPP (main:252-253); this also skips when the registers
 * already hold exactly the OPP's values (4.9 would rewrite the same values).
 */
static inline int x652_pll_plan(unsigned int con1, unsigned int ckdiv1, int c, int i,
				struct x652_pll_op *op)
{
	unsigned int cur_khz = x652_cpu_khz(con1, ckdiv1), khz = x652_opp_tbl[c][i].khz;
	unsigned int cur_pos = x652_posdiv_get(con1), cur_clk = x652_clkdiv_get(ckdiv1);
	unsigned int pos = x652_pv_tbl[c][i].pos, clk = x652_pv_tbl[c][i].clk;
	int n = 0;

	if (cur_khz == khz || x652_at_target(con1, ckdiv1, c, i))
		return 0;
	if (cur_khz > khz)
		op[n++] = (struct x652_pll_op){ X652_OP_DCM, 0, 0 };
	if (cur_pos < pos)
		op[n++] = (struct x652_pll_op){ X652_OP_POSDIV, x652_posdiv_sel(pos), X652_POS_SETTLE };
	if (cur_clk < clk)
		op[n++] = (struct x652_pll_op){ X652_OP_CLKDIV, x652_clkdiv_sel(clk), 0 };
	op[n++] = (struct x652_pll_op){ X652_OP_DDS, x652_dds(x652_vco_khz(c, i)), X652_PLL_SETTLE };
	if (cur_clk > clk)
		op[n++] = (struct x652_pll_op){ X652_OP_CLKDIV, x652_clkdiv_sel(clk), 0 };
	if (cur_pos > pos)
		op[n++] = (struct x652_pll_op){ X652_OP_POSDIV, x652_posdiv_sel(pos), X652_POS_SETTLE };
	op[n++] = (struct x652_pll_op){ X652_OP_DCM, x652_sync_dcm_div(khz / 1000), 0 };
	return n;
}

/* Register effect of one op, as plat:237-273 write it (CKDIV1 code in [21:17] only). */
static inline void x652_pll_apply(const struct x652_pll_op *op, unsigned int *con1, unsigned int *ckdiv1)
{
	switch (op->kind) {
	case X652_OP_POSDIV:
		*con1 = (*con1 & ~(7u << X652_CON1_POS_SHIFT)) | (op->val << X652_CON1_POS_SHIFT);
		break;
	case X652_OP_CLKDIV:
		*ckdiv1 = (*ckdiv1 & ~(0x1fu << X652_CKDIV_SHIFT)) | (op->val << X652_CKDIV_SHIFT);
		break;
	case X652_OP_DDS:
		*con1 = (*con1 & ~X652_CON1_DDS_MASK) | op->val | X652_CON1_CHG;
		break;
	default:
		break;
	}
}

/*
 * SYNC_DCM_CONFIG = MCU_MISCCFG_BASE (mcucfg + 0x400) + 0x344 (mtk_dcm_autogen.h:38, 106).
 * Per cluster: divider select [sel+6:sel] and toggle bit (dcm .h:193-224); MP0 = L (cpu0-3,
 * plat:429), MP1 = LL (plat:440), CCI (plat:451).
 */
#define X652_SYNC_DCM_CONFIG	0x744
static const unsigned int x652_dcm_sel_shift[X652_NR_CLUSTER] = { 12, 22, 2 };
static const unsigned int x652_dcm_tog_bit[X652_NR_CLUSTER] = { 11, 21, 1 };

#endif
