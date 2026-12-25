// SPDX-License-Identifier: GPL-2.0
/*
 * X652 rear flash stage 1: read the AW3644 device ID and enable registers. Never writes a
 * chip register, so the LED cannot come on.
 *
 * Same structure as 4.9 flashlights-aw3644.c: a platform driver on the stock
 * "mediatek,flashlights_aw3644" node owns the HWEN pinctrl states hwen_high/hwen_low
 * (GPIO152, stock overlay fragment@25/@26) and then registers the I2C driver for the stock
 * "mediatek,strobe_main" node (I2C5 0x63) (4.9 flashlights-aw3644.c:354-377). Nothing is
 * switched at probe. Writing 1 to the sysfs file "identify" of the I2C device does:
 *   1. HWEN high (pinctrl hwen_high)                    4.9 flashlights-aw3644.c:146
 *   2. wait 3 ms (4.9 udelay(3000); here at least 3 ms) 4.9 flashlights-aw3644.c:147
 *   3. read register 0x0c (DEVICE_ID), then 0x01 (ENABLE), SMBus byte reads as 4.9 aw_read()
 *                                                       4.9 flashlights-aw3644.c:47-57
 *   4. HWEN low (pinctrl hwen_low)                      4.9 flashlights-aw3644.c:122
 * 4.9 writes (1,0), (7,9), (8,31) after step 2 (flashlights-aw3644.c:148-150) and (1,0)
 * before step 4 (:121); none of that is done here.
 * Register numbers: ENABLE 0x01 and DEVICE_ID 0x0c are the defines of the pinned 6.12 MTK
 * AW3644 source (kernel_device_modules-6.12 drivers/misc/mediatek/flashlight/
 * flashlights-aw3644.c:50,61; HWEN states :86-87, 3 ms :102). 4.9 reads 0x01 itself
 * (flashlights-aw3644.c:112) but never 0x0c. No expected ID value is in any source: the
 * value is only reported.
 * Result: kernel log line "x652-flash: ..." and sysfs "result".
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>

#define X652_AW_ENABLE		0x01	/* 6.12 flashlights-aw3644.c:50 */
#define X652_AW_DEVICE_ID	0x0c	/* 6.12 flashlights-aw3644.c:61 */
#define X652_AW_HWEN_US		3000	/* 4.9 flashlights-aw3644.c:147 */

static DEFINE_MUTEX(x652_flash_lock);
static struct pinctrl *x652_flash_pins;
static struct pinctrl_state *x652_hwen_high, *x652_hwen_low;

struct x652_flash {
	struct i2c_client *client;
	char result[96];
};

/* "reg 0x0c 0x.. reg 0x01 0x.. hwen low 0", an I2C error as "error -N" instead of a value */
static void x652_flash_fmt(char *out, size_t size, int id, int enable, int hwen)
{
	char a[24], b[24];

	if (id < 0)
		snprintf(a, sizeof(a), "error %d", id);
	else
		snprintf(a, sizeof(a), "0x%02x", id);
	if (enable < 0)
		snprintf(b, sizeof(b), "error %d", enable);
	else
		snprintf(b, sizeof(b), "0x%02x", enable);
	snprintf(out, size, "reg 0x0c %s reg 0x01 %s hwen low %d\n", a, b, hwen);
}

static void x652_flash_identify(struct x652_flash *fl)
{
	struct device *dev = &fl->client->dev;
	int id, enable, ret;

	ret = pinctrl_select_state(x652_flash_pins, x652_hwen_high);
	if (ret) {
		dev_err(dev, "x652-flash: hwen_high: %d\n", ret);
		snprintf(fl->result, sizeof(fl->result), "error hwen_high %d\n", ret);
		return;
	}
	fsleep(X652_AW_HWEN_US);
	id = i2c_smbus_read_byte_data(fl->client, X652_AW_DEVICE_ID);
	enable = i2c_smbus_read_byte_data(fl->client, X652_AW_ENABLE);
	ret = pinctrl_select_state(x652_flash_pins, x652_hwen_low);
	if (ret)
		dev_err(dev, "x652-flash: hwen_low: %d (HWEN may still be high)\n", ret);
	x652_flash_fmt(fl->result, sizeof(fl->result), id, enable, ret);
	dev_info(dev, "x652-flash: %s", fl->result);
}

