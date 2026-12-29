load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 6.12: MediaTek GED (/proc/ged), needed by the DDK 1.13 userspace
# (libgralloc_extra GE alloc/get/set, libged, libsrv_um). The tree
# platform/drivers/gpu/mediatek-ged mirrors drivers/gpu/mediatek (ged/, hal/,
# mt-plat/, gpufreq/include/) and is copied here with its layout.
# Objects: the ged/Makefile list (with ged_debugFS.o, CONFIG_DEBUG_FS=y) plus
# hal/mtk_gpu_utility.c (the mtk_*_fp registry GED calls; built-in in the 4.19
# tree, here part of ged.ko). Options: the Makefile's user build without its
# gpufreq/DVFS/KPI ones: no MTK_GPU_DVFS (ged.c then builds MediaTek's own
# "fake gpufreq API set"), no MTK_GED_KPI, GED_KPI_CPU_BOOST, GED_FDVFS_ENABLE
# or MET_USER_EVENT_SUPPORT; GED_DVFS_DEBUG_BUF and GED_DEBUG_FS kept.
define_mgk_ddk_ko(
    name = "ged",
    srcs = [
        "ged/src/ged_debugFS.c",
        "ged/src/ged.c",
        "ged/src/ged_base.c",
        "ged/src/ged_main.c",
        "ged/src/ged_sysfs.c",
        "ged/src/ged_hal.c",
        "ged/src/ged_log.c",
        "ged/src/ged_bridge.c",
        "ged/src/ged_monitor_3D_fence.c",
        "ged/src/ged_notify_sw_vsync.c",
        "ged/src/ged_hashtable.c",
        "ged/src/ged_thread.c",
        "ged/src/ged_ge.c",
        "ged/src/ged_dvfs.c",
        "ged/src/ged_gpu_tuner.c",
        "ged/src/ged_kpi.c",
        "hal/mtk_gpu_utility.c",
    ],
    hdrs = glob(["**/*.h"]),
    includes = [
        ".",
        "ged/include",
        "ged/src",
        "gpufreq/include",
        "mt-plat",
    ],
    copts = [
        "-include",
        "$(location ged/include/config_kernel_user.h)",
        "-Wno-error",
    ],
    local_defines = [
        "GED_DVFS_DEBUG_BUF",
        "GED_DEBUG_FS",
        "X652_GPU_HAL_IN_GED",
    ],
)
