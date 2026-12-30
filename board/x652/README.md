# X652 6.12 board DT (Stage B2a)

Generated and checked by `tools/board_x652.py`; in CI it runs as the
`x652_board_dt` stage (platform mode), and `platform_acceptance` requires it.
Outputs and `x652-board-dt.json` are uploaded under `ci/board-x652/`.

- **Base** `mt6765-x652.dtb`: pinned `kernel_device_modules-6.12` `mt6765.dts`
  (hash-checked). Its donor product tail (MT6370, RT9471, Trusty, and the
  overrides that use them) is dropped; see `base.json`. Then
  `mt6765-x652-soc.dtsi` is appended. That layer restores the X652 4.9 reserved
  memory (ram_console, pstore and minirdump below ATF, Soter shared memory,
  3 MiB Wi-Fi). It also removes donor-only carve-outs and SSMR consumers, and
  the donor MT6370 VBUS reference.
- **Board overlay** `x652-h627.dtso`: generated from the validated stock overlay.
  Do not edit it by hand. Its rules are taken from the 4.9 and pinned 6.12
  driver source:
  - pio EINT `<eint type gpio mux>` becomes `<eint type>`. Each EINT is resolved
    through the 6.12 pin table: EINT 144 maps to virtual GPIO180, and TE's mux
    difference is recorded.
  - `bias-pull-down = <0>` on PU/PD pins becomes a bare `bias-pull-down`, because
    4.9 enabled the pull and 6.12 treats 0 as "disable".
  - 4.9 `regulator-default-on = <1>` (LDO off at boot) is dropped; the 6.12
    core turns unused LDOs off at late init.
  - The `bat_gm30` and `flashlights_aw3644` fragments are deferred.
- **Gates**:
  - All 16 critical providers resolve to their compatible strings in the pinned
    drivers, and PWrap > MT6357 > regulator is the parent chain.
  - All 32 MT6357 regulator constraints equal the stock values, and their node
    names match the driver.
  - Reserved memory equals stock, and no static region collides with the 23
    loader reservations or ATF 0x47d80000..0x47dd0000.
  - Every pio EINT user can be requested.
  - Every pinmux and bias argument is valid for 6.12.
  - The committed overlay is byte-identical to a fresh translation.

  - Every node the stock LK looks up and edits is present (`loader_contract`).

`board/loader-dt-contract.json` records which DT nodes the stock LK looks up
and edits. It comes from two sources:
- the live stock DT compared with the stock `boot.img` appended DTB plus
  `dtbo.img` entry 0, applied offline;
- the string references and failure branches in `lk.img`.

It holds names only, with hashes of the inputs. LK finds most nodes by path,
and libfdt lets `/emi` match `emi@10219000`:
- `/memory` is fatal if missing (`while(1)`).
- `/chosen`, `/reserved-memory` (2/2 cells), `reserve-memory-sspm_share` and
  `/firmware/android` (`android,firmware`) are required.
- `mediatek,scp` is required; `mediatek,md_attr_node` is created if missing.
- A missing `/emi` only skips `emi_info,*`, which no pinned 6.12 EMI driver reads.

The 6.12 base had no `/firmware`, so LK would have skipped the modem option
properties, and Android init would not import them. The SoC layer now adds the
stock `/firmware/android` container. Its Android 9 `vbmeta`/`fstab` children
and the donor EMI nodes are open items (`android-firmware`, `emi`).

pstore gives a log path without a serial console. X652 4.9 hard-wires ramoops
at 0x47c90000+0xe0000 (`CONFIG_PSTORE_MEM_ADDR`) with a MediaTek layout:
records, console, bconsole, ftrace, pmsg. Stock reads bconsole back as
`console-ramoops-2`. The 6.12 node stays the same region, but `ramoops` is now
listed before `mediatek,pstore`, which no 6.12 driver binds. The record (0x1000),
console (0x40000), pmsg (0x10000) and ftrace (0x1000) sizes put the 6.12
console at 0x47d1f000..0x47d5f000. That is exactly the 4.9 bconsole area, so a
warm reboot from a 6.12 attempt into stock should show the 6.12 console log.

The `pstore_layout` gate recomputes both layouts from each kernel's
`fs/pstore/ram.c` rules. 6.12 rounds sizes to powers of two and places pmsg
before ftrace. The gate requires that match, with ECC off as on 4.9.
Not yet verified: whether the preloader or LK keeps this DRAM across a warm
reset when the previous kernel was not stock.

Local run (WSL, no kernel build):
`python3 tools/board_x652.py check --dm <kernel_device_modules-6.12> --out <dir> --cpp cpp`

eMMC (msdc0) electrical values are X652 values and are gated
(`msdc0_electrical`):
- `hs400-ds-delay = <0x13014>` comes from the 4.9 HS400 autok result
  (DS 12/0/20), which was identical in five captured boots.
- Pad drive strength and pulls per pin state come from the stock msdc0 states
  and 4.9 `msdc_pin_config_by_id()`. They use the same IOCFG_LT fields as the
  6.12 pin table.

The T-PHY (`phy-mtk-tphy.ko`) is now a platform build target.

USB host VBUS works as on X652 4.9. Audited source repairs to
`usb20_host.c` drive the GPIO42 external boost through the `otg_iddig`
drvvbus states, using the stock high/low/high enable sequence. They also
restore the 4.9 ID-pin control, because with Type-C configs the ID EINT was
never re-armed. The `otg_vbus` gate checks the states and the ID EINT.

`tools/module_closure.py` (CI stage `x652_module_closure`, required by
platform acceptance) reads `.modinfo` from the built modules. Starting from the
17 platform providers, it fails on any unresolved `depends` or differing
vermagic. It also records which board compatibles are matched by a module OF
alias and writes a dependency-first load order to
`metadata/x652-module-closure.json` for the later packaging stage.

