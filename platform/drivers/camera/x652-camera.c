// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 cameras, stage 1: find the five sensors the way 4.9 does, then switch them off again.
 *
 * Binds to the stock camera node kd_camera_hw1 (mediatek,camera_hw), which already holds the
 * stock pinctrl states, camera supplies, clocks and the CAM power domain. For each slot it
 * runs the 4.9 power sequence (x652-camera-tables.h), reads the sensor ID with the 4.9 read,
 * and runs the sequence backwards. Nothing stays powered. The only register write is the
 * SP250A page select (0xfd = 0) that the 4.9 ID check also does. No SENINF, ISP or MIPI
 * register is touched; no lens, EEPROM, flash or vldo28.
 *
 * Clocks follow 4.9: CAM power domain first, then the gates imgsensor_clk_enable_all() turns
 * on, then the MCLK mux set to 24 MHz (the SensorClockFreq of all five sensors). 4.9 lets the
 * HAL pick which CAMTG mux feeds a pad; that mapping is not in the kernel, so all four are set.
 * Whether MT6765 also needs a SENINF TG register to pass MCLK to the pad is not known from
 * any kernel source here (the 4.9 HAL maps SENINF from user space); if every sensor NACKs,
 * that is the first suspect, and no register is guessed here.
 *
 * Nothing is switched at probe: the check runs when 1 is written to the sysfs file "scan"
 * (the smoke test does that after its first report, so that a fault here cannot hold up
 * module loading). Results: kernel log ("x652-camera: slot0 s5k3p9sx_mipi_raw: id 0x3109
 * ...") and the read-only sysfs file "sensors".
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>

#include "x652-camera-tables.h"

static unsigned int slots = 0x1f;
module_param(slots, uint, 0444);
MODULE_PARM_DESC(slots, "slots to check, bit n = 4.9 sensor index n (default all five)");

/* Names in kd_camera_hw1 (pinned mt6765.dts:4118-4135, 4.9 imgsensor_clk.c:20-43). */
static const char *const tg_names[] = {
	"CLK_TOP_CAMTG_SEL", "CLK_TOP_CAMTG1_SEL", "CLK_TOP_CAMTG2_SEL", "CLK_TOP_CAMTG3_SEL",
};
static const char *const cg_names[] = {
	"CLK_CAM_SENINF_CG", "CLK_MIPI_C0_26M_CG", "CLK_MIPI_C1_26M_CG", "CLK_MIPI_ANA_0A_CG",
	"CLK_TOP_CAMTM_SEL_CG", "CLK_TOP_CAMTM_208_CG",
};

struct x652_cam {
	struct device *dev;
	struct pinctrl *pinctrl;
	struct clk *tg[ARRAY_SIZE(tg_names)], *mclk24, *cg[ARRAY_SIZE(cg_names)];
	struct regulator *reg[X652_SLOTS][3];
	bool reg_on[X652_SLOTS][3];
	struct i2c_adapter *bus[X652_SLOTS];
	bool fault;
	char result[X652_SLOTS][96];
};

static void x652_wait(unsigned int ms)
{
	if (ms)
		fsleep(ms * 1000);	/* never shorter than 4.9's mdelay() */
}

static void x652_state(struct x652_cam *c, const char *name)
{
	struct pinctrl_state *st = pinctrl_lookup_state(c->pinctrl, name);

	if (IS_ERR(st) || pinctrl_select_state(c->pinctrl, st)) {
		dev_err(c->dev, "pinctrl state %s failed\n", name);
		c->fault = true;
	}
}

/* One provider call, as imgsensor_hw_power_sequence() makes it. */
static void x652_set(struct x652_cam *c, int s, u8 pin, u8 level)
{
	const struct x652_slot *slot = &x652_slots[s];
	struct regulator *reg;
	const char *name;
	int i, ret;

	switch (slot->route[pin]) {
	case X652_GPIO:	/* gpio.c:158-200: any level above 0 is high */
		if (pin < X652_PDN || pin > X652_AFVDD)
			return;
		name = slot->state[((pin - X652_PDN) << 1) + (level ? 0 : 1)];
		if (!name) {	/* 4.9: "gpio_set : pinctrl err" and go on (stock log, slot 2 DVDD) */
			dev_dbg(c->dev, "slot%d: pin %d has no state, as in 4.9\n", s, pin);
			return;
		}
		x652_state(c, name);
		return;
	case X652_CLK:
		x652_state(c, slot->mclk[level ? 0 : 1]);
		return;
	default:	/* regulator.c:252-256 */
		if (pin < X652_AVDD || pin > X652_DOVDD || level >= X652_HIGH)
			return;
		i = pin - X652_AVDD;
		reg = c->reg[s][i];
		if (!reg) {	/* 4.9: "regulator == NULL" and go on */
			dev_dbg(c->dev, "slot%d: no %s supply, as in 4.9\n", s, slot->supply[i]);
			return;
		}
		if (!level) {
			if (c->reg_on[s][i] && !regulator_disable(reg))
				c->reg_on[s][i] = false;
			return;
		}
		if (c->reg_on[s][i])
			return;
		/* Unlike 4.9, a refused voltage stops the sequence instead of enabling anyway. */
		ret = regulator_set_voltage(reg, x652_uv[level], x652_uv[level]);
		if (!ret)
			ret = regulator_enable(reg);
		if (ret) {
			dev_err(c->dev, "slot%d: %s at %d uV: %d\n", s, slot->supply[i], x652_uv[level], ret);
			c->fault = true;
			return;
		}
		c->reg_on[s][i] = true;
	}
}

/* imgsensor_hw.c:123-173. Returns the number of steps done. */
static unsigned int x652_power_on(struct x652_cam *c, int s, const struct x652_sensor *sen)
{
	unsigned int i;

	c->fault = false;
	for (i = 0; i < sen->steps; i++) {
		x652_set(c, s, sen->seq[i].pin, sen->seq[i].on);
		if (c->fault)
			return i + 1;
		x652_wait(sen->seq[i].delay_ms);
	}
	x652_wait(5);
	return i;
}

/* Backwards, waiting each step's on-delay before its off level (imgsensor_hw.c:151-169). */
static void x652_power_off(struct x652_cam *c, int s, const struct x652_sensor *sen, unsigned int done)
{
	int i;

	while (done--) {
		x652_wait(sen->seq[done].delay_ms);
		x652_set(c, s, sen->seq[done].pin, sen->seq[done].off);
	}
	for (i = 0; i < 3; i++)	/* a step that failed half way */
		if (c->reg_on[s][i] && !regulator_disable(c->reg[s][i]))
			c->reg_on[s][i] = false;
}

/* imgsensor_i2c_read(): register address, then one byte, in one transfer. */
static int x652_read(struct i2c_adapter *bus, u8 id, const struct x652_id *how, u16 reg, u8 *val)
{
	u8 addr[2] = { reg >> 8, reg };
	struct i2c_msg msg[2] = {
		{ .addr = id >> 1, .len = how->reg_bytes, .buf = how->reg_bytes == 2 ? addr : addr + 1 },
		{ .addr = id >> 1, .flags = I2C_M_RD, .len = 1, .buf = val },
	};
	int ret = i2c_transfer(bus, msg, 2);

	return ret == 2 ? 0 : ret < 0 ? ret : -EIO;
}

static int x652_check_id(struct x652_cam *c, int s, const struct x652_sensor *sen, u8 *at, u16 *got)
{
	const struct x652_id *how = &sen->id;
	int a, t, err = -ENODEV;
	u8 hi, lo;

	for (a = 0; a < 2 && how->addr[a]; a++)
		for (t = 0; t < how->tries[a]; t++) {
			if (how->page) {	/* main2_lifecycle.c:68 */
				u8 page[2] = { 0xfd, 0x00 };
				struct i2c_msg msg = { .addr = how->addr[a] >> 1, .len = 2, .buf = page };

				i2c_transfer(c->bus[s], &msg, 1);
			}
			hi = lo = 0;	/* 4.9 reads 0 on an error */
			err = x652_read(c->bus[s], how->addr[a], how, how->reg_hi, &hi);
			if (!err)
				err = x652_read(c->bus[s], how->addr[a], how, how->reg_lo, &lo);
			*at = how->addr[a] >> 1;
			*got = hi << 8 | lo;
			if (!err && *got == how->expect)
				return 0;
		}
	return err ? err : -ENODEV;
}

static void x652_slot(struct x652_cam *c, int s)
{
	const struct x652_slot *slot = &x652_slots[s];
	char *out = c->result[s];
	int j, err = 0;

	for (j = 0; j < 2 && slot->sensor[j]; j++) {
		const struct x652_sensor *sen = slot->sensor[j];
		unsigned int done = x652_power_on(c, s, sen);
		u8 at = 0;
		u16 got = 0;

		err = c->fault ? -EIO : x652_check_id(c, s, sen, &at, &got);
		x652_power_off(c, s, sen, done);
		if (!err) {
			snprintf(out, sizeof(c->result[s]), "slot%d %s i2c-%d 0x%02x id 0x%04x found\n", s,
				 sen->name, i2c_adapter_id(c->bus[s]), at, got);
			dev_info(c->dev, "slot%d %s: id 0x%04x at i2c-%d 0x%02x (4.9 reports 0x%04x)\n", s,
				 sen->name, got, i2c_adapter_id(c->bus[s]), at, sen->id.reported);
			return;
		}
		dev_info(c->dev, "slot%d %s: not found, last read 0x%04x at 0x%02x, error %d%s\n", s,
			 sen->name, got, at, err, c->fault ? " (power sequence stopped)" : "");
	}
	snprintf(out, sizeof(c->result[s]), "slot%d none error %d\n", s, err);
}

static int x652_clocks_on(struct x652_cam *c)
{
	unsigned int i, g = 0, t = 0;
	int ret = 0;

	for (; g < ARRAY_SIZE(cg_names); g++) {	/* imgsensor_clk_enable_all(), after the domain */
		ret = c->cg[g] ? clk_prepare_enable(c->cg[g]) : 0;
		if (ret)
			goto err;
	}
	ret = clk_prepare_enable(c->mclk24);	/* imgsensor_clk_set(): source, then mux parent */
	if (ret)
		goto err;
	for (; t < ARRAY_SIZE(tg_names); t++) {
		ret = clk_set_parent(c->tg[t], c->mclk24);
		if (!ret)
			ret = clk_prepare_enable(c->tg[t]);
		if (ret)
			goto err_mclk;
		dev_info(c->dev, "%s at %lu Hz\n", tg_names[t], clk_get_rate(c->tg[t]));
	}
	return 0;
err_mclk:
	while (t--)
		clk_disable_unprepare(c->tg[t]);
	clk_disable_unprepare(c->mclk24);
err:
	dev_err(c->dev, "camera clocks: %d\n", ret);
	for (i = 0; i < g; i++)
		if (c->cg[i])
			clk_disable_unprepare(c->cg[i]);
	return ret;
}

static void x652_clocks_off(struct x652_cam *c)
{
	int i;

	for (i = ARRAY_SIZE(tg_names) - 1; i >= 0; i--)
		clk_disable_unprepare(c->tg[i]);
	clk_disable_unprepare(c->mclk24);
	for (i = ARRAY_SIZE(cg_names) - 1; i >= 0; i--)
		if (c->cg[i])
			clk_disable_unprepare(c->cg[i]);
}

static void x652_scan(struct x652_cam *c)
{
	int s, ret;

	/* Camera clock gates live in camsys, inside the CAM domain: never touch them unpowered. */
	if (!c->dev->pm_domain) {
		dev_err(c->dev, "no CAM power domain attached; not touching camera clocks\n");
		return;
	}
	ret = pm_runtime_resume_and_get(c->dev);
	if (ret) {
		dev_err(c->dev, "CAM power domain: %d\n", ret);
		return;
	}
	if (!x652_clocks_on(c)) {
		for (s = 0; s < X652_SLOTS; s++)
			if (slots & BIT(s))
				x652_slot(c, s);
		x652_clocks_off(c);
	}
	pm_runtime_put_sync(c->dev);
}

static DEFINE_MUTEX(x652_scan_lock);

static ssize_t scan_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t n)
{
	struct x652_cam *c = dev_get_drvdata(dev);

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&x652_scan_lock);
	memset(c->result, 0, sizeof(c->result));
	x652_scan(c);
	mutex_unlock(&x652_scan_lock);
	return n;
}
static DEVICE_ATTR_WO(scan);

