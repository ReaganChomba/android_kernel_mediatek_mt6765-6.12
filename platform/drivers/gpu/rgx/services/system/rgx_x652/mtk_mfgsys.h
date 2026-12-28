/*
 * Copyright (C) 2015 MediaTek Inc.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 */

/*
 * X652 6.12: interface of the 4.9 rgx_mtk/mt6765/mtk_mfgsys.h that the DDK and
 * sysconfig.c call, kept with the same names and signatures. The 4.9 externs
 * into GED, gpufreq, SSPM, hibernation and the MTK GPU HAL are dropped: none of
 * those drivers exist on the X652 6.12 kernel (see PORTING.md, "MTK glue").
 */

#ifndef MTK_MFGSYS_H
#define MTK_MFGSYS_H

#include "servicesext.h"
#include "rgxdevice.h"

/* Control SW APM is enabled or not (4.9 mtk_mfgsys.h:22-27, MTK_BRINGUP unset) */
#ifndef MTK_BRINGUP
#define MTK_PM_SUPPORT 1
#define MTCMOS_CONTROL 1
#else
#define MTK_PM_SUPPORT 0
#endif

PVRSRV_ERROR MTKMFGSystemInit(void);
void MTKMFGSystemDeInit(void);
void MTKDisablePowerDomain(void);
void MTKFWDump(void);

/* below register interface in RGX sysconfig.c */
PVRSRV_ERROR MTKDevPrePowerState(IMG_HANDLE hSysData,
				PVRSRV_DEV_POWER_STATE eNewPowerState,
				PVRSRV_DEV_POWER_STATE eCurrentPowerState,
				IMG_BOOL bForced);

PVRSRV_ERROR MTKDevPostPowerState(IMG_HANDLE hSysData,
				PVRSRV_DEV_POWER_STATE eNewPowerState,
				PVRSRV_DEV_POWER_STATE eCurrentPowerState,
				IMG_BOOL bForced);

PVRSRV_ERROR MTKSystemPrePowerState(PVRSRV_SYS_POWER_STATE eNewPowerState);

PVRSRV_ERROR MTKSystemPostPowerState(PVRSRV_SYS_POWER_STATE eNewPowerState);

/* X652 6.12: returns 0 or a negative errno (-EPROBE_DEFER is passed on) */
int MTKRGXDeviceInit(PVRSRV_DEVICE_CONFIG *psDevConfig);
int MTKRGXDeviceDeInit(PVRSRV_DEVICE_CONFIG *psDevConfig);

#if defined(MODULE)
int mtk_mfg_async_init(void);
int mtk_mfg_2d_init(void);
#endif

#endif
