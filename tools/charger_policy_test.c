// SPDX-License-Identifier: GPL-2.0-only
/* PC test of the X652 charging rules; built and run by tools/test_ci.py. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include "../platform/drivers/charger/mt6357-charger-policy.h"
#define A(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
static struct chg_policy p; static struct chg_input in;
static enum chg_state go(int mv, int mc, long long now) { in.mv = mv; in.mcelsius = mc; in.now = now; chg_update(&p, &in); return p.state; }
static enum chg_state gi(int mv, int ma, long long now) { in.have_ma = ma >= 0; in.ma = ma; return go(mv, 25000, now); }
int main(void)
{
	in = (struct chg_input){ .plugged = true, .valid = true };
	A(go(3800, 25000, 100) == CHG_CHARGING);
	A(go(3800, 44999, 110) == CHG_CHARGING); A(go(3800, 45000, 120) == CHG_BLOCKED && p.reason == CHG_HOT);
	A(go(3800, 43500, 130) == CHG_BLOCKED); A(go(3800, 42900, 140) == CHG_CHARGING);
	A(go(3800, 4999, 150) == CHG_BLOCKED && p.reason == CHG_COLD); A(go(3800, 6000, 160) == CHG_BLOCKED); A(go(3800, 7000, 170) == CHG_CHARGING);
	in.valid = false; A(go(3800, 25000, 180) == CHG_BLOCKED && p.reason == CHG_NO_READING); in.valid = true; A(go(3800, 25000, 190) == CHG_CHARGING);
	in.fault = true; A(go(3800, 25000, 200) == CHG_BLOCKED && p.reason == CHG_FAULT); in.fault = false; A(go(3800, 25000, 210) == CHG_CHARGING);
	/* top-off by time (no current reading): starts above 4200 mV, full after 10800 s */
	A(go(4200, 25000, 900) == CHG_CHARGING && !p.in_topoff);
	A(go(4201, 25000, 1000) == CHG_CHARGING && p.in_topoff); A(go(4150, 25000, 1000 + 10799) == CHG_CHARGING); A(go(4150, 25000, 1000 + 10800) == CHG_FULL);
	A(go(4100, 25000, 9000) == CHG_FULL); A(go(4099, 25000, 9010) == CHG_CHARGING && p.started == 9010);
	A(go(4231, 25000, 9020) == CHG_FULL);			/* charged higher by 4.9 */
	A(go(4231, 50000, 9030) == CHG_BLOCKED); A(go(4150, 25000, 9040) == CHG_CHARGING);
	A(go(3900, 25000, 9010 + 43199) == CHG_CHARGING); A(go(3900, 25000, 9010 + 43200) == CHG_BLOCKED && p.reason == CHG_TIMEOUT);
	A(go(3900, 25000, 99999) == CHG_BLOCKED); in.plugged = false; A(go(3900, 25000, 100000) == CHG_UNPLUGGED); in.plugged = true; A(go(3900, 25000, 100010) == CHG_CHARGING);
	/* top-off by current: six readings in a row at or below 200 mA */
	in.plugged = false; go(3900, 25000, 200000); in.plugged = true;
	A(gi(4100, 100, 200010) == CHG_CHARGING && p.low == 0);	/* below top-off: low current does not count */
	A(gi(4205, 250, 200020) == CHG_CHARGING && p.in_topoff && p.low == 0);
	for (int k = 1; k <= 5; k++) A(gi(4205, 200, 200020 + 10 * k) == CHG_CHARGING && p.low == k);
	A(gi(4205, 201, 200080) == CHG_CHARGING && p.low == 0);	/* one high reading starts again */
	for (int k = 1; k <= 5; k++) A(gi(4205, 150, 200080 + 10 * k) == CHG_CHARGING);
	A(gi(4205, -1, 200140) == CHG_CHARGING && p.low == 0);		/* no reading starts again */
	for (int k = 1; k <= 5; k++) A(gi(4205, 150, 200140 + 10 * k) == CHG_CHARGING);
	A(gi(4205, 150, 200200) == CHG_FULL && !p.in_topoff);
	A(gi(4101, 0, 200210) == CHG_FULL); A(gi(4099, 0, 200220) == CHG_CHARGING && !p.in_topoff);
	A(chg_current_ma(4218, 4193) == 446 && chg_current_ma(4000, 4000) == 0);
	in.have_ma = false;
	/* random: never charging outside the rules */
	srand(1); long long t = 0, n = 0;
	for (long i = 0; i < 20000000; i++) {
		in.plugged = rand() % 50 != 0; in.fault = rand() % 40 == 0; in.valid = rand() % 40 != 0;
		int mv = 3500 + rand() % 1000, mc = -20000 + rand() % 90000; t += rand() % 600;
		if (go(mv, mc, t) == CHG_CHARGING) { n++; A(in.plugged && !in.fault && in.valid && mc >= 5000 && mc < 45000 && mv <= 4230 && t - p.started < 43200); }
	}
	/* BC1.2 tree and type currents: never above the 4.9 values, 450 mA without fast */
	A(chg_bc12_type(1, 1, 0, 0) == CHG_TYPE_APPLE_2_1A && chg_bc12_type(1, 0, 1, 1) == CHG_TYPE_NONSTD);
	A(chg_bc12_type(0, 1, 0, 1) == CHG_TYPE_SDP && chg_bc12_type(0, 0, 1, 0) == CHG_TYPE_CDP);
	A(chg_bc12_type(0, 0, 1, 1) == CHG_TYPE_DCP);
	A(chg_type_has_data(CHG_TYPE_SDP) && chg_type_has_data(CHG_TYPE_CDP) && chg_type_has_data(CHG_TYPE_NONSTD));
	A(!chg_type_has_data(CHG_TYPE_DCP) && !chg_type_has_data(CHG_TYPE_APPLE_2_1A) && !chg_type_has_data(CHG_TYPE_NONE));
	for (int ty = CHG_TYPE_NONE; ty <= CHG_TYPE_APPLE_2_1A; ty++)
		for (int mc = -20000; mc <= 70000; mc += 500) {
			static const int max49[] = { 450, 450, 1000, 450, 1600, 800 };	/* CS_VTH <= 4.9 limit */
			A(chg_type_ma(ty, mc, false) == 450);
			A(chg_type_ma(ty, mc, true) >= 450 && chg_type_ma(ty, mc, true) <= max49[ty]);
		}
	A(chg_type_ma(CHG_TYPE_DCP, 14999, true) == 800 && chg_type_ma(CHG_TYPE_DCP, 15000, true) == 1100);
	printf("policy ok, %lld charging steps of 20000000\n", n);
	return 0;
}
