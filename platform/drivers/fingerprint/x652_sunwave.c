// SPDX-License-Identifier: GPL-2.0
/* Native compatibility binding of X652 sf_probe/sf_ctl_ioctl.
 * Secure fingerprint messages remain owned by Microtrust teei_fp.
 * IDA evidence and intentional teardown adaptations are recorded in
 * recovered_fingerprint/native_compatibility.md in the workspace.
 *
 * X652 6.12 port of 4.9 drivers/input/fingerprint/sunwave/x652_sunwave.c
 * (01af30d8e); behaviour unchanged except for these API changes:
 *  - mt_spi_{en,dis}able_master_clk(): exported by the 6.12 spi-mt65xx module with
 *    the 4.9 meaning (clk_prepare_enable/clk_disable_unprepare of the controller's
 *    spi_clk, kernel_device_modules-6.12 drivers/spi/spi-mt65xx.c:2164-2185).
 *  - wakeup source: struct wakeup_source is no longer embeddable; registered with
 *    wakeup_source_register() under the same name "sf_wakelock".
 *  - fb notifier (SCREEN_STATUS uevents): only built with CONFIG_FB; the 6.12
 *    config has no CONFIG_FB (DRM only), so those two uevents are not sent.
 *  - proc_ops for /proc/rlkdevinfo, no_llseek dropped (nonseekable_open() stays),
 *    spi remove() returns void.
 */
#include <linux/module.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/mutex.h>
#include <linux/spi/spi.h>
#include <linux/input.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>	/* X652 6.12: 4.9 got it via of_platform.h */
#include <linux/pinctrl/consumer.h>
#include <linux/interrupt.h>
#include <linux/pm_wakeup.h>
#include <linux/workqueue.h>
#include <linux/fb.h>
#include <linux/delay.h>
#include <linux/kref.h>
#include <linux/slab.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>

/* Exported by the selected drivers/spi/spi-mt65xx-dev.c. */
extern void mt_spi_enable_master_clk(struct spi_device *spi);
extern void mt_spi_disable_master_clk(struct spi_device *spi);

struct x652_sf {
	struct spi_device *spi;
	struct miscdevice misc;
	struct input_dev *input;
	struct pinctrl *pins;
	struct pinctrl_state *reset_high, *reset_low, *irq_state;
	struct platform_device *board;
	struct mutex lock;
	struct kref refs;
	struct work_struct irq_work;
	struct notifier_block fb;
	struct wakeup_source *wake;
	unsigned int speed;
	int irq;
	bool clock_on, removed, irq_wake;
};

static const unsigned short x652_sf_keys[] = {
	0x66, 0x8b, 0x9e, 0x57, 0x1c, 0x67, 0x69, 0x6a, 0x6c, 0x8f
};

static void x652_sf_clock(struct x652_sf *sf, bool enable)
{
	if (enable == sf->clock_on)
		return;
	if (enable)
		mt_spi_enable_master_clk(sf->spi);
	else
		mt_spi_disable_master_clk(sf->spi);
	sf->clock_on = enable;
}

static int x652_sf_reset(struct x652_sf *sf)
{
	int ret;

	ret = pinctrl_select_state(sf->pins, sf->reset_high);
	if (ret)
		return ret;
	msleep(1);
	ret = pinctrl_select_state(sf->pins, sf->reset_low);
	if (ret)
		return ret;
	msleep(10);
	return pinctrl_select_state(sf->pins, sf->reset_high);
}

static void x652_sf_irq_work(struct work_struct *work)
{
	struct x652_sf *sf = container_of(work, struct x652_sf, irq_work);
	char *env[] = { "SPI_STATE=finger", NULL };

	if (!READ_ONCE(sf->removed))
		kobject_uevent_env(&sf->misc.this_device->kobj, KOBJ_CHANGE, env);
}

static irqreturn_t x652_sf_irq(int irq, void *data)
{
	struct x652_sf *sf = data;

	schedule_work(&sf->irq_work);
	__pm_wakeup_event(sf->wake, 5000);
	return IRQ_HANDLED;
}

