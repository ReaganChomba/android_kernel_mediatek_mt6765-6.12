/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * X652 MT6357 gauge arithmetic, kernel and host testable (tools/gauge_math_test.c).
 * Every formula is the 4.9 X652 one; units are the 4.9 GM3.0 units:
 *   charge 0.1 mAh, current 0.1 mA, voltage 0.1 mV, resistance 0.1 mOhm.
 * 4.9 = drivers/misc/mediatek/pmic/mt6357/v1/mt6357_gauge.c (gauge HAL) and
 *       drivers/power/supply/mediatek/battery/mtk_battery_recovery.c (in-kernel GM3.0).
 */
#ifndef MT6357_GAUGE_X652_MATH_H
#define MT6357_GAUGE_X652_MATH_H

#define X652_FG_TABLES		5	/* t0..t4: CONFIG_MTK_ADDITIONAL_BATTERY_TABLE=y */
#define X652_FG_ROWS		100	/* battery0_profile_tN_num = 0x64 (stock DT) */
#define X652_UNIT_FGCURRENT	314331	/* mt6357_gauge.c:41, 314.331 uA per LSB */
#define X652_UNIT_FGCAR		11176	/* mt6357_gauge.c:43 */

struct x652_fg_row { int mah, mv, r; };		/* mah 0.1 mAh, mv 0.1 mV, r 0.1 mOhm */

struct x652_fg_cust {
	int r_fg;		/* R_FG_VALUE * 10 (mtk_battery_core.c:960) = 100 for 10 mOhm */
	int car_tune;		/* CAR_TUNE_VALUE * 10 (mtk_battery_core.c:1035) = 1000 */
	int meter_r;		/* FG_METER_RESISTANCE as is (mtk_battery_core.c:1124) = 75 */
	int temp[X652_FG_TABLES];	/* TEMPERATURE_T0..T4: 50 25 10 0 -10 (descending) */
	struct x652_fg_row t[X652_FG_TABLES][X652_FG_ROWS];
};

/* mt6357_gauge.c:383-424 fgauge_read_current(), sign kept: > 0 charging. */
static inline int x652_fg_current(const struct x652_fg_cust *c, unsigned int raw16)
{
	long long v = raw16 & 0xffff;
	int charging = v != 0 && v <= 32767;

	if (v > 32767)
		v = 65535 - v;		/* 4.9 uses 65535, not 65536 */
	v = v * X652_UNIT_FGCURRENT / 100000;
	if (c->r_fg != 100)
		v = v * 100 / c->r_fg;
	v = v * c->car_tune / 1000;
	return charging ? (int)v : -(int)v;
}

/* mt6357_gauge.c:493-595 fgauge_get_coulomb(): CAR_CON0/CON1 -> 0.1 mAh, > 0 charged. */
static inline int x652_fg_car(const struct x652_fg_cust *c, unsigned int lo, unsigned int hi)
{
	unsigned int car = ((lo & 0xffff) >> 11) | ((hi & 0x7fff) << 5);
	int neg = (hi >> 15) & 1;
	long long v;

	if (car == 0 || car == 0xfffff)
		v = 0;
	else if (neg)
		v = 0xfffff - (long long)car;	/* 4.9: -(dvalue - 0xfffff) */
	else
		v = car;
	v = v * X652_UNIT_FGCAR / 1000;
	v = v / 10;
	v = (v + 5) / 10;
	if (c->r_fg != 100)
		v = v * 100 / c->r_fg;
	v = v * c->car_tune / 1000;
	return neg ? -(int)v : (int)v;
}

/* mtk_battery_core.c interpolation(): straight line through (x1,y1),(x2,y2). */
static inline int x652_interp(int x1, int y1, int x2, int y2, int x)
{
	if (x1 == x2)
		return y1;
	return y1 + (long long)(y2 - y1) * (x - x1) / (x2 - x1);
}

/* mtk_battery_recovery.c:812-930: table at temperature tc (clamped to t0..t4). */
static inline void x652_fg_table(const struct x652_fg_cust *c, int tc, struct x652_fg_row *out)
{
	int hi = 0, i;

	if (tc >= c->temp[0])
		tc = c->temp[0];
	if (tc <= c->temp[X652_FG_TABLES - 1])
		tc = c->temp[X652_FG_TABLES - 1];
	while (hi < X652_FG_TABLES - 2 && tc < c->temp[hi + 1])
		hi++;
	for (i = 0; i < X652_FG_ROWS; i++) {
		const struct x652_fg_row *h = &c->t[hi][i], *l = &c->t[hi + 1][i];
		int th = c->temp[hi], tl = c->temp[hi + 1];

		out[i].mah = x652_interp(tl, l->mah, th, h->mah, tc);
		out[i].mv = x652_interp(tl, l->mv, th, h->mv, tc);
		out[i].r = x652_interp(tl, l->r, th, h->r, tc);
	}
}

/* OCV_to_DOD_c() (mtk_battery_recovery.c:1847-1887), returning 0.1 mAh and R instead of %. */
static inline int x652_fg_mah_at(const struct x652_fg_row *t, int mv, int *r)
{
	int i;

	for (i = 0; i < X652_FG_ROWS; i++)
		if (t[i].mv <= mv)
			break;
	if (i == 0) {
		*r = t[0].r;
		return t[0].mah;
	}
	if (i >= X652_FG_ROWS) {
		*r = t[X652_FG_ROWS - 1].r;
		return t[X652_FG_ROWS - 1].mah;
	}
	*r = x652_interp(t[i - 1].mv, t[i - 1].r, t[i].mv, t[i].r, mv);
	return x652_interp(t[i - 1].mv, t[i - 1].mah, t[i].mv, t[i].mah, mv);
}

/*
 * Estimate only. OCV = VBAT + I*(R_bat + R_FG + R_meter), the IR term of
 * fg_compensate_battery_voltage_from_low() (mtk_battery_recovery.c:1532-1536,
 * DC_ratio 100). current_01ma > 0 is charging, so it is subtracted.
 * Returns used capacity (0.1 mAh); *soc_01pct is relative to the last table row,
 * because the 4.9 Q_MAX header values are not X652 data (see report).
 */
static inline int x652_fg_estimate(const struct x652_fg_cust *c, const struct x652_fg_row *t,
				   int vbat_01mv, int current_01ma, int *ocv_01mv, int *soc_01pct)
{
	int r, mah, ir, full = t[X652_FG_ROWS - 1].mah;

	x652_fg_mah_at(t, vbat_01mv, &r);			/* first pass: R at VBAT */
	ir = (int)(((long long)-current_01ma * (r + c->r_fg + c->meter_r)) / 1000);
	ir = ir >= 0 ? (ir + 5) / 10 : (ir - 5) / 10;
	*ocv_01mv = vbat_01mv + ir;
	mah = x652_fg_mah_at(t, *ocv_01mv, &r);
	*soc_01pct = full > 0 ? 10000 - (int)((long long)mah * 10000 / full) : -1;
	return mah;
}

#endif
