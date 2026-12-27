// SPDX-License-Identifier: GPL-2.0
/*
 * X652 FT8006P touch controller (no flash, SPI).
 *
 * Protocol, timing and register use come from the X652 4.9 driver
 * drivers/input/touchscreen/mediatek/ft8006p_no_flash/fts_x652.c, which was
 * reconstructed from the stock kernel and works on the phone. That driver used the
 * MediaTek touch framework; this one is a plain SPI input driver.
 *
 * The chip has no flash: it starts in its boot ROM and needs its firmware file at
 * every start. The file is proprietary and is not part of this tree.
 *
 * Panel power: the FT8006P is one chip for screen and touch. When x652-display powers
 * the panel off and on (its panel_power parameter), it toggles the touch reset as the
 * 4.9 panel driver does and tells this driver before and after (x652-panel-client.h).
 * As 4.9 fts_x652.c: suspend after the panel is off (register 0xa5 = 3), and on resume
 * wait for the chip ID (no firmware reload; only if the chip does not answer is the
 * firmware started again). Nothing here uses SPI or the reset while the panel is off.
 * Both drivers request the reset line non-exclusively.
 *
 * LCD bias power cycle: as 4.9 x652_fts_esd_work, when register 0xc8 reads 1 at a
 * check, the display driver cycles the bias enables (x652_panel_bias_cycle) and the
 * chip gets register 0xc9 = 1.
 *
 * Left out: the wake gestures (bias kept on).
 */
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/property.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>
#include <linux/workqueue.h>

#include "x652-panel-client.h"

#define FTS_MAX_POINTS		5
#define FTS_REPORT_LEN		91
#define FTS_SPI_MAX_HZ		6000000
#define FTS_IDLE_TRIES		350
#define FTS_IDLE_DELAY_US	150
#define FTS_FW_MAX		0x20000
#define FTS_FW_MIN		288
#define FTS_CHUNK		32752
#define FTS_BUF_LEN		(FTS_CHUNK + 8)
#define FTS_CHECK_PERIOD	(8 * HZ)
#define FTS_FW_ATTEMPTS		5
#define FTS_CHIP_ID		0x86

struct fts {
	struct spi_device *spi;
	struct input_dev *input;
	struct gpio_desc *reset;
	struct workqueue_struct *wq;
	struct delayed_work check_work;
	struct work_struct fw_work;
	struct mutex lock;	/* the bus buffers, the chip and the state below */
	const char *fw_name;
	u8 *tx, *rx;		/* DMA-safe, FTS_BUF_LEN each */
	u8 *packet;		/* one firmware chunk with its command */
	u8 report[FTS_REPORT_LEN];
	bool fw_running;
	bool fw_recovery;
	bool fw_missing;
	unsigned int bias_cycles;	/* LCD bias power cycles the chip asked for */
	bool paused;		/* the panel is being powered off or is off */
	struct notifier_block panel_nb;
	unsigned int fw_failures;
	u8 flow_last;
	u8 flow_same;
};

static u16 fts_crc(const u8 *data, size_t len)
{
	u16 crc = 0xffff;
	unsigned int bit;

	while (len--) {
		crc ^= *data++;
		for (bit = 0; bit < 8; bit++)
			crc = (crc & 1) ? (crc >> 1) ^ 0x8408 : crc >> 1;
	}
	return crc;
}

/* The chip's check over its loaded firmware: 16-bit words, starting from zero. */
static u16 fts_pram_ecc(const u8 *fw, unsigned int len)
{
	u16 ecc = 0;
	unsigned int i, bit;

	for (i = 0; i < len; i += 2) {
		ecc ^= (fw[i] << 8) | fw[i + 1];
		for (bit = 0; bit < 16; bit++)
			ecc = (ecc & 1) ? (ecc >> 1) ^ 0x8408 : ecc >> 1;
	}
	return ecc;
}

/* Byte 0, a 30 us gap, then everything from byte 4 on, in one chip select. */
static int fts_xfer(struct fts *ts, size_t len)
{
	struct spi_transfer xfer[2] = { };
	struct spi_message msg;
	int ret;

	xfer[0].tx_buf = ts->tx;
	xfer[0].len = 1;
	xfer[0].delay.value = 30;
	xfer[0].delay.unit = SPI_DELAY_UNIT_USECS;
	xfer[1].tx_buf = ts->tx + 4;
	xfer[1].rx_buf = ts->rx + 4;
	xfer[1].len = len - 4;
	spi_message_init(&msg);
	spi_message_add_tail(&xfer[0], &msg);
	spi_message_add_tail(&xfer[1], &msg);
	ret = spi_sync(ts->spi, &msg);
	if (!ret)
		udelay(150);
	return ret;
}

