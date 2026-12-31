// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 basic charging with the MT6357 PMIC's own linear charger.
 *
 * A safe first version, not the 4.9 charging system: one USB-level current for every
 * charger, no fast or dual charging and no fuel gauge. The order of the register writes
 * and the protection levels come from the 4.9 driver (pmic/mt6357/v1/mt6357_charger.c)
 * and match what a charging X652 reads back. mt6357-charger-policy.h decides when to
 * charge.
 *
 * The PMIC's charging watchdog is armed while charging and is only fed after a complete
 * check, so a hung kernel does not go on charging.
 *
 * Plug and unplug: the PMIC CHRDET_EDGE interrupt (4.9 pmic_chr_type_det_v2.c:432-433)
 * runs the check at once and wakes the phone; the poll stays as the safety net. On a
 * plug-in the 4.9 BC1.2 charger-type detection runs (hw_charging_get_charger_type()).
 */
#include <linux/delay.h>
#include <linux/iio/consumer.h>
#include <linux/interrupt.h>
#include <linux/ktime.h>
#include <linux/mfd/mt6357/registers.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeirq.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>
#include <mtk_musb.h>	/* mt_usb_is_device(), mtk_musb: musb_hdrc */
#include "mt6357-charger-policy.h"

#define POLL_SECONDS	10

/* Codes of the 4.9 tables CS_VTH, VBAT_CV_VTH, VBAT_OV_VTH and VCDT_HV_VTH. */
#define CV_4200MV	5
#define OV_4450MV	4
#define HV_7000MV	0xd
#define WDT_TIME	3	/* 32 s according to the 4.9 driver */

#define FIELD(name)	(MT6357_##name##_MASK << MT6357_##name##_SHIFT)
#define VALUE(name, v)	((v) << MT6357_##name##_SHIFT)

struct charger {
	struct device *dev;
	struct regmap *map;
	struct iio_channel *vbat, *isense;
	struct power_supply *battery, *usb, *ac;
	struct delayed_work work;
	struct chg_policy policy;
	struct chg_input last;
	bool host, chrdet;	/* last poll: USB host mode, raw RGS_CHRDET */
	bool polled;		/* host and chrdet are from a poll */
	bool bc11_used;		/* BC1.1 block and PHY switch possibly still on */
	enum chg_type type;	/* CHG_TYPE_NONE while unplugged */
	int irq;		/* CHRDET_EDGE, or <= 0: poll only */
	struct wakeup_source *ws;	/* held while plugged (stay_awake_plugged) */
	bool awake;		/* ws held */
	int capacity;		/* last reported, -1 none */
};

static bool fast_charge;
module_param(fast_charge, bool, 0644);
MODULE_PARM_DESC(fast_charge, "4.9 per-type currents (CDP 1000 mA, DCP 800/1100 mA); off: 450 mA for every type");

/*
 * 4.9 holds "charger suspend wakelock" for every charger_routine_thread pass and wakes
 * by timer (mtk_charger.c:205-217, 1520-1580). Here nothing checks the battery while
 * asleep and charger_suspend() stops charging, so the phone stays awake while plugged.
 */
static bool stay_awake_plugged = true;
module_param(stay_awake_plugged, bool, 0644);
MODULE_PARM_DESC(stay_awake_plugged, "hold a wakeup source while a charger is plugged (suspend would stop charging)");

static bool bc12 = true;
module_param(bc12, bool, 0644);
MODULE_PARM_DESC(bc12, "BC1.2 charger type detection on plug-in, as 4.9; off: every charger is a USB port");

/* 4.9 mt6357_charger.c:47-52 CS_VTH in mA; the code is the index. */
static const int cs_vth_ma[] = {
	2000, 1600, 1500, 1350, 1200, 1100, 1000, 900, 800, 700, 650, 550, 450, 300, 200, 70,
};

/* The largest step at or below ma, as 4.9 bmt_find_closest_level(). */
static unsigned int cs_code(int ma)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(cs_vth_ma); i++)
		if (cs_vth_ma[i] <= ma)
			return i;
	return ARRAY_SIZE(cs_vth_ma) - 1;
}

