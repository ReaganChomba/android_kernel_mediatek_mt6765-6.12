// SPDX-License-Identifier: GPL-2.0
/*
 * X652: the MTK platform helpers the MT6765 eccci calls, ported from the 4.9
 * tree the X652 shipped with (cited per function). Each does what the 4.9
 * function does on the X652 build; where 4.9 drives another subsystem that
 * the 6.12 port does not have, that part is named. None writes an MD, CLDMA
 * or CCIF register. All are reached only from a modem start/stop, flight
 * mode or boot handshake, which x652_ccci_power_on_allowed() refuses unless
 * the module was loaded with power_on=1 probe_hw=1. Not exported.
 */
#include <linux/err.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/printk.h>
#include <linux/regmap.h>
#include <linux/types.h>

#include <mtk_pbm.h>
#include <mt-plat/mtk-clkbuf-bridge.h>

#include "ccci_config.h"
#include "ccci_core.h"

/*
 * PBM. The X652 4.9 build has the power budget manager on: base/power/Makefile:54
 * builds pbm_v4 for MT6765, and DISABLE_PBM_FEATURE is not defined because
 * mach/mtk_pmic.h:21-37 defines DISABLE_DLPT_FEATURE only for
 * CONFIG_FPGA_EARLY_PORTING (not set, x652_h627_defconfig:1230) or
 * PT_DLPT_BRINGUP (0). So kicker_pbm_by_md() (pbm_v4/mtk_pbm.c:439-449) records
 * the MD1 on/off switch in hpf_ctrl.switch_md1 (initially 1, :57;
 * pbm_update_table_info() :344-349) and, if it changed, wakes the PBM thread,
 * which re-divides the battery power budget into CPU (PPM) and GPU limits
 * (pbm_allocate_budget_manager(), :215). It touches no modem hardware.
 * The 6.12 port has no PBM/DLPT budget manager, so only the switch is kept.
 */
static bool x652_pbm_switch_md1 = true;	/* 4.9 hpf_ctrl.switch_md1 = 1 */

void kicker_pbm_by_md(enum pbm_kicker kicker, bool status)
{
	if (kicker != KR_MD1) {
		/* 4.9 :351 warns for KR_MD3, :378 for others */
		pr_warn("x652-ccci: should not kicker %d\n", kicker);
		return;
	}
	if (x652_pbm_switch_md1 == status)
		return;
	x652_pbm_switch_md1 = status;
	pr_info("x652-ccci: PBM MD1 switch %d (no 6.12 budget manager to notify)\n",
		status);
}

/*
 * MDPM. 4.9 base/power/Makefile:58 builds mdpm_v1 for MT6765 with
 * MD_POWER_METER_ENABLE 1 (include/mdpm_v1/mt6765/mtk_mdpm_platform.h:17).
 * md_cd_smem_sub_region_init() (eccci/modem_sys1.c:766-779; here
 * modem_sys1.c, same #ifndef DISABLE_PBM_FEATURE path) calls
 * init_md_section_level(KR_MD1) after filling the DBM region during the boot
 * handshake. 4.9 mdpm_v1/mtk_mdpm_common.c:48-64 then hands the DBM share
 * memory past its guard header (get_smem_start_addr(), port_smem.c:253-268)
 * to init_md1_section_level() (mdpm_v1/mt6765/mtk_mdpm_platform.c:482-546),
 * which writes six 32-bit words the MD reads: the 5-bit section levels per
 * RAT, packed at bits 0/5/10/15/20/25. This is shared DRAM, not a register.
 * Tables: mtk_mdpm_platform.c:36-90 and mtk_mdpm_platform.h:29-158.
 * md1_ccci_ready (:61) only enables 4.9 get_md1_power() for the PBM thread,
 * which 6.12 does not have.
 */
#define X652_MDPM_SECTION_NUM	6
#define X652_MDPM_SECTION_VALUE	0x1F

enum {	/* 4.9 mtk_mdpm_platform.h:55-96 enum share_mem_mapping (u32 index) */
	X652_SECTION_LEVLE_2G = 20,
	X652_SECTION_LEVLE_3G = 21,
	X652_SECTION_LEVLE_4G = 22,
	X652_SECTION_1_LEVLE_4G = 23,
	X652_SECTION_LEVLE_TDD = 35,
	X652_SECTION_1_LEVLE_C2K = 36,
	X652_SHARE_MEM_BLOCK_NUM = 40,
};

/* index 0 is GUARDING_PATTERN (0), sections 1..6 */
static const u32 x652_section_shift[X652_MDPM_SECTION_NUM + 1] = {
	0, 0, 5, 10, 15, 20, 25 };
static const u32 x652_level_2g[X652_MDPM_SECTION_NUM + 1] = {
	0, 31, 29, 25, 21, 13, 0 };
static const u32 x652_level_3g[X652_MDPM_SECTION_NUM + 1] = {
	0, 22, 19, 17, 15, 9, 0 };
static const u32 x652_level_4g_upl1[X652_MDPM_SECTION_NUM + 1] = {
	0, 22, 20, 17, 13, 5, 0 };
static const u32 x652_level_4g_upl2[X652_MDPM_SECTION_NUM + 1] = {
	0, 22, 20, 17, 13, 5, 0 };
static const u32 x652_level_tdd[X652_MDPM_SECTION_NUM + 1] = {
	0, 21, 19, 18, 16, 13, 0 };
static const u32 x652_level_c2k[X652_MDPM_SECTION_NUM + 1] = {
	0, 23, 22, 20, 17, 16, 0 };

static u32 x652_pack_levels(const u32 *level)
{
	u32 v = 0;
	int s;

	for (s = 1; s <= X652_MDPM_SECTION_NUM; s++)
		v |= level[s] << x652_section_shift[s];
	return v;	/* & SECTION_LEN (0xFFFFFFFF) is a no-op */
}