static int fts_wait_idle(struct fts *ts, bool running)
{
	u8 want = running ? 0x11 : 0x01;
	int i;

	for (i = 0; i < FTS_IDLE_TRIES; i++) {
		udelay(FTS_IDLE_DELAY_US);
		memset(ts->tx, 0, 5);
		ts->tx[0] = 0x05;
		if (!fts_xfer(ts, 5) && (ts->rx[4] & 0xb1) == want)
			return 0;
	}
	return -EIO;
}

static int fts_cmd(struct fts *ts, bool read, const u8 *cmd, size_t len,
		   size_t payload, bool running)
{
	size_t extra = running && (read || payload) ? 2 : 0;
	int ret;

	if (len + extra > 11)
		return -EINVAL;
	ret = fts_wait_idle(ts, running);
	if (ret)
		return ret;
	memset(ts->tx, 0, 16);
	ts->tx[0] = 0xc0;
	ts->tx[4] = (read ? 0xa0 : 0x00) | (len + extra);
	memcpy(ts->tx + 5, cmd, len);
	if (extra) {
		ts->tx[5 + len] = payload >> 8;
		ts->tx[6 + len] = payload;
	}
	return fts_xfer(ts, len + extra + 5);
}

static int fts_read(struct fts *ts, u8 cmd, u8 *data, size_t len, bool running)
{
	int ret;

	ret = fts_cmd(ts, true, &cmd, 1, len, running);
	if (!ret)
		ret = fts_wait_idle(ts, running);
	if (ret)
		return ret;
	memset(ts->tx, 0, len + 6);
	ts->tx[0] = 0x3f;
	ret = fts_xfer(ts, len + 6);
	if (ret)
		return ret;
	memcpy(data, ts->rx + 4, len);
	if (fts_crc(data, len) != (ts->rx[4 + len] | (ts->rx[5 + len] << 8)))
		return -EIO;
	return 0;
}

/* cmdlen bytes of buf are the command, the rest is its data. */
static int fts_write(struct fts *ts, const u8 *buf, size_t cmdlen, size_t len, bool running)
{
	size_t payload = len - cmdlen;
	int ret;

	ret = fts_cmd(ts, false, buf, cmdlen, payload, running);
	if (ret || !payload)
		return ret;
	ret = fts_wait_idle(ts, running);
	if (ret)
		return ret;
	memset(ts->tx, 0, 4);
	ts->tx[0] = 0x3f;
	memcpy(ts->tx + 4, buf + cmdlen, payload);
	return fts_xfer(ts, payload + 4);
}

static int fts_read_reg(struct fts *ts, u8 reg, u8 *value)
{
	return fts_read(ts, reg, value, 1, ts->fw_running);
}

static void fts_reset(struct fts *ts)
{
	gpiod_set_value_cansleep(ts->reset, 1);
	msleep(5);
	gpiod_set_value_cansleep(ts->reset, 0);
}

static int fts_wait_valid(struct fts *ts)
{
	u8 id = 0;
	int i;

	for (i = 0; i < 5; i++) {
		if (!fts_read_reg(ts, 0xa3, &id) && id == FTS_CHIP_ID)
			return 0;
		msleep(200);
	}
	return -EIO;
}

static int fts_identify(struct fts *ts)
{
	static const u8 start[] = { 0x55, 0xaa };
	u8 id[2] = { };
	int i, ret = -EIO;

	for (i = 0; i < 3; i++) {
		fts_reset(ts);
		mdelay(8);	/* the boot ROM listens for a short time: do not sleep */
		ret = fts_write(ts, start, 1, sizeof(start), false);
		if (ret)
			continue;
		usleep_range(10000, 12000);
		ret = fts_read(ts, 0x90, id, sizeof(id), false);
		if (!ret && id[0] == FTS_CHIP_ID && (id[1] | 0x80) == 0xa2)
			return 0;
	}
	dev_err(&ts->spi->dev, "no FT8006P found: error %d, id %02x%02x\n", ret, id[0], id[1]);
	return -ENODEV;
}

