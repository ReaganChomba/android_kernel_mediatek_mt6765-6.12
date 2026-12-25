load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 stage 1: MD1/CCCI read-only probe (LK hand-off, ccci carve-outs, MD1 power
# state, VMODEM). No register, PMIC, clock or memory write.
define_mgk_ddk_ko(
    name = "x652-md-probe",
    srcs = [
        "x652-md-probe.c",
    ],
)
