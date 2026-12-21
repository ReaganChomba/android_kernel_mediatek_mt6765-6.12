// SPDX-License-Identifier: GPL-2.0
/*
 * MT6765 SoC temperature: five on-die sensors read by the thermal controller.
 *
 * The 6.12 donor has no driver for this SoC: soc_temp.c knows the same controller
 * on other chips, and the MT6765 code in drivers/misc/mediatek/thermal needs the
 * whole legacy bundle (GPU, PPM and cooler interfaces). The controller layout and
 * order of operations come from the working X652 4.9 driver
 * (drivers/misc/mediatek/thermal, mt6765/src/mtk_tc.c and
 * common/thermal_zones/mtk_ts_cpu_noBank.c).
 *
 * The controller samples each sensor through AUXADC channel 11 on its own. When
 * the filtered value passes the protection threshold it asks the RGU (watchdog
 * block) for a reset. That needs no running kernel, and like 4.9 it is set to
 * 117 degrees C.
 *
 * Thermal sensor ids: 0 is the hottest of the five, 1..5 are TS_MCU1..TS_MCU5.
 */
#include <linux/bits.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/iio/consumer.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/nvmem-consumer.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/thermal.h>

#include "mt6765-soc-temp.h"

#define HW_RESET_MCELSIUS	117000	/* 4.9 trip_temp[0] */
#define PLAUSIBLE_MIN_MCELSIUS	(-40000)

/* Thermal controller, per bank */
#define TEMPMONCTL0		0x000
#define TEMPMONCTL1		0x004
#define TEMPMONCTL2		0x008
#define TEMPMONINT		0x00c
#define TEMPMONINTSTS		0x010
#define TEMPMONIDET0		0x014
#define TEMPMONIDET1		0x018
#define TEMPMONIDET2		0x01c
#define TEMPMSRCTL0		0x038
#define TEMPMSRCTL1		0x03c
#define TEMPAHBPOLL		0x040
#define TEMPAHBTO		0x044
#define TEMPADCPNP0		0x048
#define TEMPADCPNP1		0x04c
#define TEMPADCPNP2		0x050
#define TEMPADCMUX		0x054
#define TEMPADCEN		0x060
#define TEMPPNPMUXADDR		0x064
#define TEMPADCMUXADDR		0x068
#define TEMPADCENADDR		0x074
#define TEMPADCVALIDADDR	0x078
#define TEMPADCVOLTADDR		0x07c
#define TEMPRDCTRL		0x080
#define TEMPADCVALIDMASK	0x084
#define TEMPADCVOLTAGESHIFT	0x088
#define TEMPADCWRITECTRL	0x08c
#define TEMPMSR0		0x090
#define TEMPMSR1		0x094
#define TEMPMSR2		0x098
#define TEMPADCPNP3		0x0b4
#define TEMPMSR3		0x0b8
#define TEMPPROTCTL		0x0c0
#define TEMPPROTTC		0x0cc
/* Thermal controller, global */
#define THAHBST0		0xf18
#define PTPSPARE0		0xf20
#define PTPSPARE1		0xf24
#define PTPSPARE2		0xf28

#define TEMP_MSR_MASK		0xfff
#define TEMPMSRCTL1_PAUSE	0x10e	/* sensing points 0 to 3 */
#define TEMPMONINT_PROTECT	BIT(31)
#define TEMPADC_VALID_BIT12	0x2c
#define FAST_INIT_VALUE		0xda1

/* AUXADC */
#define AUXADC_CON0		0x000
#define AUXADC_CON1_SET		0x008
#define AUXADC_CON1_CLR		0x00c
#define AUXADC_DAT11		0x040
#define AUXADC_CH11		BIT(11)

/* APMIXEDSYS sensor buffer */
#define TS_CON0			0x600
#define TS_CON0_BUFFER_OFF	0x30000000
#define TS_CON1			0x604

/* INFRACFG_AO reset set/clear registers */
#define INFRA_RST0_SET		0x120
#define INFRA_RST0_CLR		0x124
#define INFRA_RST0_THERM	BIT(0)

