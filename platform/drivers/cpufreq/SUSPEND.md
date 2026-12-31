# X652 system suspend on 6.12: assessment and staged plan

Status (2026-12-31): S1 and S3 are implemented in
`platform/drivers/power/x652-sleep.c` (x652-sleep.ko), untested on the phone.
It registers suspend_ops, so `mem` is PM_SUSPEND_MEM; parameter `mode`
(`/sys/module/x652_sleep/parameters/mode`): 0 refuses every suspend (default),
1 = devices + syscore suspended, one WFI, no firmware; 2 = the 4.9 SPM path
(step 3 below; SSPM transport is a polling-only client of mailbox 1, not the
whole S2 driver). `status` in the same directory reports the load-time checks
(SSPM mailbox tags, SPM firmware status, spmfw index, cpuidle "suspend" index,
INTIDs) and the last wake status. Alarm wake: x652-rtc-mt6397.ko (pinned ACK
driver unchanged, DT compatible fallback mediatek,mt6358-rtc). Not done:
SYS_CIRQ, PLT_INIT, MCDI pause, RGU SPM-WDT request, SCP resource requests,
UART sleep request handshake (4.9 `mtk8250_request_to_sleep()`, absent in the
donor 8250_mtk). Never write `freeze`: s2idle still picks PSCI state
0x01010005 with no SPM preparation.

Paths: `K49` = `mtk_base_source/android_kernel_mediatek_mt6761-62-4.9-master/android_kernel_mediatek_mt6761-62-4.9-master`,
`SPM49` = `K49/drivers/misc/mediatek/base/power/spm`, `ACK` = pinned ACK
f9211ef4 (copies fetched into `references/ack612_hdrs/`), `DM` = donor
`kernel_device_modules-6.12`.

## 1. What 4.9 does (the root of truth)

The 4.9 X652 suspends for real: `HANDOVER_X652_4.9_TO_6.12.md` section 5
records 298 successful suspends with the SPM sleep count rising by the same
number, most wakes reported as `CONN2AP`.

Config: `CONFIG_SUSPEND`, `CONFIG_PM_SLEEP=y`, `CONFIG_PM_AUTOSLEEP=y`,
`CONFIG_ARM_MTK_CPUIDLE=y`, `CONFIG_MTK_TINYSYS_SSPM_SUPPORT=y`
(`K49/arch/arm64/configs/x652_h627_defconfig:526-528,559,1614`).

Flow, in order:

1. `SPM49/common/mtk_sleep.c:386-423` registers `slp_suspend_ops`
   (`suspend_set_ops`, valid only for `PM_SUSPEND_MEM`, lines 52-58, 268-275).
   It is not PSCI SYSTEM_SUSPEND.
2. `slp_suspend_ops_enter()` (`mtk_sleep.c:162-250`) refuses with -EPERM if
   the SSPM IPI holds the SPM lock (199-205) or if the SPM firmware status is
   below 1 (207-212). The status is an ATF call,
   `MTK_SIP_KERNEL_SPM_FIRMWARE_STATUS` (`SPM49/mt6765/mtk_spm_utils.c:24-33`:
   -1 not init, 0 not loaded, 1 loaded, 2 loaded and kicked). Then it pauses
   MCDI and calls `spm_go_to_sleep()`.
3. `spm_go_to_sleep()` (`SPM49/mt6765/mtk_spm_suspend.c:309-441`):
   - reads the wake-source mask from ATF (`GET_PWR_CTRL_ARGS`,
     `SPM_PWR_CTRL_SUSPEND`, `PW_WAKE_SRC`, lines 335-336); the kernel does
     not own the mask;
   - pcm flags `suspend_pcm_flags` (lines 73-82): CPU, INFRA and DDRPHY
     power-down **allowed** (the DIS flags are commented out), VCORE DVS/DFS
     disabled, ATF abort disabled, `SPM_FLAG_SUSPEND_OPTION`;
   - timer value `sec * 32768` (347), PCM watchdog on, 30 s
     (`SPM_ARGS_PCM_WDT`, 349), watchdog put in SPM reset mode (351-358);
   - under `__spm_lock` with SPM IRQs backed up (359-363):
     `spm_suspend_pre_process()` = SSPM IPI `SPM_SUSPEND`
     (`mtk_spm_suspend_process.c:107-144`), then
     `MTK_SIP_KERNEL_SPM_SUSPEND_ARGS(pcm_flags, pcm_flags1, timer_val,
     resource_usage)` (`mtk_spm_suspend.c:124-145`);
   - UART sleep handshake `mtk8250_request_to_sleep()`; on failure it skips
     the sleep (377-381);
   - **entry**: CPU power-down is allowed, so `mtk_enter_idle_state(
     MTK_SUSPEND_MODE)` (103-106) = `cpu_pm_enter()` +
     `arm_cpuidle_suspend(7)` (`K49/drivers/misc/mediatek/base/power/cpuidle_v3/mtk_cpuidle.c:262-302`;
     `MTK_SUSPEND_MODE` = 7 in `.../include/cpuidle_v3/mtk_cpuidle.h:17-25`)
     = PSCI CPU_SUSPEND with idle state 7, `arm,psci-suspend-param =
     <0x1010005>` (`K49/arch/arm64/boot/dts/mediatek/mt6765.dts:213-215`).
     ATF runs the SPM PCM suspend program;
   - after wake: wake status from SPM registers (396), SSPM IPI `SPM_RESUME`
     (`mtk_spm_suspend_process.c:146-171`), wake reason print, IRQ restore,
     PCM watchdog off (424).
