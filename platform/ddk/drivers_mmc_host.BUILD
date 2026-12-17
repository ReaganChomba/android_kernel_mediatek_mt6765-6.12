
# Match the existing Makefile's composite SW CQHCI object and crypto condition.
define_mgk_ddk_ko(
    name = "mtk-mmc-swcqhci",
    srcs = ["mtk-mmc-swcqhci-core.c"],
    conditional_srcs = {
        "CONFIG_MMC_CRYPTO": {
            True: ["mtk-mmc-swcqhci-crypto.c"],
        },
    },
    hdrs = glob(["**/*.h"]),
    includes = ["."],
    header_deps = [
        "//kernel-6.12:x652_mmc_headers",
        "//kernel_device_modules-6.12/drivers/misc/mediatek/blocktag:headers",
        "//kernel_device_modules-6.12/drivers/ufs:headers",
    ],
    ko_deps = ["//kernel_device_modules-6.12/drivers/misc/mediatek/blocktag:blocktag"],
    copts = ["-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include"],
)