/* RGU */
#define WDT_REQ_MODE		0x030
#define WDT_REQ_MODE_KEY	0x33000000
#define WDT_REQ_IRQ_EN		0x034
#define WDT_REQ_IRQ_KEY		0x44000000
#define WDT_REQ_THERMAL		BIT(18)

struct bank {
	unsigned int offset;
	unsigned int first;	/* first sensor */
	unsigned int count;
};

static const struct bank banks[] = {
	{ .offset = 0x000, .first = 0, .count = 3 },	/* TS_MCU1..3 */
	{ .offset = 0x100, .first = 3, .count = 2 },	/* TS_MCU4..5 */
};

static const unsigned int msr[] = { TEMPMSR0, TEMPMSR1, TEMPMSR2, TEMPMSR3 };
static const unsigned int adcpnp[] = { TEMPADCPNP0, TEMPADCPNP1, TEMPADCPNP2, TEMPADCPNP3 };

struct soc_temp;

struct sensor {
	struct soc_temp *st;
	int id;
};

struct soc_temp {
	struct device *dev;
	void __iomem *base;
	void __iomem *auxadc;
	phys_addr_t base_phys, auxadc_phys, apmixed_phys;
	struct regmap *apmixed, *infracfg, *toprgu;
	struct clk_bulk_data clks[2];
	struct mt6765_cal cal;
	struct mutex lock;	/* running and the controller set-up */
	bool running;
	struct sensor sensors[MT6765_NUM_SENSORS + 1];
};

static void tc_write(struct soc_temp *st, unsigned int reg, u32 value)
{
	writel(value, st->base + reg);
}

static u32 tc_read(struct soc_temp *st, unsigned int reg)
{
	return readl(st->base + reg);
}

/* Hottest filtered reading, or -EAGAIN when no sensor has one yet. */
static int soc_temp_read(struct soc_temp *st, int id, int *mcelsius)
{
	bool found = false;
	int b, i;

	for (b = 0; b < ARRAY_SIZE(banks); b++) {
		for (i = 0; i < banks[b].count; i++) {
			int s = banks[b].first + i, raw, t;

			if (id && id != s + 1)
				continue;
			raw = tc_read(st, banks[b].offset + msr[i]) & TEMP_MSR_MASK;
			if (!raw)
				continue;
			t = mt6765_raw_to_mcelsius(&st->cal, s, raw);
			if (!found || t > *mcelsius)
				*mcelsius = t;
			found = true;
		}
	}
	return found ? 0 : -EAGAIN;
}

/* 4.9 wd_api thermal_direct_mode_config(): a request resets, it does not interrupt. */
static int soc_temp_reset_request(struct soc_temp *st, bool on)
{
	u32 value;
	int ret;

	ret = regmap_read(st->toprgu, WDT_REQ_MODE, &value);
	if (ret)
		return ret;
	value = on ? value | WDT_REQ_THERMAL : value & ~WDT_REQ_THERMAL;
	ret = regmap_write(st->toprgu, WDT_REQ_MODE, value | WDT_REQ_MODE_KEY);
	if (ret)
		return ret;
	ret = regmap_read(st->toprgu, WDT_REQ_IRQ_EN, &value);
	if (ret)
		return ret;
	return regmap_write(st->toprgu, WDT_REQ_IRQ_EN, (value & ~WDT_REQ_THERMAL) | WDT_REQ_IRQ_KEY);
}

static void soc_temp_pause(struct soc_temp *st)
{
	int b, tries;

	for (b = 0; b < ARRAY_SIZE(banks); b++)
		tc_write(st, banks[b].offset + TEMPMSRCTL1,
		    tc_read(st, banks[b].offset + TEMPMSRCTL1) | TEMPMSRCTL1_PAUSE);
	for (tries = 0; tries < 50 && tc_read(st, THAHBST0) >> 16; tries++)
		udelay(2);
	if (tries == 50)
		dev_warn(st->dev, "controller bus still busy: %#x\n", tc_read(st, THAHBST0));
	for (b = 0; b < ARRAY_SIZE(banks); b++)
		tc_write(st, banks[b].offset + TEMPMONCTL0, 0);
}

