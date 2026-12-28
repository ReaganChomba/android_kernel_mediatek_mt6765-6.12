// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 mCube MC3416 accelerometer (AP I2C1 0x4c), IIO, polled.
 *
 * No 4.9 AP driver exists for this part. Stock 4.9 runs it from the SCP sensor hub
 * ("mc34xx" overlay of scp1.img). Every register access below is the one that
 * firmware makes, recovered by the owner-authorised RE in port_plans/scp_sensors_re.md
 * (workspace-only). "SCP fw 0x..." is the SCP run address (overlay VMA; scp1.img file
 * offset = address + 0x4eeb0). Nothing comes from other drivers or datasheets. Register
 * names are not used because the firmware has none: only numbers.
 *
 * Init (SCP fw FSM table 0x33538): read 0x18 (pcode), read 0x3b (HWID), 0x07 = 0xc3,
 * 0x08 = ODR value, 0x20 = range value, 0x07 = 0xc1. The chip stays in that state while
 * bound, as on the SCP. 0x07 = 0xc3 (the SCP disable write) on suspend/remove.
 * Data: 6 bytes from 0x0d, s16 little-endian X, Y, Z. Scale 9.807 / sensitivity m/s^2.
 * The SCP firmware maps axes with cust direction 3. Here that is the DT mount-matrix, so
 * raw channels are chip axes.
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/i2c.h>
#include <linux/iio/iio.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm.h>

#define MC3416_ADDR_ALT		0x6c	/* SCP fw 0x3213c: retry address after an I2C error */

/* SCP fw 0x3210e: detect read; 0x32278: pcode = value & 0xf0 */
#define MC3416_R_PCODE		0x18
/* SCP fw 0x32298: HWID read; 0x32212: HWID = value & 0xf1 */
#define MC3416_R_HWID		0x3b
#define MC3416_R_MODE		0x07
#define MC3416_MODE_WAKE	0xc1	/* SCP fw 0x32a40/0x32a4e (init), 0x32a84/0x32a92 (enable) */
#define MC3416_MODE_STANDBY	0xc3	/* SCP fw 0x32ac8/0x32acc (init), 0x32bc6/0x32bca (disable) */
#define MC3416_R_ODR		0x08	/* SCP fw 0x32b0c-0x32b18 */
#define MC3416_R_RANGE		0x20	/* SCP fw 0x32b56-0x32b72 */
#define MC3416_R_XOUT		0x0d	/* SCP fw 0x32560-0x3256e: 6 bytes */

/* SCP fw 0x329b8: float 0x411ce979 = 9.807 (m/s^2 per g) */
#define MC3416_G_NANO		9807000000ULL

struct mc3416 {
	struct i2c_client *client;
	struct mutex lock;	/* one I2C transaction sequence at a time */
	struct iio_mount_matrix orientation;
	u8 pcode, hwid, res;
	u16 sens;		/* LSB per g */
};

static int mc3416_write(struct mc3416 *mc, u8 reg, u8 val)
{
	return i2c_smbus_write_byte_data(mc->client, reg, val);
}

static int mc3416_read(struct mc3416 *mc, u8 reg)
{
	return i2c_smbus_read_byte_data(mc->client, reg);
}