static const char *const type_names[] = {
	[CHG_TYPE_NONE] = "none", [CHG_TYPE_SDP] = "USB port", [CHG_TYPE_CDP] = "charging USB port",
	[CHG_TYPE_NONSTD] = "non-standard charger", [CHG_TYPE_DCP] = "standard charger",
	[CHG_TYPE_APPLE_2_1A] = "Apple 2.1 A charger",
};

/*
 * BC1.1 block of the PMIC, CHR_CON8 (4.9 upmu_hw.h PMIC_RG_BC11_*, the same fields as
 * the donor registers.h MT6357_RG_BC11_*). One read-modify-write per field, in the 4.9
 * order.
 */
#define BC11(name)	MT6357_RG_BC11_##name##_MASK, MT6357_RG_BC11_##name##_SHIFT

static void bc11_set(struct charger *chg, unsigned int mask, unsigned int shift, unsigned int v)
{
	regmap_update_bits(chg->map, MT6357_CHR_CON8, mask << shift, v << shift);
}

static bool bc11_cmp(struct charger *chg)
{
	unsigned int v = 0;

	regmap_read(chg->map, MT6357_CHR_CON8, &v);
	return v & FIELD(RGS_BC11_CMP_OUT);
}

/* 4.9 hw_bc11_done() */
static void bc11_done(struct charger *chg)
{
	bc11_set(chg, BC11(VSRC_EN), 0);
	bc11_set(chg, BC11(VREF_VTH), 0);
	bc11_set(chg, BC11(CMP_EN), 0);
	bc11_set(chg, BC11(IPU_EN), 0);
	bc11_set(chg, BC11(IPD_EN), 0);
	bc11_set(chg, BC11(BIAS_EN), 0);
	Charger_Detect_Release();
	chg->bc11_used = false;
}

/*
 * 4.9 hw_charging_get_charger_type() with hw_bc11_init/DCD/stepA1/stepA2/stepB2
 * (pmic_chr_type_det_v2.c:107-341): same writes, same waits, about 0.5 s. The caller has
 * checked that the USB controller is ready (4.9 waits for that at the first connect).
 */
static enum chg_type bc12_detect(struct charger *chg)
{
	bool dcd, a1 = false, a2 = false, b2 = false;
	enum chg_type type;

	msleep(200);
	bc11_set(chg, BC11(BIAS_EN), 1);
	bc11_set(chg, BC11(VSRC_EN), 0);
	bc11_set(chg, BC11(VREF_VTH), 0);
	bc11_set(chg, BC11(CMP_EN), 0);
	bc11_set(chg, BC11(IPU_EN), 0);
	bc11_set(chg, BC11(IPD_EN), 0);
	bc11_set(chg, BC11(RST), 1);
	bc11_set(chg, BC11(BB_CTRL), 1);
	bc11_set(chg, BC11(IPD_EN), 1);	/* 4.9: pull-down against PMIC leakage */
	msleep(50);
	Charger_Detect_Init();
	chg->bc11_used = true;

	/* DCD */
	bc11_set(chg, BC11(IPU_EN), 2);
	bc11_set(chg, BC11(IPD_EN), 1);
	bc11_set(chg, BC11(VREF_VTH), 1);
	bc11_set(chg, BC11(CMP_EN), 2);
	msleep(80);
	dcd = bc11_cmp(chg);
	bc11_set(chg, BC11(IPU_EN), 0);
	bc11_set(chg, BC11(IPD_EN), 0);
	bc11_set(chg, BC11(CMP_EN), 0);
	bc11_set(chg, BC11(VREF_VTH), 0);

