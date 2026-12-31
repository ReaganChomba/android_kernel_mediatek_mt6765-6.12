load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: the GCE/MDP kernel side of the stock 64-bit libdpframework.so (MDP blits and the
# camera P2/DIP path), with the X652 4.9 /dev/mtk_cmdq ABI (platform/drivers/camera/mdp,
# SOURCES). The donor mdp_drv has another ABI and no mt6765 target. Both modules have no
# device table: loaded by hand, never at boot (manual_load).

# /dev/mtk_cmdq: binds the gce@10238000 node (compatible "mediatek,mdp"), own GCE threads.
define_mgk_ddk_ko(
    name = "x652-mdp",
    srcs = [
        "x652_mdp.c",
        "x652_mdp_tables.c",
        "x652_mdp_tables.h",
        "x652_mdp_abi.h",
        "cmdq_event_common.h",
        "cmdq_subsys_common.h",
    ],
    copts = [
        "-Wno-error",
    ],
)

# /dev/mdp_sync: the 4.9 mdp_fence timeline (DpSync), no device tree node.
define_mgk_ddk_ko(
    name = "x652-mdp-sync",
    srcs = [
        "x652_mdp_sync.c",
    ],
    copts = [
        "-Wno-error",
    ],
)
