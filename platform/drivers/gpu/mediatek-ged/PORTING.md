# MediaTek GED for the X652 6.12 kernel (ged.ko)

Needed by the DDK 1.13@5776728 userspace (Motorola mt6765 set, workspace only):
libgralloc_extra -> libged ged_ge_alloc/get/set/query; libsrv_um/libGLESv2 ->
ged_create, ged_query_info, ged_boost_gpu_freq, ged_log_*. libged opens
/proc/ged O_RDONLY + FD_CLOEXEC (disassembled ged_bridge_open), so the 0644
mode from ged_main.c is enough for system, app and untrusted_app processes.

## Provenance
- Verbatim: OnePlusOSS/android_kernel_4.19_oneplus_mt6765
  d178aca45689ff6438f0cf803c8a8978fab621bb, drivers/gpu/mediatek/{ged/,
  hal/mtk_gpu_utility.c, mt-plat/mtk_gpu_utility.h,
  gpufreq/include/mtk_gpufreq.h}; sha256 per file in SOURCES.oneplus.
- Then the files changed by kelexine/android_kernel_cubot_mt6765-7.3
  e09014fbab9d09cf92cb09993e1626fd0da63c92 (19 GED files + the 3 others).
- Then the X652 6.12 changes below (git history of this directory).

## X652 changes
- ged_main.c, ged_dvfs.c: unused <mt-plat/aee.h>, <mt-plat/mtk_boot.h> not
  included; disp_session.h only for the MT6755/57/97 GED_FPS branch.
- ged_base.c: <linux/pid.h> for task_tgid_nr().
- ged_notify_sw_vsync.c: hrtimer_init + .function below 6.13 (no hrtimer_setup
  in 6.12).
- hal/mtk_gpu_utility.c: built into ged.ko; its empty init/exit compiled out
  (X652_GPU_HAL_IN_GED).

## Build options (platform/ddk/drivers_gpu_ged.BUILD)
Kept: GED_DVFS_DEBUG_BUF, GED_DEBUG_FS. Left out, compared with the Makefile:
MTK_GPU_DVFS, MET_USER_EVENT_SUPPORT, MTK_GED_KPI, GED_KPI_CPU_BOOST,
GED_FDVFS_ENABLE (unused), the CONFIG_MTK_GPU_COMMON_DVFS_SUPPORT set
(ENABLE_COMMON_DVFS, ENABLE_TIMER_BACKUP, GED_DVFS_ENABLE, GED_ENABLE_FB_DVFS,
GED_ENABLE_DYNAMIC_DVFS_MARGIN, GED_ENABLE_TIMER_BASED_DVFS_MARGIN,
GED_CONFIGURE_LOADING_BASE_DVFS_STEP, GED_ENABLE_DVFS_LOADING_MODE),
GED_MODULE_LATE_INIT, GED_LOG_SIZE_LIMITED, GED_BUFFER_LOG_DISABLE.
CONFIG_MTK_GPU_SUPPORT is =m in mgk_64_k612_defconfig, so its #ifdef blocks
(ged_dump_fw -> MTKFWDump in pvrsrvkm) stay off: ged.ko has no dependencies.

## What is stubbed (MediaTek's own code, nothing invented)
- gpufreq: without MTK_GPU_DVFS, ged.c:47-191 builds MediaTek's "fake gpufreq
  API set": every mt_gpufreq_* returns 0 (cur freq/index/volt, table_num 0,
  thermal limit, power limits) or does nothing (target, CG/MTCMOS, loading).
- DVFS policy: ged_dvfs_run() returns at gpu_dvfs_enable == 0 (only set to 1
  under ENABLE_COMMON_DVFS); no caller is built anyway. Frequency commits go
  through ged_dvfs_gpu_freq_commit_fp, which nothing registers.
- OPP statistics: the "mediatek,ged" platform probe returns -EPROBE_DEFER with
  0 OPPs (table not allocated; every use checks for NULL / oppsize). Does not
  affect /proc/ged, created first in ged_init().
- KPI (MTK_GED_KPI off): the ged_kpi_* entry points take their #else paths.
- Boost (bridge 3): ged_dvfs_set_bottom_gpu_freq computes on table_num - 1
  (wraps to UINT_MAX) but only passes it to the fake get_freq_by_idx and the
  unregistered commit pointer; no array is indexed.
- query_info GED_MAX_FREQ_IDX returns 0u - 1 (MediaTek's fake behaviour).

## Bridge coverage against the 1.13 libged (ioctl _IOWR('g', nr, 40))
Present: 0-2 log, 3 boost, 5 query_info, 6 notify_vsync, 7-8 dvfs probe/um
return, 9 event_notify, 10 wait_hw_vsync, 11 query_target_fps, 14
hint_force_mdp, 100 GE alloc, 101 GE get, 102 GE set, 103 gpu_timestamp,
105 GE info (ged_ge_query), 106 gpu_tuner_status. GE in/out sizes match libged
(alloc out 8, get in 16, set out 4, info in 4/out 16).
Missing in this GED, fail with -EFAULT and a zeroed out buffer: 15
query_dvfs_freq_pred, 16 query_gpu_dvfs_info (removed in the Cubot port), 107
ged_dmabuf_set_name, 200 ged_create_timeline.