	if (dcd) {	/* step A1 */
		bc11_set(chg, BC11(IPD_EN), 1);
		bc11_set(chg, BC11(VREF_VTH), 0);
		bc11_set(chg, BC11(CMP_EN), 1);
		msleep(80);
		a1 = bc11_cmp(chg);
		bc11_set(chg, BC11(IPD_EN), 0);
		bc11_set(chg, BC11(CMP_EN), 0);
	} else {	/* step A2 */
		bc11_set(chg, BC11(VSRC_EN), 2);
		bc11_set(chg, BC11(IPD_EN), 1);
		bc11_set(chg, BC11(VREF_VTH), 0);
		bc11_set(chg, BC11(CMP_EN), 1);
		msleep(80);
		a2 = bc11_cmp(chg);
		bc11_set(chg, BC11(VSRC_EN), 0);
		bc11_set(chg, BC11(IPD_EN), 0);
		bc11_set(chg, BC11(CMP_EN), 0);
		if (a2) {	/* step B2 */
			bc11_set(chg, BC11(VSRC_EN), 1);
			bc11_set(chg, BC11(IPD_EN), 2);
			bc11_set(chg, BC11(VREF_VTH), 0);
			bc11_set(chg, BC11(CMP_EN), 2);
			msleep(80);
			b2 = bc11_cmp(chg);
			bc11_set(chg, BC11(VSRC_EN), 0);
			bc11_set(chg, BC11(IPD_EN), 0);
			bc11_set(chg, BC11(CMP_EN), 0);
			if (b2)	/* 4.9: DCP keeps the DM voltage source */
				bc11_set(chg, BC11(VSRC_EN), 2);
		}
	}
	type = chg_bc12_type(dcd, a1, a2, b2);
	if (type != CHG_TYPE_DCP)	/* 4.9: no release for a DCP (BC1.2 spec) */
		bc11_done(chg);
	return type;
}

/*
 * On a plug-in seen outside host mode. Without detection (bc12=0, or the USB controller
 * not ready, which 4.9 waited for) the charger counts as a USB port, as before.
 */
static void charger_detect(struct charger *chg)
{
	bool detect = bc12 && READ_ONCE(mtk_musb) && is_usb_rdy();

	chg->type = detect ? bc12_detect(chg) : CHG_TYPE_SDP;
	dev_info(chg->dev, "charger type: %s%s\n", type_names[chg->type],
		 detect ? "" : " (not detected)");
}

/*
 * In USB host mode VBUS comes from the X652 OTG boost (GPIO42), not from a charger.
 * 4.9 skipped charger detection then (pmic_chr_type_det_v2.c "Now is usb host mode",
 * via mt_usb_is_device()), so it never charged from its own boost; the donor's MT6357
 * charger-type driver does the same. mtk_musb is NULL until the controller probes: with
 * no controller there is no host mode either.
 */
static bool usb_host_mode(void)
{
	return READ_ONCE(mtk_musb) && !mt_usb_is_device();
}

/*
 * USB device role from VBUS, as 4.9: pmic_chr_type_det_v2.c does charger detection on
 * every CHRDET edge (skipped in host mode) and mtk_chg_type_det.c mt_charger_set_property
 * then calls mt_usb_connect() for a USB host or non-standard charger and
 * mt_usb_disconnect() otherwise (unplugged). That is what gives the gadget back after
 * OTG host mode: the host exit (usb20_host.c do_host_work, as 4.9) stops musb and leaves
 * the PHY invalid; mt_usb_connect() starts musb and sets the PHY to device again
 * (musb_core.c do_connection_work).
 * 6.12: on CHRDET edges only (the CHRDET_EDGE interrupt, else this driver's poll; the
 * boot state stays with userspace's cmode, as before). After the BC1.2 detection a
 * standard (DCP) or Apple charger gets mt_usb_disconnect(), as 4.9; with bc12=0 or no
 * detection every charger counts as a USB host. usb_connect=0 turns this off.
 */
static bool usb_connect = true;
module_param(usb_connect, bool, 0644);
MODULE_PARM_DESC(usb_connect, "Connect/disconnect the USB gadget on VBUS edges, as 4.9 charger detection");