static int mc3416_init(struct mc3416 *mc)
{
	struct device *dev = &mc->client->dev;
	int ret;
	u8 v;

	/* SCP fw 0x32108: mdelay(10) between bus request and the first read */
	msleep(10);

	/* SCP fw 0x3210e-0x32132: read 0x18 at the cust address (0x4c) */
	ret = mc3416_read(mc, MC3416_R_PCODE);
	if (ret < 0 && mc->client->addr != MC3416_ADDR_ALT) {
		/* SCP fw 0x32138-0x32152: retry at 0x6c. Here: report only, DT names the address. */
		dev_err(dev, "no answer at 0x%02x (SCP firmware would retry at 0x%02x)\n",
			mc->client->addr, MC3416_ADDR_ALT);
		return ret;
	}
	if (ret < 0)
		return ret;
	mc->pcode = ret & 0xf0;		/* SCP fw 0x3228a */

	/* SCP fw 0x32298-0x322ba: read 0x3b */
	ret = mc3416_read(mc, MC3416_R_HWID);
	if (ret < 0)
		return ret;
	v = ret;

	/* SCP fw 0x32ac8-0x32ace: 0x07 = 0xc3 */
	ret = mc3416_write(mc, MC3416_R_MODE, MC3416_MODE_STANDBY);
	if (ret)
		return ret;

	/* SCP fw 0x3220e-0x32234: HWID & 0xf1 -> resolution class */
	mc->hwid = v & 0xf1;
	switch (mc->hwid) {
	case 0x10:
	case 0x20:
		mc->res = 2;
		break;
	case 0x21:
	case 0x60:
		mc->res = 1;
		break;
	default:
		/* SCP fw 0x3223a: "ERR: no resolution assigned!" and goes on with res 0 */
		dev_warn(dev, "reg 0x3b 0x%02x: no resolution class\n", v);
		mc->res = 0;
	}

	/* SCP fw 0x32b06-0x32b18: 0x08 = 0x15 if pcode 0xa0, else 0x09 */
	ret = mc3416_write(mc, MC3416_R_ODR, mc->pcode == 0xa0 ? 0x15 : 0x09);
	if (ret)
		return ret;

	/* SCP fw 0x32b5a-0x32b72: 0x20 = 0x29 if pcode 0xa0, else 0x02 (res 1) or 0x25 */
	ret = mc3416_write(mc, MC3416_R_RANGE,
			   mc->pcode == 0xa0 ? 0x29 : mc->res == 1 ? 0x02 : 0x25);
	if (ret)
		return ret;

	/* SCP fw 0x321a2-0x321c4: LSB/g = 64 (res 1), 4096 (pcode 0xa0), else 1024 */
	mc->sens = mc->res == 1 ? 64 : mc->pcode == 0xa0 ? 4096 : 1024;

	/* SCP fw 0x325ac-0x325c2: only pcode & 0x7f == 0x40 or 0x20 is registered */
	if ((mc->pcode & 0x7f) != 0x40 && (mc->pcode & 0x7f) != 0x20) {
		dev_err(dev, "pcode 0x%02x not accepted by the SCP firmware either\n", mc->pcode);
		return -ENODEV;
	}

	/* SCP fw 0x32a40-0x32a4e: 0x07 = 0xc1 ends the init, the chip samples from here on */
	return mc3416_write(mc, MC3416_R_MODE, MC3416_MODE_WAKE);
}

static int mc3416_read_raw(struct iio_dev *indio_dev, struct iio_chan_spec const *chan,
			   int *val, int *val2, long mask)
{
	struct mc3416 *mc = iio_priv(indio_dev);
	u8 buf[6];
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		mutex_lock(&mc->lock);
		/* SCP fw 0x3251c-0x32580: 6 bytes from 0x0d, no status read before */
		ret = i2c_smbus_read_i2c_block_data(mc->client, MC3416_R_XOUT, sizeof(buf), buf);
		mutex_unlock(&mc->lock);
		if (ret < 0)
			return ret;
		if (ret != sizeof(buf))
			return -EIO;
		/* SCP fw 0x32682-0x326cc: (b[2i+1] << 8 | b[2i]) as s16 */
		*val = (s16)(buf[2 * chan->address + 1] << 8 | buf[2 * chan->address]);
		return IIO_VAL_INT;
	case IIO_CHAN_INFO_SCALE:
		/* SCP fw 0x32702-0x32756: m/s^2 = raw * 9.807 / sensitivity */
		*val = 0;
		*val2 = div_u64(MC3416_G_NANO, mc->sens);
		return IIO_VAL_INT_PLUS_NANO;
	}
	return -EINVAL;
}

static const struct iio_mount_matrix *
mc3416_get_mount_matrix(const struct iio_dev *indio_dev, const struct iio_chan_spec *chan)
{
	struct mc3416 *mc = iio_priv(indio_dev);

	return &mc->orientation;
}

