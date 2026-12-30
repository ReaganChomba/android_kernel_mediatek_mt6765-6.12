#!/system/bin/sh
# X652 CCCI stage M1 device test: load ccci_util_lib.ko by hand, read what it
# exposes, unload it, load it again. READ ONLY:
#  - it writes no sysfs/proc file of the module (never /sys/kernel/ccci/boot,
#    which would ask eccci to boot the modem; eccci is not loaded here anyway);
#  - clear_lk_tags=0 (the default), so LK's tag list at 0x78000000 is left as is;
#  - ccci_util_lib maps only no-map ccci carve-outs and powers nothing.
# It never touches nvdata/nvram/protect partitions.
#
# Run as root from Android (or the 6.12 smoke/TWRP shell) with the module at $KO:
#   adb push ccci_util_lib.ko /data/local/tmp/ccci/
#   adb push ccci_util_m1.sh  /data/local/tmp/ccci/
#   adb shell su -c 'sh /data/local/tmp/ccci/ccci_util_m1.sh' > ccci_util_m1.log 2>&1
KO=${KO:-/data/local/tmp/ccci/ccci_util_lib.ko}
SYS=/sys/kernel/ccci

say() { echo "== $*"; }
mdprobe() {
	# MD1 power state from the stage-1 probe (read only), when it is bound.
	for f in /sys/bus/platform/drivers/x652-md-probe/*/snapshot; do
		[ -r "$f" ] && grep -E '^(spm|infra|topck|lk):' "$f"
	done
}

say "kernel $(uname -r)"
say "before: lsmod ccci"; grep -E '^ccci' /proc/modules || echo "(none)"
say "before: md probe"; mdprobe
[ -e $SYS ] && { say "FAIL: $SYS exists before insmod"; exit 1; }

DM0=$(dmesg | wc -l)
say "insmod $KO"; insmod "$KO" || { say "FAIL: insmod rc $?"; exit 1; }
grep -E '^ccci_util_lib ' /proc/modules

say "sysfs files"; ls -l $SYS
for f in version md_en kcfg_setting lk_md ft_info md1_postfix dump_max debug boot; do
	say "$SYS/$f"; cat $SYS/$f
done
say "md_chn (event log)"; cat $SYS/md_chn | tail -n 20
say "/proc entries"; ls -l /proc/ccci_dump /proc/ccci_log /proc/ccci_sib 2>&1
say "/dev nodes"; ls -l /dev/ccci_mdx_sta /dev/ccci_md1_sta /dev/ccci_pin_sta 2>&1
say "/proc/ccci_dump (first 120 lines, non-blocking reader)"
timeout 5 head -n 120 /proc/ccci_dump
say "dmesg since insmod"; dmesg | tail -n +$((DM0 + 1)) | grep -i -E 'ccci|util' | head -n 200

say "after insmod: md probe (must equal before)"; mdprobe

say "rmmod"; rmmod ccci_util_lib || { say "FAIL: rmmod rc $?"; exit 1; }
[ -e $SYS ] && { say "FAIL: $SYS still present after rmmod"; exit 1; }
[ -e /proc/ccci_dump ] && { say "FAIL: /proc/ccci_dump still present"; exit 1; }

say "re-insmod (tag list must still parse: not cleared)"
insmod "$KO" || { say "FAIL: second insmod rc $?"; exit 1; }
cat $SYS/lk_md
rmmod ccci_util_lib
say "dmesg warnings"; dmesg | tail -n +$((DM0 + 1)) | grep -E 'WARNING|BUG|Oops|refuse map|Call trace' || echo "(none)"
say "done"
