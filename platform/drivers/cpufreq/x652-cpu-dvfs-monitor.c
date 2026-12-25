// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 CPU DVFS monitor.
 *
 * 6.12 has no CPU frequency driver for this SoC, so the CPUs run at whatever the boot
 * chain left. This module reports that state and checks it against the voltages the
 * working 4.9 kernel used for the same frequency (C62LY table, see the header). It
 * writes no register and changes no clock. Stage 2: writing 1 to "raise" brings
 * VSRAM_PROC and then VPROC up to the 4.9 voltage for the clocks found (LK leaves
 * 1.5 GHz on 800 mV, where 4.9 needs 812.5 mV). It only ever raises, through the
 * MT6357 regulator driver, with the 4.9 order, limits and settle time (mon_raise()).
 *
 * Sources (X652 4.9 root of truth, drivers/misc/mediatek/base/power/cpufreq_v1/):
 *   PLL CON1 0x210/0x220/0x230, CKDIV1 0x7a4/0x7a0/0x7c0: mach/mt6765/mtk_cpufreq_platform.c:39-45
 *   decode: platform.c:307-389; mux CKDIV1[10:9]: platform.c:410-418, mtk_cpufreq_config.h:60-67
 *   PLL enable CON0 bit 0 at 0x20c/0x21c/0x22c: 6.12 drivers/clk/mediatek/clk-mt6765.c:1305-1310
 *   level from devinfo 30 and 132 bit 1: platform.c:560-591 (6.12 DT cells efuse_segment @0x78,
 *   efuse_ly @0x210, mt6765.dts:3435-3446)
 *   VPROC/VSRAM_PROC read through the MT6357 regulator driver (get_voltage_sel reads the
 *   DA_ "actual" select register, mt6357-regulator.c:430-445).
 */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/nvmem-consumer.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include "x652-c62ly-table.h"

enum { L, LL, CCI, NR };

static const char *const names[NR] = { "L(cpu0-3)", "LL(cpu4-7)", "CCI" };
static const unsigned int con0[NR] = { 0x21c, 0x20c, 0x22c };
static const unsigned int con1[NR] = { 0x220, 0x210, 0x230 };
static const unsigned int ckdiv1[NR] = { 0x7a0, 0x7a4, 0x7c0 };
static const struct x652_opp *const tables[NR] = { x652_opp_l, x652_opp_ll, x652_opp_cci };
static const char *const mux_names[4] = { "CLKSQ", "ARMPLL", "MAINPLL", "UNIVPLL" };

struct snap {
	unsigned int con0[NR], con1[NR], ckdiv1[NR];
	int vproc, vsram;
};

struct mon {
	struct device *dev;
	struct regmap *apmixed;
	void __iomem *mcucfg;
	struct regulator *vproc, *vsram;
	int level;
	struct snap boot;
};

/*
 * 4.9 buck rules, drivers/misc/mediatek/base/power/cpufreq_v1/src/mach/mt6765/
 * mtk_cpufreq_platform.h:35-40 (in 10 uV there): VSRAM = VPROC + 100 mV, VSRAM within
 * 850..1120 mV, VPROC at most 1120 mV, VSRAM - VPROC at most 350 mV.
 */
#define X652_VSRAM_DIFF_UV	100000U	/* NORMAL_DIFF_VRSAM_VPROC */
#define X652_VSRAM_MIN_UV	850000U	/* MIN_VSRAM_VOLT */
#define X652_VSRAM_MAX_UV	1120000U	/* MAX_VSRAM_VOLT */
#define X652_VPROC_MAX_UV	1120000U	/* MAX_VPROC_VOLT */
#define X652_MAX_DIFF_UV	350000U	/* MAX_DIFF_VSRAM_VPROC */

static DEFINE_MUTEX(mon_lock);

static void mon_read(struct mon *m, struct snap *s)
{
	int i;

	for (i = 0; i < NR; i++) {
		s->con0[i] = s->con1[i] = 0;
		regmap_read(m->apmixed, con0[i], &s->con0[i]);
		regmap_read(m->apmixed, con1[i], &s->con1[i]);
		s->ckdiv1[i] = readl(m->mcucfg + ckdiv1[i]);
	}
	s->vproc = m->vproc ? regulator_get_voltage(m->vproc) : -ENODEV;
	s->vsram = m->vsram ? regulator_get_voltage(m->vsram) : -ENODEV;
}

