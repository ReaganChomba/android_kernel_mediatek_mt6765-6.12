load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 Microtrust TEEI 280 (Soter 280): the 4.9 driver tree
# drivers/misc/mediatek/teei/280 (4.9 01af30d8e, SOURCES.49) copied here with its
# layout (platform/drivers/tee/teei280) and built as one module, x652-teei.ko,
# like the 4.9 obj-y build: private TEE core + soter (/dev/tee0), tz_driver
# (/dev/teei_config, /dev/teei_client, utos sysfs, tz_log), tz_vfs (/dev/tz_vfs),
# tz_dcih, teei_fp (/dev/teei_fp) and ut_keymaster (/dev/ut_keymaster).
# x652_teei.c runs the 4.9 initcalls in 4.9 order. SMC ids, the boot hand-shake
# and all shared structures are the 4.9 code unchanged. Manual load only
# (manifest test_modules); it binds microtrust,utos like x652-teei-probe.
#
# Include order and defines as the 4.9 Makefiles: 280/Makefile:21-25
# (common/include, tz_dcih, public, tz_driver/include), tz_driver/Makefile:16,38-40
# (-I tz_driver, DEBUG_DO, -Wno-error, UT_DMA_ZONE; tz_dcih.c undefines UT_DMA_ZONE
# again as tz_dcih/Makefile has none). DEBUG_DO and MTK_PLATFORM are not used by
# any source. MICROTRUST_TZ_DRIVER_MTK_BOOTPROF: there is no bootprof in 6.12, so
# the boot footprints go to the kernel log (teei_client_main.c:93-97 #else).
define_mgk_ddk_ko(
    name = "x652-teei",
    srcs = [
        "tee/soter/call.c",
        "tee/soter/core.c",
        "tee/tee_client_api.c",
        "tee/tee_core.c",
        "tee/tee_shm.c",
        "tee/tee_shm_pool.c",
        "teei_fp/fp_func.c",
        "tz_dcih/tz_dcih.c",
        "tz_dcih/tz_dcih_test.c",
        "tz_driver/backward_driver.c",
        "tz_driver/fdrv.c",
        "tz_driver/global_function.c",
        "tz_driver/irq_register.c",
        "tz_driver/notify_queue.c",
        "tz_driver/switch_queue.c",
        "tz_driver/sysfs.c",
        "tz_driver/teei_cancel_cmd.c",
        "tz_driver/teei_capi.c",
        "tz_driver/teei_client_main.c",
        "tz_driver/teei_client_transfer_data.c",
        "tz_driver/teei_fp.c",
        "tz_driver/teei_keymaster.c",
        "tz_driver/teei_smc_call.c",
        "tz_driver/tz_log.c",
        "tz_vfs/fp_vendor.c",
        "tz_vfs/vfsFun.c",
        "ut_keymaster/ut_keymaster.c",
        "x652_teei.c",
    ],
    hdrs = glob(["**/*.h"]),
    includes = [
        "common/include",
        "tz_dcih",
        "public",
        "tz_driver/include",
        "tz_driver",
    ],
    copts = [
        "-Wno-error",
        # X652 6.12 diagnostic build: clang reports these as errors by default;
        # demoted so one CI run lists every site (modpost still fails on any
        # undefined symbol). To be removed once the sites are fixed.
        "-Wno-error=implicit-function-declaration",
        "-Wno-error=int-conversion",
        "-Wno-error=incompatible-pointer-types",
        "-Wno-error=incompatible-function-pointer-types",
    ],
    local_defines = [
        "UT_DMA_ZONE",
        "CONFIG_MICROTRUST_TZ_DRIVER_MTK_BOOTPROF=0",
    ],
)
