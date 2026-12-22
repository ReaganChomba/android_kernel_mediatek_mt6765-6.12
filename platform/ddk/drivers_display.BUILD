load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: read-only probe of the display state LK leaves, before a display driver.
define_mgk_ddk_ko(
    name = "x652-display-probe",
    srcs = [
        "x652-display-probe.c",
    ],
)
