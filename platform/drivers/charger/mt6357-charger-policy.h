/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * When the X652 may charge. No hardware access, so that a PC test can run it.
 *
 * Stricter than 4.9 on purpose (4.9: up to 4.40 V, 1 to 55 degrees C): there is no
 * charge current measurement yet, so nothing tells a full battery from a filling one.
 */
#ifndef MT6357_CHARGER_POLICY_H
#define MT6357_CHARGER_POLICY_H

#define CHG_CV_MV		4200
#define CHG_NEAR_CV_MV		(CHG_CV_MV - 20)
#define CHG_ABOVE_CV_MV		(CHG_CV_MV + 30)
#define CHG_RECHARGE_MV		(CHG_CV_MV - 100)	/* 4.9 recharge_offset */
#define CHG_TOPOFF_SECONDS	(2 * 60 * 60)
#define CHG_MAX_SECONDS		43200			/* 4.9 max_charging_time */
#define CHG_MIN_MCELSIUS	5000
#define CHG_MAX_MCELSIUS	45000
#define CHG_TEMP_HYSTERESIS	2000

enum chg_state { CHG_UNPLUGGED, CHG_CHARGING, CHG_FULL, CHG_BLOCKED };
enum chg_reason { CHG_OK, CHG_NO_READING, CHG_FAULT, CHG_COLD, CHG_HOT, CHG_TIMEOUT };

struct chg_input {
	bool plugged, fault, valid;	/* valid: both readings succeeded */
	int mv, mcelsius;
	long long now;			/* seconds */
};

struct chg_policy {
	enum chg_state state;
	enum chg_reason reason;
	long long started, near_cv;	/* near_cv: 0 while below the target */
};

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
		p->near_cv = 0;
		return;
	}

	if (before == CHG_FULL) {
		p->started = in->now;	/* time spent full does not count */
		if (in->mv >= CHG_RECHARGE_MV)
			return;
	}
	p->state = CHG_CHARGING;
	if (in->mv < CHG_NEAR_CV_MV)
		p->near_cv = 0;
	else if (!p->near_cv)
		p->near_cv = in->now;
	if (in->mv > CHG_ABOVE_CV_MV || (p->near_cv && in->now - p->near_cv >= CHG_TOPOFF_SECONDS)) {
		p->state = CHG_FULL;
		p->near_cv = 0;
	}
}

#endif