/*
 * Fill the result registers from a spare register that holds a cool value. Without
 * this the first write to TEMPPROTTC can raise a false reset request (4.9
 * tscpu_thermal_fast_init()).
 */
static void soc_temp_fast_init(struct soc_temp *st, unsigned int offset)
{
	int i, tries;

	tc_write(st, PTPSPARE2, BIT(12) | FAST_INIT_VALUE);
	tc_write(st, offset + TEMPMONCTL1, 1);
	tc_write(st, offset + TEMPMONCTL2, 1);
	tc_write(st, offset + TEMPAHBPOLL, 1);
	tc_write(st, offset + TEMPAHBTO, 0xff);
	tc_write(st, offset + TEMPMONIDET0, 0);
	tc_write(st, offset + TEMPMONIDET1, 0);
	tc_write(st, offset + TEMPMSRCTL0, 0);
	for (i = 0; i < ARRAY_SIZE(adcpnp); i++)
		tc_write(st, offset + adcpnp[i], i + 1);
	tc_write(st, offset + TEMPPNPMUXADDR, st->base_phys + PTPSPARE0);
	tc_write(st, offset + TEMPADCMUXADDR, st->base_phys + PTPSPARE0);
	tc_write(st, offset + TEMPADCENADDR, st->base_phys + PTPSPARE1);
	tc_write(st, offset + TEMPADCVALIDADDR, st->base_phys + PTPSPARE2);
	tc_write(st, offset + TEMPADCVOLTADDR, st->base_phys + PTPSPARE2);
	tc_write(st, offset + TEMPRDCTRL, 0);
	tc_write(st, offset + TEMPADCVALIDMASK, TEMPADC_VALID_BIT12);
	tc_write(st, offset + TEMPADCVOLTAGESHIFT, 0);
	tc_write(st, offset + TEMPADCWRITECTRL, 3);
	tc_write(st, offset + TEMPMONINT, 0);
	tc_write(st, offset + TEMPMONCTL0, 0xf);
	for (i = 0; i < ARRAY_SIZE(msr); i++)
		for (tries = 0; tries < 20; tries++)
			if ((tc_read(st, offset + msr[i]) & TEMP_MSR_MASK) == FAST_INIT_VALUE)
				break;
}

static void soc_temp_setup_bank(struct soc_temp *st, const struct bank *bank)
{
	unsigned int offset = bank->offset;
	int i;

	tc_write(st, offset + TEMPMONCTL1, 0x0000000c);	/* unit: 12 * 256 bus clocks */
	tc_write(st, offset + TEMPMONCTL2, 0x0001003b);	/* filter and sensing interval */
	tc_write(st, offset + TEMPAHBPOLL, 0x0000030d);
	tc_write(st, offset + TEMPMSRCTL0, 0x00000492);	/* 2 of 4 samples */
	tc_write(st, offset + TEMPAHBTO, 0xffffffff);
	tc_write(st, offset + TEMPMONIDET0, 0);
	tc_write(st, offset + TEMPMONIDET1, 0);
	tc_write(st, offset + TEMPMONIDET2, 0);
	tc_write(st, offset + TEMPADCMUX, AUXADC_CH11);
	tc_write(st, offset + TEMPADCMUXADDR, st->auxadc_phys + AUXADC_CON1_CLR);
	tc_write(st, offset + TEMPADCEN, AUXADC_CH11);
	tc_write(st, offset + TEMPADCENADDR, st->auxadc_phys + AUXADC_CON1_SET);
	tc_write(st, offset + TEMPADCVALIDADDR, st->auxadc_phys + AUXADC_DAT11);
	tc_write(st, offset + TEMPADCVOLTADDR, st->auxadc_phys + AUXADC_DAT11);
	tc_write(st, offset + TEMPRDCTRL, 0);
	tc_write(st, offset + TEMPADCVALIDMASK, TEMPADC_VALID_BIT12);
	tc_write(st, offset + TEMPADCVOLTAGESHIFT, 0);
	for (i = 0; i < bank->count; i++)
		tc_write(st, offset + adcpnp[i], bank->first + i);	/* TS_CON1 sensor select */
	tc_write(st, offset + TEMPPNPMUXADDR, st->apmixed_phys + TS_CON1);
	tc_write(st, offset + TEMPADCWRITECTRL, 3);
}

