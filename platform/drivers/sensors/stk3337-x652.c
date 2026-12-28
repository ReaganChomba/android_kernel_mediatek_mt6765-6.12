// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 Sensortek STK3337 ambient light + proximity (AP I2C1 0x47), IIO, polled.
 *
 * No 4.9 AP driver exists for this part. Stock 4.9 runs it from the SCP sensor hub, with two
 * overlays on one chip ("stk3337_als" and "stk3337_ps" in scp1.img). Every register access
 * below is one that firmware makes, recovered by the owner-authorised RE in
 * port_plans/scp_sensors_re.md (workspace-only). "SCP fw 0x..." is the SCP run address
 * (overlay VMA; scp1.img file offset = address + 0x4f79f). Board numbers (thresholds,
 * lux tables) are from the firmware's stk3337 cust record (scp1.img file 0x22c00, SCP
 * 0x21d50; "cust +0x.." below). Nothing comes from other drivers or datasheets; registers
 * are numbers only.
 *
 * One deliberate merge. The ALS and PS overlays each write the 7-byte burst at 0x00 and
 * put 0 in the other overlay's byte (0x01 from ALS, 0x02 from PS). Which one runs last on
 * the SCP is unknown. Here 0x01 = 0x31 (the PS value) and 0x02 = 0x32 (the ALS value).
 * 0x04 = 0x01 is the value the PS polling path rewrites after every read (SCP fw 0x35afc).
 *
 * Both functions stay enabled while bound: the SCP samples on a timer and never waits
 * for a conversion, so no conversion time is known. The SCP dynamic PS threshold tuning
 * (smudge/tune_fae) is not ported; the hardware thresholds stay at cust 800/600.
 * No interrupt: cust +0xc = 1 selects the mode that leaves 0x04 bit 3 clear (polling), and
 * the 4.9 DT has no ALS/PS EINT.
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/i2c.h>
#include <linux/iio/iio.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm.h>

#define STK_R_STATE	0x00
#define STK_STATE_PS	BIT(0)	/* SCP fw 0x35a98 (on), 0x35a0e (off) */
#define STK_STATE_ALS	BIT(1)	/* SCP fw 0x34d2a (on), 0x34d5a/0x34d68 (off) */
#define STK_STATE_B2	BIT(2)	/* cleared on enable: SCP fw 0x34d26, 0x35a94 */
#define STK_R_INT	0x04
#define STK_R_THDH	0x06	/* SCP fw 0x35668: 0x06..0x09 = BE high, BE low */
#define STK_R_FLAG	0x10	/* SCP fw 0x3619c: 1 byte; bit 0 = far (0x36128) */
#define STK_R_PS	0x11	/* SCP fw 0x36218: 2 bytes BE */
#define STK_R_ALS	0x13	/* SCP fw 0x34a6a: 2 bytes BE */
#define STK_R_ALS_C	0x1b	/* SCP fw 0x3498a: 2 bytes BE ("als_c") */
#define STK_R_ID	0x3e	/* SCP fw 0x347fe, 0x35dbc: probe read, value not checked */
#define STK_R_RESET	0x80	/* SCP fw 0x34dd4, 0x35980 */
#define STK_R_E0	0xe0	/* SCP fw 0x34900, 0x35c94: 2-byte read */

/* stk3337 cust record (SCP 0x21d50) */
#define STK_PS_HIGH	800	/* cust +0x90 */
#define STK_PS_LOW	600	/* cust +0x94 */
static const u32 stk_als_level[16] = {	/* cust +0x14..+0x4c, [15] = next word (+0x50) */
	20, 113, 224, 335, 547, 863, 1070, 1278, 1613, 3226, 8612, 16154, 21520, 65535, 65535, 0,
};
static const u32 stk_als_value[16] = {	/* cust +0x50..+0x8c */
	0, 100, 200, 300, 500, 800, 1000, 1200, 1500, 3000, 8000, 15000, 20000, 20000, 20000, 20000,
};
#define STK_RATIO_D65	20	/* cust +0xe4 */
#define STK_RATIO_A	200	/* cust +0xe8 */
#define STK_RATIO_HZ	200	/* cust +0xec */
#define STK_TRANS_CWF	1000	/* cust +0xf0 */
#define STK_TRANS_D65	3256	/* cust +0xf4 */
#define STK_TRANS_A	13640	/* cust +0xf8 */
#define STK_TRANS_HZ	13640	/* cust +0xfc */
#define STK_ALS_CALI	1000	/* SCP fw 0x347c4: mTask+0x58 default; 1000 = no correction */

