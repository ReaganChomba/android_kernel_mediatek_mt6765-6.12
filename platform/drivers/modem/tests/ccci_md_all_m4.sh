#!/system/bin/sh
# X652 CCCI stage M4 device test. Two modes:
#
#  default (no flag): REFUSAL CHECK, MD1 STAYS OFF. Loads ccci_util_lib,
#    ccmni and ccci_md_all probe_hw=1 (power_on=0), writes start_md1=1 and
#    checks that it is refused (EPERM), that md1_state stays "0 off" and that
#    the x652-md-probe snapshot is unchanged. Same register accesses as M3.
#
#  X652_M4_POWER_ON=yes-md1 (explicit): MD1 POWER-ON, kernel only. Loads
#    ccci_md_all power_on=1 probe_hw=1, checks the preconditions below, then
#    writes start_md1=1: the 4.9 sequence runs (md_cd_start -> md_cd_power_on:
#    topckgen md1 clock, VMODEM 0.8 V, MD1 MTCMOS (clk-mt6765-pg SCP_SYS_MD1),
#    INFRA_AO_MD_SRCCLKENA 0x21, MD PLL init, MD WDT off, boot slave enable,
#    bus protection release), then waits for HS1 (control message 0x5555FFFF)
#    and HS2 (md_state 4 READY) or an exception (5). At the end it writes
#    stop_md1=1 (4.9 md_cd_power_off) unless X652_M4_STOP=0.
#
# Preconditions for the power-on mode (the script aborts before insmod if
# one fails):
#  - normal Android boot: LK loaded MD1 (/chosen/ccci,modem_info_v2 present,
#    md-probe "loaded", "md1 off"); in TWRP LK loads no MD;
#  - no ccci/ccmni module loaded yet;
#  - no ccci_fsd, ccci_mdinit, ccci_rpcd, mtkfusionrild/rild, gsm0710muxd or
#    nvram_daemon process: nothing may serve the modem's file-system requests,
#    so the modem can read or write NO nvdata/nvram/protect file. The kernel
#    itself never opens those files; the script never touches /mnt/vendor/*.
#  - nobody has /dev/ccci_fs (or any /dev/ccci_*) open, checked again while
#    the modem runs.
# Without ccci_fsd the modem's NVRAM requests stay queued in the ccci_fs
# port; it may stop before HS2 or assert (MD exception). Both are results,
# not failures, as long as there is no AP crash, bus hang or EMI MPU
# violation.
#
# ROLLBACK: reboot. Nothing persistent is written: no partition, no
# nvdata/nvram/protect file, no property, no /sys/kernel/ccci file; the
# modules are not on the boot image and never auto-load, so the next boot is
# the same as before the test (LK reloads md1img itself). If the phone hangs,
# hold power to reboot and collect /sys/fs/pstore (console-ramoops) on the
# next boot. ccci_md_all cannot be unloaded once probe_hw=1.
#
#   adb push ccci_util_lib.ko ccmni.ko ccci_md_all.ko ccci_md_all_m4.sh /data/local/tmp/ccci/
#   adb shell su -c 'sh /data/local/tmp/ccci/ccci_md_all_m4.sh' > ccci_md_all_m4.log 2>&1
#   adb shell su -c 'X652_M4_POWER_ON=yes-md1 sh /data/local/tmp/ccci/ccci_md_all_m4.sh' > ccci_md_all_m4_pon.log 2>&1
D=${D:-/data/local/tmp/ccci}
SYS=/sys/kernel/ccci
PD=/sys/bus/platform/drivers
P=/sys/module/ccci_md_all/parameters
PON=0
[ "$X652_M4_POWER_ON" = "yes-md1" ] && PON=1
WAIT=${X652_M4_WAIT:-60}

say() { echo "== $*"; }
fail() { say "FAIL: $*"; exit 1; }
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
users() {
	for p in ccci_fsd ccci_mdinit ccci_rpcd mtkfusionrild mtkrild rild gsm0710muxd nvram_daemon md_monitor; do
		pidof $p >/dev/null 2>&1 && echo "$p running ($(pidof $p))"
	done
}
ccci_open() { ls -l /proc/[0-9]*/fd 2>/dev/null | grep -E '/dev/(ccci_|ttyC)' ; }
mdlog() {
	dmesg | tail -n +$((DM0 + 1)) | grep -i -E 'ccci|ccmni|ccif|cldma|x652|md1|mdcldma|MDPM|md_state|control message|runtime data|boot_stats|exception|EE' | head -n 600
}