First real closure (run 50186351103): 17 providers, 36 modules, one vermagic.
Eight board nodes (pio, scpsys, scpsys_clk, topckgen, apmixed, infracfg_ao,
mt6357regulator, otg_iddig) have no OF alias because their drivers have an
`of_device_id` table without `MODULE_DEVICE_TABLE` (the regulator binds through
the mt6397 MFD cell by platform name). They are never autoloaded, so the closure
now requires each built board compatible to be either aliased or embedded in a
closure module image, and lists `explicit_load_required` for packaging.
A module pulled in only as a dependency must not alias-match an enabled X652
node unless the node is a board provider or the binding is listed with evidence
in `providers.json` `dependency_bindings_reviewed`. Run 50452077485 found exactly
one: `mtk_uart_apdma` binds `/dma-controller@11000580`, which uart0 uses for
tx/rx DMA in both the 4.9 stock DT and the merged 6.12 DT. A reviewed entry
that stops occurring also fails, so the list cannot go stale.

`supplier_coverage` follows each board provider's `clocks`, `power-domains`,
`phys`, `dmas`, `*-supply` and `pinctrl-N` phandles to the supplying device.
Each supplier must be enabled and matched by a closure module or by a built-in
driver, meaning its compatible is embedded in the built `vmlinux` (for example
`fixed-clock`). Otherwise the consumer can never finish probing, and the closure
fails. The `scpsys` clocks from camsys, imgsys and mmsys_config are matched by
`clk-mt6765.c`.

A `*-supply` that points at a regulator child node also needs a module (or the
built-in image) that registers a regulator by that node name. Regulator
drivers match `regulator_desc.of_match` against child node names. The
consumer's own driver is excluded, because it holds the supply id string.
Other consumers hold that string too: `ufs-mediatek.c` requests
`"dvfsrc-vcore"`, and in run 50473547281 the name-only rule counted
`ufs_mediatek_mod` as a registrar. A module therefore counts only if it also
imports `devm_regulator_register` or `regulator_register`; name-only matches are
reported as `name_without_registration`. Checked on that run's modules:
`mtk-dvfsrc-regulator.ko` and `mt6357-regulator.ko` import
`devm_regulator_register`, and `ufs-mediatek-mod.ko` does not.
This rule caught mmc0 `dvfsrc-vcore-supply`:
- The X652 DT gives mmc0 `req-vcore = <800000>`, and `mtk-mmc.c` requests
  that vcore through the regulator on runtime resume.
- `mtk-dvfsrc.c` (in the closure) only creates the `mtk-dvfsrc-regulator`
  platform device. The `dvfsrc-vcore` regulator is registered by
  `mtk-dvfsrc-regulator.ko`.
- `mtk-mmc.c` treats any regulator error as "absent", so without that module
  eMMC still probes but silently skips the vcore request.
- `mtk-dvfsrc-regulator.ko` is now a platform provider. Its match table has
  `mediatek,mt6765-dvfsrc` with MT6765 vcore/vscp tables, and MTK maps it to
  the mt6761 family in `mgk_64.bzl`.

After the closure passes, the stage copies the closure modules into
`products/x652-modules/lib/modules/0.0/` and writes `modules.load` in closure
load order. It then runs the pinned `prebuilts/kernel-build-tools` depmod with
`-e -F System.map` (the System.map next to the checked vmlinux). The stage fails
on:
- any "unknown symbol" or "disagrees" warning;
- a `modules.dep` entry that differs from the transitive modinfo `depends`;
- a module listed before its dependencies;
- a board node with an OF alias that `modules.alias` would not autoload.

The report is `metadata/x652-module-staging.json`, and `modules.load`, `.dep`,
`.alias` and `.softdep` are copied to `metadata/x652-modules.*`. This is not a
ramdisk or image, and nothing is deployed.

Local check against run 50473547281's 37 modules (kmod 29 depmod): passed,
about 20 MB. Removing `__ksymtab_devm_regulator_register` from System.map makes
depmod report both regulator modules, so the symbol check is live.

eMMC `mtk_mmc` pulls in the UFS stack: `rpmb_mtk` links `ufs_mediatek_mod`
because `CONFIG_DEVICE_MODULES_SCSI_UFS_MEDIATEK=m`. X652 has no UFS host
(4.9 `x652_h627_defconfig`: `SCSI_UFSHCD` not set), the merged X652 DT has no
UFS node, and `ufs_mediatek_mod` matches only `mediatek,mt8183-ufshci*`, so
these modules load inert. Disabling the option is not a config-only change:
`rpmb-mtk.c` takes `BOOTDEV_UFS` and `struct tag_bootmode` from `ufs-mediatek.h`,
which it includes only under that option, and uses them unconditionally in
`dt_get_boot_type()`.

GPIO44 keeps its DSI_TE function because no X652-loaded module requests the
`dsi_te` EINT. The 6.12 display driver (`mediatek_v2`, not in the provider set)
does request it from its ESD path and then restores the pad through the display
pinctrl state `mode_te_te`, which the stock X652 DT lacks. The `dsi_te_unconsumed`
gate fails if a provider package uses the EINT without a `mode_te_te` state that
muxes GPIO44 to function 1 (DSI_TE).

This is not a deployable or hardware-accepted image. Open items (OTG_CTL and
low-battery gating, USB device role, display TE mux, secure memory, CCCI) are
listed in `base.json` and repeated in the report.

## Smoke-test packaging (Stage B4a, artifact only)

`tools/package_x652.py` (CI stage `x652_package`) builds
`products/x652-boot/x652-612-smoke-recovery.img`, `x652-612-dtbo.img` and the
ramdisk. The report is `metadata/x652-package.json`, always with
`deployable: false`. Nothing in CI writes to a device.

Why the recovery format: the stock LK applies the boot image's
`recovery_dtbo` only when it boots the partition named `recovery`. For
`boot` and for `fastboot boot` it applies the `dtbo` partition, which holds
the stock 4.9 overlay. That overlay does not apply to the 6.12 base DTB
(`fdtoverlay`: `FDT_ERR_NOTFOUND`), and LK asserts when `ufdt_apply_overlay`
fails. The recovery image therefore carries the 6.12 overlay as its own DT
table.