struct stk3337 {
	struct i2c_client *client;
	struct mutex lock;	/* serialises multi-transfer reads */
};

static int stk_write(struct stk3337 *stk, u8 reg, u8 val)
{
	return i2c_smbus_write_byte_data(stk->client, reg, val);
}

static int stk_read16(struct stk3337 *stk, u8 reg)
{
	u8 b[2];
	int ret = i2c_smbus_read_i2c_block_data(stk->client, reg, 2, b);

	if (ret < 0)
		return ret;
	if (ret != 2)
		return -EIO;
	return b[0] << 8 | b[1];	/* SCP fw 0x34978, 0x35acc: big-endian */
}

static int stk_init(struct stk3337 *stk)
{
	/* SCP fw 0x34e00-0x34e50 / 0x3592c-0x3596e: burst from 0x00 (merged, see header) */
	static const u8 burst[6] = {
		0x00,	/* 0x00: both overlays write mTask+0x65 = 0 (0x347f0, 0x35d90) */
		0x31,	/* 0x01: PS value (SCP fw 0x35d86); ALS writes 0 */
		0x32,	/* 0x02: ALS value, cust +0x104 "alsctrl1_val" (0x347c6); PS writes 0 */
		0x80,	/* 0x03: cust +0x100 (0x3484c, 0x35e06) */
		0x01,	/* 0x04: ALS 0x34e30 with cust +0xc != 0; PS poll rewrite 0x35afc */
		0x20,	/* 0x05: SCP fw 0x34e3c, 0x35958 */
	};
	/* SCP fw ALS 0x34e70..0x3502c, PS 0x35904..0x357ac: same order and values */
	static const u8 regs[][2] = {
		{ 0x4e, 0x20 }, { 0x4f, 0x3f }, { 0xa0, 0x10 }, { 0xaa, 0x0b },
		{ 0xa1, 0x0f }, { 0x4d, 0x00 },
		{ 0xdb, 0x04 },	/* cust +0x108 "agctrl_val" (0x34fde) */
		{ 0xfa, 0x01 },
	};
	u8 thd[4] = { STK_PS_HIGH >> 8, STK_PS_HIGH & 0xff, STK_PS_LOW >> 8, STK_PS_LOW & 0xff };
	struct i2c_client *c = stk->client;
	int ret, i;

	ret = stk_write(stk, 0x05, 0x7f);	/* SCP fw 0x34d98, 0x359b8 */
	if (ret)
		return ret;
	/* SCP fw 0x34dd4, 0x35980: 0x80 = 0; the firmware issues the next write without a delay */
	ret = stk_write(stk, STK_R_RESET, 0x00);
	if (ret)
		return ret;
	ret = i2c_smbus_write_i2c_block_data(c, STK_R_STATE, sizeof(burst), burst);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		ret = stk_write(stk, regs[i][0], regs[i][1]);
		if (ret)
			return ret;
	}
	/* SCP fw 0x34900 / 0x35c94: read 2 bytes at 0xe0; 0x3506a / 0x360e6: 0xe0 -> 0xf4 = 0xc0 */
	ret = stk_read16(stk, STK_R_E0);
	if (ret < 0)
		return ret;
	if ((ret >> 8) == 0xe0) {
		ret = stk_write(stk, 0xf4, 0xc0);
		if (ret)
			return ret;
	}
	/* SCP fw 0x35648-0x356a2 (PS on; also 0x35762/0x3571a at init): 0x06..0x09, psoff 0 */
	return i2c_smbus_write_i2c_block_data(c, STK_R_THDH, sizeof(thd), thd);
}

