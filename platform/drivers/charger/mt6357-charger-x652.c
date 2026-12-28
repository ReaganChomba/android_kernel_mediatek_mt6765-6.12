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
 */
#include <linux/iio/consumer.h>
#include <linux/ktime.h>
#include <linux/mfd/mt6357/registers.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>
#include <mtk_musb.h>	/* mt_usb_is_device(), mtk_musb: musb_hdrc */
#include "mt6357-charger-policy.h"

#define POLL_SECONDS	10

/* Codes of the 4.9 tables CS_VTH, VBAT_CV_VTH, VBAT_OV_VTH and VCDT_HV_VTH. */
#define CS_450MA	0xc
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
	struct power_supply *battery, *usb;
	struct delayed_work work;
	struct chg_policy policy;
	struct chg_input last;
	bool host, chrdet;	/* last poll: USB host mode, raw RGS_CHRDET */
	bool polled;		/* host and chrdet are from a poll */
};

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
 * 6.12: seen at this driver's poll (up to POLL_SECONDS late), on CHRDET edges only (the
 * boot state stays with userspace's cmode, as before), and without the 4.9 BC1.2 charger
 * type detection (not ported), so a dedicated charger also counts as a USB host; there
 * nothing answers the gadget's pull-up. usb_connect=0 turns this off.
 */
static bool usb_connect = true;
module_param(usb_connect, bool, 0644);
MODULE_PARM_DESC(usb_connect, "Connect/disconnect the USB gadget on VBUS edges, as 4.9 charger detection");

static void charger_usb_role(struct charger *chg, bool was_host, bool was_chrdet, bool first)
{
	/*
	 * Host mode ending with VBUS still seen counts as an edge too: between two polls
	 * the boost may have gone off and a PC cable come in (4.9 got both interrupts).
	 */
	bool edge = was_chrdet != chg->chrdet || (was_host && chg->chrdet);

	if (!usb_connect || first || chg->host || !edge || !READ_ONCE(mtk_musb))
		return;
	dev_info(chg->dev, "VBUS %s: USB %s\n", chg->chrdet ? "in" : "out",
		 chg->chrdet ? "connect" : "disconnect");
	if (chg->chrdet)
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
static int charger_on(struct charger *chg)
{
	int ret = charger_protect(chg);

	if (!ret)
		ret = regmap_update_bits(chg->map, MT6357_CHR_CON0,
					 FIELD(RG_CS_VTH) | FIELD(RG_CS_EN) | FIELD(RG_VBAT_CV_EN),
					 VALUE(RG_CS_VTH, CS_450MA) | VALUE(RG_CS_EN, 1) |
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
	int ret;

	charger_read(chg, &in);
	chg->polled = true;
	if (was_host != chg->host)
		dev_info(chg->dev, "USB host mode %s, CHRDET %d\n", chg->host ? "on: not charging" : "off",
			 chg->chrdet);
	charger_usb_role(chg, was_host, was_chrdet, first);
	chg_update(&chg->policy, &in);
	chg->last = in;
	/* Both paths write every time: LK or a glitch must not leave another setting behind. */
	ret = chg->policy.state == CHG_CHARGING ? charger_on(chg) : charger_off(chg);
	if (ret) {
		dev_err_ratelimited(chg->dev, "PMIC write failed: %d\n", ret);
		charger_off(chg);
	}
	if (!old.in_topoff && chg->policy.in_topoff)
		dev_info(chg->dev, "top-off: %d mV, %d mA; full at %d mA x%d or after %d s\n",
			 in.mv, in.have_ma ? in.ma : 0, CHG_FULL_MA, CHG_FULL_COUNT,
			 CHG_TOPOFF_SECONDS);
	if (old.state != chg->policy.state || old.reason != chg->policy.reason) {
		dev_info(chg->dev, "%s%s, %d mV, %d mA, %d mC\n", states[chg->policy.state],
			 reasons[chg->policy.reason], in.mv, in.have_ma ? in.ma : 0, in.mcelsius);
		power_supply_changed(chg->battery);
		power_supply_changed(chg->usb);
	}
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

static int usb_get(struct power_supply *psy, enum power_supply_property prop,
		   union power_supply_propval *val)
{
	struct charger *chg = power_supply_get_drvdata(psy);

	if (prop != POWER_SUPPLY_PROP_ONLINE)
		return -EINVAL;
	val->intval = chg->last.plugged;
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
static const struct power_supply_desc usb_desc = {
	.name = "usb",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = usb_props,
	.num_properties = ARRAY_SIZE(usb_props),
	.get_property = usb_get,
};

static void charger_stop(struct charger *chg)
{
	cancel_delayed_work_sync(&chg->work);
	charger_off(chg);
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

	dev_info(dev, "ready: 450 mA, %d mV, boot loader left %#x %#x %#x\n", CHG_CV_MV, con0, con1, con9);
	queue_delayed_work(system_freezable_wq, &chg->work, HZ);
	return 0;
}

static void charger_remove(struct platform_device *pdev)
{
	charger_stop(platform_get_drvdata(pdev));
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
