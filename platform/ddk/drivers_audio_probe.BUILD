load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 audio stage 1: read-only MT6357 audio IDs and AFE clock lookup, run on request.
# The donor MT6765/MT6357 ASoC stack is Kbuild-only and not yet ported.
define_mgk_ddk_ko(
    name = "x652-audio-probe",
    srcs = [
        "x652-audio-probe.c",
    ],
)
