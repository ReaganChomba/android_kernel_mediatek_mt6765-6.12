load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: MT6765 SoC sensors. The donor only covers this SoC in its legacy thermal bundle.
define_mgk_ddk_ko(
    name = "mt6765-soc-temp",
    srcs = [
        "mt6765-soc-temp.c",
        "mt6765-soc-temp.h",
    ],
)