/* Charger type and USB role on a cable edge (charger_work, after charger_read). */
static void charger_cable(struct charger *chg, bool was_host, bool was_chrdet, bool first)
{
	/*
	 * Host mode ending with VBUS still seen counts as an edge too: between two polls
	 * the boost may have gone off and a PC cable come in (4.9 got both interrupts).
	 */
	bool edge = was_chrdet != chg->chrdet || (was_host && chg->chrdet);
	bool in = chg->chrdet && !chg->host;
	bool connect;

	if (!in) {
		chg->type = CHG_TYPE_NONE;	/* 4.9: CHARGER_UNKNOWN, also in host mode */
		if (chg->bc11_used)
			bc11_done(chg);		/* 4.9 chrdet_int_handler on unplug */
	}
	if (first || chg->host || !edge) {
		/* At boot no detection, as before: it would disturb a running USB link. */
		if (in && chg->type == CHG_TYPE_NONE)
			chg->type = CHG_TYPE_SDP;
		return;
	}
	if (in)
		charger_detect(chg);
	if (!usb_connect || !READ_ONCE(mtk_musb))
		return;
	connect = in && chg_type_has_data(chg->type);
	dev_info(chg->dev, "VBUS %s: USB %s\n", in ? "in" : "out", connect ? "connect" : "disconnect");
	if (connect)
		mt_usb_connect();
	else
		mt_usb_disconnect();
}

static int charger_off(struct charger *chg)
{
	int ret = regmap_update_bits(chg->map, MT6357_CHR_CON1, FIELD(RG_CHR_EN), 0);

	return regmap_update_bits(chg->map, MT6357_CHR_CON9, FIELD(RG_CHRWDT_EN), 0) ?: ret;
}

/* Feeding must write even if the register already reads the same value. */
static int charger_feed(struct charger *chg)
{
	return regmap_write_bits(chg->map, MT6357_CHR_CON9,
				 FIELD(RG_CHRWDT_TD) | FIELD(RG_CHRWDT_EN) | FIELD(RG_CHRWDT_WR),
				 VALUE(RG_CHRWDT_TD, WDT_TIME) | VALUE(RG_CHRWDT_EN, 1) |
				 VALUE(RG_CHRWDT_WR, 1));
}

/*
 * Also before every charge: CSDAC_MODE was found cleared after the cable had been out
 * (device run 13), and 4.9 sets it each time too.
 */
static int charger_protect(struct charger *chg)
{
	int ret;

	ret = regmap_update_bits(chg->map, MT6357_CHR_TOP_CON3,
				 FIELD(RG_VCDT_MODE) | FIELD(RG_VCDT_HV_VTH) | FIELD(RG_VBAT_OV_VTH),
				 VALUE(RG_VCDT_HV_VTH, HV_7000MV) | VALUE(RG_VBAT_OV_VTH, OV_4450MV));
	if (!ret)
		ret = regmap_update_bits(chg->map, MT6357_CHR_CON0,
					 FIELD(RG_VCDT_HV_EN) | FIELD(RG_VBAT_OV_EN),
					 VALUE(RG_VCDT_HV_EN, 1) | VALUE(RG_VBAT_OV_EN, 1));
	if (!ret)
		ret = regmap_update_bits(chg->map, MT6357_CHR_CON1, FIELD(RG_CSDAC_MODE),
					 VALUE(RG_CSDAC_MODE, 1));
	return ret;
}

