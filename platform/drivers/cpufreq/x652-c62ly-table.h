/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * X652 CPU operating points, copied from the working 4.9 tree:
 *   drivers/misc/mediatek/base/power/cpufreq_v1/src/mach/mt6765/mtk_cpufreq_opp_table.h
 *   C62LY block (lines 552-657): FREQ* in kHz, VOLT*_VPROC in 10 uV.
 * 4.9 picks this block as CPU_LEVEL_5 (mtk_cpufreq_platform.c:560-591; table index
 * mtk_cpufreq_opp_table.h:716-718). Every captured X652 4.9 boot logs level 5
 * ("[Power/cpufreq] 5,0,...", first field = level). Only the derived level is used
 * here; the efuse words behind it are never stored.
 *
 * Cluster mapping (4.9 mtk_cpufreq_platform.c:52-75, 219-225): "L" = CPU0-3 (MP0,
 * ARMPLL_L CON1 0x1000c220, CKDIV1 0x102007a0); "LL" = CPU4-7 (MP1, ARMPLL CON1
 * 0x1000c210, CKDIV1 0x102007a4); CCI = CCIPLL CON1 0x1000c230, CKDIV1 0x102007c0.
 * All three share one supply, MT6357 VPROC (+ VSRAM_PROC), mtk_cpufreq_platform.c:60-61.
 *
 * The donor 6.12 copy (cpufreq_v2/src/plat_k6765) differs at OPP14 LL (501 MHz,
 * 643.75 mV); 4.9 is the reference, so 460 MHz / 625.0 mV stays.
 */
#ifndef X652_C62LY_TABLE_H
#define X652_C62LY_TABLE_H

#define X652_NR_OPP	16
#define X652_CPU_LEVEL	5	/* CPU_LEVEL_5, "C62LY" (mtk_cpufreq_config.h:31) */

struct x652_opp {
	unsigned int khz;
	unsigned int uv;
};

/* Highest first, as in 4.9. uv = 4.9 value (10 uV) * 10. */
static const struct x652_opp x652_opp_l[X652_NR_OPP] = {	/* lines 554-569, 608-623 */
	{ 2001000, 1118750 }, { 1961000, 1081250 }, { 1927000, 1043750 }, { 1897000, 1012500 },
	{ 1868000,  981250 }, { 1838000,  950000 }, { 1809000,  918750 }, { 1779000,  887500 },
	{ 1750000,  850000 }, { 1617000,  812500 }, { 1484000,  800000 }, { 1351000,  737500 },
	{ 1218000,  693750 }, { 1085000,  656250 }, {  979000,  625000 }, {  900000,  600000 },
};

static const struct x652_opp x652_opp_ll[X652_NR_OPP] = {	/* lines 572-587, 625-640 */
	{ 1500000, 1118750 }, { 1429000, 1081250 }, { 1367000, 1043750 }, { 1314000, 1012500 },
	{ 1261000,  981250 }, { 1208000,  950000 }, { 1155000,  918750 }, { 1102000,  887500 },
	{ 1050000,  850000 }, {  948000,  812500 }, {  846000,  800000 }, {  745000,  737500 },
	{  643000,  693750 }, {  542000,  656250 }, {  460000,  625000 }, {  400000,  600000 },
};

static const struct x652_opp x652_opp_cci[X652_NR_OPP] = {	/* lines 590-605, 642-657 */
	{ 1048000, 1118750 }, {  997000, 1081250 }, {  953000, 1043750 }, {  915000, 1012500 },
	{  877000,  981250 }, {  839000,  950000 }, {  801000,  918750 }, {  763000,  887500 },
	{  724000,  850000 }, {  658000,  812500 }, {  592000,  800000 }, {  525000,  737500 },
	{  459000,  693750 }, {  392000,  656250 }, {  339000,  625000 }, {  300000,  600000 },
};

/*
 * Lowest 4.9 table voltage that covers khz: the voltage of the slowest OPP that is at
 * least as fast. 0 = faster than the whole table (outside what 4.9 ever ran).
 */
static inline unsigned int x652_opp_min_uv(const struct x652_opp *t, unsigned int khz)
{
	int i;

	for (i = X652_NR_OPP - 1; i >= 0; i--)
		if (t[i].khz >= khz)
			return t[i].uv;
	return 0;
}

/*
 * 4.9 frequency decode, mtk_cpufreq_platform.c:307-389 (_cpu_freq_calc, pll_to_clk):
 * CON1[21:0] = DDS (26 MHz * DDS / 2^14), CON1[26:24] = post divider 1/2/4/8 (else 16),
 * CKDIV1[21:17] = clock divider code (8 = /1, 9 = 3/4, 10 = 2/4, 11 = 1/4, 16..20 fifths,
 * 24..29 sixths). The CPU mux is CKDIV1[10:9] (platform.c:410-418; 1 = ARMPLL,
 * mtk_cpufreq_config.h:60-67). 4.9 decodes the PLL whatever the mux says.
 */
static inline unsigned int x652_cpu_khz(unsigned int con1, unsigned int ckdiv1_reg)
{
	unsigned int posdiv = (con1 >> 24) & 0x7, ckdiv = (ckdiv1_reg >> 17) & 0x1f;
	unsigned int f = (((con1 & 0x3fffff) * 26) >> 14) * 1000;

	f = posdiv == 0 ? f : posdiv == 1 ? f / 2 : posdiv == 2 ? f / 4 : posdiv == 3 ? f / 8 : f / 16;
	switch (ckdiv) {
	case 9: return f * 3 / 4;
	case 10: return f * 2 / 4;
	case 11: return f * 1 / 4;
	case 17: return f * 4 / 5;
	case 18: return f * 3 / 5;
	case 19: return f * 2 / 5;
	case 20: return f * 1 / 5;
	case 25: return f * 5 / 6;
	case 26: return f * 4 / 6;
	case 27: return f * 3 / 6;
	case 28: return f * 2 / 6;
	case 29: return f * 1 / 6;
	default: return f;	/* 8, 16, 24 and unknown codes: undivided, as 4.9 */
	}
}

#endif