static int fts_enter_boot(struct fts *ts)
{
	static const u8 start = 0x55;
	u8 id[2];
	int i, j;

	for (i = 0; i < 30; i++) {
		fts_reset(ts);
		mdelay(8);
		for (j = 0; j < 3; j++) {
			if (fts_write(ts, &start, 1, 1, false))
				continue;
			mdelay(8);
			if (!fts_read(ts, 0x90, id, sizeof(id), false) &&
			    id[0] == FTS_CHIP_ID && id[1] == 0x22)
				return 0;
		}
	}
	return -EIO;
}

static int fts_download_once(struct fts *ts, const u8 *fw, unsigned int len, u16 ecc)
{
	static const u8 run = 0x08;
	u8 *packet = ts->packet;
	unsigned int off, chunk, poll;
	u8 value[2];
	int ret;

	for (off = 0; off < len; off += chunk) {
		chunk = min_t(unsigned int, FTS_CHUNK, len - off);
		packet[0] = 0xae;
		packet[1] = off >> 16;
		packet[2] = off >> 8;
		packet[3] = off;
		packet[4] = chunk >> 8;
		packet[5] = chunk;
		memcpy(packet + 6, fw + off, chunk);
		ret = fts_write(ts, packet, 6, chunk + 6, false);
		if (ret)
			return ret;
	}
	memset(packet, 0, 7);
	packet[0] = 0xcc;
	packet[5] = len >> 8;
	packet[6] = len;
	ret = fts_write(ts, packet, 7, 7, false);
	if (ret)
		return ret;
	usleep_range(2000, 3000);
	for (poll = 0; poll < 100; poll++) {
		ret = fts_read(ts, 0xce, value, 1, false);
		if (ret)
			return ret;
		if (!value[0])
			break;
		usleep_range(1000, 2000);
	}
	if (poll == 100)
		return -ETIMEDOUT;
	ret = fts_read(ts, 0xcd, value, 2, false);
	if (ret)
		return ret;
	if (ecc != ((value[0] << 8) | value[1]))
		return -EBADMSG;
	return fts_write(ts, &run, 1, 1, false);
}

static int fts_download(struct fts *ts, const struct firmware *fw, bool enter_boot)
{
	unsigned int len, attempt;
	int ret = -EINVAL;
	u16 ecc;

	if (fw->size < FTS_FW_MIN || fw->size > FTS_FW_MAX)
		return ret;
	len = (fw->data[256] << 8) | fw->data[257];
	if (len < FTS_FW_MIN || len > fw->size || (len & 1) ||
	    len + ((fw->data[258] << 8) | fw->data[259]) != 0xffff)
		return ret;
	ecc = fts_pram_ecc(fw->data, len);
	ts->fw_running = false;
	for (attempt = 0; attempt < 3; attempt++) {
		ret = enter_boot ? fts_enter_boot(ts) : 0;
		if (!ret)
			ret = fts_download_once(ts, fw->data, len, ecc);
		if (!ret) {
			ts->fw_running = true;
			break;
		}
	}
	return ret;
}

/* Every finger that is not in the frame counts as lifted. */
static void fts_release_all(struct fts *ts)
{
	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
}

static void fts_fw_work(struct work_struct *work)
{
	struct fts *ts = container_of(work, struct fts, fw_work);
	struct device *dev = &ts->spi->dev;
	const struct firmware *fw;
	u8 id[2], mode = 0;
	bool recovery;
	int ret;

	/* The file may be on a partition that is not mounted yet: fts_check_work asks again. */
	ret = firmware_request_nowarn(&fw, ts->fw_name, dev);
	if (ret) {
		if (!ts->fw_missing)
			dev_warn(dev, "firmware %s not available yet: %d\n", ts->fw_name, ret);
		ts->fw_missing = true;
		return;
	}
	ts->fw_missing = false;

	mutex_lock(&ts->lock);
	if (ts->paused) {
		/* the panel is off; its power-on asks for the firmware again if needed */
		mutex_unlock(&ts->lock);
		release_firmware(fw);
		return;
	}
	recovery = ts->fw_recovery;
	ts->fw_recovery = false;
	if (recovery) {
		/* Reload without a reset only if the chip fell back to its boot ROM. */
		ts->fw_running = false;
		if (fts_read(ts, 0x90, id, sizeof(id), false) ||
		    id[0] != FTS_CHIP_ID || id[1] != 0x22 ||
		    fts_read_reg(ts, 0xd0, &mode) || mode != 2) {
			ts->fw_running = true;
			goto unlock;
		}
	}
	ret = fts_download(ts, fw, !recovery);
	if (!ret) {
		msleep(50);
		ret = fts_wait_valid(ts);
	}
	fts_release_all(ts);
	if (ret) {
		ts->fw_running = false;
		ts->fw_failures++;
		dev_err(dev, "firmware start failed (%u): %d\n", ts->fw_failures, ret);
	} else {
		ts->fw_failures = 0;
		dev_info(dev, "firmware running\n");
	}
unlock:
	mutex_unlock(&ts->lock);
	release_firmware(fw);
}