/* Limits first, then the watchdog, then the charger. */
static int charger_on(struct charger *chg, unsigned int cs)
{
	int ret = charger_protect(chg);

	if (!ret)
		ret = regmap_update_bits(chg->map, MT6357_CHR_CON0,
					 FIELD(RG_CS_VTH) | FIELD(RG_CS_EN) | FIELD(RG_VBAT_CV_EN),
					 VALUE(RG_CS_VTH, cs) | VALUE(RG_CS_EN, 1) |
					 VALUE(RG_VBAT_CV_EN, 1));
	if (!ret)
		ret = regmap_update_bits(chg->map, MT6357_CHR_TOP_CON5,
					 FIELD(RG_VBAT_CV_VTH) | FIELD(RG_PCHR_FLAG_EN),
					 VALUE(RG_VBAT_CV_VTH, CV_4200MV) | VALUE(RG_PCHR_FLAG_EN, 1));
	if (!ret)
		ret = regmap_update_bits(chg->map, MT6357_CHR_CON1,
					 FIELD(RG_ULC_DET_EN) | FIELD(RG_HWCV_EN),
					 VALUE(RG_ULC_DET_EN, 1) | VALUE(RG_HWCV_EN, 1));
	if (!ret)
		ret = charger_feed(chg);
	if (!ret)
		ret = regmap_update_bits(chg->map, MT6357_CHR_CON1,
					 FIELD(RG_CSDAC_EN) | FIELD(RG_CHR_EN),
					 VALUE(RG_CSDAC_EN, 1) | VALUE(RG_CHR_EN, 1));
	return ret;
}

static void charger_read(struct charger *chg, struct chg_input *in)
{
	struct thermal_zone_device *zone = thermal_zone_get_zone_by_name("battery-thermal");
	unsigned int top = 0, con2 = 0;

	*in = (struct chg_input){ .now = ktime_get_boottime_seconds() };
	int isense;

	chg->host = usb_host_mode();	/* first: is_host is set before the boost starts */

	in->valid = !IS_ERR(zone) && !thermal_zone_get_temp(zone, &in->mcelsius) &&
		    iio_read_channel_processed(chg->vbat, &in->mv) >= 0 && in->mv > 0;
	in->have_ma = in->valid && chg->isense &&
		      iio_read_channel_processed(chg->isense, &isense) >= 0 && isense > 0;
	if (in->have_ma)
		in->ma = chg_current_ma(isense, in->mv);
	if (regmap_read(chg->map, MT6357_CHR_TOP_CON0, &top) ||
	    regmap_read(chg->map, MT6357_CHR_CON2, &con2)) {
		in->plugged = true;	/* unknown: a fault, not an empty socket */
		in->fault = true;
		return;
	}
	chg->chrdet = top & FIELD(RGS_CHRDET);
	in->plugged = chg->chrdet && !chg->host;	/* the boost is not a charger */
	in->fault = (top & FIELD(RGS_VBAT_OV_DET)) || (con2 & FIELD(RGS_VCDT_HV_DET));
}

static int battery_capacity(struct charger *chg);

static void charger_work(struct work_struct *work)
{
	static const char *const states[] = { "unplugged", "charging", "full", "blocked" };
	static const char *const reasons[] = {
		"", ": no reading", ": hardware fault", ": too cold", ": too hot", ": took too long",
	};
	struct charger *chg = container_of(work, struct charger, work.work);
	struct chg_policy old = chg->policy;
	struct chg_input in;
	bool was_host = chg->host, was_chrdet = chg->chrdet, first = !chg->polled;
	enum chg_type was_type = chg->type;
	unsigned int cs;
	bool awake;
	int ret, capacity;

	charger_read(chg, &in);
	chg->polled = true;
	if (was_host != chg->host)
		dev_info(chg->dev, "USB host mode %s, CHRDET %d\n", chg->host ? "on: not charging" : "off",
			 chg->chrdet);
	charger_cable(chg, was_host, was_chrdet, first);
	chg_update(&chg->policy, &in);
	chg->last = in;
	awake = in.plugged && READ_ONCE(stay_awake_plugged);
	if (awake != chg->awake) {
		chg->awake = awake;
		if (awake)
			__pm_stay_awake(chg->ws);
		else
			__pm_relax(chg->ws);
	}
	/* Both paths write every time: LK or a glitch must not leave another setting behind. */
	cs = cs_code(chg_type_ma(chg->type, in.mcelsius, fast_charge));
	ret = chg->policy.state == CHG_CHARGING ? charger_on(chg, cs) : charger_off(chg);
	if (ret) {
		dev_err_ratelimited(chg->dev, "PMIC write failed: %d\n", ret);
		charger_off(chg);
	}
	if (!old.in_topoff && chg->policy.in_topoff)
		dev_info(chg->dev, "top-off: %d mV, %d mA; full at %d mA x%d or after %d s\n",
			 in.mv, in.have_ma ? in.ma : 0, CHG_FULL_MA, CHG_FULL_COUNT,
			 CHG_TOPOFF_SECONDS);
	capacity = battery_capacity(chg);
	if (old.state != chg->policy.state || old.reason != chg->policy.reason ||
	    was_type != chg->type) {
		dev_info(chg->dev, "%s%s, %d mV, %d mA, %d mC, %s at %d mA\n", states[chg->policy.state],
			 reasons[chg->policy.reason], in.mv, in.have_ma ? in.ma : 0, in.mcelsius,
			 type_names[chg->type], cs_vth_ma[cs]);
		power_supply_changed(chg->battery);
		power_supply_changed(chg->usb);
		power_supply_changed(chg->ac);
	} else if (capacity != chg->capacity) {
		power_supply_changed(chg->battery);	/* healthd updates the percentage now */
	}
	chg->capacity = capacity;
	queue_delayed_work(system_freezable_wq, &chg->work, POLL_SECONDS * HZ);
}

