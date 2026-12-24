load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: display driver on the path LK leaves running.
define_mgk_ddk_ko(
    name = "x652-display",
    srcs = [
        "x652-display.c",
        "x652-panel-client.h",
        "x652_panel_init_table.h",
        "x652_panel_pack.h",
    ],
)
