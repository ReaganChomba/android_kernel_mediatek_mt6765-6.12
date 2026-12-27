/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * panel power events from x652-display to the FT8006P touch driver.
 *
 * The FT8006P is one chip for screen and touch. On 4.9 the panel driver toggles the
 * touch reset together with the panel reset (lcm_resume, ft8006p_hdp_dsi_vdo_tm_tm_x652.c
 * lines 331-338) while the touch driver is suspended: the TPD fb notifier suspends touch
 * after the panel is off and resumes it after the panel is on (mtk_tpd.c:432-457,
 * FB_EVENT_BLANK is sent after fb_blank, fbmem.c:1067-1073).
 */
#ifndef X652_PANEL_CLIENT_H
#define X652_PANEL_CLIENT_H

#include <linux/notifier.h>

enum x652_panel_event {
	X652_PANEL_OFF_PRE,	/* stop SPI traffic and leave the reset line alone */
	X652_PANEL_OFF_POST,	/* panel and bias off (4.9 x652_fts_suspend runs here) */
	X652_PANEL_ON_POST,	/* bias on, both resets released, init table sent (4.9 x652_fts_resume) */
};

int x652_panel_register_client(struct notifier_block *nb);
int x652_panel_unregister_client(struct notifier_block *nb);
/* 4.9 fts_x652.c x652_fts_esd_work LCD bias ENN/ENP cycle; 0, or -ENODEV/-EBUSY/-EAGAIN */
int x652_panel_bias_cycle(void);

#endif
