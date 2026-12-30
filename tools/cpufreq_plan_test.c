/*
 * Userspace check of the X652 CPU DVFS tables and the 4.9 write sequences
 * (platform/drivers/cpufreq/x652-cpufreq-plan.h). gcc, no kernel headers.
 * Build: gcc -Wall -Wextra -Werror -O2 -o cpufreq_plan_test tools/cpufreq_plan_test.c && ./cpufreq_plan_test
 */
#include <stdio.h>

#include "../platform/drivers/cpufreq/x652-cpufreq-plan.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static const char *const name[X652_NR_CLUSTER] = { "L", "LL", "CCI" };

/* 4.9 opp_tbl_method_*_C62LY, mtk_cpufreq_opp_table.h:1076-1134, typed in separately. */
static const unsigned char method[X652_NR_CLUSTER][X652_NR_OPP][2] = {
	{ {1,1},{1,1},{1,1},{1,1},{1,1},{1,1},{1,1},{1,1},{1,1},{1,1},{2,1},{2,1},{2,1},{2,1},{2,1},{2,1} },
	{ {2,1},{2,1},{2,1},{2,1},{2,1},{2,1},{2,1},{2,1},{2,1},{2,1},{2,1},{4,1},{4,1},{4,1},{4,2},{4,2} },
	{ {2,1},{2,1},{2,1},{2,1},{2,1},{2,1},{2,1},{2,1},{4,1},{4,1},{4,1},{4,1},{4,2},{4,2},{4,2},{4,2} },
};

/* LK's boot clocks as the 6.12 monitor decoded them on the phone (run logs): VCO MHz, posdiv code. */
static const unsigned int boot_vco[X652_NR_CLUSTER] = { 2999, 3199, 2399 };
static const unsigned int boot_khz[X652_NR_CLUSTER] = { 1499500, 799750, 599750 };

static unsigned int dds_for_mhz(unsigned int mhz)
{
	unsigned int d = (mhz << 14) / 26;

	while (((d * 26) >> 14) < mhz)
		d++;
	return d;
}

static void check_tables(void)
{
	int c, i;

	for (c = 0; c < X652_NR_CLUSTER; c++)
		for (i = 0; i < X652_NR_OPP; i++) {
			const struct x652_pv *p = &x652_pv_tbl[c][i];
			unsigned int vco = x652_vco_khz(c, i);

			CHECK(p->mhz * 1000u == x652_opp_tbl[c][i].khz, "%s OPP%d pv %u MHz vs table %u kHz",
			      name[c], i, p->mhz, x652_opp_tbl[c][i].khz);
			CHECK(x652_vcode_to_10uv(p->vcode) * 10 == x652_opp_tbl[c][i].uv, "%s OPP%d pv code %u vs %u uV",
			      name[c], i, p->vcode, x652_opp_tbl[c][i].uv);
			CHECK(p->pos == method[c][i][0] && p->clk == method[c][i][1], "%s OPP%d dividers %u/%u vs method %u/%u",
			      name[c], i, p->pos, p->clk, method[c][i][0], method[c][i][1]);
			/* 4.9 clk-mt6765.c:1289-1290: ARMPLL/CCIPLL VCO 1500..3800 MHz */
			CHECK(vco >= 1500000 && vco <= 3800000, "%s OPP%d VCO %u kHz outside 1.5-3.8 GHz", name[c], i, vco);
			if (i)
				CHECK(x652_opp_tbl[c][i].khz < x652_opp_tbl[c][i - 1].khz &&
				      x652_opp_tbl[c][i].uv <= x652_opp_tbl[c][i - 1].uv, "%s OPP%d not descending", name[c], i);
			/* All clusters share one buck: same voltage per index (tbl:608-657). */
			CHECK(x652_opp_tbl[c][i].uv == x652_opp_l[i].uv, "%s OPP%d voltage differs from L", name[c], i);
		}
	CHECK(x652_opp_l[X652_OPP_FIRST].uv == 812500, "stage 1 top voltage %u", x652_opp_l[X652_OPP_FIRST].uv);
	CHECK(x652_opp_l[X652_OPP_FIRST].khz == 1617000 && x652_opp_ll[X652_OPP_FIRST].khz == 948000 &&
	      x652_opp_cci[X652_OPP_FIRST].khz == 658000, "stage 1 top OPP");
	/* The boot clocks need OPP9 (L, CCI) and OPP10 (LL): inside stage 1. */
	CHECK(x652_idx_for_khz(x652_opp_l, boot_khz[X652_L]) == 9, "L boot idx");
	CHECK(x652_idx_for_khz(x652_opp_ll, boot_khz[X652_LL]) == 10, "LL boot idx");
	CHECK(x652_idx_for_khz(x652_opp_cci, boot_khz[X652_CCI]) == 9, "CCI boot idx");
	CHECK(x652_idx_for_khz(x652_opp_l, 2100000) == 0, "above OPP0 -> 0");
	/* Enable puts L on the table point below LK's clock: OPP10 1484 MHz at 800 mV. */
	CHECK(x652_idx_at_most(x652_opp_l, boot_khz[X652_L]) == 10, "L boot snaps to OPP10");
	CHECK(x652_idx_at_most(x652_opp_l, 1617000) == 9 && x652_idx_at_most(x652_opp_l, 800000) == 15,
	      "idx_at_most edges");
}

