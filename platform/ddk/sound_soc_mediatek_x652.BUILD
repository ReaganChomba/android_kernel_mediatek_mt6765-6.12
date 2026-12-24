load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

# Created as kernel_device_modules-6.12/sound/soc/mediatek/x652/BUILD.bazel (manifest "create" + "copy").
# X652 stage-1 audio: the donor's own MT6765/MT6357 legacy ("NEW_ARCH" common_int) stack,
# same architecture as X652 4.9. Module split = donor common_int/Makefile + codec/Makefile;
# module set = kernel/kleaf/mgk_64.bzl:4143,4146-4173 (mt6765 overlay) minus snd-soc-rt5509.
# Own package because a BUILD file in common_int/, mt6765/ or codec/ would hide their
# Kconfig from the root mgk_configs glob. Same depth as codec/, so nothing relative breaks;
# the two ../../codecs/ includes are repaired to the copied headers.
#
# Deliberately NOT copied from the donor Makefiles:
#   -Wno-incompatible-pointer-types   keeps kCFI-breaking callback types a build error
#                                     (scripts/Makefile.extrawarn:95, CONFIG_CFI_CLANG=y)
#   -D_MT_IDLE_HEADER                 no mtk_idle notifier provider in the X652 closure
#   -I.../mediatek_v2, mcdi           DRM notifier repaired out; deep-buffer uses the donor's
#                                     own ASOC_TEMP_BYPASS switch
# ko_deps were derived from EXPORT_SYMBOL users in the pinned sources
# in the repaired sources; modpost in the DDK build is the authority.

package(default_visibility = ["//visibility:public"])

AUD_HDRS = glob(["*.h"])

# Vendor diagnostics that do not change generated code. The legacy stack was written for
# gcc on 4.9 and never built with the 6.12 clang -Wall -Wextra -Werror set (CI 51617452927:
# 'const' return qualifier, mtk-soc-afe-control.h:278). Kept as errors: pointer types (kCFI),
# implicit declarations, return type, strict prototypes, format argument counts, VLAs,
# uninitialized use and the frame size limit.
AUD_NEUTRAL_WARNINGS = [
    "-Wno-ignored-qualifiers",
    "-Wno-unused-function",
    "-Wno-unused-variable",
    "-Wno-unused-label",
    "-Wno-unused-value",
    "-Wno-unused-but-set-parameter",
    "-Wno-implicit-fallthrough",
    "-Wno-undef",
    "-Wno-misleading-indentation",
    "-Wno-parentheses-equality",
    "-Wno-tautological-compare",
    "-Wno-tautological-constant-compare",
    "-Wno-enum-conversion",
    "-Wno-pointer-bool-conversion",
    "-Wno-bitwise-instead-of-logical",
    "-Wno-single-bit-bitfield-constant-conversion",
    "-Wno-format-extra-args",
    "-Wno-self-assign",
]

AUD_COPTS = [
    "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include",
    "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/mt-plat",
    "-I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/spm",
] + AUD_NEUTRAL_WARNINGS

P = "//kernel_device_modules-6.12/sound/soc/mediatek/x652:"

define_mgk_ddk_ko(
    name = "mtk-auddrv-gpio",
    srcs = ["mtk-auddrv-gpio.c"] + AUD_HDRS,   # + X652 extamp source_repair
    includes = ["."],
    copts = AUD_COPTS,
)

define_mgk_ddk_ko(
    name = "mtk-soc-speaker-amp",
    srcs = ["mtk-soc-speaker-amp.c"] + AUD_HDRS,  # CONFIG_SND_SOC_RT5509 off -> NOT_SMARTPA only
    includes = ["."],
    copts = AUD_COPTS,
)

define_mgk_ddk_ko(
    name = "mtk-soc-sound",
    srcs = ["mtk-auddrv-afe.c", "mtk-soc-pcm-common.c", "mtk-soc-pcm-dummy.c"] + AUD_HDRS,
    includes = ["."],
    copts = AUD_COPTS,
    local_defines = ["_REG_SYNC_WRITE"],   # sound/soc/mediatek/Makefile (NEW_ARCH)
)

