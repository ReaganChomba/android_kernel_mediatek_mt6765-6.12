#!/system/bin/sh
# X652 CCCI stage M3 device test: load ccci_util_lib.ko, ccmni.ko and
# ccci_md_all.ko probe_hw=1 by hand and check what the probe-only eccci
# creates. PROBE ONLY, MD1 STAYS OFF:
#  - ccci_md_all registers the md_ccci_rtc, modem, CLDMA and CCIF platform
#    drivers; they bind md_ccci_rtc, mdcldma@10014000, cldmadriver@10014000
#    and ccifdriver@10209000, never mddriver (x652-md-probe keeps it);
#  - probing writes no MD, CLDMA or CCIF register (the list of accesses is in
#    ccci_md_all_m3.expected); the MD1 start/power-on/force-assert paths are
#    refused whatever power_on says, and this script asks for none of them;
#  - no sysfs/proc/dev file is written, no /dev/ccci_* is opened, no ccmni
#    interface is brought up (never /sys/kernel/ccci/boot);
#  - clear_lk_tags stays 0, LK's tag list is left as is.
# It never touches nvdata/nvram/protect partitions.
#
# ccci_md_all cannot be unloaded once probe_hw=1 (eccci has no probe
# teardown): the script checks that rmmod is refused; reboot afterwards.
# Run in normal Android boot (LK loads MD1 there). In TWRP LK loads no MD, so
# only the "recovery" lines of the expected output apply.
#
#   adb push ccci_util_lib.ko ccmni.ko ccci_md_all.ko ccci_md_all_m3.sh /data/local/tmp/ccci/
#   adb shell su -c 'sh /data/local/tmp/ccci/ccci_md_all_m3.sh' > ccci_md_all_m3.log 2>&1
D=${D:-/data/local/tmp/ccci}
SYS=/sys/kernel/ccci
PD=/sys/bus/platform/drivers

say() { echo "== $*"; }
mdprobe() {
	for f in $PD/x652-md-probe/*/snapshot; do
		[ -r "$f" ] && grep -E '^(spm|infra|topck|lk):' "$f"
	done
}
irqs() { grep -E 'CCIF|CLDMA|MD_WDT|ccci|ccif|cldma' /proc/interrupts || echo "(none)"; }
bound() {
	for d in driver_modem ccci_hif_cldma ccci_hif_ccif md_ccci_rtc x652-md-probe; do
		echo "$d: $(ls $PD/$d 2>/dev/null | grep -v -E '^(bind|unbind|uevent|module)$' | tr '\n' ' ')"
	done
}

say "kernel $(uname -r)"
say "before: lsmod"; grep -E '^(ccci|ccmni)' /proc/modules || echo "(none)"
say "before: md probe"; mdprobe
B=$(mdprobe | md5sum)
say "before: interrupts"; irqs
[ -e /sys/class/ccci_node ] && { say "FAIL: ccci_node class exists before insmod"; exit 1; }

DM0=$(dmesg | wc -l)
for m in ccci_util_lib ccmni; do
	say "insmod $m"; insmod "$D/$m.ko" || { say "FAIL: insmod $m rc $?"; exit 1; }
done
say "insmod ccci_md_all probe_hw=1"
insmod "$D/ccci_md_all.ko" probe_hw=1 || { say "FAIL: insmod ccci_md_all rc $?"; exit 1; }
grep -E '^(ccci|ccmni)' /proc/modules
say "parameters"; cat /sys/module/ccci_md_all/parameters/power_on /sys/module/ccci_md_all/parameters/probe_hw
say "util sysfs"; cat $SYS/lk_md $SYS/md_en
say "md state (read only)"; cat $SYS/boot; echo
say "platform drivers and bound devices"; bound
say "deferred"; cat /sys/kernel/debug/devices_deferred 2>/dev/null | grep -i ccci || echo "(none or debugfs not mounted)"
say "interrupts"; irqs
say "ccmni devices (all DOWN)"
for n in $(ls /sys/class/net | grep ccmni); do
	echo "$n $(cat /sys/class/net/$n/operstate) flags $(cat /sys/class/net/$n/flags)"
done
say "ccci char devices"; ls /dev | grep -E '^(ccci|ttyC)' | tr '\n' ' '; echo
say "dmesg since insmod"; dmesg | tail -n +$((DM0 + 1)) | grep -i -E 'ccci|ccmni|ccif|cldma|x652|md1|mdcldma' | head -n 300

say "after: md probe (must equal before)"; mdprobe
[ "$(mdprobe | md5sum)" = "$B" ] || say "FAIL: md probe snapshot changed"

say "rmmod ccci_md_all (must be refused)"
if rmmod ccci_md_all 2>&1; then say "FAIL: ccci_md_all unloaded"; else echo "refused (expected)"; fi
say "dmesg warnings"
dmesg | tail -n +$((DM0 + 1)) | grep -E 'WARNING|BUG|Oops|refuse map|Call trace|refused|SError|bus hang' || echo "(none)"
say "done (reboot to unload)"
