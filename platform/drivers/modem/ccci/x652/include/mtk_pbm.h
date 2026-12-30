/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 shim for <mtk_pbm.h> (power budget manager), used by the MD1 power
 * on/off sequence in eccci/mt6765/md_sys1_platform.c. Declarations as 4.9
 * include/mt-plat/mt6765/include/mach/mtk_mdpm_api.h:26-33 (enum) and
 * mtk_pbm.h:26 (kicker_pbm_by_md). The functions are in x652/x652_ccci_shim.c,
 * ported from 4.9 pbm_v4 and mdpm_v1 (see there).
 *
 * DISABLE_PBM_FEATURE stays undefined, as on the X652 4.9 build: 4.9
 * mach/mtk_pbm.h:21-23 defines it only from DISABLE_DLPT_FEATURE, which
 * mach/mtk_pmic.h:21-37 defines only for CONFIG_FPGA_EARLY_PORTING (not set,
 * x652_h627_defconfig:1230) or PT_DLPT_BRINGUP (0). So modem_sys1.c
 * md_cd_smem_sub_region_init() zero-fills the DBM region and calls
 * init_md_section_level(), as 4.9 eccci/modem_sys1.c:766-779 does.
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
