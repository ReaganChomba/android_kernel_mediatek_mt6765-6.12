load("//build/bazel_mgk_rules:mgk_ddk_ko.bzl", "define_mgk_ddk_ko")

package(
    default_visibility = [
        "//visibility:public",
    ],
)

# X652 6.12 CCCI (modem), stage M1/M2 groundwork. Sources: Motorola's MT6765
# 4.19 CCCI (LineageOS/android_kernel_motorola_mt6765 2e297cee, see
# SOURCES.motorola), whose ABI the Lineage motorola mt6765-common userspace
# expects; tree platform/drivers/modem/ccci copied here with its layout.
#
# ccci_util_lib: the ccci_util/Makefile object list (lib_fo, load_img, sys,
# private_log, time, main, ld_md_errno, broadcast, pin_broadcast, sib, md_rat),
# as a module. It parses LK's /chosen ccci,modem_info_v2 hand-off and tag list
# (read only by default), and creates /sys/kernel/ccci/*, /proc/ccci_dump,
# /proc/ccci_log, /dev/ccci_md*_sta and /dev/ccci_pin_sta. It powers nothing and
# binds no device. Manifest "autoload": false: never in modules.load.
# -Wno-error: imported vendor code (as ged.ko); warnings stay in the build log.
define_mgk_ddk_ko(
    name = "ccci_util_lib",
    srcs = [
        "ccci_util/ccci_util_lib_fo.c",
        "ccci_util/ccci_util_lib_load_img.c",
        "ccci_util/ccci_util_lib_sys.c",
        "ccci_util/ccci_private_log.c",
        "ccci_util/ccci_util_lib_time.c",
        "ccci_util/ccci_util_lib_main.c",
        "ccci_util/ccci_util_ld_md_errno.c",
        "ccci_util/ccci_util_broadcast.c",
        "ccci_util/ccci_util_pin_broadcast.c",
        "ccci_util/ccci_util_sib.c",
        "ccci_util/ccci_util_md_rat.c",
        "ccci_util/x652_md_type_49.c",
    ],
    hdrs = glob(["**/*.h"]),
    includes = [
        "ccci_util",
        "include",
    ],
    copts = [
        "-Wno-error",
        # Kbuild sets -fstrict-flex-arrays=3 (only [] is flexible); with UBSAN_BOUNDS
        # (trap) an access past a 4.9-style trailing [0]/[1] member traps (M4 phone run:
        # brk #0x5512 in ccci_ringbuf_write on ccci_ringbuf.buffer[0]). Trailing [0]
        # members are [] now (size-neutral); ex_fatal_v3.filename[0] (union member) and
        # ccci_ipi_msg.data[1] (sized by sizeof) stay, so level 1 treats trailing [0]/[1]
        # as flexible for these modules (the later -fstrict-flex-arrays wins).
        "-fstrict-flex-arrays=1",
    ],
)

# ccmni: the CCCI network devices (ccmni0..), Motorola ccmni.c with 6.12 netdev
# API changes. No module init: it only exports ccmni_ops to ccci_md_all, which
# registers the devices when a modem is probed. Manifest "autoload": false.
define_mgk_ddk_ko(
    name = "ccmni",
    srcs = [
        "ccmni/ccmni.c",
    ],
    hdrs = glob(["**/*.h"]),
    includes = [
        "x652/include",
        "include",
        "ccmni",
        "eccci/inc",
        "eccci/mt6765",
        "eccci",
    ],
    local_defines = [
        "CCCI_CCMNI_MODULE",
    ],
    copts = [
        "-Wno-error",
        # Kbuild sets -fstrict-flex-arrays=3 (only [] is flexible); with UBSAN_BOUNDS
        # (trap) an access past a 4.9-style trailing [0]/[1] member traps (M4 phone run:
        # brk #0x5512 in ccci_ringbuf_write on ccci_ringbuf.buffer[0]). Trailing [0]
        # members are [] now (size-neutral); ex_fatal_v3.filename[0] (union member) and
        # ccci_ipi_msg.data[1] (sized by sizeof) stay, so level 1 treats trailing [0]/[1]
        # as flexible for these modules (the later -fstrict-flex-arrays wins).
        "-fstrict-flex-arrays=1",
    ],
)

