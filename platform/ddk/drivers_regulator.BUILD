
# X652: native MT6357 regulator implementation and native MFD provider.
define_mgk_ddk_ko(
    name = "mt6357-regulator",
    srcs = ["mt6357-regulator.c"],
    hdrs = glob(["**/*.h"]),
    includes = ["."],
    ko_deps = ["//kernel_device_modules-6.12/drivers/mfd:mt6397"],
    copts = ["-I$(srctree)/drivers/regulator"],
)
