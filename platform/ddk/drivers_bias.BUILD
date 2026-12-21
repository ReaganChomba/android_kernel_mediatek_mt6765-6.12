load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: LCD bias supply. The donor tree has no driver for the KTD2151.
define_mgk_ddk_ko(
    name = "ktd2151-x652",
    srcs = [
        "ktd2151-x652.c",
    ],
)