/* The chip must answer, and its flow counter must move; otherwise start it again. */
static bool fts_alive(struct fts *ts)
{
	u8 id = 0, flow = 0;
	int i;

	for (i = 0; i < 3; i++) {
		if (!fts_read_reg(ts, 0xa3, &id) && id == FTS_CHIP_ID) {
			if (!fts_read_reg(ts, 0x91, &flow)) {
				ts->flow_same = flow == ts->flow_last ? ts->flow_same + 1 : 0;
				ts->flow_last = flow;
			}
			if (ts->flow_same < 5)
				return true;
		}
		msleep(20);
	}
	ts->flow_same = 0;
	return false;
}

static void fts_check_work(struct work_struct *work)
{
	struct fts *ts = container_of(to_delayed_work(work), struct fts, check_work);
	struct device *dev = &ts->spi->dev;
	u8 value = 0;

	mutex_lock(&ts->lock);
	if (ts->paused)
		goto out;
	if (!ts->fw_running) {
		if (ts->fw_failures < FTS_FW_ATTEMPTS)
			queue_work(ts->wq, &ts->fw_work);
		goto out;
	}
	if (!fts_read_reg(ts, 0x8d, &value) && value == 0xa5)
		goto out;
	value = 0;
	if ((fts_read_reg(ts, 0x00, &value) || !(value & 0x70)) && !fts_alive(ts)) {
		dev_warn(dev, "chip stopped answering, starting it again\n");
		ts->fw_running = false;
		fts_release_all(ts);
		queue_work(ts->wq, &ts->fw_work);
		goto out;
	}
	value = 0;
	if (!fts_read_reg(ts, 0xc8, &value) && value == 1) {
		/* 4.9 x652_fts_esd_work: bias ENN/ENP cycle, then register 0xc9 = 1 */
		static const u8 done[] = { 0xc9, 0x01 };
		int ret = x652_panel_bias_cycle();

		if (ret) {
			dev_warn_ratelimited(dev, "chip asks for an LCD bias power cycle: not done (%d)\n", ret);
		} else {
			memcpy(ts->packet, done, sizeof(done));
			ret = fts_write(ts, ts->packet, 1, sizeof(done), true);
			dev_info(dev, "LCD bias power cycle %u done, register 0xc9 = 1 %s\n",
				 ++ts->bias_cycles, ret ? "not written" : "written");
		}
	}
out:
	mutex_unlock(&ts->lock);
	queue_delayed_work(ts->wq, &ts->check_work, FTS_CHECK_PERIOD);
}

static void fts_report(struct fts *ts, const u8 *buf)
{
	unsigned int n = buf[1] & 0x0f, i;
	const u8 *p;

	if (n > FTS_MAX_POINTS)
		return;
	/* Check the whole frame before reporting any of it. */
	for (i = 0, p = buf + 2; i < FTS_MAX_POINTS; i++, p += 6) {
		u8 id = p[2] >> 4;

		if (id >= 10)
			break;
		/* Stock fts_read_parse_touchdata: DOWN (0) or CONTACT (2) with no points. */
		if (id >= FTS_MAX_POINTS || (((p[0] >> 6) | 2) == 2 && !n))
			return;
	}
	for (i = 0, p = buf + 2; i < FTS_MAX_POINTS; i++, p += 6) {
		u8 id = p[2] >> 4;

		if (id >= 10)
			break;
		/* Stock fts_input_report_b: only DOWN (0) and CONTACT (2) hold a finger;
		 * UP (1) and NO_EVENT (3) release it (4.9 IDA, touch_event_handler). */
		if (((p[0] >> 6) | 2) != 2)
			continue;
		input_mt_slot(ts->input, id);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, true);
		input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR, p[5] >> 4 ?: 9);
		input_report_abs(ts->input, ABS_MT_POSITION_X, ((p[0] & 0x0f) << 8) | p[1]);
		input_report_abs(ts->input, ABS_MT_POSITION_Y, ((p[2] & 0x0f) << 8) | p[3]);
	}
	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
}