/* One line; "ok" only if every cluster runs from its own PLL inside the 4.9 table. */
static ssize_t mon_format(struct mon *m, const struct snap *s, char *buf, size_t size)
{
	unsigned int need = 0, khz, uv;
	size_t n = 0;
	bool ok = m->level == X652_CPU_LEVEL && s->vproc > 0;
	int i;

	for (i = 0; i < NR; i++) {
		unsigned int mux = (s->ckdiv1[i] >> 9) & 3;

		khz = x652_cpu_khz(s->con1[i], s->ckdiv1[i]);
		uv = x652_opp_min_uv(tables[i], khz);
		if (!(s->con0[i] & 1) || mux != 1 || !uv)
			ok = false;
		need = max(need, uv);
		n += scnprintf(buf + n, size - n, "%s %u kHz %s%s need %u uV; ", names[i], khz,
			       mux_names[mux], s->con0[i] & 1 ? "" : " PLL-OFF", uv);
	}
	if (s->vproc < (int)need)
		ok = false;
	n += scnprintf(buf + n, size - n, "vproc %d uV vsram %d uV level %d; %s; %s\n",
		       s->vproc, s->vsram, m->level,
		       memcmp(s, &m->boot, sizeof(*s)) ? "CHANGED since probe" : "same as probe",
		       ok ? "inside 4.9 C62LY" : "OUTSIDE 4.9 table");
	return n;
}

/* Highest 4.9 voltage any cluster needs at its current clock; 0 if one is above the table. */
static unsigned int mon_need(const struct snap *s)
{
	unsigned int need = 0, uv;
	int i;

	for (i = 0; i < NR; i++) {
		uv = x652_opp_min_uv(tables[i], x652_cpu_khz(s->con1[i], s->ckdiv1[i]));
		if (!uv)
			return 0;
		need = max(need, uv);
	}
	return need;
}

/* 4.9 mt6357_vproc/vsram_settletime(), mtk_cpufreq_platform.c:47-49, 117-157:
 * 8.33 mV/us up, plus PMIC_CMD_DELAY_TIME 5 us. */
static unsigned int mon_settle_us(int old_uv, int new_uv)
{
	return new_uv > old_uv ? DIV_ROUND_UP(new_uv - old_uv, 8330) + 5 : 5;
}

/*
 * Raise only. 4.9 _cpufreq_set_locked_volt() "UP" path, mtk_cpufreq_main.c:426-476:
 * VSRAM first (target VPROC + 100 mV, clamped), then VPROC, then the settle time.
 * One step is enough while VSRAM - VPROC stays within 350 mV.
 */
static int mon_raise(struct mon *m)
{
	unsigned int need, vsram;
	struct snap s;
	int ret;

	mon_read(m, &s);
	need = mon_need(&s);
	if (m->level != X652_CPU_LEVEL || !m->vproc || !m->vsram || s.vproc <= 0 || s.vsram <= 0)
		return -ENODEV;
	if (!need || need > X652_VPROC_MAX_UV)
		return -ERANGE;
	if (s.vproc >= (int)need)
		return 0;
	vsram = clamp(need + X652_VSRAM_DIFF_UV, X652_VSRAM_MIN_UV, X652_VSRAM_MAX_UV);
	if (vsram < (unsigned int)s.vsram)
		vsram = s.vsram;
	if (vsram - need > X652_MAX_DIFF_UV)
		return -ERANGE;
	if (vsram > (unsigned int)s.vsram) {
		ret = regulator_set_voltage(m->vsram, vsram, X652_VSRAM_MAX_UV);
		if (ret)
			return ret;
	}
	ret = regulator_set_voltage(m->vproc, need, X652_VPROC_MAX_UV);
	udelay(max(mon_settle_us(s.vproc, need), mon_settle_us(s.vsram, vsram)));
	return ret;
}

static ssize_t raise_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	struct mon *m = dev_get_drvdata(dev);
	struct snap s;
	char *line;
	int ret;

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&mon_lock);
	ret = mon_raise(m);
	mutex_unlock(&mon_lock);
	line = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (line) {
		mon_read(m, &s);
		mon_format(m, &s, line, PAGE_SIZE);
		dev_info(dev, "raise %d: %s", ret, line);
		kfree(line);
	}
	return ret ?: count;
}
static DEVICE_ATTR_WO(raise);

