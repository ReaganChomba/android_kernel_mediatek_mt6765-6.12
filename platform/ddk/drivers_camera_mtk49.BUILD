load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: the stock camera HAL's kernel side, ported from the 4.9 tree with its layout
# (platform/drivers/camera/mtk49: imgsensor/, camcal/, lens/; each has a SOURCES.49).
# x652_config.h carries the 4.9 defconfig values and is forced into every object.
# The donor 6.12 MT6765 imgsensor (isp4_c) has Oplus-modified kd_imgsensor headers
# (more scenarios, 32 sensors) and no X652 sensors, so the 4.9 headers are used.
# None has a device table: loaded by hand, never at boot (manual_load).

# /dev/kd_camera_hw: imgsensor v1 framework, MT6765 camera_hw (gpio/mclk/regulator),
# imgsensor_clk and the x652_h627 sensors (S5K3P9SX, S5KGD1, SP250A, OV2685, GC5035,
# GC6153), one module like the 4.9 obj-y build. It binds mediatek,camera_hw like the
# stage-1 x652-camera, which must be unbound first. clk-common: mt_get_ckgen_freq().
define_mgk_ddk_ko(
    name = "x652-imgsensor",
    srcs = [
        "imgsensor/common/v1/imgsensor.c",
        "imgsensor/common/v1/imgsensor_hw.c",
        "imgsensor/common/v1/imgsensor_i2c.c",
        "imgsensor/common/v1/imgsensor_legacy.c",
        "imgsensor/common/v1/imgsensor_proc.c",
        "imgsensor/common/v1/imgsensor_sensor_list.c",
        "imgsensor/mt6765/camera_hw/gpio/gpio.c",
        "imgsensor/mt6765/camera_hw/imgsensor_cfg_table.c",
        "imgsensor/mt6765/camera_hw/mclk/mclk.c",
        "imgsensor/mt6765/camera_hw/regulator/regulator.c",
        "imgsensor/mt6765/camera_project/x652_h627/gc5035_mipi_raw/native.c",
        "imgsensor/mt6765/camera_project/x652_h627/gc6153_serial_yuv/gc6153_x652.c",
        "imgsensor/mt6765/camera_project/x652_h627/native_feature.c",
        "imgsensor/mt6765/camera_project/x652_h627/ov2685_mipi_raw/native.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/gc5035_control.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/gc5035_open.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/gc5035_otp_group.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/gc5035_otp_native.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/imgsensor_info.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/imgsensor_resolution.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/main2_lifecycle.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/native_state.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/ov2685_stream.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/raw_sensor_close.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/samsung_exposure.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/samsung_open.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/samsung_stream.c",
        "imgsensor/mt6765/camera_project/x652_h627/recovered/sp250a_stream.c",
        "imgsensor/mt6765/camera_project/x652_h627/s5k3p9sx_mipi_raw/native.c",
        "imgsensor/mt6765/camera_project/x652_h627/s5kgd1_mipi_raw/native.c",
        "imgsensor/mt6765/camera_project/x652_h627/sp250a_mipi_raw/native.c",
        "imgsensor/mt6765/imgsensor_clk.c",
    ],
    hdrs = glob([
        "x652_config.h",
        "imgsensor/**/*.h",
        "imgsensor/**/*.inc",
    ]),
    includes = [
        "imgsensor/inc",
        "imgsensor/common/v1",
        "imgsensor/mt6765",
        "imgsensor/mt6765/camera_hw",
    ],
    copts = [
        "-include",
        "$(location x652_config.h)",
        "-Wno-error",
    ],
    ko_deps = [
        "//kernel_device_modules-6.12/drivers/clk/mediatek:clk-common",
        # x652_mmdvfs_*: the camera clock steps (4.9 PM_QOS_CAM_FREQ)
        "//kernel_device_modules-6.12/drivers/media/platform/x652:x652-smi",
    ],
)

# /dev/CAM_CAL_DRV: 4.9 cam_cal (EEPROM reads for S5K3P9SX/S5KGD1, the GC5035 OTP words
# from x652-imgsensor). Needs x652-imgsensor loaded first.
define_mgk_ddk_ko(
    name = "x652-camcal",
    srcs = [
        "camcal/src/cam_cal_list.c",
        "camcal/src/eeprom_I2C_driver.c",
        "camcal/src/eeprom_driver.c",
        "camcal/src/x652_sensorotp.c",
    ],
    hdrs = glob([
        "x652_config.h",
        "camcal/**/*.h",
        "imgsensor/inc/*.h",
    ]),
    includes = [
        "camcal/inc",
        "camcal/src",
        "imgsensor/inc",
    ],
    copts = [
        "-include",
        "$(location x652_config.h)",
        "-Wno-error",
    ],
    ko_deps = ["//kernel_device_modules-6.12/drivers/media/platform/x652/mtk49:x652-imgsensor"],
)

# /dev/MAINAF: 4.9 lens/main with the DW9714AF and FP5510E2AF actuators (camera_main_af).
define_mgk_ddk_ko(
    name = "x652-mainaf",
    srcs = [
        "lens/main/main_lens.c",
        "lens/main/common/dw9714af/DW9714AF.c",
        "lens/main/common/fp5510e2af/FP5510E2AF.c",
    ],
    hdrs = glob([
        "lens/main/inc/*.h",
    ]),
    includes = [
        "lens/main/inc",
    ],
    copts = [
        "-Wno-error",
    ],
)

# /dev/camera-isp: the MGK isp_4 mt6765 driver (camera_isp_4_c.c) with the 4.9 MT6765
# ABI restored for the stock HAL (isp/x652_isp49.inc: TRANSFOR_CCU_REG, DFS through the
# x652-smi camera MMDVFS, PM QoS bandwidth without mmqos, ION_* keep as dma-buf references,
# the 4.9 SET_PM_QOS_INFO size).
# Powers ISP/CAM through runtime-PM links to the x652-smi larbs: load x652-smi first.
define_mgk_ddk_ko(
    name = "x652-isp",
    srcs = [
        "isp/camera_isp_4_c.c",
    ],
    hdrs = glob([
        "isp/inc/*.h",
        "isp/*.inc",
    ]),
    includes = [
        "isp",
    ],
    copts = [
        "-Wno-error",
    ],
    ko_deps = ["//kernel_device_modules-6.12/drivers/media/platform/x652:x652-smi"],
)