/* Reset request at HW_RESET_MCELSIUS, only on top of believable readings. */
static int soc_temp_protect(struct soc_temp *st)
{
	int b, id, tries;

	for (id = 1; id <= MT6765_NUM_SENSORS; id++) {
		int t = 0, ret = -EAGAIN;

		for (tries = 0; tries < 20; tries++) {
			ret = soc_temp_read(st, id, &t);
			if (!ret)
				break;
			usleep_range(5000, 6000);
		}
		if (ret || t < PLAUSIBLE_MIN_MCELSIUS || t >= HW_RESET_MCELSIUS) {
			dev_err(st->dev, "sensor %d reads %d (%d): hardware over-temperature reset NOT enabled\n",
				id, t, ret);
			return ret ? ret : -ERANGE;
		}
	}
	for (b = 0; b < ARRAY_SIZE(banks); b++) {
		unsigned int offset = banks[b].offset;
		u32 mask = tc_read(st, offset + TEMPMONINT);

		tc_write(st, offset + TEMPMONINT, 0);
		tc_write(st, offset + TEMPPROTCTL, 0x20000);
		tc_write(st, offset + TEMPPROTTC,
		    mt6765_mcelsius_to_raw(&st->cal, banks[b].first, HW_RESET_MCELSIUS));
		tc_write(st, offset + TEMPMONINT, mask | TEMPMONINT_PROTECT);
		tc_write(st, offset + TEMPMONINTSTS, tc_read(st, offset + TEMPMONINTSTS));
	}
	return soc_temp_reset_request(st, true);
}

/* Power-up order of 4.9 init_thermal(), also used on resume. Clocks are on. */
static int soc_temp_start(struct soc_temp *st)
{
	int b, ret;
	u32 value;

	ret = soc_temp_reset_request(st, false);
	if (ret)
		return ret;

	ret = regmap_write(st->infracfg, INFRA_RST0_SET, INFRA_RST0_THERM);
	if (!ret)
		ret = regmap_write(st->infracfg, INFRA_RST0_CLR, INFRA_RST0_THERM);
	if (!ret)
		ret = regmap_clear_bits(st->apmixed, TS_CON0, TS_CON0_BUFFER_OFF);
	if (!ret) {
		udelay(200);
		ret = regmap_read(st->apmixed, TS_CON0, &value);
	}
	if (ret)
		return ret;
	if (value & TS_CON0_BUFFER_OFF) {
		dev_err(st->dev, "sensor buffer stays off: %#x\n", value);
		return -EIO;
	}

	for (b = 0; b < ARRAY_SIZE(banks); b++)
		soc_temp_fast_init(st, banks[b].offset);
	soc_temp_pause(st);

	writel(readl(st->auxadc + AUXADC_CON0) & ~AUXADC_CH11, st->auxadc + AUXADC_CON0);
	writel(AUXADC_CH11, st->auxadc + AUXADC_CON1_CLR);
	for (b = 0; b < ARRAY_SIZE(banks); b++)
		soc_temp_setup_bank(st, &banks[b]);
	writel(AUXADC_CH11, st->auxadc + AUXADC_CON1_SET);
	for (b = 0; b < ARRAY_SIZE(banks); b++)
		tc_write(st, banks[b].offset + TEMPMONCTL0, GENMASK(banks[b].count - 1, 0));
	for (b = 0; b < ARRAY_SIZE(banks); b++)
		tc_write(st, banks[b].offset + TEMPMSRCTL1,
		    tc_read(st, banks[b].offset + TEMPMSRCTL1) & ~TEMPMSRCTL1_PAUSE);

	msleep(20);	/* replace the fast-init value: four samples take about 12 ms */
	return 0;
}