What the gates recompute from the built bytes, against `boot_image` in
`board/loader-dt-contract.json`:

- **Kernel placement:** `kernel_addr` 0x40000000. The 6.12 Image has
  `text_offset` 0, so it must start 2 MiB aligned. LK also requires 0x80000
  alignment.
- **LK windows:** LK's kernel reservation (0x7800000) ends at or below
  `tags_addr`. The loaded Image fits inside that reservation.
- **Fixed addresses and limits:** `tags_addr` and `ramdisk_addr` equal the LK
  constants. The ramdisk is at most 64 MiB and the DTB at most 512 KiB.
- **Reservations:** none of the three windows overlaps another stock LK
  reservation (ATF, pl-bootarg, LK, scratch, pstore and the rest).
- **Image size:** the image stays within the stock recovery AVB footer's
  `original_image_size`, so the stock vbmeta blob past it is not overwritten.
- **Ramdisk contents:** the ramdisk holds `/init` and exactly the staged
  `modules.load` set.
- **Module strip:** modules are stripped with the pinned
  `llvm-objcopy --strip-debug`. Only `.debug_*` and `.rela.debug_*` sections
  may disappear; per-module hashes before and after are recorded.

The ramdisk `/init` is `platform/smoke/init.c`, built static with the pinned
NDK r27c. It loads `mtk_wdt.ko` first, then the rest in order, logs each
result, deferred probes, `/proc/partitions` and `/proc/modules` to the kernel
log, waits 8 s, then repeats a short report (interrupts, temperatures, battery
voltage, eMMC read) for 5 minutes and restarts. With `/init.chain` present (a recovery init in a
local test ramdisk; never in this repository) it hands over to it instead.

Watchdog: LK leaves the RGU watchdog running with interval 0xFFF (about 32 s).
The first device test (2026-12-20) ended in a hardware watchdog reset about
30 s after boot, so `mtk_wdt` (`toprgu@10007000`, `mediatek,mt6589-wdt`; the
RGU MODE/LENGTH/RESTART/SWRST registers and keys equal the stock 4.9
`mtk_wdt.h`) is now a provider. The node has no interrupts, so there is no
pretimeout: hardware length 31 s, pinged by the watchdog core every 15.5 s. It never writes to a block device. The kernel log lands in the
pstore console region, which stock 4.9 reads back as `console-ramoops-2`.

Not verified:

- that DRAM keeps the region across this restart;
- that the restart returns to the boot partition.

Each device action needs its own authorization: backing up recovery,
writing it, booting it and restoring it.

## Stage B7: temperatures and battery voltage

