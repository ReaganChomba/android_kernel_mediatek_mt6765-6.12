load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: GE8320 stage-1 power and ID probe (4.9 MTCMOS/HWAPM sequence, no firmware,
# no DDK). Temporary: it binds mediatek,doma, so it must be dropped when the
# DDK 1.10@5130912 pvrsrvkm port binds the GPU node. Replaces x652-rgx-probe.
define_mgk_ddk_ko(
    name = "x652-gpu-probe",
    srcs = [
        "x652-gpu-probe.c",
    ],
)
