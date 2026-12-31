load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: system suspend after the 4.9 MT6765 SPM suspend path (suspend_ops, SSPM
# SPM_SUSPEND IPI, ATF SPM SMCs, PSCI "suspend" state). Mode 0 (default) refuses every
# suspend; nothing is written until /sys/module/x652_sleep/parameters/mode is set.
define_mgk_ddk_ko(
    name = "x652-sleep",
    srcs = [
        "x652-sleep.c",
    ],
)

# X652: MT6357 RTC (alarm wake-up, /dev/rtc0). The pinned ACK drivers/rtc/rtc-mt6397.c,
# unchanged; provider_gate copies it after checking its hash (manifests/platform.json
# copy_ack). The board DT adds "mediatek,mt6358-rtc" to the mtk_rtc node: MT6357 has the
# MT6358 register layout at base 0x588 (4.9 upmu_hw.h:264-293, WRTGR at +0x3a).
define_mgk_ddk_ko(
    name = "x652-rtc-mt6397",
    srcs = [
        "x652-rtc-mt6397.c",
    ],
)