| Reading | 6.12 driver | X652 4.9 equivalent |
|---|---|---|
| Five SoC sensors and their maximum | `platform/drivers/thermal/mt6765-soc-temp.c` (new) | `mtktscpu`, `tzts1..5` |
| Board and modem-PA thermistors | `mt6577_auxadc` + ACK `generic-adc-thermal` | `mtktsAP`, `mtktsbtsmdpa` |
| Battery temperature | `mt635x-auxadc` + ACK `generic-adc-thermal` | battery `temp` |
| Battery and charger voltage | `mt635x-auxadc` IIO channels `BATADC`, `VCDT` | battery `voltage_now` |
| Factory calibration words | `nvmem_mtk-devinfo` (from the loader's `atag,devinfo`) | devinfo |

The donor covers the MT6765 sensors only in its legacy thermal bundle, which
needs GPU, PPM and cooler interfaces, so there is one small new driver. Its
register values and order of operations come from the 4.9 source. The
conversion maths was compared with the 4.9 functions on 34.9 million random
values (all equal); `test_ci.py` keeps a few of them.

Over-temperature handling:

- **117 degrees C:** the thermal controller resets the phone through the RGU,
  without the kernel, as in 4.9. The driver arms this only if all five sensors
  give believable readings, and says so in the log if it does not.
- **110 degrees C:** the kernel restarts the phone. This is lower than 4.9
  (117) because 6.12 cannot slow the CPUs yet.
- **Battery at 60 degrees C:** reported only, until the reading is checked on
  the phone. 4.9 restarts there.

Thermistor tables are resistances from 4.9 in `thermistors.json`;
`board_x652.py` turns them into millivolts. Not included: battery level and
current (gauge), charging control, PMIC temperatures, CPU slowing.

## Stage B8: first screen and touch

| Part | 6.12 driver | Notes |
|---|---|---|
| Screen | ACK `simpledrm` (built in) | Draws into the buffer LK leaves on the panel |
| Touch | `platform/drivers/touchscreen/ft8006p-x652.c` (new) | FT8006P on SPI2, `spi-mt65xx` |

The screen is a first step, not the display driver. LK keeps the panel, the
backlight and the display hardware running, and the kernel only writes pixels:
no vsync, no sleep, no brightness. The buffer address, size and format come
from LK's own log in recovery mode. A normal boot still has to be checked.
The panel gate in `board_x652.py` keeps the buffer inside the memory LK
reserves for it.

The touch driver follows the working 4.9 driver. Both were run on a PC against
the same simulated chip: the SPI traffic for finding the chip, loading the
firmware, checking it and reading touches was byte-identical, and 200,000
random touch frames gave the same events. The test chip is only as good as
what the 4.9 driver tells about it, so the phone has the last word.

The chip has no flash and needs
`focaltech_ts_fw_ft8006p_hdp_dsi_vdo_tm_tm_x652.bin` in a firmware directory at
every start. The file is proprietary and not in this repository; without it the
driver finds the chip, reports the missing file and asks again every 8 seconds.
Sleeping with the panel: see the display's panel power. When the chip asks for
an LCD bias power cycle (register 0xc8 = 1 at the 8 s check), the display driver
cycles the bias enables as 4.9 `x652_fts_esd_work` (ENN low, 5 ms, ENP low, 6 ms,
ENP high, 5 ms, ENN high; `x652_panel_bias_cycle`) and the touch driver writes 1
to register 0xc9. Not included yet: wake gestures.

The smoke init shows colour bars and a grey ramp, and draws where a finger
touches.

## Stage B9: keys, and two USB warnings

| Part | 6.12 driver | Notes |
|---|---|---|
| Volume keys | donor `mtk-kpd` | On the SoC keypad: position 0 is volume up, 1 is volume down |
| Power key | `platform/drivers/keyboard/mt6357-pwrkey-x652.c` (new) | MT6357 PMIC, press and release interrupts |

The donor device tree has volume down at keypad position 0 and volume up on the
PMIC home key. On X652 that would report volume up as volume down. The keys gate
in `board_x652.py` compares the map with the 4.9 one.

The power key driver also sets up holding the key to restart a hung phone, with
the 4.9 values. The ACK `mtk-pmic-keys` driver writes that setting to the bits of
older PMICs and would turn it off on MT6357. The donor driver needs an Oplus
module.

Two kernel warnings on every boot are gone: the USB controller driver turned off
a supply it had never turned on (a dummy regulator on X652), and created
`/proc/mtk_usb` a second time.

## Stage B10: basic charging

`platform/drivers/charger/` (new) drives the MT6357's own linear charger. X652
has no separate charger chip, and the donor only has the algorithm above it.

What LK leaves behind (device run 11): charger switched on at the 200 mA
setting, charging watchdog off, battery cut-off at 4.5 V. 4.9 uses 4.45 V and
the watchdog.

| | 4.9, USB port | This driver |
|---|---|---|
| Current setting | 450 mA | 450 mA, for every charger |
| Charge voltage | 4.40 V | 4.20 V |
| Battery temperature | 1 to 55 degrees C | 5 to 45 degrees C |
| Battery / input cut-off | 4.45 V / 7 V | the same |
| Charging watchdog | on | on, fed only after a complete check |
| Total time | 12 hours | 12 hours, and 2 hours near the charge voltage |

The lower voltage is deliberate: without a charge current reading nothing tells
a full battery from a filling one. So the battery stops at roughly 80 percent,
and one that 4.9 filled above 4.23 V shows "Full" and is not charged. The rules
are in `mt6357-charger-policy.h`; `tools/charger_policy_test.c` runs them on a PC.

Cable and type (draft, x652/agent-power): the PMIC CHRDET_EDGE interrupt
(`<&main_pmic 54>`, 4.9 `pmic_chr_type_det_v2.c:432`) runs the check at once and
wakes the phone; the 10 s poll stays. On a plug-in the 4.9 BC1.2 detection runs
(`hw_charging_get_charger_type()`), not at boot; a standard or Apple charger gets
`mt_usb_disconnect()` and the `ac` supply goes online. Currents stay 450 mA unless
`fast_charge=1` (CDP 1000, DCP 800/1100, Apple 800 mA: at or below the 4.9 values).
Not included: fast (PE) and dual charging, fuel gauge and battery percentage. The battery zone now switches the phone off at 60 degrees C.

## Stage B11: I2C

The donor's `i2c-mt65xx` driver runs the seven I2C buses at 400 kHz, numbered as
on 4.9. Its `clock-div` stays 1: this driver works out the hardware divider
itself, and with the 4.9 value of 5 the buses would run five times too fast.
4.9 also writes 0x28 to the controller's DEBUGCTRL register; the 6.12 driver
does not. If transfers fail, that is the first difference to look at.

`platform/drivers/regulator/ktd2151-x652.c` (new) reads the LCD bias chip on
bus 5 and compares it with what the 4.9 panel driver sets. It writes nothing:
the first screen runs on this supply. The panel driver will need it.

Not included: the flash (AW3644), cameras and the other devices on these buses.

## Stage B12b: X652 display driver on LK's display path

`platform/drivers/display/x652-display.c` replaces simpledrm. It keeps the display
path LK starts (DSI video mode, OVL0, RDMA0, the panel as LK set it up) and changes
only OVL0 layer 3 and the display PWM. The donor's full display stack would need
about 45 more modules and the GCE command engine.

What LK leaves (its log and the dumped LK image):

- "ddp path m4u off": the display reads physical memory, not through the IOMMU.
- Layer 0 shows the logo at 0x7ef40000 (pitch 2944), layer 3 the screen at
  0x7f3be000 (pitch 2880), both BGRA8888 with alpha 255.
- Its video memory 0x7ef40000 size 0xfb0000 is passed to the kernel as a no-map
  /reserved-memory node (`mblock-8-framebuffer`); see `board/loader-dt-contract.json`.
- The PWM has period 1023 and the duty in CON_1 bits 28:16 (LK: 202).

The driver first logs the registers it depends on (larb0, OVL0, RDMA0, mutex 0,
DSI timing, PWM). It takes over only if OVL0 does not use the IOMMU, its area is
720x1600, layer 3 is on and inside the video memory, and LK's no-map reservation
covers exactly `x652,lk-video-memory`. Otherwise it stops and simpledrm stays.

- Buffers: fixed 4.5 MiB slots in LK's video memory (3 of them), XRGB8888,
  ARGB8888, XBGR8888, ABGR8888 or RGB565. Layer 3 is made opaque as in the donor
  (alpha 255 and constant blending). XBGR/ABGR (bytes R,G,B,A) set the layer byte
  swap, as the donor (`OVL_CON_CLRFMT_RGBA8888 | OVL_CON_BYTE_SWAP`) and 4.9
  (`UFMT_RGBA8888`: format 2, byte swap). The smoke test shows one XBGR8888 frame,
  bars in normal order, which must look the same as the first frame.
- TWRP 9.0 (minuitwrp) for this driver: `TARGET_RECOVERY_PIXEL_FORMAT := "RGBX_8888"`
  gives DRM XBGR8888 with pixelflinger RGBA_8888 (same byte order), and its fbdev
  path ignores the setting, so a 4.9 TWRP is unchanged. `BGRA_8888` would swap red
  and blue on both kernels (DRM ARGB8888 with pixelflinger RGBA_8888; on fbdev it adds
  an R/B byte swap each frame). Unset gives the run 17 crash below.
- Backlight: `/sys/class/backlight/x652-backlight`, 0 to 1023, starting at LK's
  level; 0 switches the PWM off.
- Vsync: the RDMA0 "frame done" interrupt (SPI 218, active low through sysirq, as
  the stock `disp_rdma0` node; bits and the write-~status acknowledge as 4.9
  `ddp_irq.c`). Layer changes are written there, in the vertical blanking, and
  page-flip events are sent there. If no frame-done interrupt arrives within
  100 ms at probe, the driver writes changes at once and has no vblank.
  Underflow and abnormal interrupts are counted in the log.
- A page flip without an event is a blocking commit (waits for the previous flip
  and the vblank). TWRP 3.7 flips that way, twice in a row, and got -EBUSY from
  the nonblocking path (device run 16). Flips with an event stay nonblocking.
- Device run 16: vsync 60.5 Hz (120 vblanks in 1982 ms, 60 flips with events in
  997 ms, 60 interrupts/s, no underflow). TWRP found the card, chose RGB565 and
  found `x652-backlight` by itself.
- Device run 17: 30 back-to-back flips without events in 499 ms (one per vblank).
  The stock TWRP 3.7.0_9 then crashes in its own DRM backend: it creates a 16-bit
  RGB565 dumb buffer (pixel_bytes 2) but sets pixelflinger's format to BGRA_8888
  (4 bytes), so it draws past its buffers. That TWRP only ever drew through 4.9
  fbdev, which GKI 6.12 does not have. With a test-only TWRP whose format matches
  (RGB_565, one instruction), TWRP ran on this driver: picture and touch correct,
  `uname -a` in its terminal showed 6.12. A TWRP for 6.12 needs a matching DRM
  pixel format (a TWRP build issue, not a kernel one).
- Device run 15: took over from LK; RGB565 and the backlight seen working.
- Panel sleep: output off = backlight off, then DCS 0x28 (20 ms) and 0x10 (120 ms);
  output on = 0x11, 120 ms, 0x29 (4.9 panel driver waits). Short DCS packets go
  through the DSI VM-command registers in video mode, as 4.9 sends its 0x29
  (`ddp_dsi.c` DSI_set_cmdq_V2, DSI_EnableVM_CMD; VM_CMD_DONE polled, 50 ms limit).
  The video stream, DSI clocks, LCD bias and panel/touch reset stay on, so the
  panel keeps its registers and the touch firmware stays loaded (4.9 instead
  stops video, powers the panel down and resends its init table in command
  mode). Removed after device run 18; replaced by panel power (below).
- Device run 18: XBGR8888 frame accepted; panel sleep and wake each took 155 ms
  with no DCS errors, but after the wakes in TWRP the picture had two thin black
  columns with flickering edges at the left, the same after every wake (run 17,
  without panel sleep, looked right). So the panel needs the 4.9 wake path; until
  then output off/on only switches the backlight.
- Panel power (`panel_power`, module parameter, on by default since the path
  reset below; `panel_power=0` gives the backlight-only off/on of runs 17/19): the
  4.9 power-off/on. Off: touch told first (X652_PANEL_OFF_PRE: IRQ off, work
  cancelled), video stop as 4.9 `ddp_dsi_stop` (DSI_START 0, command mode, not
  busy, HS clock off), then the rest of LK's display path stopped as 4.9
  `dpmgr_path_stop` (RDMA0 `rdma_stop`, OVL0 and OVL0_2L `ovl_stop`; the path is
  mutex 0 with OVL0_2L, OVL0, RDMA0, PWM0, DSI0: MUTEX0_MOD0 0x00090380), 0x28,
  20 ms, 0x10, 270 ms, LCD bias ENN, 5 ms, ENP off,
  then the touch chip to sleep (0xa5 = 3). On: bias as 4.9 (ENN low, ENP low,
  ENP high, ENN high, KTD2151 0x00/0x01 = 0x14, 0x03 = 0x33, 0xff = 0x80), after
  the 4.9 `dpmgr_path_reset` (mutex 0 reset, OVL0_2L/OVL0 `ovl_reset`, RDMA0
  `rdma_reset`, DSI `DSI_Reset`) as 4.9 `primary_display_resume` does before the
  panel, touch
  and panel reset as the 4.9 panel driver, the 113-entry init table in command
  mode (`x652_panel_init_table.h`, generated from the 4.9 panel driver, equal to
  the table LK sends; `tools/panel_table_test.c` checks the packets), OVL0_2L,
  OVL0, RDMA0 started and mutex 0 enabled (4.9 `dpmgr_path_start`/`_trigger`), video
  again, 0x29 120 ms after the 0x11, then the touch driver checks the chip ID and
  reloads its firmware if the chip lost it. Pins: reset GPIO45, ENP GPIO154, ENN
  GPIO159 and the touch reset GPIO174 (shared with the touch driver), as the
  stock mtkfb pinctrl states; gate `panel_power`. If any pin, the KTD2151 or
  started burst-mode DSI is missing at probe, the driver logs "panel power not
  available" and keeps the backlight-only blank. The smoke test runs three
  off/on cycles. Nothing is reconfigured after the resets, as in the 4.9 ESD
  recovery (`disp_recovery.c`: stop, reset, panel, start, trigger), so the resets
  must keep the module settings; `path_reset=0` (module parameter) skips the
  stop/reset/start of OVL/RDMA/mutex/DSI, as device run 23 (three cycles without
  errors, picture not checked). Device run 18's artefacts came from sleep in/out
  in video mode, which is gone.
- Not yet: more layers.

The gate `display` checks that each register block is at the address of its stock
display node, that the video memory is LK's framebuffer reservation and that the
display holds the same clocks as the first screen, and that its interrupt is the
stock RDMA0 one.

## Charging: full detection (as 4.9)

The charger reads the charge current as (ISENSE - BATSNS) * 1000 / 56 mA (4.9
`pmic_get_charging_current`, r_sense default 56: 25 mV at the 450 mA setting
gives 446 mA, device run 14) and reports it as `current_now`. As 4.9
`x652_linear_charging.c` with the stock DT values: above 4.2 V
(`topoff_voltage`) the battery is in top-off; it is full after 6 readings in a
row (10 s apart) at or below 200 mA (`chg_full_current`), or after 3 hours of
top-off; charging starts again below 4.1 V (`recharge_offset` 100 mV). The
stricter limits stay: full at once above 4.23 V, 5 to 45 degrees C, 12 hours.

## The boot loader's watchdog

LK leaves the hardware watchdog running with about 5 seconds left when the
kernel starts (device run 9: two resets at 5.18 s of kernel time). `mtk_wdt` has
to load before that. Every init for this phone must load it among the first
modules, and a slow console can use up the time: the first run 9 image had a full
screen console that took 25 to 50 ms per line.

## Combined stage-1 build (after device run 19)

One build with the 4.9 panel power-off/on (above) and a first, mostly read-only
step for each remaining block. Nothing here loads firmware, starts a secure OS,
changes CPU frequency or voltage, or writes the gauge beyond its latch bits.

- Fuel gauge (`platform/drivers/gauge`, layer `mt6765-x652-gauge.dtsi`, gate
  `gauge`): binds `mtk_gauge` (MFD cell "mt6357-gauge"), reads gauge current
  and the coulomb counter as 4.9 `mt6357_gauge.c` (only FGADC_CON1 bits 0 and 3,
  the latch handshake, are written) and estimates the charge from the stock
  battery0 profile (copied from the stock `bat_gm30` node, byte-equal, gate).
  No power_supply and no capacity: 4.9 has no X652 Q_MAX, so the estimate is
  relative to the table end and nothing acts on it. The donor's RTC nvmem cells
  are dropped (no RTC driver in the closure). `tools/gauge_math_test.c` checks
  the arithmetic against the stock tables. Smoke line `gauge:`.
- CPU frequency (`platform/drivers/cpufreq`, layer `mt6765-x652-cpufreq.dtsi`,
  gate `cpu_dvfs`): read-only report of ARMPLL/CCIPLL, CKDIV1, VPROC and
  VSRAM_PROC against the 4.9 C62LY table (level 5, from the efuse segment
  cells; only the level is printed). It writes nothing (the gate scans its
  source). On 4.9 SSPM firmware does DVFS; no 6.12 driver does it yet. Smoke
  line `cpu dvfs:`.
- USB OTG: the charger does not charge while the USB controller is in host mode
  (`mt_usb_is_device()`, as 4.9 charger detection), so the phone never charges
  from its own GPIO42 boost; log "USB host mode on: not charging, CHRDET n". The
  smoke test logs every OTG change to `/otg.log` (the serial link is gone in
  host mode) and makes a USB disk read-only before reading 4 MiB of it. Device
  role after host mode, as 4.9 (charger detection on every CHRDET edge, then
  `mt_usb_connect()`/`mt_usb_disconnect()`): the charger driver calls
  `mt_usb_connect()` when VBUS comes in outside host mode and
  `mt_usb_disconnect()` when it goes away (log "VBUS in: USB connect"); seen at
  its 10 s poll, without the 4.9 BC1.2 type detection (a wall charger also gets
  the pull-up), `usb_connect=0` turns it off. `mt_usb_disconnect` is exported by
  a source repair in `musb_core.c`. The smoke test no longer writes cmode 0/3.
- Modem: smoke only, read only. In recovery mode LK loads no modem and makes no
  CCCI carve-outs; the smoke test checks that LK's `ccci,modem_info_v2` and the
  reserved memory agree ("modem: RESULT ... consistent"). No CCCI module.
- Connectivity (`platform/drivers/connectivity`, layer
  `mt6765-x652-connectivity.dtsi`, gate `consys`): stage 1a binds
  `consys@18002000` and reads only always-on AP registers (SPM power status,
  CONN bus protection, the CONNSYS CPU reset bit); supplies VCN18/VCN28/VCN33
  are named, not enabled. `power-domains` is removed for this stage, because
  genpd would power CONN at bind with the donor's bus-protection table, which
  differs from 4.9. The chip-ID test (`chipid_test`) refuses until a later
  build restores the domain with the 4.9 table. Smoke lines `consys:`.
- GPU (`platform/drivers/gpu/x652-gpu-probe.c`, layer `mt6765-x652-gpu.dtsi`,
  gate `gpu`; replaces the run-20 x652-rgx-probe): idle at load. `echo 1 >
  id_test` (smoke report 3) runs the 4.9 first GPU power-on once: DVFSRC Vcore
  request 0.8 V, mfg_sel on MFGPLL (26 MHz if the rate is outside the 4.9 OPP0),
  MFG_ASYNC and MFG with the 4.9 clk-mt6765-pg.c sequence, the 4.9 HWAPM table
  (`hwapm=0`: software core0 instead, the 4.9 PTPOD path), then reads the BVNC
  (expected 22.87.104.18, DDK 1.10@5130912) and powers off in the 4.9 order.
  No RGX register write, interrupt or firmware.
  The donor `ged-supply` is dropped (no GED driver in the closure).
- TEE (`platform/drivers/tee/x652-teei-probe.c`): binds `microtrust,utos`, counts
  its two interrupts and checks the soter shared memory and the 0x70000000
  teei reservation without mapping them. No SMC: the first 280-driver SMC starts
  the secure OS.
- Cameras (`platform/drivers/camera`, gate `camera`): binds `kd_camera_hw1`.
  Writing 1 to `scan` (the smoke test does it after its first report) powers
  each of the five sensors with its 4.9 sequence under the CAM power domain,
  reads its ID and powers it off. The AF supply (vldo28, also the touch supply)
  is never taken. No SENINF, ISP, lens, EEPROM or flash.
- Audio (`platform/drivers/audio/x652-audio-probe.c`): no device and no DT change.
  On request (the smoke test, after its first report) it reads the MT6357 audio
  ID registers (AUD_TOP_ID 0x2080, AUDIO_DIG_ID 0x1580) and DCXO_CW14 through
  the PMIC wrapper, and looks up the 18 AFE clocks without enabling them. No AFE
  register is read: with the audio clocks off that could stall the bus. The
  donor ASoC stack itself is ported on branch x652/audio (see below).

## Audio stage 1: donor MT6765/MT6357 ASoC stack (branch x652/audio)

- The donor's own legacy MT6765 stack (`sound/soc/mediatek/common_int`, `mt6765`,
  `codec/mtk-soc-codec-6357.c`; the mt6765 module set in `kernel/kleaf/mgk_64.bzl`) is
  the same architecture as the X652 4.9 audio. It is copied flat into its own package,
  `sound/soc/mediatek/x652` (`platform/ddk/sound_soc_mediatek_x652.BUILD`, 29 modules),
  after 58 `source_repairs` generated by `tools/audio/gen_audio_repairs.py` from the
  pinned donor (rerun it to check them). ACCDET, BTCVSD and the MT6357 efuse use the
  donor's existing DDK targets.
