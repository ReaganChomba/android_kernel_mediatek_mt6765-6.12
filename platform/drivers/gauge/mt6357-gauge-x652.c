// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 MT6357 fuel gauge, stage 1: READ ONLY.
 *
 * Reads the MT6357 gauge (coulomb counter CAR and gauge current through the 10 mOhm
 * sense resistor) the way 4.9 X652 does (pmic/mt6357/v1/mt6357_gauge.c), and estimates
 * the charge from the X652 stock battery0 tables (4.9 battery id 0). It never resets
 * the counter, never writes calibration, offsets, thresholds, interrupts, RTC or nvmem.
 * The voltage-based estimate (IR-compensated OCV looked up in those tables, not the 4.9
 * gm30 coulomb-counting algorithm) is published as the capacity of a "x652-gauge"
 * power_supply of type Unknown, which healthd ignores; the charger's "battery" supply
 * reads it from there, so no symbol links the two modules.
 * The only PMIC writes are the latch handshake bits FG_SW_READ_PRE and FG_SW_CLEAR in
 * FGADC_CON1, which 4.9 and the donor 6.12 driver write on every reading.
 *
 * Binds the mtk_gauge node of the pinned MT6765 base (MFD cell "mt6357-gauge"),
 * like mt6357-charger-x652 binds the pulse charger node.
 */
#include <linux/cleanup.h>
#include <linux/iio/consumer.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/thermal.h>
#include "mt6357-gauge-x652-math.h"

/* 4.9 mt6765 upmu_hw.h (MT6357_PMIC_REG_BASE 0): line numbers in the report. */
#define X652_FGADC_CON0		0x0d08	/* FG_ON bit 0, FG_CAL 3:2, FG_SON_SLP_EN bit 8 */
#define X652_FGADC_CON1		0x0d0a	/* SW_READ_PRE bit 0, SW_CLEAR bit 3, LATCHDATA_ST bit 15 */
#define X652_FGADC_CAR_CON0	0x0d12	/* FG_CAR_15_00 */
#define X652_FGADC_CAR_CON1	0x0d14	/* FG_CAR_31_16 */
#define X652_FGADC_CUR_CON0	0x0d8a	/* FG_CURRENT_OUT */
#define X652_SYSTEM_INFO_CON0	0x0d9a	/* 4.9 GAUGE_CON0_SOC bits 15:9 (mt6357_gauge.c:239-241) */
#define X652_AUXADC_ADC20	0x10ac	/* PWRON_PCHR OCV 14:0, RDY bit 15 */
#define READ_PRE		BIT(0)
#define SW_CLEAR		BIT(3)
#define LATCHED			BIT(15)

struct x652_gauge {
	struct device *dev;
	struct regmap *map;
	struct iio_channel *vbat;
	struct mutex lock;
	int car0;			/* CAR at probe, 0.1 mAh */
	struct x652_fg_cust cust;
	struct x652_fg_row t[X652_FG_ROWS];	/* at the last temperature, under lock */
	/* lock also serialises the FGADC_CON1 latch handshake */
	struct power_supply *psy;
};

static int wait_latch(struct x652_gauge *g, bool set)
{
	unsigned int v = 0;
	int i;

	for (i = 0; i < 1000; i++) {	/* 4.9 and donor: up to 1000 polls */
		if (regmap_read(g->map, X652_FGADC_CON1, &v))
			return -EIO;
		if (!!(v & LATCHED) == set)
			return 0;
	}
	return -ETIMEDOUT;
}

/*
 * One latch for current and CAR: 4.9 step "(5) (Read other data)" (mt6357_gauge.c:366).
 * The caller holds g->lock (gauge_read and probe), which serialises the handshake.
 */
static int gauge_latch(struct x652_gauge *g, int *ma01, int *car01)
{
	unsigned int cur = 0, lo = 0, hi = 0;
	int ret, clear;

	lockdep_assert_held(&g->lock);
	ret = regmap_update_bits(g->map, X652_FGADC_CON1, READ_PRE | SW_CLEAR, READ_PRE) ?:
	      wait_latch(g, true);
	if (!ret)
		ret = regmap_read(g->map, X652_FGADC_CUR_CON0, &cur) ?:
		      regmap_read(g->map, X652_FGADC_CAR_CON0, &lo) ?:
		      regmap_read(g->map, X652_FGADC_CAR_CON1, &hi);
	/* donor post_gauge_update(): CLEAR=1 with READ_PRE=0, wait, CLEAR=0 - always */
	regmap_update_bits(g->map, X652_FGADC_CON1, READ_PRE | SW_CLEAR, SW_CLEAR);
	clear = wait_latch(g, false);
	ret = ret ?: clear;
	regmap_update_bits(g->map, X652_FGADC_CON1, READ_PRE | SW_CLEAR, 0);
	if (ret)
		return ret;
	*ma01 = x652_fg_current(&g->cust, cur);
	*car01 = x652_fg_car(&g->cust, lo, hi);
	return 0;
}

