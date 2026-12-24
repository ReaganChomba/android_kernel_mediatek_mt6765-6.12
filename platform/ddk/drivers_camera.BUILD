load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: camera sensors, stage 1. Powers each sensor with its 4.9 sequence, reads its ID, powers
# it off. The donor's MT6765 imgsensor (isp4_c) has sources but no DDK target, and no X652 sensors.
define_mgk_ddk_ko(
    name = "x652-camera",
    srcs = [
        "x652-camera.c",
        "x652-camera-tables.h",
    ],
)