- Repairs: 6.12 `.remove` returns void (platform/i2c/component) and the component
  `.copy` takes an `iov_iter`; the vendor callbacks are wrapped, so the build keeps
  `-Werror=incompatible-pointer-types` (the donor Makefile turns it off) and kCFI
  sees the right types. The pcm-dummy `.prepare` gets the component argument. The
  display notifier (mediatek-drm) and the SPM v0 suspend hook are compiled out.
- X652 values from 4.9: the speaker amplifier is one raw GPIO151 pulse with 40 ms
  warm-up and 500 us off (the donor sends 3 pulses), and the RT5509 smart PA is off
  (`# CONFIG_SND_SOC_RT5509 is not set`, as the 4.9 X652 defconfig).
- Static checks against the pinned ACK headers (no compiler): every component,
  DAI, platform and I2C callback type, every kcontrol/DAPM/IRQ/timer/work callback,
  initializer fields (dai_link arrays included), include paths, and `ko_deps` against
  the `EXPORT_SYMBOL` users. `gate_audio` checks the AFE, codec, ACCDET, BTCVSD and
  extamp nodes against stock.
- Smoke test: PID 1 does not load the audio modules (the kernel panics on oops). After
  the second report a child sets `panic_on_oops=0`, loads them, and plays 0.5 s of
  1 kHz at -30 dBFS through line-out at -10 dB and the external amplifier, then
  turns everything off and the gains to -40 dB. The parent sets `panic_on_oops=1`
  again when the child ends. Listen for one short quiet beep.

