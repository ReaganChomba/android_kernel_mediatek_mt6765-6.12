load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 rear flash stage 1: AW3644 HWEN and read-only ID read, run on request. Writes no chip
# register. The pinned flashlight core and its AW3644 driver (no DDK target) are not used.
define_mgk_ddk_ko(
    name = "x652-flash-probe",
    srcs = [
        "x652-flash-probe.c",
    ],
)
