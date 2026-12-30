/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 shim for <mt-plat/sync_write.h>, which the MT6765 CCCI headers
 * (eccci/mt6765/ccci_platform.h, ccif_hif_platform.h, cldma_reg.h) include.
 * Same macros as 4.9 include/mt-plat/sync_write.h:25-50 (__KERNEL__ part):
 * a relaxed write followed by mb().
 */
#ifndef _X652_MT_SYNC_WRITE_H
#define _X652_MT_SYNC_WRITE_H

#include <linux/io.h>

#define mt_reg_sync_writel(v, a) \
	do { \
		__raw_writel((v), (void __force __iomem *)((a))); \
		mb(); \
	} while (0)

#define mt_reg_sync_writew(v, a) \
	do { \
		__raw_writew((v), (void __force __iomem *)((a))); \
		mb(); \
	} while (0)

#define mt_reg_sync_writeb(v, a) \
	do { \
		__raw_writeb((v), (void __force __iomem *)((a))); \
		mb(); \
	} while (0)

#define mt_reg_sync_writeq(v, a) \
	do { \
		__raw_writeq((v), (void __force __iomem *)((a))); \
		mb(); \
	} while (0)

#endif
