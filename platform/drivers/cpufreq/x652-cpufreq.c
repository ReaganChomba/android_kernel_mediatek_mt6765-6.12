// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 CPU frequency scaling, stage 1.
 *
 * MT6765: L = cpu0-3 on ARMPLL_L, LL = cpu4-7 on ARMPLL, CCI on CCIPLL, all on one MT6357
 * VPROC + VSRAM_PROC pair. Tables, rules and write order come from the X652 4.9 tree; see
 * x652-cpufreq-plan.h for every citation and for the caveat that matters most: the X652 4.9
 * kernel let SSPM firmware do DVFS (CONFIG_HYBRID_CPU_DVFS), so the AP-side sequence used
 * here is 4.9 source that never ran on a shipped MT6765 kernel. The phone has to prove it.
 *
 * Nothing changes at load: probe only reads. Writing 1 to
 * /sys/bus/platform/devices/x652-cpufreq/enable checks the hardware again and registers the
 * cpufreq driver. Every OPP change then runs, under one lock, 4.9 _cpufreq_set_locked()
 * (mtk_cpufreq_main.c:639-813):
 *   1. VSRAM then VPROC up to the shared 4.9 voltage, in 4.9 steps (main:727-737, 425-478)
 *   2. the cluster PLL: sync DCM, dividers, DDS (main:750-752, 225-325)
 *   3. CCI to the fastest CCI OPP under that voltage (main:761-764, 192-222, 544-611)
 *   4. VPROC then VSRAM down (main:768-779, 480-524)
 * Only OPP9..OPP15 are offered (L 900..1617 MHz, LL 400..948 MHz, at most 812.5 mV); see
 * X652_OPP_FIRST for what is left out and why.
 *
 * Enable is refused, with the reason in "state", if the efuse level is not 5 (C62LY), a
 * cluster mux is not on its ARMPLL, a PLL is under FHCTL hopping control (4.9 would then
 * hop through FHCTL, which this driver does not do), a divider code is outside the 4.9
 * decode, a boot clock is above stage 1, or VSRAM/VPROC break the 4.9 rule. Do not use the
 * monitor's "raise" together with this driver: its regulator request would hold VPROC up
 * (the change then reports -EBUSY in "state" but stays safe).
 */
#include <linux/bits.h>
#include <linux/cpufreq.h>
#include <linux/cpumask.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/nvmem-consumer.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/suspend.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include "x652-cpufreq-plan.h"

/* 4.9 mtk_cpufreq_platform.c:39-45: CON1 in apmixedsys, CKDIV1 in mcucfg */
static const unsigned int con1_reg[X652_NR_CLUSTER] = { 0x220, 0x210, 0x230 };
static const unsigned int ckdiv1_reg[X652_NR_CLUSTER] = { 0x7a0, 0x7a4, 0x7c0 };
/*
 * FHCTL_HP_EN = fhctl + 0x4 (4.9 freqhopping/mt6765/mt_fhreg.h:40); bit = FH PLL id
 * (mt_freqhopping.c:235): ARMPLL_L FH_PLL7, ARMPLL FH_PLL0, CCIPLL FH_PLL8 (platform.c:22-24).
 */
#define X652_FHCTL_HP_EN	0x4
static const unsigned int fh_bit[X652_NR_CLUSTER] = { 7, 0, 8 };
static const char *const cl_name[X652_NR_CLUSTER] = { "L", "LL", "CCI" };

struct xcf {
	struct device *dev;
	struct regmap *apmixed;
	void __iomem *mcucfg, *fhctl;
	struct regulator *vproc, *vsram;
	int level;
	int idx[X652_NR_CLUSTER];	/* 4.9 p->idx_opp_tbl, full-table index */
	int on[2];			/* 4.9 p->armpll_is_available, L and LL */
	int err;			/* last change error, 0 if none */
	unsigned int changes;
	const char *why;		/* why enable was refused */
	bool registered;
	bool suspending;		/* 4.9 p->dvfs_disable_by_suspend, main:1518-1537 */
	struct cpufreq_frequency_table table[2][X652_NR_EXPOSED + 1];
};

static struct xcf *xcf_dev;
static DEFINE_MUTEX(xcf_lock);		/* the shared rail, the PLLs and xcf state */
static DEFINE_MUTEX(xcf_enable_lock);	/* never held across xcf_lock users */

