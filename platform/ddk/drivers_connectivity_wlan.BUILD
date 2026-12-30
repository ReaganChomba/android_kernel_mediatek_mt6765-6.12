load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 6.12 CONNSYS stage 3: Wi-Fi, package
# kernel_device_modules-6.12/drivers/misc/mediatek/connectivity/x652_wlan (the
# tree platform/drivers/connectivity/wlan is copied here with its layout).
# Source: danya2271/kuroneko_r_mt6765 9c94c431 drivers/misc/mediatek/connectivity/wlan
# (see adaptor/README.md); built for manual loading only (manifest test_modules).

# /dev/wmtWifi and /dev/fw_log_wifi. Objects and flags: adaptor/Makefile.4.9-reference
# without conninfra (ADAPTOR_OPTS unset), CONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH=y
# (fw_log_wifi.o), WMT_IDC_SUPPORT=0 as the X652 6.12 WMT.
define_mgk_ddk_ko(
    name = "wmt_chrdev_wifi",
    srcs = [
        "adaptor/wmt_cdev_wifi.c",
        "adaptor/fw_log_wifi.c",
    ],
    hdrs = glob(["adaptor/*.h"]),
    includes = ["adaptor"],
    copts = [
        "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/mt-plat",
        "-Wno-error",
    ],
    local_defines = [
        "CFG_ANDORID_CONNINFRA_SUPPORT=0",
        "CFG_ANDORID_CONNINFRA_COREDUMP_SUPPORT=0",
        "WMT_IDC_SUPPORT=0",
        "MTK_WCN_WMT_STP_EXP_SYMBOL_ABSTRACT",
        "CREATE_NODE_DYNAMIC=1",
    ],
    header_deps = [
        "//kernel_device_modules-6.12/drivers/misc/mediatek/connectivity/x652_wmt:wmt_drv_headers",
    ],
    ko_deps = [
        "//kernel_device_modules-6.12/drivers/misc/mediatek/connectivity/x652_wmt:wmt_drv",
    ],
)
