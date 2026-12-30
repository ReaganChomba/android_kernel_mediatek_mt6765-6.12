// SPDX-License-Identifier: GPL-2.0
/*
 * X652: MTK platform functions the MT6765 eccci calls that the 6.12 port does
 * not have yet. Each is a not-ported stub: it logs and does nothing. All are
 * reached only from a modem power on/off, stop or flight-mode path, which
 * x652_ccci_power_on_allowed() refuses in this build. Before the power-on
 * stage each must be replaced by the real 6.12 driver call, checked against
 * the 4.9 implementation named below. Not exported: module-internal only.
 */
#include <linux/printk.h>
#include <linux/types.h>

#include <mtk_pbm.h>
#include <mt-plat/mtk-clkbuf-bridge.h>

/* 4.9: drivers/misc/mediatek/base/power/pbm (mtk_pbm.h:26). */
void kicker_pbm_by_md(enum pbm_kicker kicker, bool status)
{
	pr_err("x652-ccci: kicker_pbm_by_md(%d, %d) not ported\n", kicker, status);
}

/*
 * 4.9: base/power/mdpm_v1/mtk_mdpm_common.c:49 reads the MD DBM share memory
 * for the power meter. Called from md_cd_smem_sub_region_init()
 * from md_cd_send_runtime_data_v2() (modem_sys1.c), i.e. only in a modem
 * boot handshake.
 */
void init_md_section_level(enum pbm_kicker kicker)
{
	pr_err("x652-ccci: init_md_section_level(%d) not ported\n", kicker);
}

/* 4.9: base/power/clkbuf_v1 (mtk_clkbuf_ctl.h:61), MT6357 DCXO buffers. */
void clk_buf_set_by_flightmode(bool is_flightmode_on)
{
	pr_err("x652-ccci: clk_buf_set_by_flightmode(%d) not ported\n",
		is_flightmode_on);
}

/*
 * 4.9: base/power/spm/mt6765/mtk_spm_utils.c:42 returns
 * !(PCM_REG13_DATA (SPM + 0x134) & R13_MD1_SRCCLKENA (bit 2), pcm_def.h:155).
 * Called by md_cd_pre_stop() (modem_sys1.c) only. Not ported: answers
 * "asleep" so the caller does not spin.
 */
bool spm_is_md1_sleep(void)
{
	pr_err("x652-ccci: spm_is_md1_sleep() not ported\n");
	return true;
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