static ssize_t identify_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t n)
{
	struct x652_flash *fl = dev_get_drvdata(dev);

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&x652_flash_lock);
	x652_flash_identify(fl);
	mutex_unlock(&x652_flash_lock);
	return n;
}
static DEVICE_ATTR_WO(identify);

static ssize_t result_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct x652_flash *fl = dev_get_drvdata(dev);
	ssize_t n;

	mutex_lock(&x652_flash_lock);
	n = sysfs_emit(buf, "%s", fl->result[0] ? fl->result : "not run\n");
	mutex_unlock(&x652_flash_lock);
	return n;
}
static DEVICE_ATTR_RO(result);

static struct attribute *x652_flash_attrs[] = { &dev_attr_identify.attr, &dev_attr_result.attr, NULL };
ATTRIBUTE_GROUPS(x652_flash);

/* 4.9 aw_i2c_probe(), flashlights-aw3644.c:291-298: functionality check, no chip access */
static int x652_flash_i2c_probe(struct i2c_client *client)
{
	struct x652_flash *fl;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -ENODEV;
	fl = devm_kzalloc(&client->dev, sizeof(*fl), GFP_KERNEL);
	if (!fl)
		return -ENOMEM;
	fl->client = client;
	i2c_set_clientdata(client, fl);
	dev_info(&client->dev, "ready; write 1 to identify to read AW3644 registers 0x0c and 0x01\n");
	return 0;
}

static const struct of_device_id x652_flash_i2c_match[] = {
	{ .compatible = "mediatek,strobe_main" },	/* 4.9 flashlights-aw3644.c:354 */
	{ }
};
MODULE_DEVICE_TABLE(of, x652_flash_i2c_match);

static struct i2c_driver x652_flash_i2c_driver = {
	.driver = {
		.name = "x652-flash-probe",
		.of_match_table = x652_flash_i2c_match,
		.dev_groups = x652_flash_groups,
	},
	.probe = x652_flash_i2c_probe,
};

/* 4.9 aw_probe(), flashlights-aw3644.c:366-378 */
static int x652_flash_probe(struct platform_device *pdev)
{
	struct pinctrl *pins = devm_pinctrl_get(&pdev->dev);
	struct pinctrl_state *high, *low;

	if (IS_ERR(pins))
		return dev_err_probe(&pdev->dev, PTR_ERR(pins), "pinctrl\n");
	high = pinctrl_lookup_state(pins, "hwen_high");
	if (IS_ERR(high))
		return dev_err_probe(&pdev->dev, PTR_ERR(high), "no hwen_high state\n");
	low = pinctrl_lookup_state(pins, "hwen_low");
	if (IS_ERR(low))
		return dev_err_probe(&pdev->dev, PTR_ERR(low), "no hwen_low state\n");
	mutex_lock(&x652_flash_lock);
	x652_flash_pins = pins;
	x652_hwen_high = high;
	x652_hwen_low = low;
	mutex_unlock(&x652_flash_lock);
	return i2c_add_driver(&x652_flash_i2c_driver);
}

static void x652_flash_remove(struct platform_device *pdev)
{
	i2c_del_driver(&x652_flash_i2c_driver);
}

static const struct of_device_id x652_flash_match[] = {
	{ .compatible = "mediatek,flashlights_aw3644" },	/* 4.9 flashlights-aw3644.c:387 */
	{ }
};
MODULE_DEVICE_TABLE(of, x652_flash_match);

static struct platform_driver x652_flash_driver = {
	.driver = {
		.name = "x652-flash-probe",
		.of_match_table = x652_flash_match,
	},
	.probe = x652_flash_probe,
	.remove = x652_flash_remove,
};
module_platform_driver(x652_flash_driver);

MODULE_DESCRIPTION("X652 AW3644 flash stage 1: HWEN and read-only ID read");
MODULE_LICENSE("GPL");