/* 4.9 cpu_dvfs[] cpu_id 0 (L) and 4 (LL), mtk_cpufreq_platform.c:52-75 */
static int xcf_cluster(unsigned int cpu)
{
	return cpu < 4 ? X652_L : X652_LL;
}

static void xcf_regs(struct xcf *x, int c, unsigned int *con1, unsigned int *ckdiv1)
{
	*con1 = 0;
	regmap_read(x->apmixed, con1_reg[c], con1);
	*ckdiv1 = readl(x->mcucfg + ckdiv1_reg[c]);
}

/* Can this cluster's clock be changed the 4.9 way? NULL if yes. */
static const char *xcf_check(struct xcf *x, int c)
{
	unsigned int con1, ckdiv1;

	xcf_regs(x, c, &con1, &ckdiv1);
	if (((ckdiv1 >> X652_MUX_SHIFT) & 3) != X652_MUX_ARMPLL)
		return "mux not on ARMPLL";
	if (!x652_divs_known(con1, ckdiv1))
		return "divider code outside the 4.9 decode";
	if (readl(x->fhctl + X652_FHCTL_HP_EN) & BIT(fh_bit[c]))
		return "PLL under FHCTL hopping control";
	if (x652_cpu_khz(con1, ckdiv1) > x652_opp_tbl[c][X652_OPP_FIRST].khz)
		return "clock above stage 1";
	return NULL;
}

/* _sync_opp_tbl_idx(), main:1135-1156 */
static void xcf_sync(struct xcf *x, int c)
{
	unsigned int con1, ckdiv1;

	xcf_regs(x, c, &con1, &ckdiv1);
	x->idx[c] = x652_idx_for_khz(x652_opp_tbl[c], x652_cpu_khz(con1, ckdiv1));
}

/* sync_dcm_set_{mp0,mp1,cci}_div(), dcm mtk_dcm_internal.c:211-330: select, toggle 0, toggle 1 */
static void xcf_sync_dcm(struct xcf *x, int c, unsigned int div)
{
	void __iomem *r = x->mcucfg + X652_SYNC_DCM_CONFIG;
	unsigned int sel = x652_dcm_sel_shift[c], tog = BIT(x652_dcm_tog_bit[c]);

	writel((readl(r) & ~(0x7fu << sel)) | (div << sel), r);
	mb();
	writel(readl(r) & ~tog, r);
	mb();
	writel(readl(r) | tog, r);
	mb();
}

/* The mt6765 pll_ops, mtk_cpufreq_platform.c:237-273 (writes are mt_reg_sync_writel: + mb) */
static void xcf_pll_write(struct xcf *x, int c, const struct x652_pll_op *op, int n)
{
	unsigned int v;
	int k;

	for (k = 0; k < n; k++) {
		switch (op[k].kind) {
		case X652_OP_DCM:
			xcf_sync_dcm(x, c, op[k].val);
			break;
		case X652_OP_POSDIV:	/* adjust_posdiv(): CON1[26:24] */
			regmap_update_bits(x->apmixed, con1_reg[c], 7u << X652_CON1_POS_SHIFT,
					   op[k].val << X652_CON1_POS_SHIFT);
			break;
		case X652_OP_CLKDIV:	/* adjust_clkdiv(): CKDIV1[21:17] */
			v = readl(x->mcucfg + ckdiv1_reg[c]);
			writel((v & ~(0x1fu << X652_CKDIV_SHIFT)) | (op[k].val << X652_CKDIV_SHIFT),
			       x->mcucfg + ckdiv1_reg[c]);
			break;
		case X652_OP_DDS:	/* adjust_armpll_dds(): CON1[21:0] | CHG */
			v = 0;
			regmap_read(x->apmixed, con1_reg[c], &v);
			regmap_write(x->apmixed, con1_reg[c],
				     (v & ~X652_CON1_DDS_MASK) | op[k].val | X652_CON1_CHG);
			break;
		}
		mb();
		if (op[k].delay_us)
			udelay(op[k].delay_us);
	}
}

/* set_cur_volt_proc_cpu()/set_cur_volt_sram_cpu(), mtk_cpufreq_platform.c:90-136 */
static int xcf_reg_set(struct regulator *r, unsigned int v10)
{
	return regulator_set_voltage(r, v10 * 10, X652_REG_MAX_10UV * 10);
}