struct gauge_reading {
	int ma01, car01, mv, mc, ocv, soc, used;
	bool have_mv, have_t;
};

static int gauge_read(struct x652_gauge *g, struct gauge_reading *r)
{
	struct thermal_zone_device *zone = thermal_zone_get_zone_by_name("battery-thermal");
	int ret;

	*r = (struct gauge_reading){ .mc = 25000 };
	/* sysfs and the power_supply both read: one latch handshake at a time */
	guard(mutex)(&g->lock);
	ret = gauge_latch(g, &r->ma01, &r->car01);
	if (ret)
		return ret;
	r->have_mv = iio_read_channel_processed(g->vbat, &r->mv) >= 0 && r->mv > 0;
	if (!r->have_mv)
		return 0;
	r->have_t = !IS_ERR(zone) && !thermal_zone_get_temp(zone, &r->mc);
	if (!r->have_t)
		r->mc = 25000;			/* reported as t=? */
	x652_fg_table(&g->cust, r->mc / 1000, g->t);
	r->used = x652_fg_estimate(&g->cust, g->t, r->mv * 10, r->ma01, &r->ocv, &r->soc);
	return 0;
}

static ssize_t x652_gauge_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct x652_gauge *g = dev_get_drvdata(dev);
	struct gauge_reading r;
	int ret = gauge_read(g, &r);

	if (ret)
		return sysfs_emit(buf, "error %d\n", ret);
	if (!r.have_mv)
		return sysfs_emit(buf, "i_ma=%d.%d car_mah=%d.%d no vbat\n", r.ma01 / 10, abs(r.ma01) % 10,
				  (r.car01 - g->car0) / 10, abs(r.car01 - g->car0) % 10);
	return sysfs_emit(buf, "i_ma=%d.%d dcar_mah=%d.%d vbat=%d ocv_est=%d t=%s%d used_mah=%d soc_est=%d.%02d\n",
			  r.ma01 / 10, abs(r.ma01) % 10, (r.car01 - g->car0) / 10, abs(r.car01 - g->car0) % 10,
			  r.mv, r.ocv / 10, r.have_t ? "" : "?", r.mc / 1000, r.used / 10, r.soc / 100, r.soc % 100);
}
static DEVICE_ATTR_RO(x652_gauge);

static int gauge_psy_get(struct power_supply *psy, enum power_supply_property prop,
			 union power_supply_propval *val)
{
	struct x652_gauge *g = power_supply_get_drvdata(psy);
	struct gauge_reading r;
	int ret = gauge_read(g, &r);

	if (ret)
		return ret;
	if (!r.have_mv || r.soc < 0)
		return -ENODATA;
	switch (prop) {
	case POWER_SUPPLY_PROP_CAPACITY:
		val->intval = clamp((r.soc + 50) / 100, 0, 100);
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_OCV:
		val->intval = r.ocv * 100;	/* 0.1 mV -> uV */
		return 0;
	default:
		return -EINVAL;
	}
}

static const enum power_supply_property gauge_props[] = {
	POWER_SUPPLY_PROP_CAPACITY, POWER_SUPPLY_PROP_VOLTAGE_OCV,
};

static const struct power_supply_desc gauge_desc = {
	.name = "x652-gauge",
	.type = POWER_SUPPLY_TYPE_UNKNOWN,	/* healthd skips it; "battery" is the charger's */
	.properties = gauge_props,
	.num_properties = ARRAY_SIZE(gauge_props),
	.get_property = gauge_psy_get,
	.no_thermal = true,
};