static ssize_t state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mon *m = dev_get_drvdata(dev);
	struct snap s;

	mon_read(m, &s);
	return mon_format(m, &s, buf, PAGE_SIZE);
}
static DEVICE_ATTR_RO(state);

static struct attribute *mon_attrs[] = { &dev_attr_state.attr, &dev_attr_raise.attr, NULL };
ATTRIBUTE_GROUPS(mon);

static int mon_cell(struct device *dev, const char *name, u32 *val)
{
	struct nvmem_cell *cell = devm_nvmem_cell_get(dev, name);
	size_t len;
	void *buf;

	if (IS_ERR(cell))
		return PTR_ERR(cell);
	buf = nvmem_cell_read(cell, &len);
	if (IS_ERR(buf))
		return PTR_ERR(buf);
	*val = 0;
	memcpy(val, buf, min_t(size_t, len, sizeof(*val)));
	kfree(buf);
	return 0;
}

/* 4.9 _mt_cpufreq_get_cpu_level(), platform.c:560-591. Only the level is kept. */
static int mon_level(struct device *dev)
{
	u32 seg, ly;
	int lv, ret;

	ret = mon_cell(dev, "segment", &seg) ?: mon_cell(dev, "ly", &ly);
	if (ret)
		return ret == -EPROBE_DEFER ? ret : -1;
	lv = (seg == 0x2 || seg == 0x5) ? 2 :
	     (seg == 0x4 || seg == 0x3) ? 3 :
	     (seg == 0x1 || seg == 0x7 || seg == 0x8 || seg == 0xf) ? 4 : 3;
	if ((ly >> 1) & 1)
		lv = 5;
	return lv;
}

static void mon_unmap(void *p)
{
	iounmap(p);
}

static int mon_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np;
	struct mon *m;
	char *line;
	int ret;

	m = devm_kzalloc(dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	m->dev = dev;
	m->apmixed = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,apmixedsys");
	if (IS_ERR(m->apmixed))
		return dev_err_probe(dev, PTR_ERR(m->apmixed), "apmixedsys\n");
	/* of_iomap() does not claim the range, which other drivers own. Read only. */
	np = of_parse_phandle(dev->of_node, "mediatek,mcucfg", 0);
	m->mcucfg = np ? of_iomap(np, 0) : NULL;
	of_node_put(np);
	if (!m->mcucfg)
		return dev_err_probe(dev, -ENODEV, "mcucfg\n");
	ret = devm_add_action_or_reset(dev, mon_unmap, (void __force *)m->mcucfg);
	if (ret)
		return ret;
	/* Consumer handles: read, and raised only by mon_raise(); never enabled or disabled. */
	m->vproc = devm_regulator_get_optional(dev, "vproc");
	m->vsram = devm_regulator_get_optional(dev, "vsram-proc");
	if (IS_ERR(m->vproc) || IS_ERR(m->vsram)) {
		if (PTR_ERR(m->vproc) == -EPROBE_DEFER || PTR_ERR(m->vsram) == -EPROBE_DEFER)
			return -EPROBE_DEFER;
		m->vproc = IS_ERR(m->vproc) ? NULL : m->vproc;
		m->vsram = IS_ERR(m->vsram) ? NULL : m->vsram;
	}
	m->level = mon_level(dev);
	if (m->level == -EPROBE_DEFER)
		return -EPROBE_DEFER;
	platform_set_drvdata(pdev, m);
	mon_read(m, &m->boot);

	line = devm_kzalloc(dev, PAGE_SIZE, GFP_KERNEL);
	if (line) {
		mon_format(m, &m->boot, line, PAGE_SIZE);
		dev_info(dev, "boot state: %s", line);
		devm_kfree(dev, line);
	}
	return 0;
}

static const struct of_device_id mon_of_match[] = {
	{ .compatible = "x652,mt6765-cpu-dvfs-monitor" },
	{ }
};
MODULE_DEVICE_TABLE(of, mon_of_match);

static struct platform_driver mon_driver = {
	.driver = {
		.name = "x652-cpu-dvfs-monitor",
		.of_match_table = mon_of_match,
		.dev_groups = mon_groups,
	},
	.probe = mon_probe,
};
module_platform_driver(mon_driver);

MODULE_DESCRIPTION("X652 CPU clock and voltage report, raise to the 4.9 voltage");
MODULE_LICENSE("GPL");
