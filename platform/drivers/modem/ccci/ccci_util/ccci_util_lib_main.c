// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2015 MediaTek Inc.
 */

#include <linux/module.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/interrupt.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/mm.h>
#include <linux/kfifo.h>

#include <linux/firmware.h>
#include <linux/syscalls.h>
#include <linux/uaccess.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/of.h>
#ifdef CONFIG_OF
#include <linux/of_fdt.h>
#endif
#include <asm/setup.h>
#include <linux/atomic.h>

#include "ccci_util_lib_main.h"

static int __init ccci_util_init(void)
{
	ccci_log_init();
	ccci_util_fo_init();
	ccci_common_sysfs_init();
	ccci_timer_for_md_init();
	ccci_util_broadcast_init();
	ccci_sib_init();
	ccci_util_pin_broadcast_init();

	return 0;
}

/*
 * X652 6.12: a loadable module (4.19: subsys_initcall, built in). It binds no
 * device and has no OF/alias table, so nothing loads it automatically.
 */
static void __exit ccci_util_exit(void)
{
	ccci_util_pin_broadcast_exit();
	ccci_sib_exit();
	ccci_util_broadcast_exit();
	ccci_common_sysfs_exit();
	ccci_util_fo_exit();
	ccci_log_exit();
}

module_init(ccci_util_init);
module_exit(ccci_util_exit);
MODULE_DESCRIPTION("MTK CCCI UTIL Driver");
MODULE_LICENSE("GPL");
