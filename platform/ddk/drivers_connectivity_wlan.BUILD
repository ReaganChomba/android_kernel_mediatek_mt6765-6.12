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

# /dev/wmtWifi. Objects and flags: adaptor/Makefile.4.9-reference without
# conninfra (ADAPTOR_OPTS unset), WMT_IDC_SUPPORT=0 as the X652 6.12 WMT.
# fw_log_wifi.o is built, but CONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH is not a
# 6.12 Kconfig symbol, so /dev/fw_log_wifi is compiled out here, in wmt_drv
# and in gen4m alike.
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

# wlan_drv_gen4m.ko: the gen4m CONNAC (soc1_0) Wi-Fi driver over AXI (see
# gen4m/README.md). Objects and flags: what gen4m/Makefile.4.9-reference
# builds and defines for MTK_PLATFORM=mt6765 MTK_COMBO_CHIP=CONNAC
# WLAN_CHIP_ID=6765 CONFIG_MTK_COMBO_WIFI_HIF=axi MTK_ANDROID_WMT=y
# MTK_ANDROID_EMI=y (evaluated with GNU make), plus
# os/linux/plat/mt6765/plat_priv.c (the 4.9 platform Kbuild object), except:
#  - CFG_BUILT_IN_DRIVER=0: loadable module, as the X652 4.9 module build.
#  - CONFIG_MTK_EMI is not defined: no mt_emi_api on 6.12. plat_priv.c's
#    !CONFIG_MTK_EMI branch locks Wi-Fi EMI MPU region 29 itself with the 4.9
#    ATF SMCs and the stock permissions (x652_emi_mpu=0 skips it); wmt_drv
#    still does not program CONNSYS region 25.
#  - X652_NO_FB_NOTIFY: no fbdev blank notifier on 6.12 (DRM display); the
#    PM notifier is kept.
#  - WMT_IDC_SUPPORT=0 as wmt_drv.
#  - CFG_SUPPORT_SCAN_CACHE_RESULT=0 (4.9: 1): it includes cfg80211's private
#    net/wireless/core.h (kalUpdateBssTimestamp), which the DDK sandbox does not
#    expose (CI 52773870579: 'wireless/core.h' file not found). Without it a
#    scan skipped under heavy traffic is not answered from the BSS cache.
# The -U chip list of the Makefile only undefines names nothing defines.
# Sources are listed OS-glue first (most 6.12 API exposure, compiled first).
# Not loaded at boot (manifest test_modules); needs wmt_drv, wmt_chrdev_wifi
# and the GKI cfg80211 (rfkill).
define_mgk_ddk_ko(
    name = "wlan_drv_gen4m",
    srcs = [
        "gen4m/os/linux/gl_init.c",
        "gen4m/os/linux/gl_kal.c",
        "gen4m/os/linux/gl_bow.c",
        "gen4m/os/linux/gl_wext.c",
        "gen4m/os/linux/gl_wext_priv.c",
        "gen4m/os/linux/gl_ate_agent.c",
        "gen4m/os/linux/gl_qa_agent.c",
        "gen4m/os/linux/gl_hook_api.c",
        "gen4m/os/linux/gl_rst.c",
        "gen4m/os/linux/gl_cfg80211.c",
        "gen4m/os/linux/gl_proc.c",
        "gen4m/os/linux/gl_sys.c",
        "gen4m/os/linux/gl_vendor.c",
        "gen4m/os/linux/gl_p2p.c",
        "gen4m/os/linux/gl_p2p_cfg80211.c",
        "gen4m/os/linux/gl_p2p_init.c",
        "gen4m/os/linux/gl_p2p_kal.c",
        "gen4m/os/linux/platform.c",
        "gen4m/os/linux/hif/common/hal_pdma.c",
        "gen4m/os/linux/hif/common/kal_pdma.c",
        "gen4m/os/linux/hif/common/dbg_pdma.c",
        "gen4m/os/linux/hif/axi/axi.c",
        "gen4m/os/linux/plat/mt6765/plat_priv.c",
        "gen4m/chips/common/cmm_asic_connac.c",
        "gen4m/chips/common/dbg_connac.c",
        "gen4m/chips/common/fw_dl.c",
        "gen4m/chips/connac/connac.c",
        "gen4m/common/dump.c",
        "gen4m/common/wlan_lib.c",
        "gen4m/common/wlan_oid.c",
        "gen4m/common/wlan_bow.c",
        "gen4m/common/debug.c",
        "gen4m/common/wlan_p2p.c",
        "gen4m/common/wlan_he.c",
        "gen4m/nic/nic.c",
        "gen4m/nic/nic_tx.c",
        "gen4m/nic/nic_txd_v1.c",
        "gen4m/nic/nic_rxd_v1.c",
        "gen4m/nic/nic_rx.c",
        "gen4m/nic/nic_pwr_mgt.c",
        "gen4m/nic/nic_rate.c",
        "gen4m/nic/cmd_buf.c",
        "gen4m/nic/que_mgt.c",
        "gen4m/nic/nic_cmd_event.c",
        "gen4m/nic/nic_umac.c",
        "gen4m/nic/p2p_nic.c",
        "gen4m/mgmt/ais_fsm.c",
        "gen4m/mgmt/aaa_fsm.c",
        "gen4m/mgmt/assoc.c",
        "gen4m/mgmt/auth.c",
        "gen4m/mgmt/bss.c",
        "gen4m/mgmt/cnm.c",
        "gen4m/mgmt/cnm_timer.c",
        "gen4m/mgmt/cnm_mem.c",
        "gen4m/mgmt/hem_mbox.c",
        "gen4m/mgmt/mib.c",
        "gen4m/mgmt/privacy.c",
        "gen4m/mgmt/rate.c",
        "gen4m/mgmt/rlm.c",
        "gen4m/mgmt/rlm_domain.c",
        "gen4m/mgmt/reg_rule.c",
        "gen4m/mgmt/rlm_obss.c",
        "gen4m/mgmt/rlm_protection.c",
        "gen4m/mgmt/rrm.c",
        "gen4m/mgmt/rsn.c",
        "gen4m/mgmt/saa_fsm.c",
        "gen4m/mgmt/scan.c",
        "gen4m/mgmt/scan_fsm.c",
        "gen4m/mgmt/scan_cache.c",
        "gen4m/mgmt/swcr.c",
        "gen4m/mgmt/roaming_fsm.c",
        "gen4m/mgmt/tkip_mic.c",
        "gen4m/mgmt/hs20.c",
        "gen4m/mgmt/tdls.c",
        "gen4m/mgmt/wnm.c",
        "gen4m/mgmt/qosmap.c",
        "gen4m/mgmt/ap_selection.c",
        "gen4m/mgmt/wmm.c",
        "gen4m/mgmt/mddp.c",
        "gen4m/mgmt/stats.c",
        "gen4m/mgmt/p2p_dev_fsm.c",
        "gen4m/mgmt/p2p_dev_state.c",
        "gen4m/mgmt/p2p_role_fsm.c",
        "gen4m/mgmt/p2p_role_state.c",
        "gen4m/mgmt/p2p_func.c",
        "gen4m/mgmt/p2p_scan.c",
        "gen4m/mgmt/p2p_ie.c",
        "gen4m/mgmt/p2p_rlm.c",
        "gen4m/mgmt/p2p_assoc.c",
        "gen4m/mgmt/p2p_bss.c",
        "gen4m/mgmt/p2p_rlm_obss.c",
        "gen4m/mgmt/p2p_fsm.c",
        "gen4m/mgmt/wapi.c",
    ],
    hdrs = glob([
        "gen4m/**/*.h",
        "adaptor/*.h",
    ]),
    includes = [
        "gen4m/include",
        "gen4m/include/chips",
        "gen4m/include/mgmt",
        "gen4m/include/nic",
        "gen4m/os",
        "gen4m/os/linux/include",
        "gen4m/os/linux/hif/common/include",
        "gen4m/os/linux/hif/axi/include",
        "adaptor",
    ],
    copts = [
        "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/mt-plat",
        "-Wno-error",
        "-ferror-limit=0",
        # Kbuild sets -fstrict-flex-arrays=3 (only [] is flexible), so with
        # UBSAN_BOUNDS (trap) any access past a 4.9-style trailing [0]/[1]
        # "variable part" member traps (phone run 3: brk #0x5512 in
        # nicCmdEventQueryNicCapabilityV2 on aucBuffer[0]). The [0] members
        # are converted to [] (size-neutral, as in the MTK 6.12 gen4m). The
        # 87 trailing [1] members are audited (PORTING.md "Trailing [1]
        # audit"): 71 are [] with their sizeof users kept byte-identical by
        # FLEX1_SIZEOF, 14 are real 1-byte reserved fields, and 2 stay [1]
        # (PARAM_BSSID_EX.aucIEs, PARAM_NETWORK_ADDRESS.aucAddress: used as
        # array elements) but are indexed past [0], so level 1 still treats
        # trailing [0]/[1] as flexible for this module only (later
        # -fstrict-flex-arrays wins). All other array bounds checks stay on.
        "-fstrict-flex-arrays=1",
        "-Wno-format",
        "-Wno-parentheses",
        "-Wno-unused-result",
        "-Wno-unused-value",
        "-Wno-unused-variable",
    ],
    local_defines = [
        "ARP_MONITER_ENABLE=1",
        "BUILD_QA_DBG=0",
        "CFG_ANDORID_CONNINFRA_COREDUMP_SUPPORT=0",
        "CFG_ANDORID_CONNINFRA_SUPPORT=0",
        "CFG_BUILT_IN_DRIVER=0",
        "CFG_DRIVER_INITIAL_RUNNING_MODE=3",
        "CFG_ENABLE_GTK_FRAME_FILTER=0",
        "CFG_ENABLE_HOST_BUS_TIMEOUT=0",
        "CFG_HS20_DEBUG=0",
        "CFG_MET_PACKET_TRACE_SUPPORT=0",
        "CFG_MET_TAG_SUPPORT=0",
        "CFG_MTK_ANDROID_EMI=1",
        "CFG_MTK_ANDROID_WMT=1",
        "CFG_MTK_MCIF_WIFI_SUPPORT=0",
        "CFG_MTK_MDDP_WH_SUPPORT=0",
        "CFG_SUPPORT_802_11AX=0",
        "CFG_SUPPORT_AEE=0",
        "CFG_SUPPORT_AGPS_ASSIST=0",
        "CFG_SUPPORT_CHNL_CONFLICT_REVISE=0",
        "CFG_SUPPORT_CONNAC2X=0",
        "CFG_SUPPORT_CONNAC2X_2x2=0",
        "CFG_SUPPORT_CONNINFRA=0",
        "CFG_SUPPORT_DEBUG_FS=0",
        "CFG_SUPPORT_DUAL_STA=0",
        "CFG_SUPPORT_PASSPOINT=0",
        "CFG_SUPPORT_PRE_ON_PHY_ACTION=0",
        "CFG_SUPPORT_TSF_USING_BOOTTIME=1",
        "CFG_SUPPORT_TWT=0",
        "CFG_TC10_FEATURE=0",
        "CFG_TC1_FEATURE=0",
        "CFG_TC3_FEATURE=0",
        "CFG_TWT_SMART_STA=0",
        "CFG_WIFI_IP_SET=1",
        "CFG_WPS_DISCONNECT=1",
        "CONFIG_TEST_ENGINE_OFFLOAD=0",
        "CONFIG_WLAN_DRV_BUILD_IN=0",
        "CONFIG_WLAN_SERVICE=0",
        "CONNAC",
        "DBG=0",
        "LINUX",
        "MTK_WCN_WMT_STP_EXP_SYMBOL_ABSTRACT",
        "WLAN_INCLUDE_PROC",
        "WMT_IDC_SUPPORT=0",
        "_HIF_AXI=1",
        "X652_NO_FB_NOTIFY",
        "CFG_SUPPORT_SCAN_CACHE_RESULT=0",
    ],
    header_deps = [
        "//kernel_device_modules-6.12/drivers/misc/mediatek/connectivity/x652_wmt:wmt_drv_headers",
    ],
    ko_deps = [
        ":wmt_chrdev_wifi",
        "//kernel_device_modules-6.12/drivers/misc/mediatek/connectivity/x652_wmt:wmt_drv",
        # connectivity_export_show_stack (gl_kal.h kal_show_stack, gl_rst.c)
        "//kernel_device_modules-6.12/drivers/misc/mediatek/connectivity:connadp",
    ],
)
