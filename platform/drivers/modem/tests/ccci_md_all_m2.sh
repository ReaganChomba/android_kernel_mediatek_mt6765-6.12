#!/system/bin/sh
# X652 CCCI stage M2 device test: load ccci_util_lib.ko, ccmni.ko and
# ccci_md_all.ko by hand, check what the eccci skeleton creates, unload in
# reverse order. READ ONLY:
#  - ccci_md_all is loaded without probe_hw (default 0), so it registers no
#    platform driver, binds nothing (mddriver stays with x652-md-probe) and
#    maps no MD/CLDMA/CCIF register; its MD1 power-on is refused whatever
#    power_on says (stage M3, ccci_md_all_m3.sh, loads it with probe_hw=1);
#  - no sysfs/proc/dev file is written (never /sys/kernel/ccci/boot);
#  - clear_lk_tags stays 0, LK's tag list is left as is.
# It never touches nvdata/nvram/protect partitions.
#
#   adb push ccci_util_lib.ko ccmni.ko ccci_md_all.ko ccci_md_all_m2.sh /data/local/tmp/ccci/
#   adb shell su -c 'sh /data/local/tmp/ccci/ccci_md_all_m2.sh' > ccci_md_all_m2.log 2>&1
D=${D:-/data/local/tmp/ccci}
SYS=/sys/kernel/ccci

say() { echo "== $*"; }
mdprobe() {
	for f in /sys/bus/platform/drivers/x652-md-probe/*/snapshot; do
		[ -r "$f" ] && grep -E '^(spm|infra|topck|lk):' "$f"
	done
}
bound() { ls /sys/bus/platform/drivers/driver_modem /sys/bus/platform/drivers/ccci_hif_cldma \
	/sys/bus/platform/drivers/ccci_hif_ccif /sys/bus/platform/drivers/md_ccci_rtc 2>&1; }

say "kernel $(uname -r)"
say "before: lsmod"; grep -E '^(ccci|ccmni)' /proc/modules || echo "(none)"
say "before: md probe"; mdprobe
B=$(mdprobe | md5sum)
[ -e /sys/class/ccci_node ] && { say "FAIL: ccci_node class exists before insmod"; exit 1; }

DM0=$(dmesg | wc -l)
for m in ccci_util_lib ccmni ccci_md_all; do
	say "insmod $m"; insmod "$D/$m.ko" || { say "FAIL: insmod $m rc $?"; exit 1; }
done
grep -E '^(ccci|ccmni)' /proc/modules
say "parameters"; cat /sys/module/ccci_md_all/parameters/power_on /sys/module/ccci_md_all/parameters/probe_hw
say "class"; ls -l /sys/class/ccci_node
say "platform drivers (must not exist)"; bound
say "ccmni devices (must be none)"; ls /sys/class/net | grep ccmni || echo "(none)"
say "ccci char devices (must be none)"; ls /dev | grep -E '^(ccci_|ttyC)' | grep -v -E '^ccci_(mdx|md1|pin)_sta$' || echo "(none)"
say "util sysfs"; cat $SYS/lk_md $SYS/md_en
say "dmesg since insmod"; dmesg | tail -n +$((DM0 + 1)) | grep -i -E 'ccci|ccmni|x652' | head -n 200

say "after: md probe (must equal before)"; mdprobe
[ "$(mdprobe | md5sum)" = "$B" ] || say "FAIL: md probe snapshot changed"

for m in ccci_md_all ccmni ccci_util_lib; do
	say "rmmod $m"; rmmod $m || { say "FAIL: rmmod $m rc $?"; exit 1; }
done
[ -e /sys/class/ccci_node ] && { say "FAIL: ccci_node class still present"; exit 1; }
say "dmesg warnings"; dmesg | tail -n +$((DM0 + 1)) | grep -E 'WARNING|BUG|Oops|refuse map|Call trace|refused' || echo "(none)"
say "done"
