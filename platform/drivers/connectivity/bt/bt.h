/*
*  Copyright (C) 2016 MediaTek Inc.
*
* This program is free software: you can redistribute it and/or modify it under the terms of the
* GNU General Public License version 2 as published by the Free Software Foundation.
*
* This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
* without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
* See the GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License along with this program.
* If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef _BT_EXP_H_
#define _BT_EXP_H_

#include <linux/init.h>
#include <linux/module.h>
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/sched.h>
#include <asm/current.h>
#include <linux/uaccess.h>
#include <linux/fcntl.h>
#include <linux/poll.h>
#include <linux/time.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/printk.h>
#include <linux/uio.h>
#include <linux/workqueue.h>

#include "wmt_exp.h"
#include "stp_exp.h"


#define TRUE   1
#define FALSE  0

/* Flags to control BT FW log flow */
#define OFF 0x00
#define ON  0xff

#define PFX                     "[MTK-BT]"
#define BT_LOG_DBG              4
#define BT_LOG_INFO             3
#define BT_LOG_WARN             2
#define BT_LOG_ERR              1
#define RAW_MAX_BYTES           30

static uint8_t raw_buf[RAW_MAX_BYTES * 5 + 10] __maybe_unused;
extern UINT32 gBtDbgLevel;

/*
 * X652 6.12: the reference compiles every log to nothing; the stock X652
 * bt_drv.ko (sha256 cea50b67...) prints "[MTK-BT] %s: ..." at err (3), warn
 * (4) and info (6) level and has no debug strings, so do the same: info and
 * up are printed (gated by gBtDbgLevel, default BT_LOG_INFO), debug is
 * compiled out (format still checked).
 */
#define BT_LOG_PRT_DBG(fmt, arg...) \
	no_printk(PFX " %s: " fmt, __func__, ##arg)
#define BT_LOG_PRT_INFO(fmt, arg...) \
	do { if (gBtDbgLevel >= BT_LOG_INFO) \
		pr_info(PFX " %s: " fmt, __func__, ##arg); } while (0)
#define BT_LOG_PRT_WARN(fmt, arg...) \
	do { if (gBtDbgLevel >= BT_LOG_WARN) \
		pr_warn(PFX " %s: " fmt, __func__, ##arg); } while (0)
#define BT_LOG_PRT_ERR(fmt, arg...) \
	do { if (gBtDbgLevel >= BT_LOG_ERR) \
		pr_err(PFX " %s: " fmt, __func__, ##arg); } while (0)
#define BT_LOG_PRT_INFO_RATELIMITED(fmt, arg...) \
	do { if (gBtDbgLevel >= BT_LOG_INFO) \
		pr_info_ratelimited(PFX " %s: " fmt, __func__, ##arg); } while (0)

#define BT_LOG_PRT_DBG_RAW(p, l, fmt, ...)	((void)0)

#define BT_LOG_PRT_INFO_RAW(p, l, fmt, ...)	((void)0)

struct bt_dbg_st {
	bool trx_enable;
	uint16_t trx_opcode;
	struct completion trx_comp;
	void(*trx_cb) (char *buf, int len);
	int rx_len;
	char rx_buf[64];
};

struct pm_qos_ctrl {
	struct semaphore sem;
	struct workqueue_struct *task;
	struct delayed_work work;
	u_int8_t is_hold;
};

/* *****************************************************************************************
 * BT Logger Tool will send 3 levels(Low, SQC and Debug)
 * Driver will not check its range so we can provide capability of extention.
 ******************************************************************************************/
#define DEFAULT_LEVEL 0x02 /* 0x00:OFF, 0x01: LOW POWER, 0x02: SQC, 0x03: DEBUG */

/*
 * X652 6.12: optional parts of the reference that the stock X652 bt_drv.ko
 * does not have (no bt_dbg/register_pm_notifier/ioremap/pm_qos imports,
 * no "bt_dbg" strings) are off: /proc/driver/bt_dbg (dbg_bt.c, not
 * imported), the suspend-time HOST_MAILBOX register read and trace_printk.
 */
#ifndef BT_DBG_PROC_SUPPORT
#define BT_DBG_PROC_SUPPORT 0
#endif
#ifndef BT_PM_NOTIFY_SUPPORT
#define BT_PM_NOTIFY_SUPPORT 0
#endif
#ifndef BT_FTRACE_SUPPORT
#define BT_FTRACE_SUPPORT 0
#endif

extern int  fw_log_bt_init(void);
extern void fw_log_bt_exit(void);
extern void bt_state_notify(UINT32 on_off);
extern ssize_t send_hci_frame(const PUINT8 buf, size_t count);

#endif

