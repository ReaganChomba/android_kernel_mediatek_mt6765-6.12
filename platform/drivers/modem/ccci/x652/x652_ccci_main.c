// SPDX-License-Identifier: GPL-2.0
/*
 * X652 6.12 ccci_md_all.ko: Motorola's MT6765 eccci (core, buffer manager,
 * fsm, CLDMA/CCIF hif, ports, mt6765 platform) as one module.
 *
 * Motorola's KMODULE layout split this into ccci_md_all/ccci_ccif/ccci_dpmaif
 * with a module_init in modem_sys1.c, ccci_hif_cldma.c and ccci_hif_ccif.c
 * each; they cannot share one .ko, so this file is the only init.
 *
 * Stage M2 (default, probe_hw=0): init runs ccci_init() only (the
 * "ccci_node" device class and the skb pools). No platform driver is
 * registered, so no MD, CLDMA or CCIF register is mapped.
 *
 * Stage M3 (probe_hw=1, this build has X652_CCCI_PROBE_HW): also registers
 * the md_ccci_rtc, modem, CLDMA and CCIF platform drivers, which bind the
 * 4.9-named nodes md_ccci_rtc, mdcldma@10014000, cldmadriver@10014000 and
 * ccifdriver@10209000 (board/x652/mt6765-x652-modem.dtsi), never the donor
 * mddriver node that x652-md-probe binds. Probing maps registers and
 * requests the CCIF data IRQ but writes no MD, CLDMA or CCIF register: the
 * accesses are listed in platform/drivers/modem/tests/ccci_md_all_m3.expected.
 *
 * In both stages the MD1 start is refused whatever power_on says:
 * fsm_routine_start(), md_cd_start(), md_cd_power_on() and
 * ccci_md_force_assert() all ask x652_ccci_power_on_allowed().
 * Nothing here reads or writes nvdata, nvram or protect partitions.
 */
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/printk.h>

#include "ccci_config.h"
#include "ccci_core.h"
#include "modem_sys.h"
#include "x652_ccci.h"

static bool power_on;
module_param(power_on, bool, 0444);
MODULE_PARM_DESC(power_on,
	"Allow MD1 power-on (default 0). Refused in this build: the power-on sequence has not been tested on the device.");

static bool probe_hw;
module_param(probe_hw, bool, 0444);
MODULE_PARM_DESC(probe_hw,
	"Register the CCCI platform drivers (default 0). Probing writes no MD/CLDMA/CCIF register; MD1 start stays refused.");

bool x652_ccci_power_on_allowed(int md_id, const char *what)
{
	/* The MD1 power-on sequence (md_sys1_platform.c md_cd_power_on, its
	 * clkbuf/PBM/MDPM/SPM/vcore helpers and the PMIC steps) is ported from
	 * 4.9 but has never run on the device, and the first run must use
	 * copies of the nvdata/protect partitions. Until then, never allow it.
	 */
	pr_err("x652-ccci: md%d %s refused: MD1 power-on not enabled (power_on=%d)\n",
		md_id + 1, what, power_on);
	return false;
}

#ifdef X652_CCCI_PROBE_HW
/*
 * Order of Motorola's built-in link (eccci/Makefile:65-77, 156-157):
 * ccci_rtc, then modem_sys1 before hif/ccci_hif_cldma, then ccci_ccif.
 * 4.9 initialises the CLDMA and CCIF HIFs from the modem probe
 * (4.9 modem_sys1.c:1536-1540 ccci_hif_init()), i.e. only when
 * md_cd_get_modem_hw_info() found MD1 enabled; so register them only if
 * the modem probed (in recovery LK loads no MD: "modem 1 not enable").
 */
static int x652_ccci_probe_hw(void)
{
	int ret;

	ret = x652_ccci_rtc_register();
	if (ret)
		return ret;
	ret = x652_ccci_modem_register();
	if (ret)
		return ret;
	if (!ccci_md_get_modem_by_id(MD_SYS1)) {
		pr_info("x652-ccci: no MD1 modem probed, CLDMA/CCIF not registered\n");
		return 0;
	}
	ret = x652_ccci_cldma_register();
	if (ret)
		return ret;
	return x652_ccci_ccif_register();
}
#endif

static int __init x652_ccci_init(void)
{
	int ret;

	ret = ccci_init();
	if (ret) {
		pr_err("x652-ccci: ccci_init failed %d\n", ret);
		return ret;
	}
#ifdef X652_CCCI_PROBE_HW
	if (probe_hw) {
		ret = x652_ccci_probe_hw();
		if (ret) {
			/* registered drivers stay: eccci has no probe teardown */
			pr_err("x652-ccci: driver registration failed %d\n", ret);
		}
		/* eccci has no teardown for a probed modem: never unload */
		__module_get(THIS_MODULE);
		pr_info("x652-ccci: eccci core ready (MD_GENERATION %d), platform drivers registered (probe_hw), power_on=%d (refused)\n",
			MD_GENERATION, power_on);
		return 0;
	}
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

MODULE_DESCRIPTION("X652 MT6765 CCCI (eccci) driver, stage M3 probe-only");
MODULE_LICENSE("GPL");