static int stk_set_state(struct stk3337 *stk, bool on)
{
	int s = i2c_smbus_read_byte_data(stk->client, STK_R_STATE);	/* SCP fw 0x34934, 0x35cc0 */

	if (s < 0)
		return s;
	if (on)	/* SCP fw 0x34d26-0x34d2a (ALS on), 0x35a94-0x35a98 (PS on) */
		s = (s & ~STK_STATE_B2) | STK_STATE_ALS | STK_STATE_PS;
	else	/* SCP fw 0x34d68 (ALS off, no PS: & ~0x06), 0x35a0e (PS off: & ~0x01) */
		s &= ~(STK_STATE_B2 | STK_STATE_ALS | STK_STATE_PS);
	return stk_write(stk, STK_R_STATE, s);
}

/* SCP fw 0x34af8-0x34c84 (stk3x3x_get_als_value), cust +0x10c = 0 */
static u32 stk_lux(u32 raw, u32 c)
{
	u32 trans, lux, idx, lo_l, lo_v, hi_l, hi_v, span, ratio;

	if (!c || raw > 45000) {	/* 0x34b32, 0x34b64-0x34b6a */
		trans = STK_TRANS_CWF;
	} else {
		ratio = raw ? (u16)(c * c / raw) : 0;	/* 0x34b6c-0x34b76 (udiv by 0 = 0) */
		if (ratio > STK_RATIO_HZ)
			trans = STK_TRANS_HZ;
		else if (ratio > STK_RATIO_A)
			trans = STK_TRANS_A;
		else if (ratio > STK_RATIO_D65)
			trans = STK_TRANS_D65;
		else
			trans = STK_TRANS_CWF;
	}
	lux = raw * STK_ALS_CALI / trans;	/* 0x34bcc-0x34bd4 */
	if (trans != 1000)			/* 0x34be4-0x34bea */
		return lux;

	for (idx = 0; idx < 15 && lux >= stk_als_level[idx]; idx++)	/* 0x34bee-0x34bfc */
		;
	hi_l = stk_als_level[idx];	/* idx 15 reads the next word, als_value[0] */
	hi_v = stk_als_value[idx];
	lo_l = idx ? stk_als_level[idx - 1] : 0;
	lo_v = idx ? stk_als_value[idx - 1] : 0;
	if ((s32)lo_l < (s32)hi_l && (s32)lo_v < (s32)hi_v) {	/* 0x34c54-0x34c74 */
		span = hi_l - lo_l;
		lo_v = (lo_v * span + ((span + 1) >> 1) + (lux - lo_l) * (hi_v - lo_v)) / span;
	}
	return (s32)lo_v < 13 ? 0 : lo_v;	/* 0x34c78-0x34c7c */
}

