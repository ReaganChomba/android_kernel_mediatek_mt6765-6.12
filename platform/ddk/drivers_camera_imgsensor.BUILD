load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: /dev/kd_camera_hw for the stock camera HAL. The 4.9 imgsensor v1 framework, MT6765
# camera_hw (gpio/mclk/regulator pinctrl + supplies), imgsensor_clk and the x652_h627 project
# sensors (S5K3P9SX, S5KGD1, SP250A, OV2685, GC5035, GC6153), with the 4.9 kd_imgsensor headers
# (the donor 6.12 ones are Oplus-modified). The tree platform/drivers/camera/imgsensor keeps
# the 4.9 layout (SOURCES.49); x652_imgsensor_config.h carries the 4.9 defconfig values.
# One module, like the 4.9 obj-y build. No device table: loaded by hand, never at boot
# (it binds mediatek,camera_hw like the stage-1 x652-camera, which must be unbound first).
# clk-common: mt_get_ckgen_freq() (KDIMGSENSORIOC_X_GET_CSI_CLK).
define_mgk_ddk_ko(
    name = "x652-imgsensor",
    srcs = [
        "common/v1/imgsensor.c",
        "common/v1/imgsensor_hw.c",
        "common/v1/imgsensor_i2c.c",
        "common/v1/imgsensor_legacy.c",
        "common/v1/imgsensor_proc.c",
        "common/v1/imgsensor_sensor_list.c",
        "mt6765/camera_hw/gpio/gpio.c",
        "mt6765/camera_hw/imgsensor_cfg_table.c",
        "mt6765/camera_hw/mclk/mclk.c",
        "mt6765/camera_hw/regulator/regulator.c",
        "mt6765/camera_project/x652_h627/gc5035_mipi_raw/native.c",
        "mt6765/camera_project/x652_h627/gc6153_serial_yuv/gc6153_x652.c",
        "mt6765/camera_project/x652_h627/native_feature.c",
        "mt6765/camera_project/x652_h627/ov2685_mipi_raw/native.c",
        "mt6765/camera_project/x652_h627/recovered/gc5035_control.c",
        "mt6765/camera_project/x652_h627/recovered/gc5035_open.c",
        "mt6765/camera_project/x652_h627/recovered/gc5035_otp_group.c",
        "mt6765/camera_project/x652_h627/recovered/gc5035_otp_native.c",
        "mt6765/camera_project/x652_h627/recovered/imgsensor_info.c",
        "mt6765/camera_project/x652_h627/recovered/imgsensor_resolution.c",
        "mt6765/camera_project/x652_h627/recovered/main2_lifecycle.c",
        "mt6765/camera_project/x652_h627/recovered/native_state.c",
        "mt6765/camera_project/x652_h627/recovered/ov2685_stream.c",
        "mt6765/camera_project/x652_h627/recovered/raw_sensor_close.c",
        "mt6765/camera_project/x652_h627/recovered/samsung_exposure.c",
        "mt6765/camera_project/x652_h627/recovered/samsung_open.c",
        "mt6765/camera_project/x652_h627/recovered/samsung_stream.c",
        "mt6765/camera_project/x652_h627/recovered/sp250a_stream.c",
        "mt6765/camera_project/x652_h627/s5k3p9sx_mipi_raw/native.c",
        "mt6765/camera_project/x652_h627/s5kgd1_mipi_raw/native.c",
        "mt6765/camera_project/x652_h627/sp250a_mipi_raw/native.c",
        "mt6765/imgsensor_clk.c",
    ],
    hdrs = glob([
        "**/*.h",
        "**/*.inc",
    ]),
    includes = [
        "inc",
        "common/v1",
        "mt6765",
        "mt6765/camera_hw",
    ],
    copts = [
        "-include",
        "$(location x652_imgsensor_config.h)",
        "-Wno-error",
    ],
    ko_deps = ["//kernel_device_modules-6.12/drivers/clk/mediatek:clk-common"],
)