## Combined stage-2 build (after device run 21)

One build that takes every remaining block one step further. Order in the smoke
test: CPU voltage after report 1; vibrator, SD, fingerprint, flash, cameras and
the audio test after report 2; the CONNSYS chip-ID test last, after report 4.

- CPU voltage (`cpu-dvfs-monitor/raise`, gate `cpu_dvfs`): LK leaves the L
  cluster at 1499.5 MHz and the CCI at 599.75 MHz on VPROC 800 mV; the 4.9
  C62LY table needs 812.5 mV there. Raise only: VSRAM_PROC first (VPROC +
  100 mV, 850..1120 mV), then VPROC, with the 4.9 settle time
  (cpufreq_v1 mtk_cpufreq_platform.h:35-40, mtk_cpufreq_main.c:426-476). No
  clock is changed. The gate allows exactly these two regulator writes.
- Cameras (gate `i2c`): stock sets `ch_offset_default = <0x100>` on i2c2/3/4/6
  and 4.9 i2c-mtk.c adds it to every access; without it every camera ID read
  timed out. `ch-offset-i2c = <0x100>` plus `x652,boot-shadow-mode`, a source
  repair in the vendor i2c-mt65xx that skips the direct SHADOW_REG_MODE (0x8c)
  and SCP-channel writes 4.9 never makes at boot (4.9 sets shadow mode only on
  resume, through ATF at 0xf8c).
