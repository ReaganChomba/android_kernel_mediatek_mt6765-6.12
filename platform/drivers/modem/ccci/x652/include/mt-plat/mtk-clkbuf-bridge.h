/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 shim for <mt-plat/mtk-clkbuf-bridge.h>. md_sys1_platform.c calls only
 * clk_buf_set_by_flightmode(), declared as 4.9
 * base/power/include/clkbuf_v1/mtk_clkbuf_ctl.h:61. On the X652 4.9 build it
 * only stores a flag (no DCXO access); x652/x652_ccci_shim.c does the same.
 */
#ifndef _X652_MTK_CLKBUF_BRIDGE_H
#define _X652_MTK_CLKBUF_BRIDGE_H

#include <linux/types.h>

void clk_buf_set_by_flightmode(bool is_flightmode_on);

#endif
