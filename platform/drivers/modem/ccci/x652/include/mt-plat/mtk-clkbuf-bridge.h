/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 shim for <mt-plat/mtk-clkbuf-bridge.h>. md_sys1_platform.c calls only
 * clk_buf_set_by_flightmode(), declared as 4.9
 * base/power/include/clkbuf_v1/mtk_clkbuf_ctl.h:61. The 6.12 port has no
 * clkbuf_v1 driver for the MT6357 DCXO yet; the function is a not-ported stub
 * in x652/x652_ccci_shim.c, reached only by a modem power-on/off or flight
 * mode change, which this build refuses.
 */
#ifndef _X652_MTK_CLKBUF_BRIDGE_H
#define _X652_MTK_CLKBUF_BRIDGE_H

#include <linux/types.h>

void clk_buf_set_by_flightmode(bool is_flightmode_on);

#endif
