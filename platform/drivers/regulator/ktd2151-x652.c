// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 LCD bias supply (KTD2151, I2C5 address 0x3e): read-only check.
 *
 * LK has switched the supply on and the first screen depends on it, so this driver only
 * reads the settings and reports them. It is also the first device on the 6.12 I2C bus.
 * The 4.9 panel driver writes the values below, and then 0x80 to register 0xff. That
 * last write is not repeated here: what it does to the chip is not confirmed.
 *
 * Switching the supply (GPIO 154 and 159) comes with the panel driver.
 */
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>

static const struct {
	u8 reg;
	u8 value;
} ktd2151_4_9[] = {
	{ 0x00, 0x14 },
	{ 0x01, 0x14 },
	{ 0x03, 0x33 },
};

static int ktd2151_probe(struct i2c_client *client)
{
	int i, value, differ = 0;

	for (i = 0; i < ARRAY_SIZE(ktd2151_4_9); i++) {
		value = i2c_smbus_read_byte_data(client, ktd2151_4_9[i].reg);
		if (value < 0)
			return dev_err_probe(&client->dev, value, "no answer for register 0x%02x\n",
					     ktd2151_4_9[i].reg);
		dev_info(&client->dev, "register 0x%02x = 0x%02x, 4.9 sets 0x%02x\n",
			 ktd2151_4_9[i].reg, value, ktd2151_4_9[i].value);
		differ += value != ktd2151_4_9[i].value;
	}
	dev_info(&client->dev, "LCD bias found, %d of %d settings differ from 4.9\n",
		 differ, i);
	return 0;
}

static const struct of_device_id ktd2151_of_match[] = {
	{ .compatible = "mediatek,i2c_lcd_bias" },
	{ }
};
MODULE_DEVICE_TABLE(of, ktd2151_of_match);

static struct i2c_driver ktd2151_driver = {
	.driver = {
		.name = "ktd2151-x652",
		.of_match_table = ktd2151_of_match,
	},
	.probe = ktd2151_probe,
};
module_i2c_driver(ktd2151_driver);

MODULE_DESCRIPTION("X652 KTD2151 LCD bias check");
MODULE_LICENSE("GPL");