static void soc_temp_stop(struct soc_temp *st)
{
	soc_temp_reset_request(st, false);
	soc_temp_pause(st);
	regmap_set_bits(st->apmixed, TS_CON0, TS_CON0_BUFFER_OFF);
}

static int soc_temp_get_temp(struct thermal_zone_device *tz, int *temp)
{
	struct sensor *sensor = thermal_zone_device_priv(tz);
	struct soc_temp *st = sensor->st;
	int ret;

	mutex_lock(&st->lock);
	ret = st->running ? soc_temp_read(st, sensor->id, temp) : -EAGAIN;
	mutex_unlock(&st->lock);
	return ret;
}

static const struct thermal_zone_device_ops soc_temp_ops = {
	.get_temp = soc_temp_get_temp,
};

static int soc_temp_calibrate(struct soc_temp *st)
{
	struct nvmem_cell *cell;
	size_t len;
	u32 *word;

	cell = devm_nvmem_cell_get(st->dev, "thermal_efuse_cell");
	if (IS_ERR(cell))
		return dev_err_probe(st->dev, PTR_ERR(cell), "no calibration cell\n");
	word = nvmem_cell_read(cell, &len);
	if (IS_ERR(word))
		return dev_err_probe(st->dev, PTR_ERR(word), "calibration not readable\n");
	if (len != MT6765_CAL_WORDS * sizeof(*word)) {
		kfree(word);
		return dev_err_probe(st->dev, -EINVAL, "calibration has %zu bytes\n", len);
	}
	mt6765_cal_init(&st->cal, word);
	kfree(word);
	if (!st->cal.calibrated)
		dev_warn(st->dev, "sensors not calibrated in this SoC, using defaults\n");
	return 0;
}

/* The channel keeps this device behind the AUXADC driver, which powers the ADC. */
static int soc_temp_find_auxadc(struct soc_temp *st)
{
	struct device_node *np = st->dev->of_node;
	struct of_phandle_args args;
	struct iio_channel *channel;
	struct resource res;
	int ret;

	channel = devm_iio_channel_get(st->dev, "thermal");
	if (IS_ERR(channel))
		return dev_err_probe(st->dev, PTR_ERR(channel), "no AUXADC channel\n");
	ret = of_parse_phandle_with_args(np, "io-channels", "#io-channel-cells", 0, &args);
	if (ret)
		return ret;
	ret = of_address_to_resource(args.np, 0, &res);
	of_node_put(args.np);
	if (ret)
		return ret;
	st->auxadc_phys = res.start;
	st->auxadc = devm_ioremap(st->dev, res.start, resource_size(&res));	/* shared with its driver */
	return st->auxadc ? 0 : -ENOMEM;
}

static struct regmap *soc_temp_syscon(struct soc_temp *st, const char *name, phys_addr_t *phys)
{
	struct device_node *np = of_parse_phandle(st->dev->of_node, name, 0);
	struct regmap *map;
	struct resource res;

	if (!np)
		return ERR_PTR(-ENODEV);
	map = syscon_node_to_regmap(np);
	if (!IS_ERR(map) && phys) {
		int ret = of_address_to_resource(np, 0, &res);

		if (ret)
			map = ERR_PTR(ret);
		else
			*phys = res.start;
	}
	of_node_put(np);
	return map;
}

static void soc_temp_shutdown_action(void *data)
{
	struct soc_temp *st = data;

	mutex_lock(&st->lock);
	if (st->running) {
		st->running = false;
		soc_temp_stop(st);
		clk_bulk_disable_unprepare(ARRAY_SIZE(st->clks), st->clks);
	}
	mutex_unlock(&st->lock);
}