define_mgk_ddk_ko(
    name = "snd-mtk-soc-codec-6357",
    srcs = ["mtk-soc-codec-6357.c", "mtk-auddrv-ana.c"] + AUD_HDRS,
    includes = ["."],
    copts = AUD_COPTS,
    # Optional: AUDIO_USING_WRAP reads HP trim through the pmic_efuse nvmem (same OTP
    # byte 0xae) instead of driving the OTP registers next to nvmem-mt635x-efuse.
    # local_defines = ["AUDIO_USING_WRAP"],
    ko_deps = [
        P + "mtk-auddrv-gpio",
        P + "mtk-soc-speaker-amp",
        "//kernel_device_modules-6.12/sound/soc/codecs:mt6357-accdet",
    ],
)

define_mgk_ddk_ko(
    name = "mtk-soc-sound-cycle-dependent",
    srcs = [
        "mtk-soc-afe-control.c",
        "mt6765-sound.c",
        "mtk-soc-afe-connection.c",
        "mtk-auddrv-clk.c",
        "mtk-soc-pcm-dl1-i2s0.c",
        "mtk-soc-pcm-dl2.c",
        "mtk-soc-pcm-voice-md2-bt.c",
        "mtk-soc-pcm-voice-md2.c",
        "mtk-soc-pcm-voice-md1.c",
        "mtk-soc-pcm-voice-md1-bt.c",
        "mtk-soc-pcm-voice-usb.c",
    ] + AUD_HDRS,
    includes = ["."],
    copts = AUD_COPTS,
    ko_deps = [
        P + "mtk-soc-sound",
        P + "mtk-auddrv-gpio",
        P + "snd-mtk-soc-codec-6357",
        "//kernel_device_modules-6.12/drivers/misc/mediatek/aee/aed:aee_aed",
    ],
)

# One module per PCM/DAI, as common_int/Makefile.
[define_mgk_ddk_ko(
    name = m,
    srcs = [m + ".c"] + AUD_HDRS,
    includes = ["."],
    copts = AUD_COPTS,
    local_defines = ["ASOC_TEMP_BYPASS"] if m == "mtk-soc-pcm-deep-buffer-dl" else None,
    ko_deps = [P + "mtk-soc-sound", P + "mtk-soc-sound-cycle-dependent"] + extra,
) for m, extra in [
    ("mtk-soc-pcm-capture", []),
    ("mtk-soc-pcm-dl1", [P + "mtk-auddrv-gpio"]),
    ("mtk-soc-pcm-routing", [P + "mtk-auddrv-gpio", P + "mtk-soc-speaker-amp", P + "snd-mtk-soc-codec-6357"]),
    ("mtk-soc-pcm-capture2", []),
    ("mtk-soc-pcm-i2s2-adc2", []),
    ("mtk-soc-pcm-voice-usb-echoref", []),
    ("mtk-soc-pcm-dl1-i2s0Dl1", []),
    ("mtk-soc-pcm-i2s0-awb", []),
    ("mtk-soc-pcm-uldlloopback", []),
    ("mtk-soc-pcm-deep-buffer-dl", []),
    ("mtk-soc-pcm-mrgrx", []),
    ("mtk-soc-pcm-mrgrx-awb", []),
    ("mtk-soc-pcm-fm-i2s", []),
    ("mtk-soc-pcm-fm-i2s-awb", []),
    ("mtk-soc-pcm-dl1-awb", []),
    ("mtk-soc-pcm-dl1-bt", []),
    ("mtk-soc-pcm-bt-dai", []),
    ("mtk-soc-dai-stub", []),
    ("mtk-soc-pcm-fmtx", []),
    ("mtk-soc-tdm-capture", []),
    ("mtk-soc-pcm-hp-impedance", []),
    ("mtk-soc-machine", [P + "mtk-soc-speaker-amp", P + "snd-mtk-soc-codec-6357",
                         "//kernel_device_modules-6.12/sound/soc/codecs:mt6357-accdet"]),
]]

define_mgk_ddk_ko(
    name = "mtk-soc-dai-routing",
    srcs = ["mtk-soc-dai-routing.c"] + AUD_HDRS,
    includes = ["."],
    copts = AUD_COPTS,
)

define_mgk_ddk_ko(
    name = "mtk-soc-codec-dummy",
    srcs = ["mtk-soc-codec-dummy.c"] + AUD_HDRS,
    includes = ["."],
    copts = AUD_COPTS,
)