void init_md_section_level(enum pbm_kicker kicker)
{
	void __iomem *share_mem;
	int size = 0;

	if (kicker != KR_MD1) {
		pr_warn("x652-ccci: unknown MD kicker: %d\n", kicker);
		return;
	}
	share_mem = get_smem_start_addr(MD_SYS1, SMEM_USER_RAW_DBM, &size);
	/* 4.9 does not check; the DBM region is CCCI_SMEM_SIZE_DBM + 2 guards */
	if (!share_mem || size < X652_SHARE_MEM_BLOCK_NUM * 4) {
		pr_err("x652-ccci: DBM share memory missing (%d bytes)\n", size);
		return;
	}
	iowrite32(x652_pack_levels(x652_level_2g),
		share_mem + 4 * X652_SECTION_LEVLE_2G);
	iowrite32(x652_pack_levels(x652_level_3g),
		share_mem + 4 * X652_SECTION_LEVLE_3G);
	iowrite32(x652_pack_levels(x652_level_4g_upl1),
		share_mem + 4 * X652_SECTION_LEVLE_4G);
	iowrite32(x652_pack_levels(x652_level_4g_upl2),
		share_mem + 4 * X652_SECTION_1_LEVLE_4G);
	iowrite32(x652_pack_levels(x652_level_tdd),
		share_mem + 4 * X652_SECTION_LEVLE_TDD);
	iowrite32(x652_pack_levels(x652_level_c2k),
		share_mem + 4 * X652_SECTION_1_LEVLE_C2K);
	pr_info("x652-ccci: AP2MD1 section level 2G 0x%x 3G 0x%x 4G_upL1 0x%x 4G_upL2 0x%x TDD 0x%x C2K 0x%x\n",
		ioread32(share_mem + 4 * X652_SECTION_LEVLE_2G),
		ioread32(share_mem + 4 * X652_SECTION_LEVLE_3G),
		ioread32(share_mem + 4 * X652_SECTION_LEVLE_4G),
		ioread32(share_mem + 4 * X652_SECTION_1_LEVLE_4G),
		ioread32(share_mem + 4 * X652_SECTION_LEVLE_TDD),
		ioread32(share_mem + 4 * X652_SECTION_1_LEVLE_C2K));
}

/*
 * clkbuf. 4.9 base/power/clkbuf_v1/mtk_clkbuf_ctl.c:87-95 stores the flag and
 * calls clk_buf_ctrl_bblpm_hw(on), a weak empty function (:77-79) that the
 * MT6765 build does not override (clkbuf_v1/mt6765/mtk_clkbuf_hw.c:219 has only
 * clk_buf_control_bblpm(), a different function). The flag is read only by
 * is_clk_buf_under_flightmode() (:82-85), which no 4.9 code calls. So on the
 * X652 this is a flag store with no DCXO access, and so is the port.
 */
static bool x652_clkbuf_flightmode;

void clk_buf_set_by_flightmode(bool is_flightmode_on)
{
	x652_clkbuf_flightmode = is_flightmode_on;
	pr_info("x652-ccci: clk_buf flight mode %d (4.9: flag only)\n",
		is_flightmode_on);
}

/*
 * SPM. 4.9 base/power/spm/mt6765/mtk_spm_utils.c:41-44:
 * !(spm_read(PCM_REG13_DATA) & R13_MD1_SRCCLKENA), with PCM_REG13_DATA =
 * SPM_BASE + 0x134 (mtk_spm_reg.h:99), R13_MD1_SRCCLKENA = bit 2
 * (pcm_def.h:155) and SPM_BASE the "mediatek,sleep" node's reg 0
 * (mtk_spm.c:114-118). The same node exists here (donor mt6765.dts
 * sleep@10006000, a syscon), so this is the same read through its regmap.
 * A read of an AP-side SPM register only; called by md_cd_pre_stop()
 * (modem_sys1.c) while it polls the MD into sleep.
 */
#define X652_SPM_PCM_REG13_DATA		0x134
#define X652_SPM_R13_MD1_SRCCLKENA	BIT(2)

bool spm_is_md1_sleep(void)
{
	static struct regmap *spm;
	unsigned int val;

	if (IS_ERR_OR_NULL(spm)) {
		spm = syscon_regmap_lookup_by_compatible("mediatek,sleep");
		if (IS_ERR(spm)) {
			pr_err("x652-ccci: SPM regmap: %ld\n", PTR_ERR(spm));
			return true;	/* as before: do not spin in pre_stop */
		}
	}
	if (regmap_read(spm, X652_SPM_PCM_REG13_DATA, &val))
		return true;
	return !(val & X652_SPM_R13_MD1_SRCCLKENA);
}

/*
 * 4.9: the X652 defconfig has CONFIG_MTK_ECCCI_C2K=y, which builds the
 * c2k_usb rawbulk gadget (drivers/misc/mediatek/Makefile:54); without it
 * the weak fallback in ccci_util/ccci_util_dummy.c:107 returns 0. The 6.12
 * port has no rawbulk gadget, so this is that same fallback. It is reached
 * only from port_char.c c2k_req_push_to_usb(), i.e. when the rawbulk gadget
 * has switched a C2K channel to USB bypass, which cannot happen here.
 */
int rawbulk_push_upstream_buffer(int transfer_id, const void *buffer,
		unsigned int length); /* 4.9 eccci/port/port_char.h:18 */
int rawbulk_push_upstream_buffer(int transfer_id, const void *buffer,
		unsigned int length)
{
	pr_err_ratelimited("x652-ccci: rawbulk_push_upstream_buffer(%d) not ported\n",
		transfer_id);
	return 0;
}
