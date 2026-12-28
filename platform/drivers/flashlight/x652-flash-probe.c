// SPDX-License-Identifier: GPL-2.0
/*
 * X652 rear flash (AW3644) as a standard 6.12 LED class flash device, "x652:flash":
 *   /sys/class/leds/x652:flash/brightness        torch, 0 = off, 1..8 = 4.9 torch levels 0..7
 *   /sys/class/leds/x652:flash/flash_brightness  1..22 = 4.9 flash levels 8..29
 *   /sys/class/leds/x652:flash/flash_timeout     us, 1000..350000, default 100000
 *   /sys/class/leds/x652:flash/flash_strobe      1 = one flash for flash_timeout, 0 = stop
 * The numbers are 4.9 level indices, not currents: 4.9 states no current for any of them
 * (4.9 Documentation/x652-aw3644.md, "hardware register values, not asserted current
 * ratings").
 *
 * Every chip access is the 4.9 X652 AW3644 driver (drivers/misc/mediatek/flashlight/
 * flashlights-aw3644.c, reconstructed from the stock kernel) for the rear LED, which the
 * stock device table puts on channel 1, decouple 1 (4.9 Documentation/x652-aw3644.md:36):
 *   power up    HWEN high, 3 ms, write (1,0) (7,9) (8,31)      aw_set_driver :146-150
 *   torch level write reg 5 = 0, reg 6 = aw_torch1[level], 3 ms aw_raw_brightness :70-83
 *   flash level write reg 3 = 0, reg 4 = aw_flash1[level], 3 ms aw_level :86-99
 *   torch on    write reg 1 = 10                               aw_enable :110,114
 *   flash on    write reg 1 = 14                               aw_enable :108,114
 *   off         write reg 1 = 0                                :175, :232
 *   power down  write reg 1 = 0, HWEN low                      aw_uninit :117-122
 * Register 3/5 is written 0, not read-modify-written: that is the 4.9 path for every
 * scenario but 1 (:76-79), and the 4.9 torch uses scenario 3 (x652-torch.h:57).
 * Flash timeout: 4.9 ends a flash from a timer that writes reg 1 = 0 (:170-176), default
 * 100 ms (:309); the longest 4.9 flash time is 350 ms (x652-torch.h:68), used here as the
 * upper bound. The timer here is a delayed work: the flash may last up to one jiffy longer.
 * As in 4.9 the end of a flash turns the whole chip off, so a strobe is refused (-EBUSY)
 * while the torch is on. The chip is powered only while the torch or a flash is on.
 *
 * Stage-1 test kept: writing 1 to the I2C device's sysfs "identify" (only while the LED is
 * off) does HWEN high, 3 ms, reads 0x0c (DEVICE_ID) and 0x01 (ENABLE), HWEN low; result in
 * "result". Register numbers ENABLE 0x01 and DEVICE_ID 0x0c are the defines of the pinned
 * 6.12 MTK AW3644 source (drivers/misc/mediatek/flashlight/flashlights-aw3644.c:50,61);
 * the ID value is only reported (device runs 22/23: 0x3a).
 *
 * Structure as 4.9: a platform driver on "mediatek,flashlights_aw3644" owns the HWEN
 * pinctrl states hwen_high/hwen_low (GPIO152, stock overlay fragment@25/@26) and registers
 * the I2C driver for "mediatek,strobe_main" (I2C5 0x63) (4.9 flashlights-aw3644.c:354-389).
 * Nothing is switched at probe.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/led-class-flash.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>

#define X652_AW_ENABLE		0x01	/* 6.12 flashlights-aw3644.c:50 */
#define X652_AW_DEVICE_ID	0x0c	/* 6.12 flashlights-aw3644.c:61 */
#define X652_AW_HWEN_US		3000	/* 4.9 flashlights-aw3644.c:147 */
#define X652_AW_LEVEL_US	3000	/* 4.9 flashlights-aw3644.c:83 */
#define X652_AW_FLASH_REG	3	/* 4.9 flashlights-aw3644.c:73, channel 1 +1 :80 */
#define X652_AW_TORCH_REG	5	/* 4.9 flashlights-aw3644.c:73, channel 1 +1 :80 */
#define X652_AW_ON_TORCH	10	/* 4.9 flashlights-aw3644.c:110, channel 1 */
#define X652_AW_ON_FLASH	14	/* 4.9 flashlights-aw3644.c:108, channel 1 */
#define X652_TIMEOUT_US		100000	/* 4.9 flashlights-aw3644.c:309 (100 ms) */
#define X652_TIMEOUT_MAX_US	350000	/* 4.9 x652-torch.h:68 (350 ms) */