static int battery_get(struct power_supply *psy, enum power_supply_property prop,
		       union power_supply_propval *val)
{
	struct charger *chg = power_supply_get_drvdata(psy);
	struct chg_policy policy = chg->policy;
	struct chg_input in = chg->last;

	switch (prop) {
	case POWER_SUPPLY_PROP_STATUS:
		val->intval = policy.state == CHG_CHARGING ? POWER_SUPPLY_STATUS_CHARGING :
			      policy.state == CHG_FULL ? POWER_SUPPLY_STATUS_FULL :
			      policy.state == CHG_BLOCKED ? POWER_SUPPLY_STATUS_NOT_CHARGING :
			      POWER_SUPPLY_STATUS_DISCHARGING;
		return 0;
	case POWER_SUPPLY_PROP_HEALTH:
		val->intval = policy.reason == CHG_COLD ? POWER_SUPPLY_HEALTH_COLD :
			      policy.reason == CHG_HOT ? POWER_SUPPLY_HEALTH_OVERHEAT :
			      policy.reason == CHG_TIMEOUT ? POWER_SUPPLY_HEALTH_SAFETY_TIMER_EXPIRE :
			      policy.reason == CHG_OK ? POWER_SUPPLY_HEALTH_GOOD :
			      POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;
		return 0;
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		return 0;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LION;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		val->intval = in.mv * 1000;
		return in.valid ? 0 : -ENODATA;
	case POWER_SUPPLY_PROP_TEMP:
		val->intval = in.mcelsius / 100;
		return in.valid ? 0 : -ENODATA;
	case POWER_SUPPLY_PROP_CURRENT_NOW:	/* charge current, positive into the battery */
		val->intval = in.ma * 1000;
		return in.have_ma ? 0 : -ENODATA;
	case POWER_SUPPLY_PROP_CAPACITY: {
		/* The estimate of mt6357-gauge-x652 (4.9 battery0 tables), read by name. */
		struct power_supply *gauge = power_supply_get_by_name("x652-gauge");
		int ret;

		if (!gauge)
			return -ENODATA;
		ret = power_supply_get_property(gauge, POWER_SUPPLY_PROP_CAPACITY, val);
		power_supply_put(gauge);
		if (!ret && policy.state == CHG_FULL)
			val->intval = 100;	/* charge terminated: full by the 4.9 end condition */
		return ret;
	}
	default:
		return -EINVAL;
	}
}

static int battery_capacity(struct charger *chg)
{
	union power_supply_propval val;

	return battery_get(chg->battery, POWER_SUPPLY_PROP_CAPACITY, &val) ? -1 : val.intval;
}

static int usb_get(struct power_supply *psy, enum power_supply_property prop,
		   union power_supply_propval *val)
{
	struct charger *chg = power_supply_get_drvdata(psy);

	if (prop != POWER_SUPPLY_PROP_ONLINE)
		return -EINVAL;
	val->intval = chg->last.plugged;
	return 0;
}

