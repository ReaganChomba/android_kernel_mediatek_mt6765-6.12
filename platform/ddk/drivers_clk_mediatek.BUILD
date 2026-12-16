# X652 Stage B: register the native provider sources; no hardware implementation replacement.

define_mgk_ddk_ko(
    name = 'clk-mt6765',
    srcs = ['clk-mt6765.c'],
    ko_deps = ['//kernel_device_modules-6.12/drivers/clk/mediatek:clk-common'],
    hdrs = glob(["**/*.h"]),
    includes = ["."],
    copts = ["-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include", "-I$(DEVICE_MODULES_PATH)/include/linux/soc/mediatek"],
)

define_mgk_ddk_ko(
    name = 'clk-mt6765-pg',
    srcs = ['clk-mt6765-pg.c'],
    ko_deps = ['//kernel_device_modules-6.12/drivers/clk/mediatek:clk-common', '//kernel_device_modules-6.12/drivers/clk/mediatek:clk-mt6765'],
    hdrs = glob(["**/*.h"]),
    includes = ["."],
    copts = ["-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include", "-I$(DEVICE_MODULES_PATH)/include/linux/soc/mediatek"],
)

define_mgk_ddk_ko(
    name = 'clkchk-mt6765',
    srcs = ['clkchk-mt6765.c'],
    ko_deps = ['//kernel_device_modules-6.12/drivers/clk/mediatek:clk-common'],
    hdrs = glob(["**/*.h"]),
    includes = ["."],
    copts = ["-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include", "-I$(DEVICE_MODULES_PATH)/include/linux/soc/mediatek"],
)

define_mgk_ddk_ko(
    name = 'clk-fmeter-mt6765',
    srcs = ['clk-fmeter-mt6765.c'],
    ko_deps = ['//kernel_device_modules-6.12/drivers/clk/mediatek:clk-common'],
    hdrs = glob(["**/*.h"]),
    includes = ["."],
    copts = ["-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include", "-I$(DEVICE_MODULES_PATH)/include/linux/soc/mediatek"],
)

define_mgk_ddk_ko(
    name = 'clkdbg-mt6765',
    srcs = ['clkdbg-mt6765.c'],
    ko_deps = ['//kernel_device_modules-6.12/drivers/clk/mediatek:clk-common', '//kernel_device_modules-6.12/drivers/clk/mediatek:clkchk-mt6765'],
    hdrs = glob(["**/*.h"]),
    includes = ["."],
    copts = ["-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include", "-I$(DEVICE_MODULES_PATH)/include/linux/soc/mediatek"],
)

define_mgk_ddk_ko(
    name = 'mt6765_clkmgr',
    srcs = ['mt6765_clkmgr.c'],
    ko_deps = ['//kernel_device_modules-6.12/drivers/clk/mediatek:clk-common', '//kernel_device_modules-6.12/drivers/clk/mediatek:clk-mt6765', '//kernel_device_modules-6.12/drivers/clk/mediatek:clk-mt6765-pg'],
    hdrs = glob(["**/*.h"]),
    includes = ["."],
    copts = ["-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include", "-I$(DEVICE_MODULES_PATH)/include/linux/soc/mediatek"],
)