/* set_cur_volt_wrapper(), main:360-541. uv: the new VPROC. */
static int xcf_set_volt(struct xcf *x, unsigned int uv)
{
	struct x652_vstep s[X652_MAX_VSTEPS];
	int vproc = regulator_get_voltage(x->vproc), vsram = regulator_get_voltage(x->vsram);
	int n, k, ret = 0;

	if (vproc <= 0 || vsram <= 0)
		return -EIO;
	n = x652_volt_plan(vproc / 10, vsram / 10, uv / 10, s, X652_MAX_VSTEPS);
	if (n < 0)
		return -ERANGE;
	for (k = 0; k < n && !ret; k++) {
		if (s[k].sram_first)
			ret = xcf_reg_set(x->vsram, s[k].vsram) ?: xcf_reg_set(x->vproc, s[k].vproc);
		else
			ret = xcf_reg_set(x->vproc, s[k].vproc) ?: xcf_reg_set(x->vsram, s[k].vsram);
		udelay(s[k].delay_us);
	}
	if (ret)
		return ret;
	vproc = regulator_get_voltage(x->vproc);
	vsram = regulator_get_voltage(x->vsram);
	if (vproc < (int)uv || !x652_volt_valid(vsram / 10, vproc / 10))
		return -EIO;
	/* Another consumer (the monitor's raise) can hold the rail higher: safe, but say so. */
	return vproc > (int)uv ? -EBUSY : 0;
}

/* _cpufreq_set_locked() + _cpufreq_set_locked_cci(), main:639-813, 544-611. xcf_lock held. */
static int xcf_change(struct xcf *x, int c, int i)
{
	struct x652_pll_op op[X652_MAX_PLL_OPS];
	unsigned int con1, ckdiv1, uv;
	int cci, n, cur, ret;
	const char *why;

	/* 4.9 changes nothing between PM_SUSPEND_PREPARE and PM_POST_SUSPEND (main:371-373, 826). */
	if (x->suspending)
		return -EAGAIN;
	why = xcf_check(x, c) ?: xcf_check(x, X652_CCI);
	if (why) {
		dev_warn_ratelimited(x->dev, "%s: %s, no change\n", cl_name[c], why);
		return -EIO;
	}
	uv = x652_shared_uv(x->idx, x->on, c, i, &cci);
	if (i < X652_OPP_FIRST || uv > x652_opp_l[X652_OPP_FIRST].uv || cci < X652_OPP_FIRST)
		return -ERANGE;
	cur = regulator_get_voltage(x->vproc);
	if (cur <= 0)
		return -EIO;
	if (uv > (unsigned int)cur) {
		ret = xcf_set_volt(x, uv);
		if (ret && ret != -EBUSY)
			return ret;
	}

	xcf_regs(x, c, &con1, &ckdiv1);
	n = x652_pll_plan(con1, ckdiv1, c, i, op);
	xcf_pll_write(x, c, op, n);
	x->idx[c] = i;

	xcf_regs(x, X652_CCI, &con1, &ckdiv1);
	n = x652_pll_plan(con1, ckdiv1, X652_CCI, cci, op);
	xcf_pll_write(x, X652_CCI, op, n);
	x->idx[X652_CCI] = cci;

	cur = regulator_get_voltage(x->vproc);
	if (cur <= 0)
		return -EIO;
	return (unsigned int)cur > uv ? xcf_set_volt(x, uv) : 0;
}

static int xcf_target_index(struct cpufreq_policy *policy, unsigned int index)
{
	struct xcf *x = xcf_dev;
	int ret;

	mutex_lock(&xcf_lock);
	ret = xcf_change(x, xcf_cluster(policy->cpu), policy->freq_table[index].driver_data);
	x->changes++;
	x->err = ret;
	mutex_unlock(&xcf_lock);
	/* -EBUSY: the clocks changed, only the rail is held higher by someone else. */
	return ret == -EBUSY ? 0 : ret;
}

static unsigned int xcf_get(unsigned int cpu)
{
	struct xcf *x = xcf_dev;
	unsigned int con1, ckdiv1;
	int c = xcf_cluster(cpu), i;

	if (!x || cpu >= 8)
		return 0;
	xcf_regs(x, c, &con1, &ckdiv1);
	/* The 4.9 decode truncates (1617 MHz reads 1616): name the OPP the registers hold. */
	for (i = 0; i < X652_NR_OPP; i++)
		if (x652_at_target(con1, ckdiv1, c, i))
			return x652_opp_tbl[c][i].khz;
	return x652_cpu_khz(con1, ckdiv1);
}

