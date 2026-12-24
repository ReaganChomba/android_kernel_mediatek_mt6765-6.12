load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: CONNSYS stage-1 probe (no firmware, no WMT). Temporary: it binds
# mediatek,mt6765-consys, so it must be dropped when the donor wmt_drv is integrated.
define_mgk_ddk_ko(
    name = "x652-consys-probe",
    srcs = [
        "x652-consys-probe.c",
    ],
)
