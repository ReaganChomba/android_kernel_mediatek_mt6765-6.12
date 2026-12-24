load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652: read-only CPU clock/voltage report. The donor's MT6765 DVFS (cpufreq_v2
# plat_k6765) is a legacy Kbuild module that needs SSPM; it is not used.
define_mgk_ddk_ko(
    name = "x652-cpu-dvfs-monitor",
    srcs = [
        "x652-c62ly-table.h",
        "x652-cpu-dvfs-monitor.c",
    ],
)