/* 4.9 mtk_chg_type_det.c mt_ac_get_property: online for every type but a USB port. */
static int ac_get(struct power_supply *psy, enum power_supply_property prop,
		  union power_supply_propval *val)
{
	struct charger *chg = power_supply_get_drvdata(psy);
	enum chg_type t = chg->type;

	if (prop != POWER_SUPPLY_PROP_ONLINE)
		return -EINVAL;
	val->intval = chg->last.plugged && t != CHG_TYPE_NONE && t != CHG_TYPE_SDP &&
		      t != CHG_TYPE_CDP;
	return 0;
}

static const enum power_supply_property battery_props[] = {
	POWER_SUPPLY_PROP_STATUS, POWER_SUPPLY_PROP_HEALTH, POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_TECHNOLOGY, POWER_SUPPLY_PROP_VOLTAGE_NOW, POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_CURRENT_NOW, POWER_SUPPLY_PROP_CAPACITY,
};
static const enum power_supply_property usb_props[] = { POWER_SUPPLY_PROP_ONLINE };

static const struct power_supply_desc battery_desc = {
	.name = "battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = battery_props,
	.num_properties = ARRAY_SIZE(battery_props),
	.get_property = battery_get,
	.no_thermal = true,	/* battery-thermal already exists */
};
static const struct power_supply_desc ac_desc = {
	.name = "ac",
	.type = POWER_SUPPLY_TYPE_MAINS,
	.properties = usb_props,
	.num_properties = ARRAY_SIZE(usb_props),
	.get_property = ac_get,
};
/*
 * usb stays online for every charger (unlike 4.9 mt_usb_get_property): the vendor
 * charger-mode script x652-charger.sh takes usb/online as "cable in".
 */
static const struct power_supply_desc usb_desc = {
	.name = "usb",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = usb_props,
	.num_properties = ARRAY_SIZE(usb_props),
	.get_property = usb_get,
};

/* CHRDET_EDGE: plug or unplug. Check now, and keep the phone awake for it. */
static irqreturn_t charger_irq(int irq, void *data)
{
	struct charger *chg = data;

	pm_wakeup_event(chg->dev, 2000);	/* the check plus BC1.2, about 0.5 s */
	mod_delayed_work(system_freezable_wq, &chg->work, 0);
	return IRQ_HANDLED;
}

static void charger_stop(struct charger *chg)
{
	cancel_delayed_work_sync(&chg->work);
	charger_off(chg);
}

static void charger_ws_free(void *ws)
{
	wakeup_source_unregister(ws);	/* also relaxes it */
}