static int stk_read_raw(struct iio_dev *indio_dev, struct iio_chan_spec const *chan,
			int *val, int *val2, long mask)
{
	struct stk3337 *stk = iio_priv(indio_dev);
	int ret, raw, c;

	mutex_lock(&stk->lock);
	switch (chan->type) {
	case IIO_LIGHT:
		raw = stk_read16(stk, STK_R_ALS);	/* SCP fw 0x34a4c */
		ret = raw;
		if (raw < 0)
			break;
		if (mask == IIO_CHAN_INFO_RAW) {
			*val = raw;
			ret = IIO_VAL_INT;
			break;
		}
		c = stk_read16(stk, STK_R_ALS_C);	/* SCP fw 0x34974 */
		ret = c;
		if (c < 0)
			break;
		*val = stk_lux(raw, c);
		ret = IIO_VAL_INT;
		break;
	case IIO_INTENSITY:
		ret = stk_read16(stk, STK_R_ALS_C);	/* SCP fw 0x34974 */
		if (ret >= 0) {
			*val = ret;
			ret = IIO_VAL_INT;
		}
		break;
	case IIO_PROXIMITY:
		/* SCP fw polling path 0x36180 (FLAG), 0x3611c (0x11 read), 0x35ac8 */
		ret = i2c_smbus_read_byte_data(stk->client, STK_R_FLAG);
		if (ret < 0)
			break;
		raw = stk_read16(stk, STK_R_PS);
		ret = raw;
		if (raw < 0)
			break;
		/* raw < psoff -> 0 (0x35ada); psoff is 0 without SCP cali. 0x35afc: 0x04 = 0x01 */
		ret = stk_write(stk, STK_R_INT, 0x01);
		if (ret)
			break;
		*val = raw;
		ret = IIO_VAL_INT;
		break;
	default:
		ret = -EINVAL;
	}
	mutex_unlock(&stk->lock);
	return ret;
}

static const struct iio_chan_spec stk_channels[] = {
	{
		.type = IIO_LIGHT,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) | BIT(IIO_CHAN_INFO_PROCESSED),
	}, {
		.type = IIO_INTENSITY,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	}, {
		.type = IIO_PROXIMITY,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	},
};

static const struct iio_info stk_info = {
	.read_raw = stk_read_raw,
};

static void stk_off(void *data)
{
	stk_set_state(data, false);
}

static int stk_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct iio_dev *indio_dev;
	struct stk3337 *stk;
	int ret, id;

	indio_dev = devm_iio_device_alloc(dev, sizeof(*stk));
	if (!indio_dev)
		return -ENOMEM;
	stk = iio_priv(indio_dev);
	stk->client = client;
	mutex_init(&stk->lock);
	i2c_set_clientdata(client, indio_dev);

	/* SCP fw 0x347fe-0x34826: only the transfer status decides; the value is logged */
	id = i2c_smbus_read_byte_data(client, STK_R_ID);
	if (id < 0)
		return dev_err_probe(dev, id, "no answer at 0x%02x\n", client->addr);

	ret = stk_init(stk);
	if (ret)
		return dev_err_probe(dev, ret, "init failed\n");
	ret = stk_set_state(stk, true);
	if (ret)
		return dev_err_probe(dev, ret, "enable failed\n");
	ret = devm_add_action_or_reset(dev, stk_off, stk);
	if (ret)
		return ret;
	dev_info(dev, "reg 0x3e 0x%02x, ALS+PS on (polled)\n", id);

	indio_dev->name = "stk3337";
	indio_dev->info = &stk_info;
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = stk_channels;
	indio_dev->num_channels = ARRAY_SIZE(stk_channels);
	return devm_iio_device_register(dev, indio_dev);
}

static int stk_suspend(struct device *dev)
{
	return stk_set_state(iio_priv(i2c_get_clientdata(to_i2c_client(dev))), false);
}

static int stk_resume(struct device *dev)
{
	return stk_set_state(iio_priv(i2c_get_clientdata(to_i2c_client(dev))), true);
}

static DEFINE_SIMPLE_DEV_PM_OPS(stk_pm_ops, stk_suspend, stk_resume);

static const struct of_device_id stk_of_match[] = {
	{ .compatible = "x652,stk3337" },
	{ }
};
MODULE_DEVICE_TABLE(of, stk_of_match);

static const struct i2c_device_id stk_id[] = {
	{ "stk3337-x652" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, stk_id);

static struct i2c_driver stk_driver = {
	.driver = {
		.name = "stk3337-x652",
		.of_match_table = stk_of_match,
		.pm = pm_sleep_ptr(&stk_pm_ops),
	},
	.probe = stk_probe,
	.id_table = stk_id,
};
module_i2c_driver(stk_driver);

MODULE_DESCRIPTION("X652 STK3337 light/proximity (register use from the stock SCP firmware)");
MODULE_LICENSE("GPL");