#if IS_ENABLED(CONFIG_FB)
static int x652_sf_fb(struct notifier_block *nb, unsigned long event, void *data)
{
	struct x652_sf *sf = container_of(nb, struct x652_sf, fb);
	struct fb_event *fb = data;
	char *env_on[] = { "SCREEN_STATUS=ON", NULL };
	char *env_off[] = { "SCREEN_STATUS=OFF", NULL };
	int blank;

	if (event != FB_EVENT_BLANK || !fb || !fb->data)
		return NOTIFY_DONE;
	blank = *(int *)fb->data;
	if (blank == FB_BLANK_UNBLANK || blank == FB_BLANK_POWERDOWN)
		kobject_uevent_env(&sf->misc.this_device->kobj, KOBJ_CHANGE,
			blank == FB_BLANK_UNBLANK ? env_on : env_off);
	return NOTIFY_OK;
}
#endif

static int x652_sf_identify(struct x652_sf *sf)
{
	static const u8 commands[][10] = {
		{ 0xa0, 0x5f },
		{ 0x60, 0x9f, 0x28, 0x02 },
		{ 0x60, 0x28, 0x02 },
		{ 0x1c, 0x1c, 0x1c },
		{ 0x96, 0x69, 0, 0, 0x1e, 0, 0x02 },
	};
	static const u8 lengths[] = { 6, 7, 6, 3, 10 };
	u8 *tx, *rx;
	unsigned int retry, stage;
	int ret = -ENODEV;

	tx = kzalloc(16, GFP_KERNEL);
	rx = kzalloc(16, GFP_KERNEL);
	if (!tx || !rx) {
		ret = -ENOMEM;
		goto out;
	}
	msleep(10);
	for (retry = 0; retry < 4; retry++) {
		for (stage = 0; stage < ARRAY_SIZE(commands); stage++) {
			struct spi_transfer transfer = {
				.tx_buf = tx, .rx_buf = rx,
				.len = lengths[stage], .speed_hz = sf->speed,
				.bits_per_word = 8,
			};
			struct spi_message message;

			if (stage == 3)
				msleep(200);
			memcpy(tx, commands[stage], 10);
			memset(rx, 0, 16);
			spi_message_init(&message);
			spi_message_add_tail(&transfer, &message);
			ret = spi_sync(sf->spi, &message);
			if (ret)
				break;
			if ((stage == 0 && !memcmp(rx + 2, "SunW", 4)) ||
			    (stage == 1 && rx[5] == 0x82) ||
			    (stage == 2 && rx[4] == 0x82) ||
			    (stage == 4 && (rx[8] == 0xfa || rx[9] == 0xfa))) {
				ret = 0;
				goto out;
			}
			if (stage == 3)
				msleep(5);
		}
	}
	ret = -ENODEV;
out:
	kfree(tx);
	kfree(rx);
	return ret;
}

static void x652_sf_free(struct kref *refs)
{
	struct x652_sf *sf = container_of(refs, struct x652_sf, refs);

	put_device(&sf->spi->dev);
	kfree(sf);
}

static int x652_sf_open(struct inode *inode, struct file *file)
{
	struct x652_sf *sf = container_of(file->private_data,
					struct x652_sf, misc);

	mutex_lock(&sf->lock);
	if (sf->removed) {
		mutex_unlock(&sf->lock);
		return -ENODEV;
	}
	kref_get(&sf->refs);
	file->private_data = sf;
	mutex_unlock(&sf->lock);
	return nonseekable_open(inode, file);
}

static int x652_sf_release(struct inode *inode, struct file *file)
{
	struct x652_sf *sf = file->private_data;

	kref_put(&sf->refs, x652_sf_free);
	return 0;
}

