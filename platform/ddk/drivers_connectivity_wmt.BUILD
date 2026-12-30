load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")
load("//build/kernel/kleaf:kernel.bzl", "ddk_headers")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 6.12 CONNSYS stage 2: WMT core + MT6765 platform, wmt_drv.ko, package
# kernel_device_modules-6.12/drivers/misc/mediatek/connectivity/x652_wmt (the
# tree platform/drivers/connectivity/wmt is copied here with its layout).
#
# Source: danya2271/kuroneko_r_mt6765 9c94c431 drivers/misc/mediatek/connectivity/common
# (the WMT that ran Wi-Fi on the X652 4.9 kernel, 2026-12-11) with the X652 4.9
# adaptations and the 6.12 API port; see platform/drivers/connectivity/PORTING.md.
#
# Objects: Makefile.4.9-reference for CONFIG_MTK_COMBO_CHIP="CONSYS_6765"
# (CONNSYS_PLATFORM=mt6765), user build, without the two objects it does not
# build for a user build or at all: test/wmt_step_test.o (eng only, not
# imported) and wmt_plat_stub.o (commented out in that Makefile).
#
# Flags: the 4.9 Makefile ccflags for that configuration (ARM64, SOC chip,
# GEN2 WLAN tag, no MT6631 A-die string -> CONSYS_PMIC_CTRL_6635=1, exactly as
# the working 4.9 build), except:
#  - WMT_IDC_SUPPORT=0: no CCCI/conn_md module in the 6.12 closure (4.9: 1).
#  - X652_WMT_AEE=0: aee_aed is not in the closure; WMT asserts are logged
#    only (replaces IS_ENABLED(CONFIG_MTK_AEE_AED) in osal/stp_dbg).
#  - X652_NO_FB_NOTIFY: no fbdev blank notifier on 6.12 (DRM display).
#
# Not loaded at boot: this module is built for manual loading only (manifest
# "test_modules"); it binds mediatek,mt6765-consys like x652-consys-probe, so
# only one of the two may be loaded.
define_mgk_ddk_ko(
    name = "wmt_drv",
    srcs = [
        "common_detect/wmt_detect_pwr.c",
        "common_detect/wmt_detect.c",
        "common_detect/sdio_detect.c",
        "common_detect/mtk_wcn_stub_alps.c",
        "common_detect/wmt_gpio.c",
        "common_detect/drv_init/fm_drv_init.c",
        "common_detect/drv_init/conn_drv_init.c",
        "common_detect/drv_init/bluetooth_drv_init.c",
        "common_detect/drv_init/wlan_drv_init.c",
        "common_detect/drv_init/common_drv_init.c",
        "common_detect/drv_init/gps_drv_init.c",
        "common_main/platform/mt6765.c",
        "common_main/platform/wmt_plat_alps.c",
        "common_main/platform/mtk_wcn_consys_hw.c",
        "common_main/platform/mtk_wcn_cmb_hw.c",
        "common_main/core/wmt_ic_6628.c",
        "common_main/core/wmt_conf.c",
        "common_main/core/stp_core.c",
        "common_main/core/wmt_ctrl.c",
        "common_main/core/wmt_func.c",
        "common_main/core/wmt_core.c",
        "common_main/core/psm_core.c",
        "common_main/core/wmt_ic_soc.c",
        "common_main/core/wmt_lib.c",
        "common_main/core/wmt_ic_6620.c",
        "common_main/core/stp_exp.c",
        "common_main/core/wmt_ic_6632.c",
        "common_main/core/wmt_exp.c",
        "common_main/core/btm_core.c",
        "common_main/core/wmt_ic_6630.c",
        "common_main/linux/hif_sdio.c",
        "common_main/linux/stp_dbg_soc.c",
        "common_main/linux/stp_dbg_combo.c",
        "common_main/linux/osal.c",
        "common_main/linux/wmt_dev.c",
        "common_main/linux/stp_sdio.c",
        "common_main/linux/bgw_desense.c",
        "common_main/linux/wmt_idc.c",
        "common_main/linux/stp_uart.c",
        "common_main/linux/wmt_dbg.c",
        "common_main/linux/stp_dbg.c",
        "common_main/linux/wmt_user_proc.c",
        "common_main/linux/wmt_proc_dbg.c",
        "common_main/linux/wmt_alarm.c",
        "common_main/linux/fw_log_wmt.c",
        "common_main/linux/wmt_step.c",
        "common_main/linux/stp_btif.c",
        "debug_utility/ring.c",
        "debug_utility/ring_emi.c",
        "debug_utility/connsys_debug_utility.c",
    ],
    hdrs = glob(["**/*.h"]),
    includes = [
        "common_main/include",
        "common_main/linux/include",
        "common_main/platform/include",
        "common_main/core/include",
        "common_detect",
        "common_detect/drv_init/inc",
        "debug_utility",
    ],
    copts = [
        "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include",
        "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/mt-plat",
        "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/btif/common/inc",
        "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/connectivity/common",
        "-Wno-error",
    ],
    local_defines = [
        "CONFIG_MTK_WCN_ARM64",
        "WMT_IDC_SUPPORT=0",
        "MTK_WCN_WMT_STP_EXP_SYMBOL_ABSTRACT",
        "CONSYS_PMIC_CTRL_6635=1",
        "WMT_PLAT_ALPS=1",
        "MTK_WCN_SOC_CHIP_SUPPORT",
        "MTK_WCN_WLAN_GEN2",
        "WMT_UART_RX_MODE_WORK=0",
        "WMT_SDIO_MODE=1",
        "WMT_CREATE_NODE_DYNAMIC=1",
        # user build, as stock (TARGET_BUILD_VARIANT=user): no WMT debug
        # support, no CFG_WMT_STEP; CONFIG_MTK_DEVAPC is not in the closure.
        "WMT_DBG_SUPPORT=0",
        "WMT_DEVAPC_DBG_SUPPORT=0",
        "X652_WMT_AEE=0",
        "X652_NO_FB_NOTIFY",
    ],
    header_deps = [
        "//kernel_device_modules-6.12/drivers/misc/mediatek/btif:btif_drv_headers",
        "//kernel_device_modules-6.12/drivers/misc/mediatek/connectivity:connadp_headers",
        "//kernel-6.12:x652_mmc_core_headers",
    ],
    ko_deps = [
        "//kernel_device_modules-6.12/drivers/misc/mediatek/btif:btif_drv",
        "//kernel_device_modules-6.12/drivers/misc/mediatek/connectivity:connadp",
    ],
)

# WMT export headers for the consumers (wmt_chrdev_wifi, wlan_drv_gen4m):
# wmt_exp.h, stp_exp.h and what they include, connsys_debug_utility.h.
ddk_headers(
    name = "wmt_drv_headers",
    hdrs = glob(["**/*.h"]),
    includes = [
        "common_main/include",
        "common_main/linux/include",
        "common_main/platform/include",
        "common_main/core/include",
        "debug_utility",
    ],
)