static irqreturn_t fts_irq(int irq, void *data)
{
	static const u8 blank[] = { 0xff, 0xff, 0xff, 0xff, 0xff };
	struct fts *ts = data;
	u8 *report = ts->report;
	int ret;

	mutex_lock(&ts->lock);
	if (!ts->fw_running || ts->paused)
		goto out;
	memset(report, 0xff, FTS_REPORT_LEN);
	ret = fts_read(ts, 0x01, report, FTS_REPORT_LEN, true);
	if ((report[0] & 0xf0) != 0x90) {
		if (ret) {
			ts->fw_recovery = true;
			queue_work(ts->wq, &ts->fw_work);
		}
		goto out;
	}
	if (ret)
		goto out;
	if (!memcmp(report + 1, blank, sizeof(blank))) {
		fts_release_all(ts);
		fts_wait_valid(ts);
		goto out;
	}
	fts_report(ts, report);
out:
	mutex_unlock(&ts->lock);
	return IRQ_HANDLED;
}

/*
 * Panel power events from x652-display (4.9 fts_x652.c x652_fts_suspend/resume, which
 * the 4.9 touch framework called after the panel was off and after it was on again).
 */
static int fts_panel_event(struct notifier_block *nb, unsigned long event, void *unused)
{
	struct fts *ts = container_of(nb, struct fts, panel_nb);
	struct device *dev = &ts->spi->dev;
	static const u8 sleep[] = { 0xa5, 0x03 };

	switch (event) {
	case X652_PANEL_OFF_PRE:
		disable_irq(ts->spi->irq);
		mutex_lock(&ts->lock);
		ts->paused = true;
		mutex_unlock(&ts->lock);
		cancel_delayed_work_sync(&ts->check_work);
		cancel_work_sync(&ts->fw_work);
		mutex_lock(&ts->lock);
		fts_release_all(ts);
		mutex_unlock(&ts->lock);
		break;
	case X652_PANEL_OFF_POST:
		/* 4.9 x652_fts_suspend: register 0xa5 = 3. Errors do not matter. */
		mutex_lock(&ts->lock);
		if (ts->fw_running) {
			memcpy(ts->packet, sleep, sizeof(sleep));
			fts_write(ts, ts->packet, 1, sizeof(sleep), true);
		}
		mutex_unlock(&ts->lock);
		break;
	case X652_PANEL_ON_POST:
		mutex_lock(&ts->lock);
		ts->paused = false;
		fts_release_all(ts);
		if (fts_wait_valid(ts)) {
			dev_warn(dev, "no chip ID after panel power on, starting the firmware again\n");
			ts->fw_running = false;
			queue_work(ts->wq, &ts->fw_work);
		} else {
			dev_info(dev, "chip answers after panel power on\n");
		}
		mutex_unlock(&ts->lock);
		enable_irq(ts->spi->irq);
		queue_delayed_work(ts->wq, &ts->check_work, FTS_CHECK_PERIOD);
		break;
	}
	return NOTIFY_OK;
}

static void fts_panel_unregister(void *data)
{
	struct fts *ts = data;

	x652_panel_unregister_client(&ts->panel_nb);
}

/* Runs after the interrupt is freed, so nothing can queue work any more. */
static void fts_stop(void *data)
{
	struct fts *ts = data;

	cancel_delayed_work_sync(&ts->check_work);
	cancel_work_sync(&ts->fw_work);
	destroy_workqueue(ts->wq);
}