static long x652_sf_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct x652_sf *sf = file->private_data;
	void __user *user = (void __user *)arg;
	u32 key[2], zero = 0;
	char version[32] = "v2.2.26-2018-06-19";
	long ret = 0;

	mutex_lock(&sf->lock);
	if (sf->removed) {
		ret = -ENODEV;
		goto out;
	}
	switch (cmd) {
	case 0x7300: case 0x7301: case 0x7303: case 0x7304:
	case 0x7307: case 0x7308: case 0x7321:
	case 0xc008730a: case 0x80046b04:
		/* Verified no-operation cases in the production ioctl switch. */
		break;
	case 0x6b05: case 0x7302:
		ret = x652_sf_reset(sf);
		break;
	case 0x7305:
		x652_sf_clock(sf, true);
		break;
	case 0x7306:
		x652_sf_clock(sf, false);
		break;
	case 0x730b: case 0x40046b04:
		sf->speed = (u32)arg;
		break;
	case 0x730d: case 0x40046b11:
		ret = put_user(zero, (u32 __user *)user) ? -EFAULT : 0;
		break;
	case 0x80087320:
		ret = copy_to_user(user, version, sizeof(version)) ? -EFAULT : 0;
		break;
	case 0x40087309:
		if (copy_from_user(key, user, sizeof(key))) {
			ret = -EFAULT;
			break;
		}
		input_report_key(sf->input,
			key[0] >= 1 && key[0] <= ARRAY_SIZE(x652_sf_keys) ?
			x652_sf_keys[key[0] - 1] : KEY_UNKNOWN, !!key[1]);
		input_sync(sf->input);
		break;
	case 0x7330: case 0x7331:
		/* Stock BUG paths are unsupported instead of panicking the kernel. */
		ret = -EOPNOTSUPP;
		break;
	default:
		ret = -EINVAL;
	}
out:
	mutex_unlock(&sf->lock);
	return ret;
}

static const struct file_operations x652_sf_fops = {
	.owner = THIS_MODULE,
	.open = x652_sf_open,
	.release = x652_sf_release,
	.unlocked_ioctl = x652_sf_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = x652_sf_ioctl,
#endif
};

/*
 * The stock fingerprint HAL service picks its vendor module from this file and
 * gives up without it. Stock publishes more device details here; only the line
 * that the HAL needs is provided.
 */
static int x652_sf_devinfo_show(struct seq_file *m, void *unused)
{
	seq_puts(m, "[FINGERPRINT=sunwave_tee]\n");
	return 0;
}

static int x652_sf_devinfo_open(struct inode *inode, struct file *file)
{
	return single_open(file, x652_sf_devinfo_show, NULL);
}