static int xcf_init(struct cpufreq_policy *policy)
{
	struct xcf *x = xcf_dev;
	unsigned int cpu, first;
	const char *why;
	int c;

	if (!x || policy->cpu >= 8)
		return -ENODEV;
	c = xcf_cluster(policy->cpu);
	mutex_lock(&xcf_lock);
	why = xcf_check(x, c);
	if (!why) {
		xcf_sync(x, c);
		x->on[c] = 1;	/* main:1426-1427 */
	}
	mutex_unlock(&xcf_lock);
	if (why) {
		dev_warn(x->dev, "%s: %s, cluster not scaled\n", cl_name[c], why);
		return -ENODEV;
	}
	first = c == X652_L ? 0 : 4;
	cpumask_clear(policy->cpus);
	for (cpu = first; cpu < first + 4; cpu++)
		if (cpu_possible(cpu))
			cpumask_set_cpu(cpu, policy->cpus);
	policy->freq_table = x->table[c];
	policy->cpuinfo.transition_latency = X652_TRANSITION_NS;
	return 0;
}

static int xcf_online(struct cpufreq_policy *policy)
{
	struct xcf *x = xcf_dev;
	int c = xcf_cluster(policy->cpu);

	mutex_lock(&xcf_lock);
	xcf_sync(x, c);
	x->on[c] = 1;		/* CPU_ONLINE, main:966-969 */
	mutex_unlock(&xcf_lock);
	return 0;
}

/*
 * Last CPU of the cluster going down: 4.9 sets the cluster to its lowest OPP and marks it
 * unavailable (cpu_dvfs_hp_action FREQ_LOW, mtk_cpufreq_platform.c:478-506; main:977-999).
 */
static int xcf_offline(struct cpufreq_policy *policy)
{
	struct xcf *x = xcf_dev;
	int c = xcf_cluster(policy->cpu), ret;

	mutex_lock(&xcf_lock);
	ret = xcf_change(x, c, X652_OPP_LAST);
	if (ret && ret != -EBUSY)
		x->err = ret;
	x->on[c] = 0;
	mutex_unlock(&xcf_lock);
	return 0;
}

static void xcf_exit(struct cpufreq_policy *policy)
{
	struct xcf *x = xcf_dev;

	mutex_lock(&xcf_lock);
	x->on[xcf_cluster(policy->cpu)] = 0;
	mutex_unlock(&xcf_lock);
}

static struct cpufreq_driver xcf_driver = {
	/*
	 * No CPUFREQ_NEED_INITIAL_FREQ_CHECK: 6.12 cpufreq_online() BUG()s if that first change
	 * fails (ACK drivers/cpufreq/cpufreq.c:1524-1539). enable_store() puts L on a table
	 * point itself, slowing down, before registering.
	 */
	.name		= "x652-cpufreq",
	/*
	 * cpufreq_online() then registers each policy as a cooling device for the
	 * soc-thermal cooling maps (#cooling-cells on the CPU nodes,
	 * mt6765-x652-cpufreq.dtsi), the 6.12 stand-in for 4.9 cpu_adaptive_0/PPM.
	 */
	.flags		= CPUFREQ_IS_COOLING_DEV,
	.verify		= cpufreq_generic_frequency_table_verify,
	.target_index	= xcf_target_index,
	.get		= xcf_get,
	.init		= xcf_init,
	.online		= xcf_online,
	.offline	= xcf_offline,
	.exit		= xcf_exit,
	.attr		= cpufreq_generic_attr,
};

/* Everything enable needs; NULL if ready. xcf_lock held. Also resyncs the indices. */
static const char *xcf_ready(struct xcf *x)
{
	int vproc = regulator_get_voltage(x->vproc), vsram = regulator_get_voltage(x->vsram);
	const char *why;
	int c;

	if (x->level != X652_CPU_LEVEL)
		return "efuse level is not 5 (C62LY)";
	if (vproc <= 0 || vsram <= 0 || !x652_volt_valid(vsram / 10, vproc / 10))
		return "VPROC/VSRAM unreadable or outside the 4.9 rule";
	for (c = 0; c < X652_NR_CLUSTER; c++) {
		why = xcf_check(x, c);
		if (why)
			return why;
		xcf_sync(x, c);
	}
	x->on[X652_L] = x->on[X652_LL] = 0;
	return NULL;
}