static int charger_probe(struct platform_device *pdev)
{
	struct mt6397_chip *chip = dev_get_drvdata(pdev->dev.parent);
	struct power_supply_config cfg = { };
	struct device *dev = &pdev->dev;
	unsigned int con0 = 0, con1 = 0, con9 = 0;
	struct charger *chg;
	int ret;

	if (!chip || !chip->regmap)
		return dev_err_probe(dev, -ENODEV, "no PMIC register map\n");
	chg = devm_kzalloc(dev, sizeof(*chg), GFP_KERNEL);
	if (!chg)
		return -ENOMEM;
	chg->dev = dev;
	chg->map = chip->regmap;
	INIT_DELAYED_WORK(&chg->work, charger_work);
	chg->capacity = -1;
	chg->ws = wakeup_source_register(dev, "x652-charging");
	if (!chg->ws)
		return -ENOMEM;
	ret = devm_add_action_or_reset(dev, charger_ws_free, chg->ws);
	if (ret)
		return ret;
	platform_set_drvdata(pdev, chg);
	chg->vbat = devm_iio_channel_get(dev, "vbat");
	if (IS_ERR(chg->vbat))
		return dev_err_probe(dev, PTR_ERR(chg->vbat), "battery voltage\n");
	chg->isense = devm_iio_channel_get(dev, "isense");
	if (IS_ERR(chg->isense)) {
		if (PTR_ERR(chg->isense) == -EPROBE_DEFER)
			return -EPROBE_DEFER;
		dev_warn(dev, "no ISENSE channel: top-off ends by time only\n");
		chg->isense = NULL;
	}

	regmap_read(chg->map, MT6357_CHR_CON0, &con0);
	regmap_read(chg->map, MT6357_CHR_CON1, &con1);
	regmap_read(chg->map, MT6357_CHR_CON9, &con9);
	ret = charger_off(chg) ?: charger_protect(chg);
	if (ret)
		return dev_err_probe(dev, ret, "PMIC setup\n");

	cfg.drv_data = chg;
	chg->battery = devm_power_supply_register(dev, &battery_desc, &cfg);
	if (IS_ERR(chg->battery))
		return PTR_ERR(chg->battery);
	chg->usb = devm_power_supply_register(dev, &usb_desc, &cfg);
	if (IS_ERR(chg->usb))
		return PTR_ERR(chg->usb);
	chg->ac = devm_power_supply_register(dev, &ac_desc, &cfg);
	if (IS_ERR(chg->ac))
		return PTR_ERR(chg->ac);

	/*
	 * MT6357_IRQ_CHRDET_EDGE from the DT (board charger layer); the PMIC interrupt
	 * already serves the power key. Without it the poll alone sees the cable.
	 */
	chg->irq = platform_get_irq_byname_optional(pdev, "chrdet");
	if (chg->irq == -EPROBE_DEFER)
		return -EPROBE_DEFER;
	if (chg->irq > 0) {
		ret = devm_request_threaded_irq(dev, chg->irq, NULL, charger_irq, IRQF_ONESHOT,
						"chrdet", chg);
		if (ret)
			return dev_err_probe(dev, ret, "CHRDET interrupt\n");
		device_init_wakeup(dev, true);
		ret = dev_pm_set_wake_irq(dev, chg->irq);
		if (ret)
			dev_warn(dev, "a cable cannot wake the phone: %d\n", ret);
	} else {
		dev_warn(dev, "no CHRDET interrupt: cable seen at the %d s poll\n", POLL_SECONDS);
	}

	dev_info(dev, "ready: %s, %d mV, CHRDET irq %d, boot loader left %#x %#x %#x\n",
		 fast_charge ? "4.9 type currents" : "450 mA", CHG_CV_MV, chg->irq, con0, con1, con9);
	queue_delayed_work(system_freezable_wq, &chg->work, HZ);
	return 0;
}

static void charger_remove(struct platform_device *pdev)
{
	struct charger *chg = platform_get_drvdata(pdev);

	if (chg->irq > 0) {
		dev_pm_clear_wake_irq(&pdev->dev);
		disable_irq(chg->irq);	/* no new check after the last one */
	}
	charger_stop(chg);
	if (chg->awake)
		__pm_relax(chg->ws);
	chg->awake = false;
	if (chg->bc11_used)
		bc11_done(chg);
}

static int charger_suspend(struct device *dev)
{
	charger_stop(dev_get_drvdata(dev));	/* nothing checks the battery while asleep */
	return 0;
}

static int charger_resume(struct device *dev)
{
	struct charger *chg = dev_get_drvdata(dev);

	queue_delayed_work(system_freezable_wq, &chg->work, 0);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(charger_pm_ops, charger_suspend, charger_resume);

static const struct of_device_id charger_of_match[] = {
	{ .compatible = "mediatek,mt6357-pulse-charger" },
	{ }
};
MODULE_DEVICE_TABLE(of, charger_of_match);

static struct platform_driver charger_driver = {
	.driver = {
		.name = "mt6357-charger-x652",
		.of_match_table = charger_of_match,
		.pm = pm_sleep_ptr(&charger_pm_ops),
	},
	.probe = charger_probe,
	.remove = charger_remove,
	.shutdown = charger_remove,
};
module_platform_driver(charger_driver);

MODULE_DESCRIPTION("X652 basic MT6357 charging");
MODULE_LICENSE("GPL");