static void check_level(void)
{
	/* plat:567-579 */
	CHECK(x652_cpu_level(0x0, 0x2) == 5 && x652_cpu_level(0x7, 0x3) == 5, "ly bit -> level 5");
	CHECK(x652_cpu_level(0x2, 0) == 2 && x652_cpu_level(0x5, 0) == 2, "level 2");
	CHECK(x652_cpu_level(0x3, 0) == 3 && x652_cpu_level(0x4, 0) == 3 && x652_cpu_level(0x9, 0) == 3, "level 3");
	CHECK(x652_cpu_level(0x1, 1) == 4 && x652_cpu_level(0xf, 0) == 4 && x652_cpu_level(0x8, 0) == 4, "level 4");
}

/* Frequency of a cluster for the register pair, as the 4.9 decode. */
static unsigned int khz_of(unsigned int con1, unsigned int ckdiv1)
{
	return x652_cpu_khz(con1, ckdiv1);
}

static void run_plan(int c, unsigned int con1, unsigned int ckdiv1, int to, const char *what)
{
	struct x652_pll_op op[X652_MAX_PLL_OPS];
	unsigned int start = khz_of(con1, ckdiv1), target = x652_opp_tbl[c][to].khz, hi, f;
	int n = x652_pll_plan(con1, ckdiv1, c, to, op), k, dds = 0;

	hi = start > target ? start : target;
	CHECK(n >= 0 && n <= X652_MAX_PLL_OPS, "%s %s->OPP%d: %d ops", name[c], what, to, n);
	if (n <= 0) {
		CHECK(x652_at_target(con1, ckdiv1, c, to) || start == target, "%s %s->OPP%d: no ops but not there",
		      name[c], what, to);
		return;
	}
	CHECK(op[0].kind == X652_OP_DCM ? (start > target && op[0].val == 0) : start < target,
	      "%s %s->OPP%d: DCM 0 only when slowing", name[c], what, to);
	CHECK(op[n - 1].kind == X652_OP_DCM && op[n - 1].val == x652_sync_dcm_div(target / 1000),
	      "%s %s->OPP%d: last op DCM", name[c], what, to);
	for (k = 0; k < n; k++) {
		x652_pll_apply(&op[k], &con1, &ckdiv1);
		f = khz_of(con1, ckdiv1);
		/* No step runs the cluster faster than the faster end point (+1 MHz decode slack). */
		CHECK(f <= hi + 1000, "%s %s->OPP%d: step %d at %u kHz > %u", name[c], what, to, k, f, hi);
		if (op[k].kind == X652_OP_DDS) {
			dds++;
			CHECK(op[k].delay_us == X652_PLL_SETTLE, "DDS settle");
		}
		if (op[k].kind == X652_OP_POSDIV)
			CHECK(op[k].delay_us == X652_POS_SETTLE, "posdiv settle");
	}
	CHECK(dds == 1, "%s %s->OPP%d: %d DDS writes", name[c], what, to, dds);
	f = khz_of(con1, ckdiv1);
	CHECK(f <= target && target - f <= 1000, "%s %s->OPP%d: ends at %u kHz, want %u", name[c], what, to, f, target);
	CHECK(x652_at_target(con1, ckdiv1, c, to), "%s %s->OPP%d: registers not at target", name[c], what, to);
	CHECK(x652_pll_plan(con1, ckdiv1, c, to, op) == 0, "%s %s->OPP%d: second plan not empty", name[c], what, to);
}

