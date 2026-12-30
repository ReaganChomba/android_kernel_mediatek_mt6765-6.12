/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 shim for <mtk_pbm.h> (power budget manager), used by the MD1 power
 * on/off sequence in eccci/mt6765/md_sys1_platform.c. Declarations as 4.9
 * include/mt-plat/mt6765/include/mach/mtk_mdpm_api.h:26-33 (enum) and
 * mtk_pbm.h:26 (kicker_pbm_by_md). The 6.12 port has no PBM/MDPM; the functions
 * are not-ported stubs in x652/x652_ccci_shim.c, reached only by a modem power-on,
 * which this build refuses.
 */
#ifndef _X652_MTK_PBM_H
#define _X652_MTK_PBM_H

#include <linux/types.h>

enum pbm_kicker {
	KR_DLPT,		/* 0 */
	KR_MD1,			/* 1 */
	KR_MD3,			/* 2 */
	KR_CPU,			/* 3 */
	KR_GPU,			/* 4 */
	KR_FLASH		/* 5 */
};

void kicker_pbm_by_md(enum pbm_kicker kicker, bool status);
/* 4.9 mtk_mdpm_api.h:35 (modem power meter, base/power/mdpm_v1) */
void init_md_section_level(enum pbm_kicker kicker);

#endif