static const struct proc_ops x652_sf_devinfo_fops = {
	.proc_open = x652_sf_devinfo_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int x652_sf_probe(struct spi_device *spi)
{
	struct x652_sf *sf;
	struct device_node *np;
	unsigned int i;
	int ret;

	sf = kzalloc(sizeof(*sf), GFP_KERNEL);
	if (!sf)
		return -ENOMEM;
	sf->spi = spi;
	sf->speed = 1000000;
	get_device(&spi->dev);
	kref_init(&sf->refs);
	mutex_init(&sf->lock);
	INIT_WORK(&sf->irq_work, x652_sf_irq_work);
	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6753-fingerprint");
	if (!np) {
		ret = -ENODEV;
		goto fail;
	}
	sf->board = of_find_device_by_node(np);
	if (!sf->board) {
		of_node_put(np);
		ret = -EPROBE_DEFER;
		goto fail;
	}
	sf->irq = irq_of_parse_and_map(np, 0);
	of_node_put(np);
	sf->pins = pinctrl_get(&sf->board->dev);
	if (IS_ERR(sf->pins)) {
		ret = PTR_ERR(sf->pins);
		goto fail_board;
	}
	sf->reset_high = pinctrl_lookup_state(sf->pins, "fingerprint_reset_high");
	sf->reset_low = pinctrl_lookup_state(sf->pins, "fingerprint_reset_low");
	sf->irq_state = pinctrl_lookup_state(sf->pins, "fingerprint_pin_irq");
	if (IS_ERR(sf->reset_high) || IS_ERR(sf->reset_low) ||
	    IS_ERR(sf->irq_state) || !sf->irq) {
		ret = -EINVAL;
		goto fail_pins;
	}
	ret = pinctrl_select_state(sf->pins, sf->irq_state);
	if (ret)
		goto fail_pins;
	spi->mode = SPI_MODE_0;
	spi->bits_per_word = 8;
	spi->max_speed_hz = sf->speed;
	ret = spi_setup(spi);
	if (ret)
		goto fail_pins;
	/* sf_ctl_device_power is an observed no-op; no regulator is invented. */
	ret = x652_sf_reset(sf);
	if (ret)
		goto fail_pins;
	x652_sf_clock(sf, true);
	ret = x652_sf_identify(sf);
	x652_sf_clock(sf, false);
	if (ret)
		goto fail_pins;
	sf->input = input_allocate_device();
	if (!sf->input) {
		ret = -ENOMEM;
		goto fail_pins;
	}
	sf->input->name = "sf-keys";
	for (i = 0; i < ARRAY_SIZE(x652_sf_keys); i++)
		input_set_capability(sf->input, EV_KEY, x652_sf_keys[i]);
	input_set_capability(sf->input, EV_KEY, KEY_UNKNOWN);
	ret = input_register_device(sf->input);
	if (ret) {
		input_free_device(sf->input);
		goto fail_pins;
	}
	sf->misc.minor = MISC_DYNAMIC_MINOR;
	sf->misc.name = "sunwave_fp";
	sf->misc.fops = &x652_sf_fops;
	sf->misc.parent = &spi->dev;
	ret = misc_register(&sf->misc);
	if (ret)
		goto fail_input;
	sf->wake = wakeup_source_register(&spi->dev, "sf_wakelock");
	if (!sf->wake) {
		ret = -ENOMEM;
		goto fail_misc_only;
	}
	ret = request_threaded_irq(sf->irq, x652_sf_irq, NULL,
				  IRQF_TRIGGER_FALLING, "sf_irq", sf);
	if (ret)
		goto fail_misc;
	sf->irq_wake = !irq_set_irq_wake(sf->irq, 1);
#if IS_ENABLED(CONFIG_FB)
	sf->fb.notifier_call = x652_sf_fb;
	ret = fb_register_client(&sf->fb);
	if (ret)
		goto fail_irq;
#endif
	spi_set_drvdata(spi, sf);
	if (!proc_create("rlkdevinfo", 0444, NULL, &x652_sf_devinfo_fops))
		dev_warn(&spi->dev, "cannot create /proc/rlkdevinfo\n");
	dev_info(&spi->dev, "X652 Sunwave accepted; /dev/sunwave_fp ready\n");
	return 0;
#if IS_ENABLED(CONFIG_FB)
fail_irq:
	if (sf->irq_wake)
		irq_set_irq_wake(sf->irq, 0);
	free_irq(sf->irq, sf);
	cancel_work_sync(&sf->irq_work);
#endif
fail_misc:
	wakeup_source_unregister(sf->wake);
fail_misc_only:
	mutex_lock(&sf->lock);
	sf->removed = true;
	mutex_unlock(&sf->lock);
	misc_deregister(&sf->misc);
fail_input:
	input_unregister_device(sf->input);
fail_pins:
	pinctrl_put(sf->pins);
fail_board:
	if (sf->irq)
		irq_dispose_mapping(sf->irq);
	put_device(&sf->board->dev);
fail:
	kref_put(&sf->refs, x652_sf_free);
	return ret;
}

static void x652_sf_remove(struct spi_device *spi)
{
	struct x652_sf *sf = spi_get_drvdata(spi);

	remove_proc_entry("rlkdevinfo", NULL);
	mutex_lock(&sf->lock);
	sf->removed = true;
	x652_sf_clock(sf, false);
	mutex_unlock(&sf->lock);
#if IS_ENABLED(CONFIG_FB)
	fb_unregister_client(&sf->fb);
#endif
	if (sf->irq_wake)
		irq_set_irq_wake(sf->irq, 0);
	free_irq(sf->irq, sf);
	cancel_work_sync(&sf->irq_work);
	/* Event producers must be drained before misc.this_device is released. */
	misc_deregister(&sf->misc);
	wakeup_source_unregister(sf->wake);
	input_unregister_device(sf->input);
	pinctrl_put(sf->pins);
	irq_dispose_mapping(sf->irq);
	put_device(&sf->board->dev);
	spi_set_drvdata(spi, NULL);
	kref_put(&sf->refs, x652_sf_free);
}

static const struct of_device_id x652_sf_match[] = {
	{ .compatible = "sunwave-fp" }, { }
};
MODULE_DEVICE_TABLE(of, x652_sf_match);
static struct spi_driver x652_sf_driver = {
	.driver = { .name = "sunwave-fp", .of_match_table = x652_sf_match },
	.probe = x652_sf_probe,
	.remove = x652_sf_remove,
};
module_spi_driver(x652_sf_driver);
MODULE_DESCRIPTION("X652 Sunwave fingerprint native compatibility driver");
MODULE_LICENSE("GPL v2");
