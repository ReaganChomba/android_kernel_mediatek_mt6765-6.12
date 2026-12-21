load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: power key. The donor driver needs an Oplus module; the ACK one sets the wrong PMIC bits.
define_mgk_ddk_ko(
    name = "mt6357-pwrkey-x652",
    srcs = [
        "mt6357-pwrkey-x652.c",
    ],
)