static int read_tables(struct x652_gauge *g, struct device_node *np)
{
	struct x652_fg_cust *c = &g->cust;
	char name[32];
	u32 *v __free(kfree) = kmalloc_array(3 * X652_FG_ROWS, sizeof(*v), GFP_KERNEL);
	int k, i;

	if (!v)
		return -ENOMEM;

	if (of_property_read_u32(np, "r-fg-value", &v[0]) || !v[0])
		return -EINVAL;
	c->r_fg = v[0] * 10;		/* mtk_battery_core.c:960 */
	if (of_property_read_u32(np, "car-tune-value", &v[0]) || !v[0])
		return -EINVAL;
	c->car_tune = v[0] * 10;	/* DT default, not the factory NVRAM value */
	if (of_property_read_u32(np, "fg-meter-resistance", &v[0]))
		return -EINVAL;
	c->meter_r = v[0];
	for (k = 0; k < X652_FG_TABLES; k++) {
		snprintf(name, sizeof(name), "temperature-t%d", k);
		if (of_property_read_u32(np, name, &v[0]))
			return -EINVAL;
		c->temp[k] = (s32)v[0];
		if (k && c->temp[k] >= c->temp[k - 1])
			return -EINVAL;		/* 4.9 order: 50 25 10 0 -10 */
		snprintf(name, sizeof(name), "battery0-profile-t%d", k);
		if (of_property_read_u32_array(np, name, v, 3 * X652_FG_ROWS))
			return -EINVAL;		/* exactly 100 rows, as the stock _num */
		for (i = 0; i < X652_FG_ROWS; i++)
			c->t[k][i] = (struct x652_fg_row){ v[3 * i], v[3 * i + 1], v[3 * i + 2] };
	}
	return 0;
}

static int x652_gauge_probe(struct platform_device *pdev)
{
	struct mt6397_chip *chip = dev_get_drvdata(pdev->dev.parent);
	struct device *dev = &pdev->dev;
	unsigned int con0 = 0, info = 0, pon = 0;
	struct x652_gauge *g;
	int ma01, ret;

	if (!chip || !chip->regmap)
		return dev_err_probe(dev, -ENODEV, "no PMIC register map\n");
	g = devm_kzalloc(dev, sizeof(*g), GFP_KERNEL);
	if (!g)
		return -ENOMEM;
	g->dev = dev;
	g->map = chip->regmap;
	mutex_init(&g->lock);
	platform_set_drvdata(pdev, g);
	ret = read_tables(g, dev->of_node);
	if (ret)
		return dev_err_probe(dev, ret, "X652 battery0 profile missing or malformed\n");
	g->vbat = devm_iio_channel_get(dev, "pmic_battery_voltage");
	if (IS_ERR(g->vbat))
		return dev_err_probe(dev, PTR_ERR(g->vbat), "battery voltage\n");

	regmap_read(g->map, X652_FGADC_CON0, &con0);
	regmap_read(g->map, X652_SYSTEM_INFO_CON0, &info);
	regmap_read(g->map, X652_AUXADC_ADC20, &pon);
	if (!(con0 & BIT(0)))
		dev_warn(dev, "gauge is off (FGADC_CON0 %#x); stage 1 does not switch it on\n", con0);
	scoped_guard(mutex, &g->lock)
		ret = gauge_latch(g, &ma01, &g->car0);
	if (ret)
		return dev_err_probe(dev, ret, "gauge latch\n");
	/* REG_to_MV_value(): reg * 1800 * 10 * 3 / 32768 = 0.1 mV (mt6357_gauge.c:95-111) */
	dev_info(dev, "ready: FGADC_CON0 %#x, 4.9 stored soc %u%%, pwron ocv %s%u mV, car %d.%d mAh, i %d.%d mA\n",
		 con0, (info >> 9) & 0x7f, pon & BIT(15) ? "" : "(not ready) ",
		 (unsigned int)((pon & 0x7fff) * 54000ULL / 32768 / 10), g->car0 / 10, abs(g->car0) % 10,
		 ma01 / 10, abs(ma01) % 10);
	{
		struct power_supply_config cfg = { .drv_data = g };

		g->psy = devm_power_supply_register(dev, &gauge_desc, &cfg);
		if (IS_ERR(g->psy))
			return dev_err_probe(dev, PTR_ERR(g->psy), "power supply\n");
	}
	return 0;
}

static struct attribute *x652_gauge_attrs[] = { &dev_attr_x652_gauge.attr, NULL };
ATTRIBUTE_GROUPS(x652_gauge);	/* created after probe succeeds */

static const struct of_device_id x652_gauge_of_match[] = {
	{ .compatible = "mediatek,mt6357-gauge" },
	{ }
};
MODULE_DEVICE_TABLE(of, x652_gauge_of_match);

static struct platform_driver x652_gauge_driver = {
	.driver = {
		.name = "mt6357-gauge-x652",
		.of_match_table = x652_gauge_of_match,
		.dev_groups = x652_gauge_groups,
	},
	.probe = x652_gauge_probe,
};
module_platform_driver(x652_gauge_driver);

MODULE_DESCRIPTION("X652 MT6357 fuel gauge, read only");
MODULE_LICENSE("GPL");