static void check_pll(void)
{
	unsigned int mux = X652_MUX_ARMPLL << X652_MUX_SHIFT;
	int c, from, to;

	for (c = 0; c < X652_NR_CLUSTER; c++) {
		unsigned int boot_pos = c == X652_L ? 1 : 2;	/* /2 for L, /4 for LL and CCI */
		unsigned int con1 = (boot_pos << X652_CON1_POS_SHIFT) | dds_for_mhz(boot_vco[c]);
		unsigned int ckdiv1 = (8u << X652_CKDIV_SHIFT) | mux;

		CHECK(khz_of(con1, ckdiv1) == boot_khz[c], "%s boot decode %u", name[c], khz_of(con1, ckdiv1));
		CHECK(x652_divs_known(con1, ckdiv1), "%s boot dividers", name[c]);
		for (to = X652_OPP_FIRST; to <= X652_OPP_LAST; to++)
			run_plan(c, con1, ckdiv1, to, "boot");
		for (from = 0; from < X652_NR_OPP; from++)
			for (to = 0; to < X652_NR_OPP; to++) {
				unsigned int a = x652_target_con1(con1 & ~X652_CON1_CHG, c, from);
				unsigned int b = (x652_clkdiv_sel(x652_pv_tbl[c][from].clk) << X652_CKDIV_SHIFT) | mux;
				char what[16];

				snprintf(what, sizeof(what), "OPP%d", from);
				run_plan(c, a, b, to, what);
			}
	}
	/* Registers LK leaves, read on the phone (run 30 x652-cpufreq "state"): CKDIV1 code 0. */
	{
		static const unsigned int lk_con1[X652_NR_CLUSTER] = { 0x811cd89d, 0x821ec4ec, 0x821713b1 };
		static const unsigned int lk_ckdiv1[X652_NR_CLUSTER] = { 0x10a00, 0xaff, 0x10a00 };

		for (c = 0; c < X652_NR_CLUSTER; c++) {
			CHECK(x652_divs_known(lk_con1[c], lk_ckdiv1[c]), "%s LK dividers", name[c]);
			CHECK(khz_of(lk_con1[c], lk_ckdiv1[c]) == boot_khz[c], "%s LK decode %u", name[c],
			      khz_of(lk_con1[c], lk_ckdiv1[c]));
			for (to = X652_OPP_FIRST; to <= X652_OPP_LAST; to++)
				run_plan(c, lk_con1[c] & ~X652_CON1_CHG, lk_ckdiv1[c], to, "LK");
		}
	}
	CHECK(!x652_divs_known(3u << X652_CON1_POS_SHIFT, 8u << X652_CKDIV_SHIFT), "posdiv /8 refused");
	CHECK(!x652_divs_known(0, 9u << X652_CKDIV_SHIFT), "clkdiv 3/4 refused");
	/* dcm:194-209 */
	CHECK(x652_sync_dcm_div(1617) == 4 && x652_sync_dcm_div(1484) == 3 && x652_sync_dcm_div(900) == 1 &&
	      x652_sync_dcm_div(311) == 0 && x652_sync_dcm_div(0) == 0, "sync DCM dividers");
	/* plat:228-235 for 1617 MHz: (1617 << 14) / 26 = 1018958.8; decodes to 1616 MHz (plat:369) */
	CHECK(x652_dds(1617000) == 1018958, "DDS 1617 MHz = %u", x652_dds(1617000));
}

static void check_volt_path(unsigned int vproc, unsigned int vsram, unsigned int volt)
{
	struct x652_vstep s[X652_MAX_VSTEPS];
	int n = x652_volt_plan(vproc, vsram, volt, s, X652_MAX_VSTEPS), k;
	unsigned int p = vproc, r = vsram;

	CHECK(n >= 0, "volt %u/%u -> %u refused", vproc, vsram, volt);
	if (n < 0)
		return;
	CHECK((n == 0) == (volt == vproc), "volt %u -> %u: %d steps", vproc, volt, n);
	for (k = 0; k < n; k++) {
		CHECK(s[k].sram_first == (volt > vproc), "volt step order");
		/* State after the first write of the step, then after the second. */
		if (s[k].sram_first)
			CHECK(x652_volt_valid(s[k].vsram, p), "%u->%u step %d: VSRAM first breaks rule", vproc, volt, k);
		else
			CHECK(x652_volt_valid(r, s[k].vproc), "%u->%u step %d: VPROC first breaks rule", vproc, volt, k);
		CHECK(x652_volt_valid(s[k].vsram, s[k].vproc), "%u->%u step %d end", vproc, volt, k);
		CHECK(s[k].vsram >= X652_MIN_VSRAM && s[k].vsram <= X652_MAX_VSRAM && s[k].vproc <= X652_MAX_VPROC,
		      "%u->%u step %d limits", vproc, volt, k);
		CHECK(s[k].delay_us >= X652_MIN_SETTLE, "settle");
		p = s[k].vproc;
		r = s[k].vsram;
	}
	CHECK(p == volt, "%u -> %u ends at %u", vproc, volt, p);
	if (n)
		CHECK(r == (volt + X652_NORMAL_DIFF < X652_MIN_VSRAM ? X652_MIN_VSRAM :
			    volt + X652_NORMAL_DIFF > X652_MAX_VSRAM ? X652_MAX_VSRAM : volt + X652_NORMAL_DIFF),
		      "%u -> %u VSRAM ends at %u", vproc, volt, r);
}

