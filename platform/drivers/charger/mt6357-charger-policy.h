/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * When the X652 may charge. No hardware access, so that a PC test can run it.
 *
 * Stricter than 4.9 on purpose (4.9: up to 4.40 V, 1 to 55 degrees C).
 *
 * Full, as 4.9 x652_linear_charging.c with the stock DT values: above topoff_voltage
 * (4.2 V) the battery is in top-off, and it is full after CHG_FULL_COUNT readings in a
 * row at or below chg_full_current (200 mA), or after 3 hours of top-off. The charge
 * current is (ISENSE - BATSNS) * 1000 / r_sense, r_sense 56 (4.9
 * pmic_get_charging_current with the charger_get_rsense default; it gives 446 mA for
 * the 25 mV seen at the 450 mA setting, device run 14). Without a current reading
 * only the time ends top-off.
 */
#ifndef MT6357_CHARGER_POLICY_H
#define MT6357_CHARGER_POLICY_H

#define CHG_CV_MV		4200
#define CHG_ABOVE_CV_MV		(CHG_CV_MV + 30)
#define CHG_RECHARGE_MV		(CHG_CV_MV - 100)	/* 4.9 DT recharge_offset */
#define CHG_TOPOFF_MV		4200			/* 4.9 DT topoff_voltage */
#define CHG_FULL_MA		200			/* 4.9 DT chg_full_current */
#define CHG_FULL_COUNT		6			/* 4.9 full_count */
#define CHG_TOPOFF_SECONDS	10800			/* 4.9: (topoff_seconds >> 4) > 674 */
#define CHG_RSENSE		56			/* 4.9 charger_get_rsense default */
#define CHG_MAX_SECONDS		43200			/* 4.9 max_charging_time */
#define CHG_MIN_MCELSIUS	5000
#define CHG_MAX_MCELSIUS	45000
#define CHG_TEMP_HYSTERESIS	2000

enum chg_state { CHG_UNPLUGGED, CHG_CHARGING, CHG_FULL, CHG_BLOCKED };
enum chg_reason { CHG_OK, CHG_NO_READING, CHG_FAULT, CHG_COLD, CHG_HOT, CHG_TIMEOUT };

struct chg_input {
	bool plugged, fault, valid;	/* valid: both readings succeeded */
	bool have_ma;			/* charge current read */
	int mv, mcelsius, ma;
	long long now;			/* seconds */
};

struct chg_policy {
	enum chg_state state;
	enum chg_reason reason;
	long long started, topoff;
	bool in_topoff;
	int low;			/* readings in a row at or below CHG_FULL_MA */
};

/*
 * Charger type, as 4.9 pmic_chr_type_det_v2.c hw_charging_get_charger_type() (the 4.9
 * enum charger_type values without the Apple 1.0/0.5 A cases, which that function never
 * returns). CHG_TYPE_NONE: unplugged or not detected yet.
 */
enum chg_type { CHG_TYPE_NONE, CHG_TYPE_SDP, CHG_TYPE_CDP, CHG_TYPE_NONSTD, CHG_TYPE_DCP,
		CHG_TYPE_APPLE_2_1A };

/* The 4.9 decision tree on the comparator results of the BC1.1 steps (DCD, A1, A2, B2). */
static inline enum chg_type chg_bc12_type(bool dcd, bool a1, bool a2, bool b2)
{
	if (dcd)
		return a1 ? CHG_TYPE_APPLE_2_1A : CHG_TYPE_NONSTD;
	if (!a2)
		return CHG_TYPE_SDP;
	return b2 ? CHG_TYPE_DCP : CHG_TYPE_CDP;
}

/* 4.9 mtk_chg_type_det.c mt_charger_set_property: gadget connect for these types only. */
static inline bool chg_type_has_data(enum chg_type t)
{
	return t == CHG_TYPE_SDP || t == CHG_TYPE_CDP || t == CHG_TYPE_NONSTD;
}