say "kernel $(uname -r)"
say "mode $([ $PON = 1 ] && echo 'POWER-ON (X652_M4_POWER_ON=yes-md1)' || echo 'refusal check (MD1 stays off)')"
say "before: lsmod"; grep -E '^(ccci|ccmni)' /proc/modules && fail "a ccci/ccmni module is already loaded (reboot first)"
echo "(none)"
say "before: md probe"; mdprobe
B=$(mdprobe | md5sum)
say "before: interrupts"; irqs
[ -e /sys/class/ccci_node ] && fail "ccci_node class exists before insmod"
say "modem userspace (must be none)"; U=$(users); echo "${U:-(none)}"
say "ccci/ttyC device users (must be none)"; O=$(ccci_open); echo "${O:-(none)}"
if [ $PON = 1 ]; then
	[ -n "$U" ] && fail "modem userspace running: it could serve nvdata to the modem"
	[ -n "$O" ] && fail "a /dev/ccci_* node is open"
	[ -s /proc/device-tree/chosen/ccci,modem_info_v2 ] || fail "no /chosen/ccci,modem_info_v2: LK loaded no MD (TWRP?)"
	mdprobe | grep -q '^lk: modem_info_v2.*: loaded' || fail "md-probe: LK MD not loaded"
	mdprobe | grep -q '^spm:.* md1 off' || fail "md-probe: MD1 is not off before the test"
	say "reserved-memory ccci nodes"
	for n in /proc/device-tree/reserved-memory/*ccci*; do
		[ -d "$n" ] && echo "$(basename $n) reg $(od -An -tx1 $n/reg | tr -d ' \n') $([ -e $n/no-map ] && echo no-map)"
	done
fi

DM0=$(dmesg | wc -l)
for m in ccci_util_lib ccmni; do
	say "insmod $m"; insmod "$D/$m.ko" || fail "insmod $m rc $?"
done
if [ $PON = 1 ]; then
	say "insmod ccci_md_all power_on=1 probe_hw=1"
	insmod "$D/ccci_md_all.ko" power_on=1 probe_hw=1 || fail "insmod ccci_md_all rc $?"
else
	say "insmod ccci_md_all probe_hw=1"
	insmod "$D/ccci_md_all.ko" probe_hw=1 || fail "insmod ccci_md_all rc $?"
fi
grep -E '^(ccci|ccmni)' /proc/modules
say "parameters"; echo "power_on $(cat $P/power_on) probe_hw $(cat $P/probe_hw) md1_state $(cat $P/md1_state)"
say "util sysfs"; cat $SYS/lk_md $SYS/md_en
say "platform drivers and bound devices"; bound
say "interrupts"; irqs
say "md1_state before start (must be: 0 off; MD_STATE INVALID until the first start, 4.9 log 'md_state change from 0 to 2')"
S0=$(cat $P/md1_state); echo "$S0"
case "$S0" in 0\ off|1\ off) ;; *) fail "md1_state is not off";; esac

say "start_md1=1"
if echo 1 > $P/start_md1 2>/dev/null; then R=0; else R=1; fi
if [ $PON = 0 ]; then
	[ $R = 1 ] || fail "start_md1 accepted with power_on=0"
	echo "refused (expected)"
	S=$(cat $P/md1_state); echo "md1_state $S"
	[ "$S" = "$S0" ] || fail "md1_state changed"
else
	[ $R = 0 ] || fail "start_md1 refused with power_on=1 (see dmesg 'refused:')"
	T=0; S=""
	while [ $T -lt $WAIT ]; do
		sleep 1; T=$((T + 1))
		S=$(cat $P/md1_state)
		echo "t=${T}s md1_state $S"
		O=$(ccci_open); [ -n "$O" ] && { echo "$O"; say "WARN: a /dev/ccci_* node was opened during the test"; }
		case "$S" in 4\ *|5\ *) break;; esac
		dmesg | tail -n +$((DM0 + 1)) | grep -q 'x652-ccci: md1 .*refused:' && { say "start refused by the gate:"; dmesg | grep 'x652-ccci: md1 .*refused:' | tail -3; break; }
		# a kernel oops (M4 run 1: UBSAN trap in ccci_rpc_k holding a spinlock) leaves
		# the FSM wedged: stop waiting, do not touch stop_md1, reboot to roll back
		if dmesg | tail -n +$((DM0 + 1)) | grep -q 'Internal error:\|BUG:\|Unable to handle kernel'; then
			say "FAIL: kernel oops during start (no stop_md1; reboot to roll back):"
			dmesg | tail -n +$((DM0 + 1)) | grep -A3 'Internal error:\|BUG:\|Unable to handle kernel' | head -12
			OOPS=1; break
		fi
	done
	say "field-spanning / UBSAN warnings since insmod (must be none)"
	dmesg | tail -n +$((DM0 + 1)) | grep 'field-spanning write\|UBSAN' | head -5
	say "md1_state after ${T}s: $S (4 = HS2/READY, 5 = exception, 2/3 = waiting for HS1/HS2)"
	say "interrupts"; irqs
	say "md probe while MD1 runs"; mdprobe
	say "ccmni devices (all DOWN, nothing brings them up)"
	for n in $(ls /sys/class/net | grep ccmni); do
		echo "$n $(cat /sys/class/net/$n/operstate) flags $(cat /sys/class/net/$n/flags)"
	done
	say "ccci_dump (3 s, read only)"; timeout 3 cat /proc/ccci_dump 2>/dev/null | head -n 200
	if [ "${X652_M4_STOP:-1}" = 1 ] && [ "${OOPS:-0}" = 0 ]; then
		say "stop_md1=1"
		echo 1 > $P/stop_md1 || say "WARN: stop_md1 rc $?"
		T=0
		while [ $T -lt 20 ]; do
			sleep 1; T=$((T + 1)); S=$(cat $P/md1_state)
			case "$S" in *\ off) break;; esac
		done
		say "md1_state after stop: $S"
		say "md probe after stop"; mdprobe
	fi
fi

say "dmesg since insmod"; mdlog
if [ $PON = 0 ]; then
	say "after: md probe (must equal before)"; mdprobe
	[ "$(mdprobe | md5sum)" = "$B" ] || say "FAIL: md probe snapshot changed"
fi
say "dmesg warnings"
dmesg | tail -n +$((DM0 + 1)) | grep -E 'WARNING|BUG|Oops|refuse map|Call trace|SError|bus hang|EMI MPU|MPU\]' || echo "(none)"
say "done (reboot to unload and to reset MD1)"
