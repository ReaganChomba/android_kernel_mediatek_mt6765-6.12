// SPDX-License-Identifier: GPL-2.0
/*
 * X652 fingerprint stage 1: is the Sunwave sensor on SPI0 and does it answer the first
 * 4.9 identify command? Normal world only; no TEE, no IRQ, no misc device, no input.
 *
 * Binds the stock spi0 child "sunwave-fp" (overlay fragment@2, 8 MHz node) and takes the
 * reset/irq pinctrl states from the stock "mediatek,mt6753-fingerprint" node under odm, as
 * 4.9 does (x652_sunwave.c:315-340). Nothing is switched at probe. Writing 1 to the sysfs
 * file "identify" runs the 4.9 steps up to and including the first identify transfer:
 *   1. pinctrl "fingerprint_pin_irq" (GPIO8 input, no pull)       x652_sunwave.c:341
 *   2. SPI mode 0, 8 bits, max 1 MHz, spi_setup()                x652_sunwave.c:310,344-347
 *   3. power: none; 4.9 sf_ctl_device_power is a no-op            x652_sunwave.c:350
 *   4. reset: high, 1 ms, low, 10 ms, high (GPIO24)              x652_sunwave.c:66-79,351
 *   5. SPI clock on: 4.9 calls mt_spi_enable_master_clk()        x652_sunwave.c:55-64,354
 *      6.12: the SPI core resumes the controller for the transfer (auto_runtime_pm,
 *      spi-mt65xx.c:1794); its runtime resume enables the same spi_clk
 *      (spi-mt65xx.c:2093-2096, cf. mt_spi_enable_master_clk at :2173-2184). MT6765 has
 *      no infra request (mt6765_compat, spi-mt65xx.c:315-321).
 *   6. 10 ms                                                     x652_sunwave.c:136
 *   7. one full-duplex transfer: tx a0 5f 00 00 00 00, 6 bytes, 1 MHz, 8 bits
 *                                                                x652_sunwave.c:118-152
 *   8. match: rx[2..5] == "SunW"                                  x652_sunwave.c:155
 * 4.9 then retries and tries four more commands (x652_sunwave.c:137-165); that is not done
 * here. Reset is left high, as 4.9 leaves it after probe (x652_sunwave.c:78, 408-409).
 * Result: kernel log line "x652-fp: rx ... SunW match|no match" and sysfs "result".
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>
#include <linux/string.h>

#define X652_FP_SPEED	1000000	/* x652_sunwave.c:310 */
#define X652_FP_LEN	6	/* x652_sunwave.c:125, first entry */

static const u8 x652_fp_cmd[X652_FP_LEN] = { 0xa0, 0x5f };	/* x652_sunwave.c:119 */

struct x652_fp {
	struct spi_device *spi;
	struct platform_device *board;
	struct pinctrl *pins;
	struct pinctrl_state *reset_high, *reset_low, *irq_state;
	struct mutex lock;
	char result[96];
};

static int x652_fp_select(struct x652_fp *fp, struct pinctrl_state *st, const char *name)
{
	int ret = pinctrl_select_state(fp->pins, st);

	if (ret)
		dev_err(&fp->spi->dev, "pinctrl state %s: %d\n", name, ret);
	return ret;
}

/* x652_sf_reset(), x652_sunwave.c:66-79 */
static int x652_fp_reset(struct x652_fp *fp)
{
	int ret = x652_fp_select(fp, fp->reset_high, "fingerprint_reset_high");

	if (ret)
		return ret;
	msleep(1);
	ret = x652_fp_select(fp, fp->reset_low, "fingerprint_reset_low");
	if (ret)
		return ret;
	msleep(10);
	return x652_fp_select(fp, fp->reset_high, "fingerprint_reset_high");
}

static void x652_fp_identify(struct x652_fp *fp)
{
	struct spi_device *spi = fp->spi;
	struct spi_transfer xfer = {
		.len = X652_FP_LEN, .speed_hz = X652_FP_SPEED, .bits_per_word = 8,
	};
	u8 *tx, *rx;
	bool match;
	int ret;

	/* DMA-safe, zeroed as in 4.9 (kzalloc 16, x652_sunwave.c:130-131, 148-149) */
	tx = kzalloc(16, GFP_KERNEL);
	rx = kzalloc(16, GFP_KERNEL);
	if (!tx || !rx) {
		ret = -ENOMEM;
		goto fail;
	}
	memcpy(tx, x652_fp_cmd, sizeof(x652_fp_cmd));
	xfer.tx_buf = tx;
	xfer.rx_buf = rx;

	ret = x652_fp_select(fp, fp->irq_state, "fingerprint_pin_irq");
	if (ret)
		goto fail;
	spi->mode = SPI_MODE_0;
	spi->bits_per_word = 8;
	spi->max_speed_hz = X652_FP_SPEED;
	ret = spi_setup(spi);
	if (ret) {
		dev_err(&spi->dev, "spi_setup: %d\n", ret);
		goto fail;
	}
	ret = x652_fp_reset(fp);
	if (ret)
		goto fail;
	msleep(10);
	ret = spi_sync_transfer(spi, &xfer, 1);
	if (ret) {
		dev_err(&spi->dev, "identify transfer: %d\n", ret);
		goto fail;
	}
	match = !memcmp(rx + 2, "SunW", 4);
	snprintf(fp->result, sizeof(fp->result), "rx %6ph %s\n", rx, match ? "SunW match" : "no match");
	dev_info(&spi->dev, "x652-fp: tx %6ph rx %6ph at %u Hz: %s\n", tx, rx, X652_FP_SPEED,
		 match ? "SunW match" : "no match");
	goto out;
fail:
	snprintf(fp->result, sizeof(fp->result), "error %d\n", ret);
	dev_info(&spi->dev, "x652-fp: identify not done: %d\n", ret);
out:
	kfree(tx);
	kfree(rx);
}

