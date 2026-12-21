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
)
