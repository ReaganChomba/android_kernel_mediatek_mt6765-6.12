load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 stage 1: GE8320 power + BVNC read, idle until triggered. Not the GPU driver.
define_mgk_ddk_ko(
    name = "x652-rgx-probe",
    srcs = [
        "x652-rgx-probe.c",
    ],
)
