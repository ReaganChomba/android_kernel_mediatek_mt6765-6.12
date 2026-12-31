load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 6.12 CONNSYS stage 4: Bluetooth, package
# kernel_device_modules-6.12/drivers/misc/mediatek/connectivity/x652_bt (the
# tree platform/drivers/connectivity/bt is copied here with its layout).
# Source: danya2271/kuroneko_r_mt6765 9c94c431
# drivers/misc/mediatek/connectivity/bt/mt66xx/legacy (see README.md); built
# for manual loading only (manifest test_modules).

# bt_drv.ko: /dev/stpbt (major 192), H4 over STP/BTIF, BT func on/off
# through WMT. Objects and flags: Makefile.4.9-reference for the X652 4.9
# config (CONFIG_MTK_COMBO_BT=y, CFG_BT_PM_QOS_CONTROL unset -> PM_QOS_CONTROL=0,
# CONFIG_BT_DRV_BUILD_IN unset -> module), WMT_IDC_SUPPORT=0 as the X652 6.12
# WMT (4.9: CONFIG_MTK_CONN_LTE_IDC_SUPPORT=y; only selects a header path in
# this driver). Objects as the stock X652 bt_drv.ko: stp_chrdev_bt.o and
# fw_log_bt.o (/dev/fw_log_bt; CONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH is set in
# the 6.12 config: without fw_log_bt.o, CI run 52824443408 failed modpost on
# fw_log_bt_init/fw_log_bt_exit/bt_state_notify). dbg_bt.o is not built: it
# is not in the stock module.
define_mgk_ddk_ko(
    name = "bt_drv",
    srcs = [
        "stp_chrdev_bt.c",
        "fw_log_bt.c",
    ],
    hdrs = glob(["*.h"]),
    includes = ["."],
    copts = [
        "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/mt-plat",
        "-Wno-error",
    ],
    local_defines = [
        "PM_QOS_CONTROL=0",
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
