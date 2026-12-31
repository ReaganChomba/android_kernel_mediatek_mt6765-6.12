load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 fingerprint stage 1: Sunwave reset and the first 4.9 identify transfer on SPI0, run on
# request. Normal world only; the Microtrust fingerprint TA path is not touched.
define_mgk_ddk_ko(
    name = "x652-fp-probe",
    srcs = [
        "x652-fp-probe.c",
    ],
)

# X652 Sunwave fingerprint: the 4.9 driver (drivers/input/fingerprint/sunwave/x652_sunwave.c,
# 01af30d8e) on 6.12: /dev/sunwave_fp, input "sf-keys", /proc/rlkdevinfo
# "[FINGERPRINT=sunwave_tee]" for the stock HAL. Binds sunwave-fp like x652-fp-probe
# (unbind or do not load that one). mt_spi_{en,dis}able_master_clk come from spi-mt65xx.
# Manual load only (manifest test_modules).
define_mgk_ddk_ko(
    name = "x652-sunwave",
    srcs = [
        "x652_sunwave.c",
    ],
    ko_deps = [
        "//kernel_device_modules-6.12/drivers/spi:spi-mt65xx",
    ],
)
