load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: FT8006P touch controller. The donor tree has no driver for it.
define_mgk_ddk_ko(
    name = "ft8006p-x652",
    srcs = [
        "ft8006p-x652.c",
    ],
)