static int fts_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct input_dev *input;
	struct fts *ts;
	int ret;

	spi->mode = SPI_MODE_1;
	spi->bits_per_word = 8;
	spi->max_speed_hz = min_t(u32, spi->max_speed_hz, FTS_SPI_MAX_HZ);
	ret = spi_setup(spi);
	if (ret)
		return dev_err_probe(dev, ret, "spi setup\n");
	if (spi->irq <= 0)
		return dev_err_probe(dev, -EINVAL, "no interrupt\n");

	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;
	ts->spi = spi;
	ts->tx = devm_kzalloc(dev, FTS_BUF_LEN, GFP_KERNEL);
	ts->rx = devm_kzalloc(dev, FTS_BUF_LEN, GFP_KERNEL);
	ts->packet = devm_kzalloc(dev, FTS_BUF_LEN, GFP_KERNEL);
	if (!ts->tx || !ts->rx || !ts->packet)
		return -ENOMEM;
	mutex_init(&ts->lock);
	INIT_DELAYED_WORK(&ts->check_work, fts_check_work);
	INIT_WORK(&ts->fw_work, fts_fw_work);
	spi_set_drvdata(spi, ts);

	ret = device_property_read_string(dev, "firmware-name", &ts->fw_name);
	if (ret)
		return dev_err_probe(dev, ret, "firmware-name\n");
	/* shared with x652-display, which toggles it when it powers the panel on */
	ts->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW | GPIOD_FLAGS_BIT_NONEXCLUSIVE);
	if (IS_ERR(ts->reset))
		return dev_err_probe(dev, PTR_ERR(ts->reset), "reset gpio\n");
	ret = fts_identify(ts);
	if (ret)
		return ret;

	input = devm_input_allocate_device(dev);
	if (!input)
		return -ENOMEM;
	ts->input = input;
	/* Name and ranges as on 4.9, for input configuration files that match on them. */
	input->name = "mtk-tpd";
	input->id.bustype = BUS_SPI;
	input_set_abs_params(input, ABS_MT_POSITION_X, 0, 720, 0, 0);
	input_set_abs_params(input, ABS_MT_POSITION_Y, 0, 1600, 0, 0);
	input_set_abs_params(input, ABS_MT_TOUCH_MAJOR, 0, 15, 0, 0);
	ret = input_mt_init_slots(input, FTS_MAX_POINTS, INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (ret)
		return ret;
	ret = input_register_device(input);
	if (ret)
		return dev_err_probe(dev, ret, "input device\n");

	ts->wq = alloc_ordered_workqueue("fts_x652", 0);
	if (!ts->wq)
		return -ENOMEM;
	ret = devm_add_action_or_reset(dev, fts_stop, ts);
	if (ret)
		return ret;
	/* The trigger type comes from the device tree. */
	ret = devm_request_threaded_irq(dev, spi->irq, NULL, fts_irq, IRQF_ONESHOT, "fts_ts", ts);
	if (ret)
		return dev_err_probe(dev, ret, "interrupt\n");

	ts->panel_nb.notifier_call = fts_panel_event;
	ret = x652_panel_register_client(&ts->panel_nb);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, fts_panel_unregister, ts);
	if (ret)
		return ret;

	dev_info(dev, "FT8006P found, %u Hz\n", spi->max_speed_hz);
	queue_work(ts->wq, &ts->fw_work);
	queue_delayed_work(ts->wq, &ts->check_work, FTS_CHECK_PERIOD);
	return 0;
}

static int fts_suspend(struct device *dev)
{
	struct fts *ts = dev_get_drvdata(dev);

	disable_irq(ts->spi->irq);
	cancel_delayed_work_sync(&ts->check_work);
	cancel_work_sync(&ts->fw_work);
	return 0;
}

static int fts_resume(struct device *dev)
{
	struct fts *ts = dev_get_drvdata(dev);

	enable_irq(ts->spi->irq);
	/* Also starts the firmware again if the chip lost it. */
	queue_delayed_work(ts->wq, &ts->check_work, 0);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(fts_pm_ops, fts_suspend, fts_resume);

static const struct of_device_id fts_of_match[] = {
	{ .compatible = "focaltech,fts" },
	{ }
};
MODULE_DEVICE_TABLE(of, fts_of_match);

static const struct spi_device_id fts_id[] = {
	{ "fts" },
	{ }
};
MODULE_DEVICE_TABLE(spi, fts_id);

static struct spi_driver fts_driver = {
	.driver = {
		.name = "ft8006p-x652",
		.of_match_table = fts_of_match,
		.pm = pm_sleep_ptr(&fts_pm_ops),
	},
	.id_table = fts_id,
	.probe = fts_probe,
};
module_spi_driver(fts_driver);

MODULE_DESCRIPTION("X652 FT8006P touch controller");
MODULE_LICENSE("GPL");