- Audio stage 2: after the tone, the Headset Jack switches and 1 s from
  MultiMedia1_Capture with the stock `builtin_Mic_SingleMic` mixer path
  (vendor audio_device.xml), printed as peak / mean |x| / DC per channel, then
  1 s with the stock `builtin_Mic_Mic1` path (ADC_2 on as well). The X652 has
  one mic (stock AudioParamOptions.xml `MTK_AUDIO_NUMBER_OF_MIC` 1, no dual mic):
  with SingleMic ADC_2 is off, so the right channel is 0 as on stock (device run
  23); Mic1 should give the mic on both channels.
- Capture overruns (device runs 22/23: one every 4096 frames, kmsg
  `get_ulmem_frame_index buffer overflow ... u4DMAReadIdx:0`): the donor's
  capture copy never took the bytes read off `u4DataRemained`, which the pointer
  callback keeps adding to. Source repair in `mtk-soc-afe-control.c`
  `mtk_memblk_copy`: the read bookkeeping of 4.9 `mtk_mem_ulblk_copy`.
- SD card detect (gate `sd_detect`): stock GPIO0 active high (cd_level 1)
  instead of the donor GPIO1 active low.
- Vibrator (gate `vibrator`): donor regulator-vibrator on the MT6357 VIBR LDO
  at the stock 3.0 V (vib_vol 0x0b); one 200 ms buzz. Userspace: LED class
  `/sys/class/leds/vibrator` (`brightness`), and the 4.9 files `activate`,
  `duration`, `state` through the built-in `transient` trigger (write
  `transient` to `trigger` first); the smoke test does one 200 ms buzz each way.
  Not as 4.9: no 25 ms minimum (vib_timer 0x19) and no 15 s cap
  (4.9 vibrator_drv.c:89-96); the trigger has no default (the donor driver
  registers without init_data, so `linux,default-trigger` is not read).
