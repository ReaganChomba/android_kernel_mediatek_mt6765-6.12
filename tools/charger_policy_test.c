// SPDX-License-Identifier: GPL-2.0-only
/* PC test of the X652 charging rules; built and run by tools/test_ci.py. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include "../platform/drivers/charger/mt6357-charger-policy.h"
#define A(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
static struct chg_policy p; static struct chg_input in;
static enum chg_state go(int mv, int mc, long long now) { in.mv = mv; in.mcelsius = mc; in.now = now; chg_update(&p, &in); return p.state; }
int main(void)
{
	in = (struct chg_input){ .plugged = true, .valid = true };
	A(go(3800, 25000, 100) == CHG_CHARGING);
	A(go(3800, 44999, 110) == CHG_CHARGING); A(go(3800, 45000, 120) == CHG_BLOCKED && p.reason == CHG_HOT);
	A(go(3800, 43500, 130) == CHG_BLOCKED); A(go(3800, 42900, 140) == CHG_CHARGING);
	A(go(3800, 4999, 150) == CHG_BLOCKED && p.reason == CHG_COLD); A(go(3800, 6000, 160) == CHG_BLOCKED); A(go(3800, 7000, 170) == CHG_CHARGING);
	in.valid = false; A(go(3800, 25000, 180) == CHG_BLOCKED && p.reason == CHG_NO_READING); in.valid = true; A(go(3800, 25000, 190) == CHG_CHARGING);
	in.fault = true; A(go(3800, 25000, 200) == CHG_BLOCKED && p.reason == CHG_FAULT); in.fault = false; A(go(3800, 25000, 210) == CHG_CHARGING);
	A(go(4185, 25000, 1000) == CHG_CHARGING); A(go(4185, 25000, 1000 + 7199) == CHG_CHARGING); A(go(4185, 25000, 1000 + 7200) == CHG_FULL);
	A(go(4100, 25000, 9000) == CHG_FULL); A(go(4099, 25000, 9010) == CHG_CHARGING && p.started == 9010);
	A(go(4231, 25000, 9020) == CHG_FULL);			/* charged higher by 4.9 */
	A(go(4231, 50000, 9030) == CHG_BLOCKED); A(go(4150, 25000, 9040) == CHG_CHARGING);
	A(go(3900, 25000, 9010 + 43199) == CHG_CHARGING); A(go(3900, 25000, 9010 + 43200) == CHG_BLOCKED && p.reason == CHG_TIMEOUT);
	A(go(3900, 25000, 99999) == CHG_BLOCKED); in.plugged = false; A(go(3900, 25000, 100000) == CHG_UNPLUGGED); in.plugged = true; A(go(3900, 25000, 100010) == CHG_CHARGING);
	/* random: never charging outside the rules */
	srand(1); long long t = 0, n = 0;
	for (long i = 0; i < 20000000; i++) {
		in.plugged = rand() % 50 != 0; in.fault = rand() % 40 == 0; in.valid = rand() % 40 != 0;
		int mv = 3500 + rand() % 1000, mc = -20000 + rand() % 90000; t += rand() % 600;
		if (go(mv, mc, t) == CHG_CHARGING) { n++; A(in.plugged && !in.fault && in.valid && mc >= 5000 && mc < 45000 && mv <= 4230 && t - p.started < 43200); }
	}
	printf("policy ok, %lld charging steps of 20000000\n", n);
	return 0;
}
