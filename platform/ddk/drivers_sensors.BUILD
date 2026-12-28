load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 sensors stage 1: read-only report on request (sysfs "identify"). DT state of the SCP
# node and its reserved memory, AP I2C chip-ID reads at the SCP firmware's sensor addresses,
# and the SCP clock-control registers. No IPI, no SCP reset release, no sensor register
# write. The donor SCP (scp/cm4) and sensor 1.0 hub modules are not used.
define_mgk_ddk_ko(
    name = "x652-sensor-probe",
    srcs = [
        "x652-sensor-probe.c",
    ],
)

# X652 MMC5603 magnetometer (AP I2C1 0x30): I2C-only backport of the mainline IIO driver
# drivers/iio/magnetometer/mmc5633.c, which matches "memsic,mmc5603". The pinned 6.12 ACK
# has no driver for this part. IIO and REGMAP_I2C are built into the GKI kernel.
define_mgk_ddk_ko(
    name = "mmc5633-x652",
    srcs = [
        "mmc5633-x652.c",
    ],
)
