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
 * Stage M4 (power_on=1 and probe_hw=1, both default 0): MD1 may be started,
 * by ccci_mdinit's CCCI_IOC_DO_START_MD as in 4.9 (fsm/ccci_fsm_ioctl.c:
 * 505-517) or, for the kernel-only device test, by writing 1 to the
 * write-only parameter start_md1. x652_ccci_power_on_allowed() still refuses
 * unless LK loaded and verified the MD image (modem_run_env_ready(): LK
 * hand-off errno 0) and the MD ROM/RAM, AP<->MD share memory and CCB/csmem
 * ranges LK reported lie inside /reserved-memory children named *ccci*
 * (the two shared ones no-map). Without power_on=1 nothing changes from M3:
 * fsm_routine_start(), md_cd_start(), md_cd_power_on() and
 * ccci_md_force_assert() refuse, and no MD register is written.
 * Nothing here reads or writes nvdata, nvram or protect partitions.
 */
#include <linux/atomic.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/printk.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#include "ccci_config.h"
#include "ccci_core.h"
#include "modem_sys.h"
#include "ccci_fsm_internal.h"
#include "mt-plat/mtk_ccci_common.h"
#include "x652_ccci.h"

static bool power_on;
module_param(power_on, bool, 0444);
MODULE_PARM_DESC(power_on,
	"Allow MD1 power-on (default 0). Needs probe_hw=1, an MD image LK loaded and verified, and LK's ccci carve-outs reserved; see x652_ccci_power_on_allowed().");

static bool probe_hw;
module_param(probe_hw, bool, 0444);
MODULE_PARM_DESC(probe_hw,
	"Register the CCCI platform drivers (default 0). Probing writes no MD/CLDMA/CCIF register; MD1 start stays refused unless power_on=1.");

/* Set by md_cd_power_on() once its last step ran, cleared by md_cd_power_off(). */
static atomic_t x652_md1_powered = ATOMIC_INIT(0);

void x652_ccci_note_md1_power(bool on)
{
	atomic_set(&x652_md1_powered, on ? 1 : 0);
	pr_info("x652-ccci: md1 power %s\n", on ? "on" : "off");
}

bool x652_ccci_md1_powered(void)
{
	return atomic_read(&x652_md1_powered) != 0;
}

/*
 * True if [base, base + size) lies inside one /reserved-memory child whose
 * name contains "ccci" (LK's mblock-N-ccci, pl_lk mblock_reserve-R[18..20]
 * name:ccci), and, if need_nomap, that child has "no-map". Reads the device
 * tree only.
 */
static bool x652_in_ccci_carveout(phys_addr_t base, u64 size, bool need_nomap)
{
	struct device_node *parent, *child;
	struct reserved_mem *rmem;
	bool ok = false;

	if (!base || !size || base + size < base)
		return false;
	parent = of_find_node_by_path("/reserved-memory");
	if (!parent)
		return false;
	for_each_child_of_node(parent, child) {
		if (!strstr(child->full_name, "ccci"))
			continue;
		if (need_nomap && !of_property_read_bool(child, "no-map"))
			continue;
		rmem = of_reserved_mem_lookup(child);
		if (rmem && base >= rmem->base &&
				base + size <= rmem->base + rmem->size) {
			ok = true;
			of_node_put(child);
			break;
		}
	}
	of_node_put(parent);
	return ok;
}

/*
 * Preconditions for touching MD1. 4.9 does no MD image load, signature check
 * or EMI MPU programming in the kernel on MT6765: LK verifies md1rom/md1dsp/
 * md1drdi from the md1img partition, places them at 0xae000000, sets the MD
 * MPU regions and the MD address remap, and hands the result over in
 * /chosen/ccci,modem_info_v2 (4.9 md_cd_start() "modem image ready, bypass
 * load", modem_sys1.c:437-450; ccci_util_lib_load_img.c:1199-1253 only
 * parses the header copy LK passed). So the kernel only checks LK's result.
 */
static const char *x652_md1_not_ready(void)
{
	phys_addr_t rom_base = 0, smem_base = 0, ccb_base = 0;
	unsigned int rom_size = 0, smem_size = 0, ccb_size = 0;

	if (!modem_run_env_ready(MD_SYS1))
		return "LK did not load MD1 (lk_md not Enabled or LK load errno != 0)";
	if (get_md_resv_mem_info(MD_SYS1, &rom_base, &rom_size,
			&smem_base, &smem_size))
		return "no MD1 memory layout from LK";
	if (!x652_in_ccci_carveout(rom_base, rom_size, false))
		return "MD1 ROM/RAM is not inside a ccci reserved-memory node";
	if (!x652_in_ccci_carveout(smem_base, smem_size, true))
		return "AP<->MD1 share memory is not inside a no-map ccci reserved-memory node";
	get_md_resv_ccb_info(MD_SYS1, &ccb_base, &ccb_size);
	if (ccb_size && !x652_in_ccci_carveout(ccb_base, ccb_size, true))
		return "MD1 CCB/csmem is not inside a no-map ccci reserved-memory node";
	return NULL;
}

