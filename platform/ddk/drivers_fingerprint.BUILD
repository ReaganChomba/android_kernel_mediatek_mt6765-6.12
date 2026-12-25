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