- Fingerprint (`platform/drivers/fingerprint/x652-fp-probe.c`): Sunwave reset
  and the first 4.9 identify transfer (a0 5f, "SunW" expected); normal world
  only, no TEE.
- Flash (`platform/drivers/flashlight/x652-flash-probe.c`, layer
  `mt6765-x652-flashlight.dtsi`): LED class flash `/sys/class/leds/x652:flash`
  with the 4.9 X652 AW3644 sequence for the rear LED (stock channel 1): power up
  HWEN high, 3 ms, (1,0) (7,9) (8,31); torch reg 5 = 0, reg 6 = 4.9 torch value,
  reg 1 = 10; flash reg 3 = 0, reg 4 = 4.9 flash value, reg 1 = 14; off reg 1 = 0,
  HWEN low. `brightness` 1..8 = 4.9 torch levels 0..7, `flash_brightness` 1..22 =
  4.9 flash levels 8..29 (level indices, not currents), `flash_timeout`
  1..350 ms (default 100 ms, the 4.9 default; 350 ms is the longest 4.9 flash),
  `flash_strobe`. A strobe is refused while the torch is on (the 4.9 flash end
  turns the whole chip off). The stage-1 `identify` (HWEN, read 0x0c/0x01) is
  kept and refused while the LED is on. Smoke test: identify, then torch at
  level 1 for 200 ms, then one 100 ms flash at flash level 1.
- Connectivity stage 1b (`chipid_test`, gate `consys` stage 1b): once per boot
  and only if CONN was off at boot, the 4.9 WMT power-on order with co-clock:
  VCN18, VCN33_BT, GPIO113..121 to CONN (the 4.9 mode-register writes), VCN28
  (HW mode off), CONNSYS CPU reset asserted, CONN MTCMOS with the 4.9
  clk-mt6765-pg.c sequence and masks (not genpd: the donor table differs).
  Reads the chip ID (expected 0x10020300), HW and FW version, then powers
  everything off in the 4.9 order. Every poll is bounded to 10 ms. No firmware
  or ROM patch; the CPU reset is never released. The WMT platform source is a
  third-party MT6765 copy (kuroneko_r_mt6765), and the raw PMIC OP_EN writes
  (0x1a5a, 0x1b1e) come from the stock wmt_drv.ko report, not from source; the
  boot values are put back.
- Connectivity stage 1c (`chipid_test` value 2; the smoke test writes 2): the
  same sequence, but the HIF_ON clock check (ours) is only logged, so the chip
  ID is polled as in the 4.9 power-on. Run 22 stopped at that check (read 0).
  Port status and the stage plan: `platform/drivers/connectivity/PORTING.md`.

Added after that build (stage 1, all read-only except the GPU test):

- Modem (`platform/drivers/modem/x652-md-probe.c`, layer `mt6765-x652-modem.dtsi`,
  gate `modem`): reads the LK modem hand-off, the ccci carve-outs and the MD1
  power state against what LK's ccci-off leaves. LK loads no modem in recovery
  (lk.bin 0x27fe8), so recovery should show "not loaded". Smoke report 1.
- Sensors (`platform/drivers/sensors/x652-sensor-probe.c`, layer
  `mt6765-x652-sensors.dtsi`, gate `sensors`): the sensors are SCP-hub only (chip
  drivers in the SCP firmware, on the SCP's own I2C0). Reports the SCP state LK
  leaves (disabled in recovery) and tries ID reads at the firmware's addresses on
  AP i2c0/i2c1, to see whether the SCP I2C pads are shared. Smoke report 3.
- GPU: see the GPU bullet above (x652-gpu-probe, smoke report 3).

Not in this build: the GPU driver (the only DDK 1.10@5130912 kernel source is
the 4.9 one; a 6.12 port is about 26k lines of OS glue), the modem (LK loads no
modem in recovery), the SCP sensor hub (accelerometer, light/proximity,
magnetometer) and Android 16.

## DMA-BUF system heap for Android (x652-system-heap.ko)

Android 17's codec2 (`media.swcodec`) and gralloc allocate from `/dev/dma_heap/system`.
Without it codec2 falls back to ION, which 6.12 does not have, and crashes in
`C2AllocatorIon::setUsageMapper`. The GKI base config has `CONFIG_DMABUF_HEAPS=y` but
no `CONFIG_DMABUF_HEAPS_SYSTEM` (phone ikconfig and `base-resolved.config`). Commit
39fa4fe set that option in `configs/x652.config`. That file only reaches the
device-modules configuration, so the setting did nothing. `ci.py` now rejects
base-only options in that file (`BASE_ONLY_CONFIG`). It also requires the base to keep
`DMABUF_HEAPS=y` and to build no system heap of its own (`BASE_HEAP_CONFIG`). A
built-in "system" heap would make the module's `dma_heap_add()` fail. Then the module
would not load, and first-stage init would reboot.

The heap is the pinned ACK `drivers/dma-buf/heaps/system_heap.c` (blob e541e7c6) and
its header-only `recycle_helper.h` (blob bbd2fedf). Both are built unchanged as the DDK
module `x652-system-heap` in its own package, `drivers/dma-buf/heaps/x652`.
`provider_gate.py` (`copy_ack`) copies them from the ACK checkout and checks their
SHA-256 first. The module registers the heaps "system" and "system-uncached". It has
no DT node and no module dependencies. It is a platform provider, so it is part of
the closure and its `modules.load`. The CI depmod run against `System.map` checks
its imports.

The donor's `mtk_system_heap.c` is not used. Its `system_heap.ko` depends on the
Oplus boost-pool, osvelte and aizerofs modules and on the SMMU-v3 headers. No CMA
heap is built. With no DT CMA region, the default area comes from
`CONFIG_CMA_SIZE_MBYTES=16`, which the ACK CMA heap would name "reserved". That is
not the "linux,cma" heap that Android looks for.

The smoke report (report 1) lists `/sys/class/dma_heap`. It then allocates 4 MiB from
"system" and 64 KiB from "system-uncached", mmaps each buffer, checks that it is
zeroed, and writes and reads a pattern.
