load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 rear flash: AW3644 as LED class flash "x652:flash" (4.9 X652 register sequence), plus
# the stage-1 read-only ID read on request. The pinned flashlight core and its AW3644 driver
# (no DDK target) are not used.
define_mgk_ddk_ko(
    name = "x652-flash-probe",
    srcs = [
        "x652-flash-probe.c",
    ],
)