# ccci_md_all: Motorola's MT6765 eccci (MD_GENERATION 6293) as one module:
# core, buffer manager, modem_sys1, fsm, hif (CLDMA, CCIF, ring buffer), ports
# and the mt6765 platform layer; the Makefile object list of the built-in
# (=y) eccci build, minus the DPMAIF (6295+), mdee_dumper_v5 (6297+), UDC (a
# 4.19 addition not in 4.9) and the md_clk/auxadc drivers, plus x652/ glue
# (one module init, the power-on gate, not-ported MTK stubs) and x652/include
# shims for MTK headers. Default load (stage M2): init creates the ccci_node
# class and the skb pools only. X652_CCCI_PROBE_HW (stage M3): with the
# module parameter probe_hw=1 init also registers the md_ccci_rtc, modem,
# CLDMA and CCIF platform drivers, which probe without writing MD/CLDMA/CCIF
# registers. The MD1 start is refused in both. Stage M4: only with power_on=1
# and probe_hw=1 (both default 0), and only if LK loaded MD1 and its ccci
# carve-outs are reserved, may MD1 be started (ccci_mdinit ioctl or the
# start_md1 test parameter) through the 4.9 power-on sequence
# (x652/x652_ccci_main.c).
# Manifest "autoload": false.
# CCCI_KMODULE_ENABLE: Motorola's module build mode (ccci_init() callable,
# exported ccci_hif_get_by_id(), no mt_irq_* GIC calls).
define_mgk_ddk_ko(
    name = "ccci_md_all",
    srcs = [
        "eccci/ccci_core.c",
        "eccci/ccci_bm.c",
        "eccci/ccci_modem.c",
        "eccci/modem_sys1.c",
        "eccci/fsm/ccci_fsm.c",
        "eccci/fsm/ccci_fsm_ioctl.c",
        "eccci/fsm/ccci_fsm_monitor.c",
        "eccci/fsm/ccci_fsm_poller.c",
        "eccci/fsm/ccci_fsm_scp.c",
        "eccci/fsm/ccci_fsm_ee.c",
        "eccci/fsm/ccci_fsm_sys.c",
        "eccci/fsm/mdee_dumper_v1.c",
        "eccci/fsm/mdee_dumper_v2.c",
        "eccci/fsm/mdee_dumper_v3.c",
        "eccci/hif/ccci_hif.c",
        "eccci/hif/ccci_cldma_plat.c",
        "eccci/hif/ccci_hif_cldma.c",
        "eccci/hif/ccci_debug_info.c",
        "eccci/hif/ccci_ringbuf.c",
        "eccci/hif/ccci_hif_ccif.c",
        "eccci/port/port_cfg.c",
        "eccci/port/port_char.c",
        "eccci/port/port_ctlmsg.c",
        "eccci/port/port_misc.c",
        "eccci/port/port_ipc.c",
        "eccci/port/port_net.c",
        "eccci/port/port_poller.c",
        "eccci/port/port_proxy.c",
        "eccci/port/port_rpc.c",
        "eccci/port/port_smem.c",
        "eccci/port/port_sysmsg.c",
        "eccci/port/ccci_swtp.c",
        "eccci/mt6765/ccci_platform.c",
        "eccci/mt6765/md_sys1_platform.c",
        "eccci/ccci_rtc.c",
        "x652/x652_ccci_main.c",
        "x652/x652_ccci_shim.c",
    ],
    hdrs = glob(["**/*.h"]),
    includes = [
        "x652/include",
        "x652",
        "include",
        "eccci/mt6765",
        "eccci/inc",
        "eccci",
        "eccci/hif",
        "eccci/fsm",
        "eccci/port",
        "ccmni",
    ],
    local_defines = [
        "CCCI_KMODULE_ENABLE",
        "X652_CCCI_PROBE_HW",
    ],
    copts = [
        "-Wno-error",
        # Kbuild sets -fstrict-flex-arrays=3 (only [] is flexible); with UBSAN_BOUNDS
        # (trap) an access past a 4.9-style trailing [0]/[1] member traps (M4 phone run:
        # brk #0x5512 in ccci_ringbuf_write on ccci_ringbuf.buffer[0]). Trailing [0]
        # members are [] now (size-neutral); ex_fatal_v3.filename[0] (union member) and
        # ccci_ipi_msg.data[1] (sized by sizeof) stay, so level 1 treats trailing [0]/[1]
        # as flexible for these modules (the later -fstrict-flex-arrays wins).
        "-fstrict-flex-arrays=1",
    ],
    ko_deps = [
        ":ccci_util_lib",
        ":ccmni",
    ],
)
