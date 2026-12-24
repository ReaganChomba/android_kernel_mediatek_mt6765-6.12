/* host test of gauge_mt6357-gauge-x652-math.h against the stock X652 battery0 tables */
#include <stdio.h>
#include <string.h>
#include "../platform/drivers/gauge/mt6357-gauge-x652-math.h"
#include "gauge_test_tables.h"

int main(void)
{
	static struct x652_fg_cust c = { .r_fg = 100, .car_tune = 1000, .meter_r = 75,
					 .temp = { 50, 25, 10, 0, -10 } };
	struct x652_fg_row t[X652_FG_ROWS];
	int i, k, ocv, soc, mah;
	struct { int tc, mv, ma; } cases[] = {
		{ 30, 42020, 1250 }, { 25, 38000, -3000 }, { 25, 38000, 0 }, { 25, 36000, -1500 },
		{ 5, 37000, -2000 }, { 25, 43700, 0 }, { 25, 33000, -1000 },
	};

	for (k = 0; k < 5; k++)
		for (i = 0; i < 100; i++)
			c.t[k][i] = (struct x652_fg_row){ stock_t[k][3 * i], stock_t[k][3 * i + 1],
							  stock_t[k][3 * i + 2] };
	printf("current raw 0x0010 -> %d (0.1 mA), 0xffef -> %d, 0 -> %d\n",
	       x652_fg_current(&c, 0x10), x652_fg_current(&c, 0xffef), x652_fg_current(&c, 0));
	printf("car lo=0x0000 hi=0x0010 -> %d (0.1 mAh); hi=0xffef lo=0xf800 -> %d\n",
	       x652_fg_car(&c, 0, 0x10), x652_fg_car(&c, 0xf800, 0xffef));
	for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++) {
		x652_fg_table(&c, cases[i].tc, t);
		mah = x652_fg_estimate(&c, t, cases[i].mv, cases[i].ma, &ocv, &soc);
		printf("T=%d C vbat=%d.%d mV I=%d.%d mA -> ocv %d.%d mV used %d.%d mAh soc %d.%02d %% (full %d.%d mAh)\n",
		       cases[i].tc, cases[i].mv / 10, cases[i].mv % 10, cases[i].ma / 10, (cases[i].ma < 0 ? -cases[i].ma : cases[i].ma) % 10,
		       ocv / 10, ocv % 10, mah / 10, mah % 10, soc / 100, soc % 100, t[99].mah / 10, t[99].mah % 10);
	}
	return 0;
}
