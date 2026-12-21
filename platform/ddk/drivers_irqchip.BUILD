load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: MT6765 SPIs are active-low and need the polarity controller; GKI has no MTK_SYSIRQ.
define_mgk_ddk_ko(
    name = "irq-mtk-sysirq",
    srcs = ["irq-mtk-sysirq.c"],
)