static int soc_temp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct soc_temp *st;
	struct resource *res;
	int i, ret, hottest = 0;

	st = devm_kzalloc(dev, sizeof(*st), GFP_KERNEL);
	if (!st)
		return -ENOMEM;
	st->dev = dev;
	mutex_init(&st->lock);
	platform_set_drvdata(pdev, st);

	st->base = devm_platform_get_and_ioremap_resource(pdev, 0, &res);
	if (IS_ERR(st->base))
		return PTR_ERR(st->base);
	st->base_phys = res->start;

	ret = soc_temp_find_auxadc(st);
	if (ret)
		return ret;
	st->apmixed = soc_temp_syscon(st, "mediatek,apmixedsys", &st->apmixed_phys);
	st->infracfg = soc_temp_syscon(st, "mediatek,infracfg", NULL);
	st->toprgu = soc_temp_syscon(st, "mediatek,toprgu", NULL);
	if (IS_ERR(st->apmixed) || IS_ERR(st->infracfg) || IS_ERR(st->toprgu))
		return dev_err_probe(dev, -ENODEV, "apmixedsys, infracfg or toprgu missing\n");

	st->clks[0].id = "therm-main";
	st->clks[1].id = "auxadc-main";
	ret = devm_clk_bulk_get(dev, ARRAY_SIZE(st->clks), st->clks);
	if (ret)
		return dev_err_probe(dev, ret, "clocks\n");

	ret = soc_temp_calibrate(st);
	if (ret)
		return ret;

	ret = clk_bulk_prepare_enable(ARRAY_SIZE(st->clks), st->clks);
	if (ret)
		return ret;
	ret = soc_temp_start(st);
	if (ret) {
		clk_bulk_disable_unprepare(ARRAY_SIZE(st->clks), st->clks);
		return dev_err_probe(dev, ret, "controller start\n");
	}
	st->running = true;
	ret = devm_add_action_or_reset(dev, soc_temp_shutdown_action, st);
	if (ret)
		return ret;

	/* Readings stay useful without the reset request, so carry on if it is refused. */
	if (!soc_temp_protect(st))
		dev_info(dev, "hardware reset at %d mC\n", HW_RESET_MCELSIUS);
	soc_temp_read(st, 0, &hottest);
	dev_info(dev, "hottest sensor %d mC, calibrated %d\n", hottest, st->cal.calibrated);

	for (i = 0; i <= MT6765_NUM_SENSORS; i++) {
		struct thermal_zone_device *tz;

		st->sensors[i].st = st;
		st->sensors[i].id = i;
		tz = devm_thermal_of_zone_register(dev, i, &st->sensors[i], &soc_temp_ops);
		if (IS_ERR(tz) && PTR_ERR(tz) != -ENODEV)
			return dev_err_probe(dev, PTR_ERR(tz), "zone for sensor %d\n", i);
	}
	return 0;
}

static int soc_temp_suspend(struct device *dev)
{
	struct soc_temp *st = dev_get_drvdata(dev);

	soc_temp_shutdown_action(st);
	return 0;
}

static int soc_temp_resume(struct device *dev)
{
	struct soc_temp *st = dev_get_drvdata(dev);
	int ret;

	mutex_lock(&st->lock);
	ret = clk_bulk_prepare_enable(ARRAY_SIZE(st->clks), st->clks);
	if (!ret) {
		ret = soc_temp_start(st);
		if (ret)
			clk_bulk_disable_unprepare(ARRAY_SIZE(st->clks), st->clks);
	}
	if (!ret) {
		st->running = true;
		soc_temp_protect(st);
	}
	mutex_unlock(&st->lock);
	return ret;
}

static DEFINE_SIMPLE_DEV_PM_OPS(soc_temp_pm_ops, soc_temp_suspend, soc_temp_resume);

static const struct of_device_id soc_temp_of_match[] = {
	{ .compatible = "mediatek,mt6765-thermal" },
	{ }
};
MODULE_DEVICE_TABLE(of, soc_temp_of_match);

static struct platform_driver soc_temp_driver = {
	.probe = soc_temp_probe,
	.driver = {
		.name = "mt6765-soc-temp",
		.of_match_table = soc_temp_of_match,
		.pm = pm_sleep_ptr(&soc_temp_pm_ops),
	},
};
module_platform_driver(soc_temp_driver);

MODULE_DESCRIPTION("MediaTek MT6765 SoC temperature sensors");
MODULE_LICENSE("GPL");
