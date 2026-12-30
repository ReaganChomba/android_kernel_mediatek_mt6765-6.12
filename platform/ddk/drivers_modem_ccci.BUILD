load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 6.12 CCCI (modem), stage M1/M2 groundwork. Sources: Motorola's MT6765
# 4.19 CCCI (LineageOS/android_kernel_motorola_mt6765 2e297cee, see
# SOURCES.motorola), whose ABI the Lineage motorola mt6765-common userspace
# expects; tree platform/drivers/modem/ccci copied here with its layout.
#
# ccci_util_lib: the ccci_util/Makefile object list (lib_fo, load_img, sys,
# private_log, time, main, ld_md_errno, broadcast, pin_broadcast, sib, md_rat),
# as a module. It parses LK's /chosen ccci,modem_info_v2 hand-off and tag list
# (read only by default), and creates /sys/kernel/ccci/*, /proc/ccci_dump,
# /proc/ccci_log, /dev/ccci_md*_sta and /dev/ccci_pin_sta. It powers nothing and
# binds no device. Manifest "autoload": false: never in modules.load.
# -Wno-error: imported vendor code (as ged.ko); warnings stay in the build log.
define_mgk_ddk_ko(
    name = "ccci_util_lib",
    srcs = [
        "ccci_util/ccci_util_lib_fo.c",
        "ccci_util/ccci_util_lib_load_img.c",
        "ccci_util/ccci_util_lib_sys.c",
        "ccci_util/ccci_private_log.c",
        "ccci_util/ccci_util_lib_time.c",
        "ccci_util/ccci_util_lib_main.c",
        "ccci_util/ccci_util_ld_md_errno.c",
        "ccci_util/ccci_util_broadcast.c",
        "ccci_util/ccci_util_pin_broadcast.c",
        "ccci_util/ccci_util_sib.c",
        "ccci_util/ccci_util_md_rat.c",
    ],
    hdrs = glob(["**/*.h"]),
    includes = [
        "ccci_util",
        "include",
    ],
    copts = [
        "-Wno-error",
    ],
)
