load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 6.12: MediaTek ION compatibility over DMA-BUF heaps, /dev/ion for the
# DDK 1.13 userspace (gralloc.rogue, libgralloc_extra). Source: the Cubot P50
# Linux 7.3 ion-compat (kelexine/android_kernel_cubot_mt6765-7.3 e09014fba,
# drivers/misc/mediatek/ion-compat), copied with its layout from
# platform/drivers/ion-compat; its Makefile builds core + ioctl + mtk into one
# object (ion-compat.o), the KUnit file is not built. Buffers come from the
# "system" / "system-uncached" heaps of x652-system-heap.ko. M4U code is under
# IS_ENABLED(CONFIG_MTK_M4U), which this kernel does not set.
define_mgk_ddk_ko(
    name = "ion-compat",
    srcs = [
        "ion_compat_core.c",
        "ion_compat_internal.h",
        "ion_compat_ioctl.c",
        "ion_compat_mtk.c",
        "include/ion.h",
        "include/ion_drv.h",
        "include/ion_priv.h",
        "include/mtk_ion.h",
        "include/uapi_ion.h",
        "include/mtk/ion_drv.h",
        "include/mtk/mtk_ion.h",
    ],
    includes = [
        "include",
    ],
)
