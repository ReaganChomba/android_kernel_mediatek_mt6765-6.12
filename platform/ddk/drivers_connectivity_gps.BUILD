load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 6.12 CONNSYS stage 5: GNSS, package
# kernel_device_modules-6.12/drivers/misc/mediatek/connectivity/x652_gps (the
# tree platform/drivers/connectivity/gps is copied here with its layout).
# Source: danya2271/kuroneko_r_mt6765 9c94c431
# drivers/misc/mediatek/connectivity/gps (legacy WMT path; see README.md);
# built for manual or vendor-script loading only (manifest test_modules).

# gps_drv.ko: /dev/stpgps (major 191, GNSS data over STP/BTIF, GPS func
# on/off through WMT), /dev/gps_emi and /dev/fw_log_gps. Objects as the stock
# X652 gps_drv.ko and the 4.9 Makefile (Makefile.4.9-reference) for the X652
# 4.9 config: stp_chrdev_gps.o (CONFIG_MTK_CONN_MT3337_CHIP_SUPPORT unset, no
# L5 / LNA objects for MT6765), gps_emi.o (CONFIG_MTK_GPS_EMI=y on 4.9, given
# here as a define: it is not a 6.12 config symbol) and fw_log_gps.o
# (compiled when CONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH is set, as fw_log_bt).
# Flags: the 4.9 Makefile ccflags for CONFIG_MTK_COMBO_CHIP="CONSYS_6765"
# (SOC_CO_CLOCK_FLAG=1, WMT_CREATE_NODE_DYNAMIC=1, REMOVE_MK_NODE=0, ARM64,
# MTK_WCN_WMT_STP_EXP_SYMBOL_ABSTRACT), WMT_IDC_SUPPORT=0 as the X652 6.12 WMT,
# plus the WMT header defines gps.h needs (it includes wmt_core.h and
# mtk_wcn_consys_hw.h). X652_GPS_STOCK_ABI selects the stock feature set
# (FW control ioctl 17, no HW suspend ioctls; see gps.h);
# X652_GPS_LISTEN_RST_EVT=0 and X652_GPS_EMI_INIT=0 keep two reference-only
# paths out (README.md "Stock X652 module").
define_mgk_ddk_ko(
    name = "gps_drv",
    srcs = [
        "stp_chrdev_gps.c",
        "gps_emi.c",
        "fw_log_gps.c",
    ],
    hdrs = glob(["*.h"]),
    includes = ["."],
    copts = [
        "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include",
        "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/mt-plat",
        "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/connectivity/common",
        "-Wno-error",
    ],
    local_defines = [
        "CONFIG_MTK_WCN_ARM64",
        "CONFIG_MTK_GPS_EMI=1",
        "WMT_IDC_SUPPORT=0",
        "MTK_WCN_WMT_STP_EXP_SYMBOL_ABSTRACT",
        "SOC_CO_CLOCK_FLAG=1",
        "WMT_CREATE_NODE_DYNAMIC=1",
        "REMOVE_MK_NODE=0",
        "WMT_PLAT_ALPS=1",
        "MTK_WCN_SOC_CHIP_SUPPORT",
        "CONSYS_PMIC_CTRL_6635=1",
        "X652_WMT_AEE=0",
        "X652_GPS_STOCK_ABI",
        "X652_GPS_LISTEN_RST_EVT=0",
        "X652_GPS_EMI_INIT=0",
    ],
    header_deps = [
        "//kernel_device_modules-6.12/drivers/misc/mediatek/connectivity/x652_wmt:wmt_drv_headers",
        "//kernel_device_modules-6.12/drivers/misc/mediatek/connectivity:connadp_headers",
    ],
    ko_deps = [
        "//kernel_device_modules-6.12/drivers/misc/mediatek/connectivity/x652_wmt:wmt_drv",
    ],
)