bool x652_ccci_power_on_allowed(int md_id, const char *what)
{
	const char *why = NULL;

	if (md_id != MD_SYS1)
		why = "only MD1 exists on the X652";
	else if (!power_on)
		why = "MD1 power-on not enabled (power_on=0)";
	else if (!probe_hw)
		why = "power_on=1 needs probe_hw=1";
	else
		why = x652_md1_not_ready();
#ifndef X652_CCCI_PROBE_HW
	why = "this build has no X652_CCCI_PROBE_HW";
#endif

	if (why) {
		pr_err("x652-ccci: md%d %s refused: %s\n", md_id + 1, what, why);
		return false;
	}
	pr_info("x652-ccci: md%d %s allowed (power_on=1)\n", md_id + 1, what);
	return true;
}

/*
 * Test trigger (not in 4.9): 4.9 starts MD1 only from the CCCI_IOC_DO_START_MD
 * ioctl of a task named ccci_mdinit (fsm/ccci_fsm_ioctl.c:437, 505-517).
 * The stock X652 ccci_mdinit is 32-bit; the kernel-only device test has no
 * mdinit, so start_md1/stop_md1 append the same FSM commands the ioctls
 * append (CCCI_COMMAND_START flag 0 as this tree's ioctl; CCCI_COMMAND_STOP
 * flag 0 = CCCI_IOC_DO_STOP_MD with data 0). Both still go through
 * fsm_routine_start()'s x652_ccci_power_on_allowed().
 */
static int x652_md1_cmd(enum CCCI_FSM_COMMAND cmd, const char *name)
{
	struct ccci_fsm_ctl *ctl;

	if (!power_on || !probe_hw) {
		pr_err("x652-ccci: %s refused: needs power_on=1 probe_hw=1\n", name);
		return -EPERM;
	}
	ctl = fsm_get_entity_by_md_id(MD_SYS1);
	if (!ctl) {
		pr_err("x652-ccci: %s refused: no MD1 FSM (modem not probed)\n", name);
		return -ENODEV;
	}
	pr_info("x652-ccci: %s: appending FSM command %d\n", name, cmd);
	return fsm_append_command(ctl, cmd, 0);
}

static int x652_start_md1_set(const char *val, const struct kernel_param *kp)
{
	bool v;
	int ret = kstrtobool(val, &v);

	if (ret)
		return ret;
	return v ? x652_md1_cmd(CCCI_COMMAND_START, "start_md1") : 0;
}

static int x652_stop_md1_set(const char *val, const struct kernel_param *kp)
{
	bool v;
	int ret = kstrtobool(val, &v);

	if (ret)
		return ret;
	return v ? x652_md1_cmd(CCCI_COMMAND_STOP, "stop_md1") : 0;
}

static int x652_md1_state_get(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%d %s\n", (int)ccci_fsm_get_md_state(MD_SYS1),
		x652_ccci_md1_powered() ? "powered" : "off");
}

static const struct kernel_param_ops x652_start_md1_ops = {
	.set = x652_start_md1_set,
};
static const struct kernel_param_ops x652_stop_md1_ops = {
	.set = x652_stop_md1_set,
};
static const struct kernel_param_ops x652_md1_state_ops = {
	.get = x652_md1_state_get,
};
module_param_cb(start_md1, &x652_start_md1_ops, NULL, 0200);
MODULE_PARM_DESC(start_md1, "Write 1 to start MD1 (test trigger; needs power_on=1 probe_hw=1).");
module_param_cb(stop_md1, &x652_stop_md1_ops, NULL, 0200);
MODULE_PARM_DESC(stop_md1, "Write 1 to stop MD1 (test trigger; needs power_on=1 probe_hw=1).");
module_param_cb(md1_state, &x652_md1_state_ops, NULL, 0444);
MODULE_PARM_DESC(md1_state, "MD1 FSM state (enum MD_STATE: 1 GATED, 2 HS1 wait, 3 HS2 wait, 4 READY, 5 EXCEPTION) and power.");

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
		pr_info("x652-ccci: eccci core ready (MD_GENERATION %d), platform drivers registered (probe_hw), power_on=%d\n",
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

MODULE_DESCRIPTION("X652 MT6765 CCCI (eccci) driver, stage M4 (MD1 power-on behind power_on=1)");
MODULE_LICENSE("GPL");
