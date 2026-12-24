load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: basic charging. The donor has only the algorithm for this PMIC charger, not its driver.
define_mgk_ddk_ko(
    name = "mt6357-charger-x652",
    srcs = [
        "mt6357-charger-policy.h",
        "mt6357-charger-x652.c",
    ],
    # mt_usb_is_device()/mtk_musb (mtk_musb.h): no charging from the OTG boost.
    # Same dependency the donor bq2589x_charger declares.
    ko_deps = ["//kernel_device_modules-6.12/drivers/misc/mediatek/usb/usb20:musb_hdrc"],
)

# X652: MT6357 fuel gauge, read only (coulomb counter, gauge current, estimate from the
# stock battery0 profile). No power_supply: nothing acts on the estimate yet.
define_mgk_ddk_ko(
    name = "mt6357-gauge-x652",
    srcs = [
        "mt6357-gauge-x652-math.h",
        "mt6357-gauge-x652.c",
    ],
)