/* 4.9 aw_set_driver(), flashlights-aw3644.c:148-150 */
static const u8 x652_aw_init[][2] = { { 1, 0 }, { 7, 9 }, { 8, 31 } };
/* 4.9 flashlights-aw3644.c:41-45, channel 1 tables */
static const u8 x652_aw_torch1[] = { 7, 24, 42, 59, 76, 93, 96, 102 };
static const u8 x652_aw_flash1[] = {
	1, 5, 9, 13, 18, 22, 26, 31, 35, 39, 43, 48, 52, 56, 60,
	65, 69, 73, 77, 82, 86, 90, 95, 99, 103, 107, 112, 116, 117, 126
};
/* 4.9 aw_level(), :86-99: level < 8 uses aw_torch1[level], level >= 8 aw_flash1[level] */
#define X652_FLASH_LEVELS	(ARRAY_SIZE(x652_aw_flash1) - ARRAY_SIZE(x652_aw_torch1))

static DEFINE_MUTEX(x652_flash_lock);
static struct pinctrl *x652_flash_pins;
static struct pinctrl_state *x652_hwen_high, *x652_hwen_low;

struct x652_flash {
	struct i2c_client *client;
	struct led_classdev_flash fled;
	struct delayed_work flash_end;
	bool powered, strobe;
	unsigned int torch;	/* 0 = off, else 4.9 torch level + 1 */
	char result[96];
};

static struct x652_flash *to_x652(struct led_classdev_flash *fled)
{
	return container_of(fled, struct x652_flash, fled);
}

/* 4.9 aw_write(), flashlights-aw3644.c:59-68 (there the error is only logged) */
static int x652_aw_write(struct x652_flash *fl, u8 reg, u8 value)
{
	int ret = i2c_smbus_write_byte_data(fl->client, reg, value);

	if (ret < 0)
		dev_err(&fl->client->dev, "x652-flash: write reg %#x: %d\n", reg, ret);
	return ret;
}

/* Lock held. 4.9 aw_uninit(), :117-122 */
static void x652_aw_power_down(struct x652_flash *fl)
{
	int ret;

	if (!fl->powered)
		return;
	x652_aw_write(fl, X652_AW_ENABLE, 0);
	ret = pinctrl_select_state(x652_flash_pins, x652_hwen_low);
	if (ret)
		dev_err(&fl->client->dev, "x652-flash: hwen_low: %d (HWEN may still be high)\n", ret);
	fl->powered = false;
}

/* Lock held. 4.9 aw_set_driver(1) for the first user, :143-151 */
static int x652_aw_power_up(struct x652_flash *fl)
{
	int i, ret;

	if (fl->powered)
		return 0;
	ret = pinctrl_select_state(x652_flash_pins, x652_hwen_high);
	if (ret)
		return ret;
	fl->powered = true;
	fsleep(X652_AW_HWEN_US);
	for (i = 0; i < ARRAY_SIZE(x652_aw_init); i++) {
		ret = x652_aw_write(fl, x652_aw_init[i][0], x652_aw_init[i][1]);
		if (ret < 0) {
			x652_aw_power_down(fl);
			return ret;
		}
	}
	return 0;
}

/* Lock held. 4.9 aw_raw_brightness() for channel 1, scenario != 1: :70-83 */
static int x652_aw_level(struct x652_flash *fl, u8 reg, u8 value)
{
	int ret = x652_aw_write(fl, reg, 0);

	if (!ret)
		ret = x652_aw_write(fl, reg + 1, value);
	fsleep(X652_AW_LEVEL_US);
	return ret;
}

/* Torch: LED core brightness 0..8 */
static int x652_torch_set(struct led_classdev *cdev, enum led_brightness value)
{
	struct x652_flash *fl = to_x652(lcdev_to_flcdev(cdev));
	int ret = 0;

	mutex_lock(&x652_flash_lock);
	if (fl->strobe) {
		ret = -EBUSY;
		goto out;
	}
	if (!value) {
		fl->torch = 0;
		x652_aw_power_down(fl);
		goto out;
	}
	ret = x652_aw_power_up(fl);
	if (!ret)
		ret = x652_aw_level(fl, X652_AW_TORCH_REG, x652_aw_torch1[value - 1]);
	if (!ret)
		ret = x652_aw_write(fl, X652_AW_ENABLE, X652_AW_ON_TORCH);
	if (ret) {
		fl->torch = 0;
		x652_aw_power_down(fl);
	} else {
		fl->torch = value;
	}
out:
	mutex_unlock(&x652_flash_lock);
	return ret;
}

/* The 4.9 flash timer (:170-184): reg 1 = 0; here the chip is powered down as well. */
static void x652_flash_end(struct work_struct *work)
{
	struct x652_flash *fl = container_of(to_delayed_work(work), struct x652_flash, flash_end);

	mutex_lock(&x652_flash_lock);
	if (fl->strobe) {
		fl->strobe = false;
		x652_aw_power_down(fl);
	}
	mutex_unlock(&x652_flash_lock);
}

/* flash_brightness and flash_timeout are kept by the LED core and used at strobe time. */
static int x652_flash_brightness_set(struct led_classdev_flash *fled, u32 brightness)
{
	return 0;
}

