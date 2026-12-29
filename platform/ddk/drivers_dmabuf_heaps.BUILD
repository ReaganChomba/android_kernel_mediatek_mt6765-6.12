load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: the DMA-BUF "system" and "system-uncached" heaps (/dev/dma_heap/system) that Android's
# codec2 and gralloc allocate from. The GKI vmlinux has CONFIG_DMABUF_HEAPS=y but not
# CONFIG_DMABUF_HEAPS_SYSTEM, so this builds the pinned ACK drivers/dma-buf/heaps/system_heap.c
# (with its header-only recycle_helper.h) unchanged as a module; provider_gate copies both
# from the ACK checkout after checking their hashes (manifests/platform.json copy_ack).
define_mgk_ddk_ko(
    name = "x652-system-heap",
    srcs = [
        "recycle_helper.h",
        "x652-system-heap.c",
    ],
)