#define CHG_SAFE_MA		450	/* every type unless fast charging is allowed */
#define CHG_JEITA_T2_MCELSIUS	15000	/* 4.9 DT temp_t2_thres */

/*
 * Charge current in mA for a type. Without "fast" every type gets CHG_SAFE_MA (the
 * current behaviour). With it, the 4.9 x652_select_current() values for this board,
 * rounded down to the PMIC CS_VTH steps as 4.9 bmt_find_closest_level() does, and never
 * above them: SDP and non-standard 520 mA -> 450, CDP 1000 -> 1000, Apple 2.1 A
 * 800 -> 800, DCP (x652_linear_charging.c:105-156, mt6765.dts:3175-3181): 1880 mA
 * at 15..55 C and 800 mA at 1..15 C, then in normal boot the AP-temperature reduction
 * with a floor of 1180 mA. Here DCP gets 1100 (the CS_VTH step under that floor; 6.12
 * has no AP-temperature reduction, so the floor is the safe end) and 800 below 15 C
 * (the 4.9 power-off-charging value). Callers have already blocked charging outside
 * 5..45 C.
 */
static inline int chg_type_ma(enum chg_type t, int mcelsius, bool fast)
{
	if (!fast)
		return CHG_SAFE_MA;
	switch (t) {
	case CHG_TYPE_CDP:
		return 1000;
	case CHG_TYPE_APPLE_2_1A:
		return 800;
	case CHG_TYPE_DCP:
		return mcelsius < CHG_JEITA_T2_MCELSIUS ? 800 : 1100;
	default:
		return CHG_SAFE_MA;
	}
}

/* Charge current in mA from the ISENSE and BATSNS voltages in mV. */
static inline int chg_current_ma(int isense_mv, int batsns_mv)
{
	return (isense_mv - batsns_mv) * 1000 / CHG_RSENSE;
}

static inline void chg_update(struct chg_policy *p, const struct chg_input *in)
{
	enum chg_state before = p->state;
	int cold = CHG_MIN_MCELSIUS, hot = CHG_MAX_MCELSIUS;

	if (!in->plugged) {
		*p = (struct chg_policy){ .state = CHG_UNPLUGGED };
		return;
	}
	if (before == CHG_UNPLUGGED)
		p->started = in->now;
	if (p->reason == CHG_COLD)
		cold += CHG_TEMP_HYSTERESIS;
	if (p->reason == CHG_HOT)
		hot -= CHG_TEMP_HYSTERESIS;

	if (p->reason != CHG_TIMEOUT) {		/* a timeout lasts until unplugged */
		if (in->fault)
			p->reason = CHG_FAULT;
		else if (!in->valid)
			p->reason = CHG_NO_READING;
		else if (in->mcelsius < cold)
			p->reason = CHG_COLD;
		else if (in->mcelsius >= hot)
			p->reason = CHG_HOT;
		else if (before != CHG_FULL && in->now - p->started >= CHG_MAX_SECONDS)
			p->reason = CHG_TIMEOUT;
		else
			p->reason = CHG_OK;
	}
	if (p->reason != CHG_OK) {
		p->state = CHG_BLOCKED;
		p->in_topoff = false;
		p->low = 0;
		return;
	}

	if (before == CHG_FULL) {
		p->started = in->now;	/* time spent full does not count */
		if (in->mv >= CHG_RECHARGE_MV)
			return;
	}
	p->state = CHG_CHARGING;
	if (!p->in_topoff && in->mv > CHG_TOPOFF_MV) {
		p->in_topoff = true;
		p->topoff = in->now;
	}
	p->low = p->in_topoff && in->have_ma && in->ma <= CHG_FULL_MA ? p->low + 1 : 0;
	if (in->mv > CHG_ABOVE_CV_MV || p->low >= CHG_FULL_COUNT ||
	    (p->in_topoff && in->now - p->topoff >= CHG_TOPOFF_SECONDS)) {
		p->state = CHG_FULL;
		p->in_topoff = false;
		p->low = 0;
	}
}

#endif