static ssize_t identify_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t n)
{
	struct x652_fp *fp = dev_get_drvdata(dev);

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&fp->lock);
	x652_fp_identify(fp);
	mutex_unlock(&fp->lock);
	return n;
}
static DEVICE_ATTR_WO(identify);

static ssize_t result_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct x652_fp *fp = dev_get_drvdata(dev);
	ssize_t n;

	mutex_lock(&fp->lock);
	n = sysfs_emit(buf, "%s", fp->result[0] ? fp->result : "not run\n");
	mutex_unlock(&fp->lock);
	return n;
}
static DEVICE_ATTR_RO(result);

static struct attribute *x652_fp_attrs[] = { &dev_attr_identify.attr, &dev_attr_result.attr, NULL };
ATTRIBUTE_GROUPS(x652_fp);

static void x652_fp_put_pins(void *pins)
{
	pinctrl_put(pins);
}

static void x652_fp_put_board(void *board)
{
	put_device(&((struct platform_device *)board)->dev);
}

static int x652_fp_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct device_node *np;
	struct x652_fp *fp;
	int ret;

	fp = devm_kzalloc(dev, sizeof(*fp), GFP_KERNEL);
	if (!fp)
		return -ENOMEM;
	fp->spi = spi;
	mutex_init(&fp->lock);

	/* x652_sunwave.c:315-325 */
	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6753-fingerprint");
	if (!np)
		return dev_err_probe(dev, -ENODEV, "no mediatek,mt6753-fingerprint node\n");
	fp->board = of_find_device_by_node(np);
	of_node_put(np);
	if (!fp->board)
		return dev_err_probe(dev, -EPROBE_DEFER, "fingerprint board device not yet created\n");
	ret = devm_add_action_or_reset(dev, x652_fp_put_board, fp->board);
	if (ret)
		return ret;

	/* x652_sunwave.c:328-340. No irq_of_parse_and_map(): mapping sets the trigger type. */
	fp->pins = pinctrl_get(&fp->board->dev);
	if (IS_ERR(fp->pins))
		return dev_err_probe(dev, PTR_ERR(fp->pins), "pinctrl\n");
	ret = devm_add_action_or_reset(dev, x652_fp_put_pins, fp->pins);
	if (ret)
		return ret;
	fp->reset_high = pinctrl_lookup_state(fp->pins, "fingerprint_reset_high");
	fp->reset_low = pinctrl_lookup_state(fp->pins, "fingerprint_reset_low");
	fp->irq_state = pinctrl_lookup_state(fp->pins, "fingerprint_pin_irq");
	if (IS_ERR(fp->reset_high) || IS_ERR(fp->reset_low) || IS_ERR(fp->irq_state))
		return dev_err_probe(dev, -EINVAL, "fingerprint pinctrl states missing\n");

	spi_set_drvdata(spi, fp);
	dev_info(dev, "ready; write 1 to identify to reset the sensor and send the first 4.9 identify command\n");
	return 0;
}

static const struct of_device_id x652_fp_of_match[] = {
	{ .compatible = "sunwave-fp" },	/* stock overlay fragment@2 */
	{ }
};
MODULE_DEVICE_TABLE(of, x652_fp_of_match);

static const struct spi_device_id x652_fp_spi_id[] = {
	{ "sunwave-fp" },
	{ }
};
MODULE_DEVICE_TABLE(spi, x652_fp_spi_id);

static struct spi_driver x652_fp_driver = {
	.driver = {
		.name = "x652-fp-probe",
		.of_match_table = x652_fp_of_match,
		.dev_groups = x652_fp_groups,
	},
	.id_table = x652_fp_spi_id,
	.probe = x652_fp_probe,
};
module_spi_driver(x652_fp_driver);

MODULE_DESCRIPTION("X652 Sunwave fingerprint stage 1: reset and first identify transfer");
MODULE_LICENSE("GPL");