static int x652_flash_timeout_set(struct led_classdev_flash *fled, u32 timeout)
{
	return 0;
}

static int x652_flash_strobe_set(struct led_classdev_flash *fled, bool state)
{
	struct x652_flash *fl = to_x652(fled);
	u32 level = clamp_t(u32, fled->brightness.val, 1, X652_FLASH_LEVELS);
	int ret = 0;

	if (!state) {
		cancel_delayed_work_sync(&fl->flash_end);
		mutex_lock(&x652_flash_lock);
		if (fl->strobe) {
			fl->strobe = false;
			x652_aw_power_down(fl);
		}
		mutex_unlock(&x652_flash_lock);
		return 0;
	}
	mutex_lock(&x652_flash_lock);
	if (fl->strobe || fl->torch) {
		ret = -EBUSY;
		goto out;
	}
	ret = x652_aw_power_up(fl);
	if (!ret)
		ret = x652_aw_level(fl, X652_AW_FLASH_REG,
				    x652_aw_flash1[ARRAY_SIZE(x652_aw_torch1) + level - 1]);
	if (!ret)
		ret = x652_aw_write(fl, X652_AW_ENABLE, X652_AW_ON_FLASH);
	if (ret) {
		x652_aw_power_down(fl);
		goto out;
	}
	fl->strobe = true;
	schedule_delayed_work(&fl->flash_end, usecs_to_jiffies(fled->timeout.val));
out:
	mutex_unlock(&x652_flash_lock);
	return ret;
}

static int x652_flash_strobe_get(struct led_classdev_flash *fled, bool *state)
{
	mutex_lock(&x652_flash_lock);
	*state = to_x652(fled)->strobe;
	mutex_unlock(&x652_flash_lock);
	return 0;
}

static const struct led_flash_ops x652_flash_ops = {
	.flash_brightness_set = x652_flash_brightness_set,
	.strobe_set = x652_flash_strobe_set,
	.strobe_get = x652_flash_strobe_get,
	.timeout_set = x652_flash_timeout_set,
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

/* Lock held, chip not powered. */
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
	ssize_t ret = n;

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&x652_flash_lock);
	if (fl->powered)
		ret = -EBUSY;	/* the identify ends with HWEN low */
	else
		x652_flash_identify(fl);
	mutex_unlock(&x652_flash_lock);
	return ret;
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

/* Runs after the LED class device is gone (devm order): flash timer off, chip off. */
static void x652_flash_off(void *data)
{
	struct x652_flash *fl = data;

	cancel_delayed_work_sync(&fl->flash_end);
	mutex_lock(&x652_flash_lock);
	fl->strobe = false;
	fl->torch = 0;
	x652_aw_power_down(fl);
	mutex_unlock(&x652_flash_lock);
}

/* 4.9 aw_i2c_probe(), flashlights-aw3644.c:291-326: no chip access at probe */
static int x652_flash_i2c_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct led_classdev *cdev;
	struct x652_flash *fl;
	int ret;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -ENODEV;
	fl = devm_kzalloc(dev, sizeof(*fl), GFP_KERNEL);
	if (!fl)
		return -ENOMEM;
	fl->client = client;
	INIT_DELAYED_WORK(&fl->flash_end, x652_flash_end);
	i2c_set_clientdata(client, fl);
	ret = devm_add_action_or_reset(dev, x652_flash_off, fl);
	if (ret)
		return ret;

	cdev = &fl->fled.led_cdev;
	cdev->name = "x652:flash";
	cdev->max_brightness = ARRAY_SIZE(x652_aw_torch1);
	cdev->brightness_set_blocking = x652_torch_set;
	cdev->flags = LED_DEV_CAP_FLASH;	/* torch stays on in suspend, as a flashlight */
	fl->fled.ops = &x652_flash_ops;
	fl->fled.brightness.min = 1;
	fl->fled.brightness.max = X652_FLASH_LEVELS;
	fl->fled.brightness.step = 1;
	fl->fled.brightness.val = 1;	/* 4.9 level 8, the 4.9 torch flash (x652-torch.h:29,69) */
	fl->fled.timeout.min = 1000;	/* 4.9 timeouts are in ms (:241-243) */
	fl->fled.timeout.max = X652_TIMEOUT_MAX_US;
	fl->fled.timeout.step = 1000;
	fl->fled.timeout.val = X652_TIMEOUT_US;
	ret = devm_led_classdev_flash_register_ext(dev, &fl->fled, NULL);
	if (ret)
		return dev_err_probe(dev, ret, "LED class flash\n");
	dev_info(dev, "ready: LED class flash x652:flash (torch 1..%u, flash 1..%zu); identify for the ID read\n",
		 cdev->max_brightness, X652_FLASH_LEVELS);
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

MODULE_DESCRIPTION("X652 AW3644 rear flash: LED class flash with the 4.9 register sequence");
MODULE_LICENSE("GPL");