static ssize_t sensors_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct x652_cam *c = dev_get_drvdata(dev);
	int s, n = 0;

	for (s = 0; s < X652_SLOTS; s++)
		n += sysfs_emit_at(buf, n, "%s", c->result[s][0] ? c->result[s] : "");
	return n;
}
static DEVICE_ATTR_RO(sensors);
static struct attribute *x652_attrs[] = { &dev_attr_sensors.attr, &dev_attr_scan.attr, NULL };
ATTRIBUTE_GROUPS(x652);

static void x652_put_bus(void *bus)
{
	i2c_put_adapter(bus);
}

static int x652_cam_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct x652_cam *c;
	int s, i, ret;

	c = devm_kzalloc(dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	c->dev = dev;
	platform_set_drvdata(pdev, c);

	c->pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(c->pinctrl))
		return dev_err_probe(dev, PTR_ERR(c->pinctrl), "pinctrl\n");
	for (s = 0; s < X652_SLOTS; s++) {	/* every state must exist before anything is switched */
		const struct x652_slot *slot = &x652_slots[s];

		for (i = 0; i < 10; i++) {
			const char *name = i < 8 ? slot->state[i] : slot->mclk[i - 8];

			if (name && IS_ERR(pinctrl_lookup_state(c->pinctrl, name)))
				return dev_err_probe(dev, -EINVAL, "no pinctrl state %s\n", name);
		}
	}

	for (i = 0; i < ARRAY_SIZE(tg_names); i++) {
		c->tg[i] = devm_clk_get(dev, tg_names[i]);
		if (IS_ERR(c->tg[i]))
			return dev_err_probe(dev, PTR_ERR(c->tg[i]), "%s\n", tg_names[i]);
	}
	c->mclk24 = devm_clk_get(dev, "CLK_MCLK_24M");
	if (IS_ERR(c->mclk24))
		return dev_err_probe(dev, PTR_ERR(c->mclk24), "CLK_MCLK_24M\n");
	for (i = 0; i < ARRAY_SIZE(cg_names); i++) {
		c->cg[i] = devm_clk_get_optional(dev, cg_names[i]);
		if (IS_ERR(c->cg[i]))
			return dev_err_probe(dev, PTR_ERR(c->cg[i]), "%s\n", cg_names[i]);
	}

	for (s = 0; s < X652_SLOTS; s++) {
		const struct x652_slot *slot = &x652_slots[s];
		struct device_node *node, *parent;

		for (i = 0; i < 3; i++) {
			/* _optional: a missing supply must stay missing (4.9), not become a dummy */
			struct regulator *reg = devm_regulator_get_optional(dev, slot->supply[i]);

			if (IS_ERR(reg) && PTR_ERR(reg) != -ENODEV)
				return dev_err_probe(dev, PTR_ERR(reg), "%s\n", slot->supply[i]);
			c->reg[s][i] = IS_ERR(reg) ? NULL : reg;
		}
		node = of_find_compatible_node(NULL, NULL, slot->bus);
		parent = of_get_parent(node);
		of_node_put(node);
		if (!parent)
			return dev_err_probe(dev, -ENODEV, "no %s node\n", slot->bus);
		c->bus[s] = of_get_i2c_adapter_by_node(parent);
		of_node_put(parent);
		if (!c->bus[s])
			return dev_err_probe(dev, -EPROBE_DEFER, "bus of %s\n", slot->bus);
		ret = devm_add_action_or_reset(dev, x652_put_bus, c->bus[s]);
		if (ret)
			return ret;
	}

	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;
	for (s = 0; s < X652_SLOTS; s++)	/* mclk_init(): every MCLK pad off */
		x652_state(c, x652_slots[s].mclk[1]);
	dev_info(dev, "ready; write 1 to scan to power each sensor, read its ID and power it off\n");
	return 0;
}

static const struct of_device_id x652_cam_of_match[] = {
	{ .compatible = "mediatek,camera_hw" },
	{ }
};
MODULE_DEVICE_TABLE(of, x652_cam_of_match);

static struct platform_driver x652_cam_driver = {
	.driver = {
		.name = "x652-camera",
		.of_match_table = x652_cam_of_match,
		.dev_groups = x652_groups,
	},
	.probe = x652_cam_probe,
};
module_platform_driver(x652_cam_driver);

MODULE_DESCRIPTION("X652 camera sensor power and ID check (stage 1)");
MODULE_LICENSE("GPL");
