/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 shim for <mt-plat/mtk_boot_common.h>. The CCCI code needs only the
 * boot mode numbers: ccci_modem.c get_boot_mode_from_dts() compares the
 * bootmode word of /chosen "atag,boot" with them. Values from 4.9
 * include/mt-plat/mtk_boot_common.h:18-31 (the LK tag uses the same enum).
 * get_boot_mode() and friends are not provided (no caller is built:
 * port_proxy.c uses them only without DISABLE_MTK_BOOT_MODE, which
 * mtk_ccci_common.h defines).
 */
#ifndef _X652_MTK_BOOT_COMMON_H
#define _X652_MTK_BOOT_COMMON_H

enum boot_mode_t {
	NORMAL_BOOT = 0,
	META_BOOT = 1,
	RECOVERY_BOOT = 2,
	SW_REBOOT = 3,
	FACTORY_BOOT = 4,
	ADVMETA_BOOT = 5,
	ATE_FACTORY_BOOT = 6,
	ALARM_BOOT = 7,
	KERNEL_POWER_OFF_CHARGING_BOOT = 8,
	LOW_POWER_OFF_CHARGING_BOOT = 9,
	DONGLE_BOOT = 10,
	UNKNOWN_BOOT
};

#endif