static void check_volt(void)
{
	struct x652_vstep s[X652_MAX_VSTEPS];
	int i, j;

	for (i = 0; i < X652_NR_OPP; i++)
		for (j = 0; j < X652_NR_OPP; j++) {
			unsigned int a = x652_opp_l[i].uv / 10, b = x652_opp_l[j].uv / 10;
			unsigned int sram = a + X652_NORMAL_DIFF;

			sram = sram < X652_MIN_VSRAM ? X652_MIN_VSRAM : sram > X652_MAX_VSRAM ? X652_MAX_VSRAM : sram;
			check_volt_path(a, sram, b);
		}
	/* LK leaves 800 mV / 900 mV (run logs) */
	check_volt_path(80000, 90000, 81250);
	check_volt_path(80000, 90000, 60000);
	/* golden: one step each, main:425-524 */
	CHECK(x652_volt_plan(80000, 90000, 81250, s, X652_MAX_VSTEPS) == 1 && s[0].vsram == 91250 &&
	      s[0].vproc == 81250 && s[0].delay_us == 7, "800->812.5 mV");
	CHECK(x652_volt_plan(81250, 91250, 60000, s, X652_MAX_VSTEPS) == 1 && s[0].vsram == 85000 &&
	      s[0].vproc == 60000 && s[0].delay_us == 31, "812.5->600 mV: %u/%u %u", s[0].vsram, s[0].vproc,
	      s[0].delay_us);
	CHECK(x652_volt_plan(60000, 85000, 111875, s, X652_MAX_VSTEPS) == 2, "600->1118.75 mV in two steps");
	CHECK(x652_volt_plan(80000, 80000 + X652_MAX_DIFF + 1, 81250, s, X652_MAX_VSTEPS) < 0, "bad start refused");
	CHECK(x652_volt_plan(80000, 79000, 81250, s, X652_MAX_VSTEPS) < 0, "VSRAM below VPROC refused");
	CHECK(x652_volt_plan(0, 90000, 81250, s, X652_MAX_VSTEPS) < 0, "no VPROC refused");
}

static void check_shared(void)
{
	int idx[2] = { 9, 10 }, on[2] = { 1, 0 }, cci;
	unsigned int uv;

	/* Boot: LL off but at OPP10 (800 mV) still counts, main:202-203. */
	uv = x652_shared_uv(idx, on, X652_L, 15, &cci);
	CHECK(uv == 800000 && cci == 10, "L->OPP15 with LL at OPP10: %u uV, CCI OPP%d", uv, cci);
	uv = x652_shared_uv(idx, on, X652_L, 9, &cci);
	CHECK(uv == 812500 && cci == 9, "L->OPP9: %u uV, CCI OPP%d", uv, cci);
	idx[1] = 15;
	uv = x652_shared_uv(idx, on, X652_L, 15, &cci);
	CHECK(uv == 600000 && cci == 15, "LL parked: %u uV, CCI OPP%d", uv, cci);
	on[1] = 1;
	idx[0] = 12;
	uv = x652_shared_uv(idx, on, X652_LL, 11, &cci);
	CHECK(uv == 737500 && cci == 11, "LL->OPP11 with L at OPP12: %u uV, CCI OPP%d", uv, cci);
	CHECK(x652_idx_under_uv(x652_opp_cci, 599999) == -1, "nothing under 600 mV");
	CHECK(x652_idx_under_uv(x652_opp_cci, 812500) == 9, "CCI under 812.5 mV");
}

int main(void)
{
	check_tables();
	check_level();
	check_pll();
	check_volt();
	check_shared();
	if (fails)
		printf("%d failures\n", fails);
	else
		printf("cpufreq plan: all checks passed\n");
	return fails != 0;
}