4. SMC function IDs (`K49/drivers/misc/mediatek/include/mt-plat/mtk_secure_api.h:28-29,66-98`,
   arm64 adds `0x40000000`): SUSPEND_ARGS `0xC2000220`, FIRMWARE_STATUS
   `0xC2000221`, IRQ0_HANDLER `0xC2000222`, PWR_CTRL_ARGS `0xC2000224`,
   LEGACY_SLEEP `0xC2000225`, VCOREFS_ARGS `0xC2000226`, SPM_ARGS
   `0xC200022A`, GET_PWR_CTRL_ARGS `0xC200022B`. Argument enums:
   `SPM49/mt6765/mtk_spm_internal.h:87-118`, `SPM49/mt6765/pwr_ctrl.h:177`.
5. SSPM IPI: `sspm_ipi_send_sync(IPI_ID_SPM_SUSPEND, IPI_OPT_POLLING, spm_d,
   SPM_D_LEN, &ack, 1)` (`SPM49/mt6765/mtk_sspm.c:86-110`),
   `IPI_ID_SPM_SUSPEND` = 6 (`K49/drivers/misc/mediatek/sspm/mt6765/sspm_ipi_pin.h:25`),
   `SPM_D_LEN` = 8 words (`mtk_sspm.c:25`), commands `SPM_SUSPEND`,
   `SPM_RESUME` (`SPM49/mt6765/mtk_spm_internal.h:101-102`). The same SSPM
   transport carries 4.9 hybrid CPU DVFS (see the cpufreq caveat).
6. Firmware: the kernel loads none. It tells ATF which SPM firmware matches the
   DRAM type (`SMC_CALL(ARGS, SPM_ARGS_SPMFW_IDX, spm_get_spmfw_idx())`,
   `SPM49/mt6765/mtk_spm.c:307`; index from `mtk_spm_dram.c:112-202`). The
   phone has a `spmfw` partition (dump header reads `spmfw`) and `sspm_1/2`
   partitions; both blobs are in place before the kernel starts.
   `is_spm_enabled()` is `PCM_REG15_DATA != 0` (`mtk_spm_vcore_dvfs.c:62-65`).
7. SPM block: `mediatek,sleep` at 0x10006000, IRQ 0 (`mtk_spm.c:109-136`).
   Registers that are safe to **read** (`SPM49/mt6765/mtk_spm_reg.h`):
   POWERON_CONFIG_EN +0x000 (28), PCM_REG13_DATA +0x134 (99),
   PCM_REG15_DATA +0x13C (101), SPM_WAKEUP_STA +0x15C (109),
   PCM_FSM_STA +0x178 (116), PWR_STATUS +0x180 (118), SPM_SW_FLAG +0x600 (298).
8. cpufreq during suspend: DVFS is frozen from PM_SUSPEND_PREPARE to
   PM_POST_SUSPEND (`.../cpufreq_v1/src/mtk_cpufreq_main.c:1509-1539`, set
   paths return at 371-373 and 826). x652-cpufreq now does the same.

## 2. What 6.12 has today

- **PSCI**: v1.0 (run 8 dmesg). ACK registers its own suspend ops only if
  `PSCI_FEATURES(SYSTEM_SUSPEND)` succeeds (`ACK drivers/firmware/psci/psci.c:547-557`).
  Whether this ATF reports SYSTEM_SUSPEND is unknown; it is not the 4.9 path
  either way. If it is reported, `echo mem` would call SYSTEM_SUSPEND with no
  SPM arguments and no SSPM handshake: unknown outcome, do not try.
- **cpuidle**: `psci-cpuidle` probes (run 8) with the 7 base-DT states. The
  donor base DT sets `entry-latency-us = <3000000000>` on all of them
  (`DM/arch/arm64/boot/dts/mediatek/mt6765.dts:864` and following; the stock
  4.9 DT has 600/800, `board/reference/mt6765-stock-reference.dts:156-216`).
  The exit latency becomes entry+exit (`ACK drivers/cpuidle/dt_idle_states.c:64`),
  about 3000 s, above the 2000 s CPU-latency QoS default
  (`ACK include/linux/pm_qos.h:30`), so the menu governor never picks them:
  runtime idle is WFI only. Good, because ATF's MCDI/SODI/DPIDLE states expect
  4.9 SPM/MCDI setup that 6.12 lacks.