static const struct iio_chan_spec_ext_info mc3416_ext_info[] = {
	IIO_MOUNT_MATRIX(IIO_SHARED_BY_DIR, mc3416_get_mount_matrix),
	{ }
};

#define MC3416_CHANNEL(axis, idx) {					\
	.type = IIO_ACCEL,						\
	.modified = 1,							\
	.channel2 = IIO_MOD_##axis,					\
	.address = idx,							\
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),			\
	.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE),		\
	.ext_info = mc3416_ext_info,					\
}

static const struct iio_chan_spec mc3416_channels[] = {
	MC3416_CHANNEL(X, 0),
	MC3416_CHANNEL(Y, 1),
	MC3416_CHANNEL(Z, 2),
};

static const struct iio_info mc3416_info = {
	.read_raw = mc3416_read_raw,
};

static void mc3416_standby(void *data)
{
	struct mc3416 *mc = data;

	/* SCP fw 0x32bc6-0x32bca (disable): 0x07 = 0xc3 */
	mc3416_write(mc, MC3416_R_MODE, MC3416_MODE_STANDBY);
}

static int mc3416_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct iio_dev *indio_dev;
	struct mc3416 *mc;
	int ret;

	indio_dev = devm_iio_device_alloc(dev, sizeof(*mc));
	if (!indio_dev)
		return -ENOMEM;
	mc = iio_priv(indio_dev);
	mc->client = client;
	mutex_init(&mc->lock);
	i2c_set_clientdata(client, indio_dev);

	ret = iio_read_mount_matrix(dev, &mc->orientation);
	if (ret)
		return ret;

	ret = mc3416_init(mc);
	if (ret)
		return dev_err_probe(dev, ret, "init failed\n");
	ret = devm_add_action_or_reset(dev, mc3416_standby, mc);
	if (ret)
		return ret;
	dev_info(dev, "pcode 0x%02x hwid 0x%02x res %u, %u LSB/g\n",
		 mc->pcode, mc->hwid, mc->res, mc->sens);

	indio_dev->name = "mc3416";
	indio_dev->info = &mc3416_info;
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = mc3416_channels;
	indio_dev->num_channels = ARRAY_SIZE(mc3416_channels);
	return devm_iio_device_register(dev, indio_dev);
}

static int mc3416_suspend(struct device *dev)
{
	struct mc3416 *mc = iio_priv(i2c_get_clientdata(to_i2c_client(dev)));

	/* SCP fw 0x32bc6-0x32bca: 0x07 = 0xc3 */
	return mc3416_write(mc, MC3416_R_MODE, MC3416_MODE_STANDBY);
}

static int mc3416_resume(struct device *dev)
{
	struct mc3416 *mc = iio_priv(i2c_get_clientdata(to_i2c_client(dev)));

	/* SCP fw 0x32a84-0x32a92 (enable): 0x07 = 0xc1 */
	return mc3416_write(mc, MC3416_R_MODE, MC3416_MODE_WAKE);
}

static DEFINE_SIMPLE_DEV_PM_OPS(mc3416_pm_ops, mc3416_suspend, mc3416_resume);

static const struct of_device_id mc3416_of_match[] = {
	{ .compatible = "x652,mc3416" },
	{ }
};
MODULE_DEVICE_TABLE(of, mc3416_of_match);

static const struct i2c_device_id mc3416_id[] = {
	{ "mc3416-x652" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, mc3416_id);

static struct i2c_driver mc3416_driver = {
	.driver = {
		.name = "mc3416-x652",
		.of_match_table = mc3416_of_match,
		.pm = pm_sleep_ptr(&mc3416_pm_ops),
	},
	.probe = mc3416_probe,
	.id_table = mc3416_id,
};
module_i2c_driver(mc3416_driver);

MODULE_DESCRIPTION("X652 MC3416 accelerometer (register use from the stock SCP firmware)");
MODULE_LICENSE("GPL");
