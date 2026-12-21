// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 power key on the MT6357 PMIC, and the PMIC's hold-to-reset setting.
 *
 * Neither available driver fits. The ACK mtk-pmic-keys driver writes the hold-to-reset
 * fields of older PMICs: on MT6357 that clears PWRKEY_RST_EN, so a hung phone could no
 * longer be restarted with the power key. The donor driver needs an Oplus module.
 *
 * As on 4.9, the press and release interrupts give the state, so a short press is never
 * lost. The volume keys are on the SoC keypad (mtk-kpd); the PMIC home key is not used.
 */
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/mfd/mt6357/registers.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeirq.h>
#include <linux/pm_wakeup.h>
#include <linux/regmap.h>

/* Order of the interrupts in the MFD cell mt6357-keys. */
#define IRQ_PRESS	0
#define IRQ_RELEASE	2

/* MT6357_TOP_RST_MISC; the same fields in the 4.9 and 6.12 register headers. */
#define HOMEKEY_RST_EN	BIT(8)
#define PWRKEY_RST_EN	BIT(9)
#define PWRKEY_RST_TD	GENMASK(13, 12)

struct pwrkey {
	struct input_dev *input;
	unsigned int code;
	int irq[2];
};

static irqreturn_t pwrkey_irq(int irq, void *data)
{
	struct pwrkey *key = data;
	bool pressed = irq == key->irq[0];

	if (pressed)
		pm_wakeup_event(key->input->dev.parent, 500);
	input_report_key(key->input, key->code, pressed);
	input_sync(key->input);
	return IRQ_HANDLED;
}

static int pwrkey_probe(struct platform_device *pdev)
{
	struct mt6397_chip *chip = dev_get_drvdata(pdev->dev.parent);
	static const unsigned int index[2] = { IRQ_PRESS, IRQ_RELEASE };
	struct device *dev = &pdev->dev;
	struct device_node *child;
	struct pwrkey *key;
	u32 mode = 0;
	int i, ret;

	if (!chip || !chip->regmap)
		return dev_err_probe(dev, -ENODEV, "no PMIC register map\n");
	key = devm_kzalloc(dev, sizeof(*key), GFP_KERNEL);
	if (!key)
		return -ENOMEM;

	child = of_get_child_by_name(dev->of_node, "power");
	ret = of_property_read_u32(child, "linux,keycodes", &key->code);
	of_node_put(child);
	if (ret)
		return dev_err_probe(dev, ret, "no key code\n");

	key->input = devm_input_allocate_device(dev);
	if (!key->input)
		return -ENOMEM;
	key->input->name = "mtk-pmic-keys";
	key->input->id.bustype = BUS_HOST;
	input_set_capability(key->input, EV_KEY, key->code);
	ret = input_register_device(key->input);
	if (ret)
		return ret;

	device_init_wakeup(dev, true);
	for (i = 0; i < 2; i++) {
		key->irq[i] = platform_get_irq(pdev, index[i]);
		if (key->irq[i] < 0)
			return key->irq[i];
	}
	for (i = 0; i < 2; i++) {
		ret = devm_request_threaded_irq(dev, key->irq[i], NULL, pwrkey_irq,
						IRQF_ONESHOT | IRQF_TRIGGER_HIGH, "pwrkey", key);
		if (ret)
			return dev_err_probe(dev, ret, "interrupt %d\n", key->irq[i]);
	}

	ret = dev_pm_set_wake_irq(dev, key->irq[0]);
	if (ret)
		dev_warn(dev, "cannot wake the phone: %d\n", ret);

	/* 4.9: reset after the shortest hold time, power key alone. */
	of_property_read_u32(dev->of_node, "mediatek,long-press-mode", &mode);
	if (mode == 1) {
		ret = regmap_update_bits(chip->regmap, MT6357_TOP_RST_MISC,
					 PWRKEY_RST_EN | HOMEKEY_RST_EN | PWRKEY_RST_TD, PWRKEY_RST_EN);
		if (ret)
			return dev_err_probe(dev, ret, "hold-to-reset\n");
	}
	dev_info(dev, "power key ready, hold-to-reset %s\n", mode == 1 ? "on" : "unchanged");
	return 0;
}

static const struct of_device_id pwrkey_of_match[] = {
	{ .compatible = "mediatek,mt6357-keys" },
	{ }
};
MODULE_DEVICE_TABLE(of, pwrkey_of_match);

static struct platform_driver pwrkey_driver = {
	.driver = {
		.name = "mt6357-pwrkey-x652",
		.of_match_table = pwrkey_of_match,
	},
	.probe = pwrkey_probe,
};
module_platform_driver(pwrkey_driver);

MODULE_DESCRIPTION("X652 MT6357 power key");
MODULE_LICENSE("GPL");
