// SPDX-License-Identifier: GPL-2.0
/*
 * X652 6.12 ccci_md_all.ko: Motorola's MT6765 eccci (core, buffer manager,
 * fsm, CLDMA/CCIF hif, ports, mt6765 platform) as one module.
 *
 * Motorola's KMODULE layout split this into ccci_md_all/ccci_ccif/ccci_dpmaif
 * with a module_init in modem_sys1.c, ccci_hif_cldma.c and ccci_hif_ccif.c
 * each; they cannot share one .ko, so this file is the only init.
 *
 * Stage M2 (skeleton): init runs ccci_init() only (the "ccci_node" device
 * class and the skb pools). No platform driver is registered unless the
 * module is built with X652_CCCI_PROBE_HW, so nothing binds mddriver (that
 * node stays with x652-md-probe) and no MD, CLDMA or CCIF register is mapped.
 * md_cd_start() and md_cd_power_on() also ask x652_ccci_power_on_allowed(),
 * which refuses in this build whatever the power_on parameter says.
 * Nothing here reads or writes nvdata, nvram or protect partitions.
 */
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/printk.h>

#include "ccci_config.h"
#include "ccci_core.h"
#include "x652_ccci.h"

static bool power_on;
module_param(power_on, bool, 0444);
MODULE_PARM_DESC(power_on,
	"Allow MD1 power-on (default 0). Refused in this build: the power-on sequence is not ported.");

bool x652_ccci_power_on_allowed(int md_id, const char *what)
{
	/* The MD1 power-on sequence (md_sys1_platform.c md_cd_power_on) still
	 * calls the not-ported clkbuf/PBM shims and has not been checked
	 * against 4.9 md_sys1_platform.c; until it is, never allow it.
	 */
	pr_err("x652-ccci: md%d %s refused: MD1 power-on not ported (power_on=%d)\n",
		md_id + 1, what, power_on);
	return false;
}

static int __init x652_ccci_init(void)
{
	int ret;

	ret = ccci_init();
	if (ret) {
		pr_err("x652-ccci: ccci_init failed %d\n", ret);
		return ret;
	}
#ifdef X652_CCCI_PROBE_HW
	ret = x652_ccci_rtc_register();
	if (!ret)
		ret = x652_ccci_cldma_register();
	if (!ret)
		ret = x652_ccci_ccif_register();
	if (!ret)
		ret = x652_ccci_modem_register();
	if (ret) {
		pr_err("x652-ccci: driver registration failed %d\n", ret);
		return ret;
	}
	/* eccci has no teardown for a probed modem: never unload */
	__module_get(THIS_MODULE);
#endif
	pr_info("x652-ccci: eccci core ready (MD_GENERATION %d), no platform driver registered, power_on=%d (refused)\n",
		MD_GENERATION, power_on);
	return 0;
}

static void __exit x652_ccci_exit(void)
{
	ccci_exit();
	pr_info("x652-ccci: unloaded\n");
}

module_init(x652_ccci_init);
module_exit(x652_ccci_exit);

MODULE_DESCRIPTION("X652 MT6765 CCCI (eccci) driver, stage M2 skeleton");
MODULE_LICENSE("GPL");