/* Put L on the fastest table point at or below its clock. xcf_lock held. */
static int xcf_snap(struct xcf *x)
{
	unsigned int con1, ckdiv1;
	int i, ret;

	xcf_regs(x, X652_L, &con1, &ckdiv1);
	i = x652_idx_at_most(x652_opp_l, x652_cpu_khz(con1, ckdiv1));
	if (i < X652_OPP_FIRST)
		return -ERANGE;
	ret = xcf_change(x, X652_L, i);
	x->changes++;
	x->err = ret;
	return ret;
}

static ssize_t enable_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	struct xcf *x = dev_get_drvdata(dev);
	const char *why = NULL;
	int ret = 0;

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&xcf_enable_lock);
	if (!x->registered) {
		mutex_lock(&xcf_lock);
		why = xcf_ready(x);
		/*
		 * LK leaves L between table points (1499.5 MHz on 800 mV, where 4.9 wants
		 * 812.5 mV). Move it to the table point below by the 4.9 sequence: L and CCI
		 * slow down first, then the rail (if it was raised) follows.
		 */
		if (!why) {
			ret = xcf_snap(x);
			if (ret && ret != -EBUSY)
				why = "could not put L on a table point (see err)";
		}
		x->why = why;
		mutex_unlock(&xcf_lock);
		/* Registering calls init and the first target, which take xcf_lock. */
		ret = why ? -EPERM : cpufreq_register_driver(&xcf_driver);
		x->registered = !ret;
	}
	mutex_unlock(&xcf_enable_lock);
	dev_info(dev, "enable: %d%s%s\n", ret, why ? ", " : "", why ?: "");
	return ret ?: count;
}
static DEVICE_ATTR_WO(enable);

static ssize_t state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct xcf *x = dev_get_drvdata(dev);
	unsigned int con1, ckdiv1, hp, dcm;
	ssize_t n = 0;
	int c;

	mutex_lock(&xcf_lock);
	hp = readl(x->fhctl + X652_FHCTL_HP_EN);
	dcm = readl(x->mcucfg + X652_SYNC_DCM_CONFIG);
	for (c = 0; c < X652_NR_CLUSTER; c++) {
		xcf_regs(x, c, &con1, &ckdiv1);
		n += sysfs_emit_at(buf, n, "%s %u kHz opp %d (%u kHz) con1 %#x ckdiv1 %#x fh %u%s; ",
				   cl_name[c], x652_cpu_khz(con1, ckdiv1), x->idx[c],
				   x652_opp_tbl[c][x->idx[c]].khz, con1, ckdiv1, (hp >> fh_bit[c]) & 1,
				   c == X652_CCI ? "" : x->on[c] ? " on" : " off");
	}
	n += sysfs_emit_at(buf, n, "vproc %d uV vsram %d uV; sync_dcm %#x; level %d; offered OPP%d-%d; "
			   "%s%s; changes %u err %d%s%s\n",
			   regulator_get_voltage(x->vproc), regulator_get_voltage(x->vsram), dcm,
			   x->level, X652_OPP_FIRST, X652_OPP_LAST,
			   x->registered ? "registered" : "not registered",
			   x->suspending ? ", suspending" : "", x->changes, x->err,
			   x->why ? "; refused: " : "", x->why ?: "");
	mutex_unlock(&xcf_lock);
	return n;
}
static DEVICE_ATTR_RO(state);

static struct attribute *xcf_attrs[] = { &dev_attr_state.attr, &dev_attr_enable.attr, NULL };
ATTRIBUTE_GROUPS(xcf);

static int xcf_cell(struct device *dev, const char *name, u32 *val)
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

/* _mt_cpufreq_pm_callback(), main:1509-1539: stop changes for the whole suspend. */
static int xcf_pm_notify(struct notifier_block *nb, unsigned long action, void *ptr)
{
	struct xcf *x = xcf_dev;

	if (!x || (action != PM_SUSPEND_PREPARE && action != PM_POST_SUSPEND))
		return NOTIFY_DONE;
	mutex_lock(&xcf_lock);
	x->suspending = action == PM_SUSPEND_PREPARE;
	mutex_unlock(&xcf_lock);
	return NOTIFY_OK;
}

