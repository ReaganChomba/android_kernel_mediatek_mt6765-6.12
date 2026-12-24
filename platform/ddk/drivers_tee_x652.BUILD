load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 stage 1: Microtrust (Soter 280) normal-world contract check. Makes no SMC.
define_mgk_ddk_ko(
    name = "x652-teei-probe",
    srcs = [
        "x652-teei-probe.c",
    ],
)