- **s2idle is not safe as is.** No OSI on this PSCI, so no state has
  `enter_s2idle` (`ACK drivers/cpuidle/cpuidle-psci.c:236-251`); the s2idle
  attempt fails and `cpuidle_idle_call()` falls back to
  `cpuidle_find_deepest_state(drv, dev, U64_MAX)` (`ACK kernel/sched/idle.c:207-223`),
  which ignores latency and only skips states disabled in sysfs
  (`ACK drivers/cpuidle/cpuidle.c:84-100`). So `echo freeze` would put every
  idle CPU into PSCI CPU_SUSPEND `0x1010005` (the 4.9 suspend state) without
  any SPM or SSPM preparation.
- **Timers**: arch timer 13 MHz; all idle states carry `local-timer-stop`, and
  `systimer@10017000` (`mediatek,mt6765-timer`) has its IRQ registered (run 8
  `/proc/interrupts`), so a broadcast clockevent exists.
- **SPM/SSPM**: no SPM or SSPM driver in the port. The donor tree has only
  Kconfig files under `DM/drivers/misc/mediatek/{spm,sspm,lpm,lpm_legacy}`;
  there is no donor source to copy (and no donor substitutes are allowed).
  MUSB already logs `spm_resource_req() function not ready` (run 8).
  Reserved regions `reserve-memory-sspm_share` 0x9faf0000-0x9fffffff and
  `mblock-5-SSPM-reserved` 0x7ff00000-0x7ffbffff are present (run 8) and must
  stay as they are.
- **Wake sources**: `sleep@10006000` keeps `wakeup-source` phandles to the
  keypad, consys and the modem driver nodes (merged DT; 4.9 DT line 714). On
  4.9 the effective mask comes from ATF (step 3 above).
- **scpsys**: `mtk-scpsys-mt6765` is in the module closure. 4.9 suspend only
  logs which subsystems are on (`subsys_if_on()`); a domain left on raises
  current but does not block SPM sleep.
- **UART**: 6.12 8250_mtk has no `mtk8250_request_to_sleep()` handshake.

## 3. Staged plan

**S0, read only (next device run, no state writes):**
`cat /sys/power/state /sys/power/mem_sleep`; `cat /sys/kernel/debug/psci`
(feature list, shows SYSTEM_SUSPEND or not);
`/sys/devices/system/cpu/cpu*/cpuidle/state*/{name,usage,disable}` (expect
usage 0 except state0); via the existing monitor or `devmem`-style read only:
SPM PCM_REG15_DATA (firmware running), PCM_FSM_STA, PWR_STATUS,
SPM_SW_FLAG; `/proc/interrupts` for SPM IRQ (SPI 181) and systimer.

**S1, freeze with WFI only (small, no new driver):** before `echo freeze`,
write 1 to `disable` of cpuidle states 1-7 on every CPU so the s2idle
fallback can only pick WFI; start with `echo devices > /sys/power/pm_test`
then `core`, then real freeze; wake with the power key (keypad) and USB. This
tests device suspend/resume callbacks and wake IRQs, not SPM. Gate: the smoke
check reads `disable` back as 1 before it writes freeze.

**S2, SSPM transport:** port the 4.9 SSPM mailbox/IPI driver
(`K49/drivers/misc/mediatek/sspm/`: `sspm_helper.c` init 240-300,
`sspm_ipi_mbox.c`, `sspm_reservedmem.c`, mt6765 pin table) against the
existing reservations, read-only first (SSPM ready flag, ping). This is
also the prerequisite for the proven 4.9 hybrid CPU DVFS path.

**S3, x652 SPM suspend driver:** a `platform_suspend_ops` that replays step 3
exactly: firmware status SMC, wake-source and PCM-WDT SMCs, SSPM
`SPM_SUSPEND`, `SUSPEND_ARGS`, then PSCI CPU_SUSPEND `0x1010005` via
`cpu_pm_enter()` + `cpu_suspend()` (check which of these ACK exports to
modules; if none, this needs a vendor hook or built-in code), SSPM
`SPM_RESUME`, wake status read, PCM-WDT off. Keep cpuidle states 1-7
disabled. Test with `pm_test` levels first, then one short suspend with
power-key wake, then the 4.9 standby recording for comparison.

**S4, later:** SODI/DPIDLE runtime idle (needs MCDI + SSPM), wakeup-reason
reporting, UART sleep handshake, CONN2AP wake behaviour.

## 4. Open questions

- Does this ATF advertise PSCI SYSTEM_SUSPEND, and what would it do? (S0)
- `pcm_flags1` comes from `__sync_big_buck_ctrl_pcm_flag()`
  (`mtk_spm_suspend.c:340`); its 6.12 source of truth still has to be read.
- Which of `cpu_suspend`, `cpu_pm_enter`, `psci_cpu_suspend_enter` the pinned
  ACK exports to modules.
- `__spm_get_pcm_timer_val()` and the `sec` wake period (`SPM_PWAKE_EN`,
  `mtk_spm_suspend.c:344-347`) have to be read before S3.