static struct notifier_block xcf_pm_nb = { .notifier_call = xcf_pm_notify };

static void xcf_unmap(void *p)
{
	iounmap(p);
}

/* of_iomap() does not claim the range (other drivers own these blocks). */
static void __iomem *xcf_map(struct device *dev, const char *prop)
{
	struct device_node *np = of_parse_phandle(dev->of_node, prop, 0);
	void __iomem *p = np ? of_iomap(np, 0) : NULL;

	of_node_put(np);
	if (p && devm_add_action_or_reset(dev, xcf_unmap, (void __force *)p))
		return NULL;
	return p;
}

static int xcf_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	u32 seg = 0, ly = 0;
	struct xcf *x;
	int c, i, ret;

	if (xcf_dev)
		return -EBUSY;
	x = devm_kzalloc(dev, sizeof(*x), GFP_KERNEL);
	if (!x)
		return -ENOMEM;
	x->dev = dev;
	x->apmixed = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,apmixedsys");
	if (IS_ERR(x->apmixed))
		return dev_err_probe(dev, PTR_ERR(x->apmixed), "apmixedsys\n");
	x->mcucfg = xcf_map(dev, "mediatek,mcucfg");
	x->fhctl = xcf_map(dev, "mediatek,fhctl");
	if (!x->mcucfg || !x->fhctl)
		return dev_err_probe(dev, -ENODEV, "mcucfg/fhctl\n");
	x->vproc = devm_regulator_get(dev, "vproc");
	if (IS_ERR(x->vproc))
		return dev_err_probe(dev, PTR_ERR(x->vproc), "vproc\n");
	x->vsram = devm_regulator_get(dev, "vsram-proc");
	if (IS_ERR(x->vsram))
		return dev_err_probe(dev, PTR_ERR(x->vsram), "vsram-proc\n");
	ret = xcf_cell(dev, "segment", &seg) ?: xcf_cell(dev, "ly", &ly);
	if (ret == -EPROBE_DEFER)
		return ret;
	x->level = ret ? -1 : x652_cpu_level(seg, ly);

	for (c = X652_L; c <= X652_LL; c++) {
		for (i = 0; i < X652_NR_EXPOSED; i++) {
			x->table[c][i].driver_data = X652_OPP_FIRST + i;
			x->table[c][i].frequency = x652_opp_tbl[c][X652_OPP_FIRST + i].khz;
		}
		x->table[c][i].frequency = CPUFREQ_TABLE_END;
	}
	mutex_lock(&xcf_lock);
	for (c = 0; c < X652_NR_CLUSTER; c++)
		xcf_sync(x, c);
	x->why = xcf_ready(x);
	mutex_unlock(&xcf_lock);
	platform_set_drvdata(pdev, x);
	xcf_dev = x;
	ret = register_pm_notifier(&xcf_pm_nb);
	if (ret) {
		xcf_dev = NULL;
		return dev_err_probe(dev, ret, "pm notifier\n");
	}
	dev_info(dev, "level %d, offers OPP%d-%d, %s; write 1 to enable\n", x->level, X652_OPP_FIRST,
		 X652_OPP_LAST, x->why ?: "ready");
	return 0;
}

static void xcf_remove(struct platform_device *pdev)
{
	struct xcf *x = platform_get_drvdata(pdev);

	mutex_lock(&xcf_enable_lock);
	if (x->registered)
		cpufreq_unregister_driver(&xcf_driver);
	x->registered = false;
	mutex_unlock(&xcf_enable_lock);
	unregister_pm_notifier(&xcf_pm_nb);
	xcf_dev = NULL;
}

static const struct of_device_id xcf_of_match[] = {
	{ .compatible = "x652,mt6765-cpufreq" },
	{ }
};
MODULE_DEVICE_TABLE(of, xcf_of_match);

static struct platform_driver xcf_pdrv = {
	.driver = {
		.name = "x652-cpufreq",
		.of_match_table = xcf_of_match,
		.dev_groups = xcf_groups,
	},
	.probe = xcf_probe,
	.remove = xcf_remove,
};
module_platform_driver(xcf_pdrv);

MODULE_DESCRIPTION("X652 CPU frequency scaling (4.9 C62LY OPP9-15, VPROC before clocks)");
MODULE_LICENSE("GPL");
