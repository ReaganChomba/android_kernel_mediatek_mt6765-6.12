# X652 CONNSYS (Wi-Fi / BT / GNSS / FM) port, 4.9 -> 6.12

MT6765 internal CONNSYS (CONNAC 1, "soc1_0") with the MT6631 A-die (FM chip
string `MT6631_FM`). The CONNSYS CPU runs MediaTek firmware loaded by WMT;
the AP talks to it over STP on BTIF (WMT/BT/GPS/FM) and over AXI/PDMA (Wi-Fi).

Status on this branch: stage 1c is ready for the phone, stage 2 has started
(WMT sources imported and partly ported, **not built**). See the end of this file
for the stage plan and the open questions.

## 1. Where the 4.9 sources are

`x652_h627_defconfig` (4.9 tree, lines 1454-1499) selects:

```
CONFIG_MTK_COMBO=y  CONFIG_MTK_COMBO_CHIP_CONSYS_6765=y  CONFIG_MTK_COMBO_CHIP="CONSYS_6765"
# CONFIG_MTK_COMBO_COMM is not set
CONFIG_MTK_COMBO_BT=y  CONFIG_MTK_COMBO_GPS=y  CONFIG_MTK_COMBO_WIFI=y
CONFIG_MTK_CONN_LTE_IDC_SUPPORT=y  CONFIG_MTK_CONN_MD=y  CONFIG_MTK_BTIF=y
CONFIG_GPS=y CONFIG_MTK_GPS=y CONFIG_MTK_GPS_SUPPORT=y CONFIG_MTK_GPS_EMI=y
CONFIG_MTK_FMRADIO=y  CONFIG_MTK_FM_CHIP="MT6631_FM"
CONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH=y
CONFIG_CFG80211=y (CONFIG_CFG80211_WEXT not set)  CONFIG_WIRELESS_EXT=y
```

But the 4.9 tree builds only the glue in-tree:

| In the 4.9 kernel image | Files | Lines |
|---|---|---|
| `connadp` | `drivers/misc/mediatek/connectivity/common/{connectivity,wmt}_build_in_adapter.[ch]` | 885 |
| BTIF | `drivers/misc/mediatek/btif/common/*` | 9.3k |
| conn_md (LTE IDC) | `drivers/misc/mediatek/conn_md/*` | 1.7k |

`drivers/misc/mediatek/connectivity/Makefile` says "Do Nothing, move to standalone
repo": WMT, Wi-Fi, BT, GPS and FM were stock **out-of-tree modules** built from
MediaTek's `vendor/mediatek/kernel_modules/connectivity`, which we do not have.
The stock modules (`/vendor/lib/modules`, vermagic `4.9.117+`, all six loaded on
stock): `wmt_drv.ko` (sha256 2387c0a0...), `wmt_chrdev_wifi.ko`,
`wlan_drv_gen4m.ko` (3,711,480 bytes), `bt_drv.ko`, `gps_drv.ko`,
`fmradio_drv.ko` (inventory: `x652/connectivity_module_inventory.md`).

The X652 4.9 tree's own connectivity build, `scripts/x652/build_connectivity_reference.sh`,
compiles all six from the MT6765 source **danya2271/kuroneko_r_mt6765 9c94c431**
(`drivers/misc/mediatek/connectivity`, a Linux 4.19 Android R tree) plus the
X652 adaptation scripts `scripts/x652/adapt_*.py`. Those modules ran on the
phone: Wi-Fi associated and carried traffic on 2026-12-11 (WMT/adaptor
48ccbac57, WLAN 53303a5dd; `x652/connectivity_calibration_20261211/README.md`),
BT came up as BLE_ON. GPS and FM were never loaded. This is the source used
here; the stock binaries are the evidence for X652-specific behaviour.

Known difference between that source and stock: the stock CONSYS ops table is
344 bytes and its mapped-resource object 88 bytes; the reference's are 512 and
112 (newer revision, extra callbacks). Every X652 adaptation below removes a
reference callback that stock does not have; others may remain.

Components and the reference subset the X652 build compiles
(`MTK_PLATFORM=mt6765 MTK_COMBO_CHIP=CONNAC WLAN_CHIP_ID=6765 CONFIG_MTK_COMBO_WIFI_HIF=axi
CFG_FM_CHIP=MT6631_FM`):

| Module | Reference dir | Compiled for X652 | Size |
|---|---|---|---|
| `wmt_drv` | `common/` | `common_detect/*` (WMT detect, stub, drv_init), `common_main/core/*` (WMT, STP, PSM, BTM, all `wmt_ic_*`), `common_main/linux/*` (osal, wmt_dev, stp_btif, stp_dbg, IDC, alarm, step, fw_log_wmt, plus the combo-only stp_sdio/stp_uart/hif_sdio), `common_main/platform/{mt6765,mtk_wcn_consys_hw,mtk_wcn_cmb_hw,wmt_plat_alps}.c`, `debug_utility/*` | 100 files, 66.6k lines (imported here: `wmt/`) |
| `wmt_chrdev_wifi` | `wlan/adaptor/` | `wmt_cdev_wifi.c`, `fw_log_wifi.c`, `wifi_pwr_on.c` | 1.5k lines |
| `wlan_drv_gen4m` | `wlan/core/gen4m/` | CONNAC (`chips/connac`), AXI HIF (`os/linux/hif/axi`), `common`, `mgmt`, `nic`, `os/linux` | dir 338 files / 458k lines; the AXI/CONNAC subset is most of it |
| `bt_drv` | `bt/mt66xx/legacy/` | `stp_chrdev_bt.c`, `fw_log_bt.c`, `dbg_bt.c` | 1.7k lines |
| `gps_drv` | `gps/` (legacy path; `data_link/` is for MT6885/6893) | `stp_chrdev_gps.c`, `gps_emi.c`, `fw_log_gps.c` | 2.1k lines |
| `fmradio_drv` | `fmradio/` | `core/*`, `chips/mt6631/pub/*`, `plat/legacy_wmt.c` | ~15.7k lines |

`conninfra/` (CONNAC 2) is not used by MT6765.

## 2. Kernel interfaces

| Component | Interfaces |
|---|---|
| WMT | platform driver `mtk_wmt` on `mediatek,mt6765-consys` (same compatible as `x652-consys-probe`: only one can be loaded). Char devs: `/dev/wmtdetect` (major 154, wmt_loader), `/dev/stpwmt` (major 190, wmt_launcher; ioctls `WMT_IOCTL_*`, magic 0xa0, 1..42 in the reference), `fw_log_wmt`. procfs: `driver/wmt_dbg`, `driver/wmt_aee`, `driver/wmt_dump_info`, `driver/wmt_user_proc`. Generic netlink family `STP_DBG` (coredump/log to userspace). Wakeup sources via `wakeup_source_register()` (osal). Alarm timers (`wmt_alarm.c`). `request_firmware()` for the ROM patch and `WMT_SOC.cfg`. Exports ~99 symbols (`mtk_wcn_wmt_*`, `mtk_wcn_stp_*`, `gConEmiPhyBase`, `gConEmiSize`) used by the other five. Registers `mtk_wcn_cmb_stub_reg()` and the connadp bridge. |
| STP/BTIF | `stp_btif.c` opens BTIF as owner `CONSYS_STP` through `mtk_btif_exp.h` (`mtk_wcn_btif_open`, rx callback, rx thread). BTIF DT `btif@1100c000` (stock = 6.12 donor: regs 0x1100c000, TX DMA 0x11000880, RX DMA 0x11000900; SPI 112/132/133; clocks `btifc`, `apdmac`). |
| CONNSYS HW | DT `consys@18002000` reg 0-9 (MCU 0x18002000, TOPRGU 0x10007000, INFRACFG_AO 0x10001000, SPM 0x10006000, HIF_ON 0x18007000, TOP_MISC_OFF 0x180b1000, CFG_ON 0x180a3000, CIRQ 0x180a5000, TOP_MISC_ON 0x180c1000, HIF_PDMA 0x18004000); IRQs SPI 267 (BGF/BTIF wakeup), 269, 270 (CONN log, index 2); supplies vcn18, vcn28, vcn33_bt, vcn33_wifi; PMIC regmap via the `pmic` phandle (VCN28 HW0 mode bits, VCN18/VCN33 OP_EN); GPIO113..121 mode via 0x10005000+0x3e0/0x3f0; CONN MTCMOS (4.9: CCF clock `conn` = `scpsys` pg `SCP_SYS_CONN`); CONN CPU reset TOPRGU+0x18 bit 12 key 0x88; EMI remap INFRACFG_AO+0x380/+0x388; EMI MPU region 25; optional pinctrl states `gps_lna_state_*`. |
| CONNSYS EMI | DT `/reserved-memory/consys-reserve-memory`: compatible `mediatek,consys-reserve-memory`, no-map, size 0x400000, alignment 0x1000000, alloc-ranges 0x40000000+0x80000000, **no reg** (allocated by the kernel at boot, not by LK). 4.9: connadp `RESERVEDMEM_OF_DECLARE` -> `gConEmiPhyBase/Size`; reference: WMT looks it up through `memory-region` (`ALLOCATE_CONNSYS_EMI_FROM_KO`). Sub-regions (stock report): FW log rings +0x36500 (0x30000), coredump +0x68000 (0x18000), GPS +0x281000 (0x17e000), SW state +0x66500. The remap register keeps base>>24, hence the 16 MiB alignment. 6.12 run 22 got base 0xbf000000. |
| Wi-Fi EMI | `/reserved-memory/wifi-reserve-memory`: stock compatible `mediatek,wifi-reserve-memory`, no-map, 0x300000, align 16 MiB, same range; stock `wifi@18000000` has no `memory-region` (4.9 connadp exports `gWifiRsvMemPhyBase`). 6.12 donor: `shared-dma-pool` + `memory-region = <&wifi_mem>`, size set to the stock 0x300000 by `mt6765-x652-soc.dtsi`. WLAN MPU region 29. |
| Wi-Fi | `/dev/wmtWifi` (dynamic major; `wmt_chrdev_wifi`, written "1"/"0" by the HAL), `fw_log_wifi`; `wlan0`/`p2p0`/`ap0` netdevs; cfg80211 `wiphy_register` + nl80211 vendor commands (`gl_vendor.c`); CSR `wifi@18000000` (1 MiB, SPI 268); WPA3 external auth only if cfg80211 has `cfg80211_external_auth_request` (4.9: off). |
| BT | `/dev/stpbt` (major 192), `fw_log_bt`, `driver/bt_dbg`; data over STP. |
| GPS | `/dev/stpgps` (major 191), `/dev/gps_emi` (maps the GPS EMI window; `MNL.bin` via request_firmware), `/dev/fw_log_gps`. |
| FM | `/dev/fm` + `/proc/fm`, STP, MT6631 patch/coeff via request_firmware, FM audio through the `mtk-soc-pcm-fm-i2s*` path already in the 6.12 audio closure. |
| IDC | `wmt_idc.c` <-> `conn_md` <-> CCCI (LTE coexistence). |

## 3. Firmware (vendor partition only, never in this repo)

`/vendor/firmware/` on the stock vendor (now on the Android 17 phone only in the
backup `x652/stock_backup_20261225`): `WMT_SOC.cfg` (121 bytes;
`coex_wmt_ant_mode=1 wmt_gps_lna_pin=0 wmt_gps_lna_enable=0 co_clock_flag=1
bt_tssi_from_wifi=3 bt_tssi_target=3776`), `soc1_0_patch_mcu_1_1_hdr.bin`,
`soc1_0_ram_mcu_1_1_hdr.bin`, `soc1_0_ram_bt_1_1_hdr.bin`,
`soc1_0_ram_wifi_1_1_hdr.bin`, `WIFI_RAM_CODE_soc1_0_1_1.bin`, `wifi.cfg`,
`mt6631_fm_v1_patch.bin`, `mt6631_fm_v1_coeff.bin`, `fm_cust.cfg`, `MNL.bin`.
Optional `WMT_STEP.cfg` is absent (logged, not fatal on 4.9). The ROM patch name
is not built into WMT: wmt_launcher scans the firmware dir and passes names
with `WMT_IOCTL_SET_PATCH_NUM/INFO`; WLAN builds its names in `chips/connac/connac.c`
(`"%s_%u%s_%u.bin"` -> `WIFI_RAM_CODE_soc1_0_1_1.bin`, `"mtsoc1_0_patch_e%x_hdr.bin"`). 4.9 cmdline has
`firmware_class.path=/vendor/firmware`.

## 4. Userspace (stock Android 9) and the Android 17 target

Stock: `init.wmt_drv.rc` `insmod wmt_drv.ko` on boot; `wmt_loader` (opens
`/dev/wmtdetect`) and `wmt_launcher -p /vendor/firmware/` (oneshot/system,
`/dev/stpwmt`) bring CONNSYS up and set `vendor.connsys.driver.ready=yes`, which
triggers `insmod wmt_chrdev_wifi.ko` + `wlan_drv_${ro.vendor.wlan.gen}.ko`
(`gen4m`) and `start wlan_assistant` (init.wlan_drv.rc), and BT/GPS/FM insmods.
Wi-Fi: `android.hardware.wifi@1.0-service-mediatek` + `libwifi-hal.so` (writes
`/dev/wmtWifi`, libnl/nl80211) + `wpa_supplicant`/`wificond`. BT:
`android.hardware.bluetooth@1.0-service-mediatek`, `libbt-vendor.so` ->
`libbluetooth_mtk.so` (`/dev/stpbt`). GNSS: `vendor.mediatek.hardware.gnss@1.1-service`,
`mnld`, `mtk_agpsd` (ARM32; `/dev/stpgps`, `/dev/gps_emi`). FM client unknown.
SELinux CIL and file contexts for these nodes live on the stock vendor.

The 6.12 kernel now boots the Android 17 Cuttlefish vendor, which has none of
these. Working Wi-Fi there needs: the stock `wmt_loader`/`wmt_launcher` binaries
(static/bionic, Android 9 ABI: to be checked) or an equivalent launcher, the
firmware files, rc lines, and either the stock HIDL Wi-Fi HAL (HIDL 1.0 is still
accepted by the A17 framework only if the vendor manifest declares it) or AOSP
`android.hardware.wifi` default (AIDL, needs nl80211 only: gen4m provides it)
with `wpa_supplicant` from Cuttlefish. Device test gates below use a root shell
and `iw`/`wpa_cli` first, so the HAL question does not block stages 2-3.

## 5. 4.9 -> 6.12 changes each component needs

All: GKI module rules (no `RESERVEDMEM_OF_DECLARE`, no non-exported kernel
internals, `MODULE_IMPORT_NS` where needed), DDK BUILD instead of Kbuild
variables (`ccflags` become `copts`/`local_defines`), clang `-Werror`.

- WMT (`wmt/`): done here: `ioremap_nocache`, `struct timeval`,
  `rtc_time_to_tm`, `proc_ops`, thermal OF API, clock buffer, stock OP_EN writes,
  CONN MTCMOS.
  Still open:
  - **CONN power** (done, da6a838): reference `consys_hw_power_ctrl()` used
    `clk_prepare_enable(devm_clk_get("conn"))`. In 6.12 MGK `clk-mt6765-pg.c` the
    `SCP_SYS_CONN` gate is commented out (line 2933) and the CONN functions are
    gone, and the genpd (`mtk-scpsys-mt6765`) uses different bus-protect bits. WMT
    now runs the 4.9 clk-mt6765-pg.c:819-948 sequence itself
    (`x652_conn_mtcmos_on/off()`, same steps as the probe), and
    `consys_clk_get_from_dts()` asks for no clock. DT keeps no `power-domains`.
  - EMI MPU region 25: `emi_mpu_set_protection()` (4.9 `mt_emi_api.h`) is
    compiled out without `CONFIG_MTK_EMI`. 6.12 MGK `emi_legacy_v1/emimpu.c`
    (lists mt6765) offers `mtk_emimpu_*` via SMC `MTK_SIP_EMIMPU_CONTROL`; whether the
    X652 4.9-era ATF implements that SIP call is unknown (open question 2).
  - `stp_dbg.c` generic netlink: per-op `.policy` and family layout vs 6.12
    `genl_ops`/`genl_family`.
  - BTIF rx callback type: 6.12 MGK `MTK_WCN_BTIF_RX_CB` takes `unsigned char *`
    (4.9 header: `const unsigned char *`); check the STP rx callback passed to
    `mtk_wcn_consys_stp_btif_rx_cb_register()` against it.
  - combo-only objects (`hif_sdio.c`, `stp_sdio.c`, `sdio_detect.c`, `stp_uart.c`,
    `mtk_wcn_cmb_hw.c`, `wmt_ic_66xx.c`) include ACK `drivers/mmc/core/sdio_ops.h` and
    tty internals; MT6765 never uses them. Decide: keep (4.9 parity, needs ACK
    private headers) or drop from the object list with stubs (open question 4).
  - IDC: `WMT_IDC_SUPPORT=0` for stages 2-4 (no CCCI module in the 6.12 closure;
    recovery has no modem). Stock had it on.
  - `of_get_named_gpio()` (wifi_ant_swap_gpio) is deprecated but present in 6.12.
  - aee/aed calls: `aee.h` exists in MGK mt-plat; `CONFIG_MTK_AEE_AED` off -> stubs.
  - connadp: use 6.12 MGK `connadp` (superset of the reference headers; has
    `trigger_assert_cb`, so the 4.9 two-pointer bridge adaptation is not needed),
    which needs `mtk_low_battery_throttling` (power_throttling) in the closure.
- BTIF: 6.12 MGK `drivers/misc/mediatek/btif` (`btif_drv`) is the same driver
  (diff vs 4.9: 111/306/523 changed lines in btif_plat/btif_dma_plat/mtk_btif.c,
  mostly API updates) and binds the unchanged `mediatek,btif` node. Add to closure.
- Wi-Fi adaptor: small (cdev, `proc_ops`, wakeup sources).
- gen4m: cfg80211 6.12 API (`cfg80211_ops` signatures gained `link_id`,
  `struct cfg80211_ap_settings`, `cfg80211_ch_switch_notify`, MLO fields),
  `netif_napi_add` weight argument, `dev_addr` const (`eth_hw_addr_set`),
  `timer_setup`, `proc_ops`, `kernel_read/write`, `get_fs/set_fs` removal
  (kernel file I/O in `os/linux/gl_kal.c` and `platform.c`), `struct timespec`. AXI reserved
  memory: on 6.12 the donor gives `wifi@18000000` `memory-region` =
  `shared-dma-pool`, so the reference `of_reserved_mem_device_init` path can be
  used as written; the 4.9 `adapt_wlan_reserved_x652.py` (exported pool +
  Normal-NC mapping) was for the 4.9 connadp-only pool. The other 4.9 WLAN
  fixes still apply: `adapt_wlan_init_x652.py` (reset readiness, registration
  failure), `adapt_wlan_notifier_x652.py` (display/PM notifiers after probe),
  `adapt_wlan_address_notifier_x652.py` (IPv4 notifier once), WPA3 gate,
  `GL_PROC_OBJ` and `CFG_BUILT_IN_DRIVER=0` Makefile fixes, regulatory helper
  `__maybe_unused`.
- BT: cdev + `proc_ops`; keep the stock assert ioctl alias 0x4001b000
  (`adapt_radio_x652.py`).
- GPS: cdev, `gps_emi` mmap (`remap_pfn_range`), `proc_ops`; keep the stock
  return-0 `gps_emi_mpu_set_region_protection` (`adapt_radio_x652.py`, stock
  `gps_drv.ko .text+0x1704`).
- FM: cdev, `proc_ops`, `timer_setup`, kthread; audio path in the 6.12 audio closure.

## 6. X652 adaptations from the 4.9 work, and their status here

| 4.9 adaptation (scripts/x652 or build script) | Here |
|---|---|
| map only DT reg 0-9, devres unmap; no reg-12 INFRACFG dump (panicked); no calibration backup/restore; WMT logs at stock level 2 (`adapt_consys_x652.py`) | applied (72d9afb) |
| OF thermal zone only with `#thermal-sensor-cells` (`adapt_consys_thermal_x652.py`) | applied, then ported to the 6.12 API |
| IDC destination stays `MD_MOD_EL1` (stock .text+0x54430) | applied |
| two-pointer WMT bridge, 64-byte CMB stub layout | not needed on 6.12 (both sides rebuilt from MGK headers) |
| stock PMIC OP_EN writes 0x1a5a/0x1b1e (stock .text+0x3b30; not in the 4.9 scripts, from the probe) | applied (b5919c7) |
| WLAN: reserved memory, init, notifier, address notifier (`adapt_wlan_{reserved,init,notifier,address_notifier}_x652.py`) | applied to gen4m (a3767dd); the reserved-memory provider is replaced on 6.12, see �7 stage 3 |
| BT/GPS adaptations | stage 4+ |

## 7. Stage plan and device test gates

All runs use the TWRP/recovery test loop (6.12 TWRP in `recovery`), one CI
build per stage, root shell.

- **Stage 1c (ready, this branch, 22c4fe4):** `x652-consys-probe` chipid_test
  `2`: 4.9 power-on order, HIF_ON clock check logged only, then the 4.9 chip-ID
  poll; smoke writes `2`. Gate: `consys: chipid: status=ok chip_id=0x10020300`
  with hw/fw versions, and `after:` shows CONN off. If the log stops at
  `chipid: clock check`, the CONN bus is not clocked (stall): then compare the
  4.9 sequence again before stage 2 (open question 1).
- **Stage 2a: WMT builds.** Finish the open §5 WMT items, wire it (§8) as `wmt_drv.ko`
  with `btif_drv`, `connadp` (+ power_throttling), drop `x652-consys-probe`
  from the closure. Gate: CI compiles and module closure resolves; on the phone
  `wmt_drv` probes `18002000.consys`, logs EMI base/size = the reserved region,
  `/dev/stpwmt` and `/dev/wmtdetect` exist, CONN stays off, no oops.
- **Stage 2b: WMT powers CONNSYS on and loads the patch.** Firmware files
  copied to a test dir (e.g. `/data/x652/fw`, `firmware_class.path` set on the
  cmdline), stock `wmt_launcher -p <dir>` started from the root shell (or a
  minimal launcher sending the same ioctls, only if the stock binary cannot
  run). Gate: dmesg shows chip ID 0x10020300, ROM patch download complete,
  STP over BTIF up, `WMT_SOC.cfg` parsed (co_clock_flag=1),
  `vendor.connsys.driver.ready`-equivalent point reached; `echo 0 >` func off
  returns CONN to off (SPM status, PMIC rails off).
  *Status:* `wmt_drv.ko` is wired (fe5f8ac, `copy_port_tree`, manifest
  `test_modules`: built, reported, not in the boot closure or modules.load;
  `x652-consys-probe` stays in the closure, so `rmmod` it before `insmod
  wmt_drv`). CI 52758193136: the only wmt_drv error was the 6.11
  `platform_driver.remove` type (fixed, 8f7bd13); btif_drv and connadp built.
  Decisions: WMT_IDC_SUPPORT=0, X652_WMT_AEE=0, no fbdev notifier, combo
  objects kept (open question 4), EMI MPU not programmed (open question 2).
  *Phone run 2026-12-30 (CI artifact 18255440769):* btif_drv, connadp,
  wmt_drv load (pmic_lbat_service and pmic_lvsys_notify must be loaded first;
  low_battery_throttling probe returns -22, no `lvsys-thd` DT properties, and
  stays loaded); stock A9 `wmt_loader`/`wmt_launcher` run on A17;
  `mtk_wmt_probe` maps EMI 0xbf000000/4 MiB (CONSYS_EMI_MAPPING 0x008000bf),
  `/dev/stpwmt`; func on powers CONNSYS (0x10020300, HW/FW 0x8a00). The ROM
  patch step then fails: the launcher answers `srh_rom_patch` with `resp_-3`
  because its `srh_rom_patch` handler copies only the 16 characters of
  `/vendor/firmware` over the start of the `-p` buffer and keeps byte 16 from
  `-p` (wmt_launcher sha256 6a029631...: .rodata 0x51ff, `__strncpy_chk2`
  n=16 at 0x2128, byte 17 zeroed at 0x2130, opendir at 0x2134): it works only
  with the stock `-p /vendor/firmware/` and the files in `/vendor/firmware`
  (run 2 with `-p .../x652wifi/fw/` opened `/vendor/firmwarex`).
  The ioctl numbers and `struct wmt_rom_patch_info` (u32 + u8[4] + char[256])
  match the launcher (SET_PATCH_NUM 0x4004a00e, SET_PATCH_INFO 0x4008a00f,
  SET_ROM_PATCH_INFO 0x4008a01f), so no driver change: the test script
  bind-mounts a tmpfs copy of `/vendor/firmware` plus the firmware over it
  (overlayfs refuses casefolded /data) and runs `wmt_launcher -p
  /vendor/firmware/`. The run-2 BTIF "wait for tx allowed timeout" follows
  from it: the ROM patches are written inside the chip-ID poll while the
  CONNSYS CPU is held in reset (mt6765.c:1297; 4.9 kernel-after.txt:6990-7039),
  PWR-ON failed (-6) before the CPU release, and the stock error path still
  opened STP. BTIF clocks were enabled (CCF btifc/apdmac; TX DMA WR=RD=0x1a). EMI base: the stock DT has
  no `reg` for consys-reserve-memory; 4.9 placed it at 0xbe000000 or
  0xbf000000 from boot to boot (wifi-reserve-memory takes the other), so
  0xbf000000 matches a stock placement and the region is unchanged
  (board gate tools/board_x652.py:1088-1094 compares it to stock).
- **Stage 3: wlan0 appears and scans.** `wmt_chrdev_wifi` + `wlan_drv_gen4m`.
  *Status:* both are `test_modules` (8b9fc73, 6c2570c). `wlan_drv_gen4m.ko`
  builds on 6.12 from CI 52784479833 (4a4a93f, artifact 18255298307:
  depends=cfg80211,wmt_drv,wmt_chrdev_wifi,connadp; same vermagic as the
  kernel). Phone run 3 (2026-12-30): WMT power on, ROM patches, FW
  download, FW_START and Ready bit all work; then UBSAN bounds (trap)
  fired in nicCmdEventQueryNicCapabilityV2 on `aucBuffer[0] + offset`
  (Kbuild `-fstrict-flex-arrays=3`). a907384: all 58 trailing `[0]` struct
  members are `[]` (same size and offsets; the MTK 6.12 gen4m did the
  same), and gen4m gets `-fstrict-flex-arrays=1`, so its 87 trailing `[1]`
  "variable part" members (sized into wire structs via sizeof, e.g. mac.h
  aucInfoElem[1]) are treated as flexible until each is audited against
  the MTK 6.12 tree (audit done: section 10). Every other bounds check
  stays (541 trap sites in the module, from 563). Built in CI 52793235270,
  artifact 18258902419.
  EMI MPU: `kalSetEmiMpuProtection` is empty on 4.9 MT6765 too
  (plat_priv.c:80-82); `kalSetDrvEmiMpuProtection` (axi.c:514) programmed
  MPU region 29 over the Wi-Fi reservation on 4.9 (CONFIG_MTK_EMI=y;
  plat_priv.c:84-101) and is not programmed on 6.12 (open question 2): no
  protection is changed, but that 4.9 lock is missing. gen4m: the 93 objects
  of the 4.9 Makefile for MT6765 CONNAC AXI WMT plus `plat_priv.c`,
  `CFG_BUILT_IN_DRIVER=0`, no `CONFIG_MTK_EMI` (Wi-Fi EMI MPU region 29 not
  reprogrammed either; weak kalSetEmiMpuProtection). The 4.9 connadp exported
  `gWifiRsvMemPhyBase/Size` (RESERVEDMEM_OF_DECLARE); MGK 6.12 connadp does
  not, so `axi.c` reads the same no-map `wifi-reserve-memory` region through
  the `memory-region` of `wifi@18000000` (board: 0x300000) and refuses a
  mapped one. `CONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH` is not a 6.12 symbol:
  `/dev/fw_log_wifi` and the WMT dedicated log path are compiled out.
  `CONFIG_ANDROID` is gone on 6.12: gen4m wake locks are compiled out
  (CFG_ENABLE_WAKE_LOCK is 0 anyway). cfg80211 is a GKI module
  (`CONFIG_CFG80211=m`, with rfkill): load it from the same build.
  Device steps: `device_tests/wifi_612` in the workspace (not in this repo).
  Gate: `echo 1 > /dev/wmtWifi` creates `wlan0`, `iw dev wlan0 scan` lists
  APs; then `wpa_supplicant` association + DHCP + ping (the 4.9 result of 2026-12-11).
- **Stage 4: BT.** `bt_drv`; gate: `/dev/stpbt` open, HCI reset event over STP,
  then the BT HAL in Android.
  *Status:* `bt/` (stp_chrdev_bt.c + bt.h, pinned import c6e16ec) is a
  `test_modules` entry (`x652_bt:bt_drv`, ko_deps wmt_drv; b0e376f). 6.12 changes:
  `class_create()` without owner, `__poll_t`/EPOLL*, stock-level `[MTK-BT]`
  printks, the reference-only PM notifier (HOST_MAILBOX read), bt_dbg proc and
  trace_printk compiled out (not in the stock module), the stock assert alias
  0x4001b000 (`adapt_radio_x652.py`), interruptible rx wait (4.9: unkillable),
  init error path. The ROM patch step already downloads `soc1_0_ram_bt_1_1_hdr.bin`
  (Wi-Fi run 3), so BT func on needs no new firmware. No trailing-array structs in
  this driver (the `-fstrict-flex-arrays=3` traps hit gen4m/ccci, not here).
- **Stage 5: GNSS.** `gps_drv`; gate: `/dev/stpgps` NMEA from `mnld`, fix outdoors.
  *Status:* `gps/` (stp_chrdev_gps.c, gps.h, gps_emi.c, fw_log_gps.c; pinned import
  818a223) is a `test_modules` entry (`x652_gps:gps_drv`, ko_deps wmt_drv). It follows the
  stock X652 gps_drv.ko, an older revision (gps/README.md): ioctls 0..17 with HWVER and
  FWCTL, no HW suspend (18/19) or reset listener (20); `gps_emi` ioctls only log, so the
  module maps and writes no EMI and programs no EMI MPU region (stock never calls its
  `mtk_wcn_consys_gps_emi_init`; `MNL.bin` is 128 zero bytes). 6.12 changes:
  `class_create(name)`, `ktime_get_real_ts64`, `__poll_t`/EPOLL*, `u64_to_user_ptr`,
  init error path, load fails without `/dev/stpgps`. Not done: the stock GPS desense
  call `dvfsrc_enable_dvfs_freq_hopping()` (4.9 helio-dvfsrc-mt6765.c:583-623, SPM DDR
  frequency hopping; no 6.12 equivalent; logged on open). No trailing-array structs.
  GPS func on needs no new firmware (the CONNSYS ROM patch/RAM code is already loaded by
  wmt_launcher).
- **Stage 6: FM.** `fmradio_drv`; gate: power-up with the MT6631 patch, tune, audio.
- **Stage 7: Android 17 HALs, suspend/resume, Wi-Fi/BT coexistence, IDC with the modem.**

## 8. Wiring needed before `wmt/` can be built

Done in fe5f8ac (items 1, 2, 5) as a manual-load `test_modules` entry;
item 3 (providers, dropping `x652-consys-probe`) waits for the device gates.

1. `manifests/platform.json` `additions`: a new package, e.g.
   `kernel_device_modules-6.12/drivers/misc/mediatek/connectivity/x652_wmt/BUILD.bazel`
   (`create: true`), with the sources copied **keeping their directory tree**.
   `tools/provider_gate.py` copies `copy_port` entries flat (`Path(name).name`),
   so it needs a tree mode (e.g. `copy_port_tree: "platform/drivers/connectivity/wmt"`)
   plus a test in `tools/test_ci.py`.
2. `platform/ddk/drivers_connectivity_wmt.BUILD`: `define_mgk_ddk_ko(name =
   "wmt_drv", srcs = <the 4.9 object list from Makefile.4.9-reference, minus
   the decision in open question 4>, includes = [common_main/include,
   common_main/linux/include, common_main/linux/pri/include,
   common_main/platform/include, common_main/core/include, common_detect,
   common_detect/drv_init/inc, debug_utility], local_defines = [the Makefile
   flags: MTK_WCN_SOC_CHIP_SUPPORT, MTK_WCN_WLAN_GEN2, WMT_PLAT_ALPS=1,
   WMT_UART_RX_MODE_WORK=0, WMT_SDIO_MODE=1, WMT_CREATE_NODE_DYNAMIC=1,
   WMT_IDC_SUPPORT=0, MTK_WCN_WMT_STP_EXP_SYMBOL_ABSTRACT, CONFIG_MTK_WCN_ARM64,
   CONSYS_PMIC_CTRL_6635=1, WMT_DBG_SUPPORT=0, WMT_DEVAPC_DBG_SUPPORT=0], copts
   for mt-plat includes, header_deps = connadp_headers + btif_drv_headers, ko_deps =
   connadp + btif_drv)`. `CONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH` (stock y)
   must become a define for `fw_log_wmt.c`.
3. `platform/ddk/root.BUILD` + `manifests/platform.json` `providers`: add
   `btif_drv`, `connadp`, `mtk_low_battery_throttling`, `wmt_drv`; remove
   `x652-consys-probe` in the same change (same compatible).
4. Board DT: `consys` keeps no `power-domains` and no `clocks` (WMT power comes
   from §5); `gate_consys` stays as is (reg 0-9, IRQs, EMI properties vs stock).
5. Config: `configs/x652.config` needs nothing new for WMT itself (cfg80211 for stage 3).

## 9. Open questions

1. Run 22 read HIF_ON 0x18007000 = 0 after CONN MTCMOS on (CPU reset asserted).
   Is that normal before the CPU runs, or is a clock missing? 4.9 never reads
   it there; stage 1c answers it.
2. EMI MPU: 4.9 `emi_mpu_set_protection()` on MT6765 (emi/submodule/mpu_v1.c:213)
   is not `MTK_SIP_EMIMPU_CONTROL` but the older `MTK_SIP_KERNEL_EMIMPU_SET`
   SMC 0xC2000262 (mt-plat/mtk_secure_api.h:121,199), one call per domain
   group (group 1 first): start = addr>>16 | region<<24, end = end>>16 |
   group<<24, apc word. CONNSYS reached its EMI on 6.12 without any MPU
   programming (Wi-Fi/BT work). x652/agent-harden: gen4m plat_priv.c now locks
   WLAN region 29 with exactly the stock request (stock wlan_drv_gen4m.ko
   kalSetDrvEmiMpuProtection: region 29, apc 0x80b6da28/0x00b6db6d = LOCK,
   d0 AP + d2 CONNSYS no protection, rest forbidden), after reading the region
   back (SMC 0xC2000261) and only if it is unused; `x652_emi_mpu=0` skips it.
   WMT region 25 (stock words identical, wmt_power_reset_emi_report.md) is
   still not programmed: same mechanism, separate change.
3. 344-byte stock ops vs 512-byte reference ops: callbacks the reference has
   and stock lacks beyond the three already removed (not enumerated yet; the
   stock table is in `recovered_connectivity/binary_evidence/wmt_platform.json`).
4. Keep or drop the combo-only WMT objects (SDIO/UART/66xx) in the 6.12 build.
5. `wmt_plat_rtc_ctrl()` 32 kHz RTC GPIO for GPS: the reference skips it on
   >= 4.15; what stock does on X652 is not established.
6. Android 17 userspace: can the stock Android 9 `wmt_loader`/`wmt_launcher`
   run there (bionic/linker, SELinux), and which Wi-Fi HAL to use. They are
   aarch64 PIE binaries for `/system/bin/linker64` needing only libcutils,
   liblog, libc++, libc, libm, libdl (wlan_assistant also libnl), so they may
   run unchanged from a root shell; untested.
7. Stock wake IRQs 232/234 (`enable_irq_wake` -6 on MT_SYSIRQ) are a 4.9
   property; 6.12 irqchip behaviour for CONN wake is untested.

## 10. gen4m trailing `[1]` audit

All 87 trailing `[1]` struct members in `wlan/gen4m` (paths below are
relative to it), plus 2 on continuation lines that the first count missed.
**A** = true variable part, now `[]`; every `sizeof` user is rewritten to
`FLEX1_SIZEOF(type, member)` (os/linux/include/gl_typedef.h): offset of the
member plus one element, rounded up to the struct alignment, which is exactly
the old `sizeof` (also for unpacked structs with tail padding). No offset
changes, so firmware and on-air layouts are unchanged; old/new values were
checked by compiling the real definitions on the host, and `BUILD_BUG_ON`
pins the wire values in `nicIsActionFrameValid` and `wlanoidSetNetworkAddress`.
**B** = left `[1]` (array element, or `sizeof`-based length that cannot be kept
identical simply). **C** = a real 1-byte reserved field, left `[1]`.
Counts: A 71 (+1 extra), B 2 (+1 extra), C 14. Because B members are written
past `[0]` (and FORTIFY/UBSAN would see a 1-byte object at level 3),
`-fstrict-flex-arrays=1` stays in drivers_connectivity_wlan.BUILD.
Searched for: `sizeof(struct X)`, `sizeof(*p)`/`sizeof(p[0])` on X pointers,
`sizeof`/`ARRAY_SIZE` of the member, non-pointer instances (stack, arrays,
embedded members, unions), pointer arithmetic on X pointers, struct copies.

| struct.member | file:line | cat | reason | sizeof users fixed |
|---|---|---|---|---|
| CMD_802_11_PMKID.arPMKIDInfo | include/nic_cmd_event.h:883 | A | variable part; pointer array; struct unused | none needed |
| CAP_ANTSWP.ucReserved | include/nic_cmd_event.h:1133 | C | reserved pad (fixed layout, FW cmd/event) | - |
| EVENT_PMKID_CANDIDATE_LIST.arCandidateList | include/nic_cmd_event.h:1245 | A | variable part; FW event, read via pointer only | none needed |
| EVENT_DUMP_MEM.aucBuffer | include/nic_cmd_event.h:1321 | A | variable part; FW event, read via pointer only | none needed |
| EVENT_ACCESS_RX_STAT.au4Buffer | include/nic_cmd_event.h:1333 | A | variable part; FW event, read via pointer only | none needed |
| CMD_LINK_ATTRIB.aucReserved | include/nic_cmd_event.h:1487 | C | reserved pad; FW cmd, sizeof sent; embedded in adapter.h | - |
| CMD_BT_OVER_WIFI.ucReserved | include/nic_cmd_event.h:1556 | C | reserved pad; FW cmd, sizeof sent; stack copies | - |
| EVENT_BT_OVER_WIFI.ucReserved | include/nic_cmd_event.h:1615 | C | reserved pad (fixed layout, FW cmd/event) | - |
| CMD_CHANNEL_POWER_LIMIT.aucReserved | include/nic_cmd_event.h:1668 | C | reserved pad; element of CMD_SET_COUNTRY_CHANNEL_POWER_LIMIT array (FW cmd) | - |
| EVENT_DEBUG_MSG.aucMsg | include/nic_cmd_event.h:2275 | A | variable part; FW event, read via pointer only | none needed |
| PARAM_NETWORK_TYPE_LIST.eNetworkType | include/wlan_oid.h:417 | A | variable part; OID length uses OFFSET_OF | none needed |
| PARAM_BSSID_EX.aucIEs | include/wlan_oid.h:522 | B | used as fixed array element (adapter.h rCurrBssId[], arScanResult[]; PARAM_BSSID_LIST_EX.arBssid[]); IEs copied past [0] | - |
| PARAM_BSSID_LIST_EX.arBssid | include/wlan_oid.h:527 | A | variable part | wlan_oid.c (empty query length) |
| TX_TONE_POWER_GAIN_T.aucReserved | include/wlan_oid.h:1812 | C | reserved pad; member of a union in wlan_oid.h | - |
| SET_TTG_T.aucReserved | include/wlan_oid.h:1847 | C | reserved pad; member of a union in wlan_oid.h | - |
| TTG_ON_OFF_T.aucReserved | include/wlan_oid.h:1854 | C | reserved pad; member of a union in wlan_oid.h | - |
| PARAM_NETWORK_ADDRESS.aucAddress | include/wlan_oid.h:1967 | B | element of PARAM_NETWORK_ADDRESS_LIST.arAddress[1]; gl_kal.c sizes with `sizeof - 1` (5 incl. pad); address copied past [0] | - |
| PARAM_SEC_CONFIG.aucReserved | include/wlan_oid.h:2056 | C | reserved pad; embedded in FW event/OID structs, sizeof copy | - |
| PARAM_PEER_CAP.ucReserved | include/wlan_oid.h:2146 | C | reserved pad; embedded in FW event/OID structs, sizeof copy | - |
| EXT_CMD_SER_T.aucReserve | include/wlan_oid.h:2517 | C | reserved pad; FW ext cmd, sizeof sent, stack instance | - |
| CMD_INDICATE_PM_BSS_CONNECTED.aucReserved | include/wsys_cmd_handler_fw.h:988 | C | reserved pad; FW cmd, sizeof sent, stack instance | - |
| CMD_SET_NETWORK_ADDRESS_LIST.arNetAddress | include/wsys_cmd_handler_fw.h:1148 | A | variable part | wlan_oid.c, wlan_p2p.c (FW cmd, empty list = 12 B; BUILD_BUG_ON) |
| CMD_IPV6_NETWORK_ADDRESS_LIST.arNetAddress | include/wsys_cmd_handler_fw.h:1159 | A | variable part; struct unused | none needed |
| _IE_SR_PARAM_T.aucVarInfo | include/mgmt/he_ie.h:729 | A | variable part; only he_rlm.c (not built), OFFSET_OF | none needed |
| IPV4_NETWORK_ADDRESS_LIST.arNetAddr | include/mgmt/hs20.h:87 | A | variable part; alloc/free use OFFSET_OF | none needed |
| MSG_P2P_SCAN_REQUEST.arChannelListInfo | include/mgmt/p2p_dev.h:74 | A | variable part | p2p_role_fsm.c, gl_p2p_cfg80211.c (msg alloc) |
| MSG_P2P_ACS_REQUEST.arChannelListInfo | include/mgmt/p2p_dev.h:204 | A | variable part | gl_vendor.c (msg alloc) |
| MSG_P2P_BEACON_UPDATE.aucBuffer | include/mgmt/p2p_role.h:119 | A | variable part | gl_p2p_cfg80211.c x3 (msg alloc) |
| MSG_P2P_MGMT_FRAME_UPDATE.aucBuffer | include/mgmt/p2p_role.h:126 | A | variable part; never allocated here | none needed |
| MSG_P2P_CONNECTION_REQUEST.aucIEBuf | include/mgmt/p2p_role.h:156 | A | variable part | gl_p2p_cfg80211.c, wlan_lib.c (CFG_TEST_WIFI_DIRECT_GO), gl_p2p_kal.c x2 (dead #else) |
| TX_PWR_CTRL_ELEMENT.rChlSettingList | include/mgmt/rlm_domain.h:734 | A | variable part | rlm_domain.c x3 (alloc/free size) |
| ETH_FRAME.aucData | include/nic/mac.h:1907 | A | variable part; struct unused | none needed |
| WLAN_BEACON_FRAME.aucInfoElem | include/nic/mac.h:2051 | A | variable part | wlan_lib.c x2 (#if 0 code) |
| WLAN_BEACON_FRAME_BODY.aucInfoElem | include/nic/mac.h:2059 | A | variable part; pointer/OFFSET_OF users only | none needed |
| WLAN_DISASSOC_FRAME.aucInfoElem | include/nic/mac.h:2073 | A | variable part; pointer/OFFSET_OF users only | none needed |
| WLAN_ASSOC_REQ_FRAME.aucInfoElem | include/nic/mac.h:2088 | A | variable part; pointer/OFFSET_OF users only | none needed |
| WLAN_ASSOC_RSP_FRAME.aucInfoElem | include/nic/mac.h:2104 | A | variable part; pointer/OFFSET_OF users only | none needed |
| WLAN_REASSOC_REQ_FRAME.aucInfoElem | include/nic/mac.h:2121 | A | variable part; pointer/OFFSET_OF users only | none needed |
| WLAN_AUTH_FRAME.aucInfoElem | include/nic/mac.h:2143 | A | variable part; pointer/OFFSET_OF users only | none needed |
| WLAN_DEAUTH_FRAME.aucInfoElem | include/nic/mac.h:2157 | A | variable part; pointer/OFFSET_OF users only | none needed |
| IE_HDR.aucInfo | include/nic/mac.h:2165 | A | variable part; pointer/OFFSET_OF users only | none needed |
| IE_TIM.aucPartialVirtualMap | include/nic/mac.h:2213 | A | variable part; pointer/OFFSET_OF users only | none needed |
| IE_COUNTRY.arCountryStr | include/nic/mac.h:2263 | A | variable part | scan.c (length check, 6) |
| IE_MBO_OCE.aucSubElements | include/nic/mac.h:2390 | A | variable part; pointer/OFFSET_OF users only | none needed |
| ACTION_NEIGHBOR_REPORT_FRAME.aucInfoElem | include/nic/mac.h:2406 | A | variable part | nic_rx.c table (28; BUILD_BUG_ON), rrm.c `sizeof(*prTxFrame) - 1` |
| SUB_ELEMENT.aucOptInfo | include/nic/mac.h:2412 | A | variable part; last member of SUB_ELEMENT_LIST (size 16 either way; no sizeof users) | none needed |
| RM_CHNL_LOAD_REQ.aucSubElements | include/nic/mac.h:2428 | A | variable part; pointer/OFFSET_OF users only | none needed |
| RM_BCN_REQ.aucSubElements | include/nic/mac.h:2439 | A | variable part; pointer/OFFSET_OF users only | none needed |
| RM_FRAME_REQ.aucSubElements | include/nic/mac.h:2449 | A | variable part; pointer/OFFSET_OF users only | none needed |
| RM_STA_STATS_REQ.aucSubElements | include/nic/mac.h:2457 | A | variable part; pointer/OFFSET_OF users only | none needed |
| RM_LCI_REQ.aucSubElements | include/nic/mac.h:2465 | A | variable part; pointer/OFFSET_OF users only | none needed |
| RM_TS_MEASURE_REQ.aucSubElements | include/nic/mac.h:2474 | A | variable part; pointer/OFFSET_OF users only | none needed |
| RM_MEASURE_PAUSE_REQ.aucSubElements | include/nic/mac.h:2479 | A | variable part; pointer/OFFSET_OF users only | none needed |
| IE_EXT_CAP.aucCapabilities | include/nic/mac.h:2577 | A | variable part; pointer/OFFSET_OF users only | none needed |
| IE_VENDOR_EPIGRAM_IE.pucData | include/nic/mac.h:2651 | A | variable part; pointer/OFFSET_OF users only | none needed |
| IE_VENDOR_ADAPTIVE_11R_IE.pucData | include/nic/mac.h:2659 | A | variable part; pointer/OFFSET_OF users only | none needed |
| IE_INTOLERANT_CHNL_REPORT.aucChannelList | include/nic/mac.h:2730 | A | variable part; last member of ACTION_20_40_COEXIST_FRAME (no sizeof users; nic_rx.c uses OFFSET_OF) | none needed |
| WLAN_ACTION_FRAME.ucActionDetails | include/nic/mac.h:2780 | A | variable part | nic_rx.c min length (27 - 1; BUILD_BUG_ON) |
| ACTION_SM_REQ_FRAME.aucInfoElem | include/nic/mac.h:2814 | A | variable part | nic_rx.c table x5 (28; BUILD_BUG_ON) |
| ACTION_ADDTS_REQ_FRAME.aucInfoElem | include/nic/mac.h:2883 | A | variable part; pointer/OFFSET_OF users only | none needed |
| ACTION_ADDTS_RSP_FRAME.aucInfoElem | include/nic/mac.h:2901 | A | variable part; pointer/OFFSET_OF users only | none needed |
| _ACTION_QOS_MAP_CONFIGURE_FRAME.qosMapSet | include/nic/mac.h:2932 | A | variable part | nic_rx.c table (28, not packed; BUILD_BUG_ON) |
| ACTION_RM_REQ_FRAME.aucInfoElem | include/nic/mac.h:3027 | A | variable part | nic_rx.c table (30; BUILD_BUG_ON) |
| IE_MTK_OUI.aucInfoElem | include/nic/mac.h:3282 | A | variable part; pointer/OFFSET_OF users only | none needed |
| SUB_IE_FAST_TRANSITION.aucData | include/nic/mac.h:3383 | A | variable part; pointer/OFFSET_OF users only | none needed |
| ACTION_LM_REQUEST_FRAME.aucInfoElem | include/nic/mac.h:3410 | A | variable part; pointer/OFFSET_OF users only | none needed |
| ACTION_LM_REPORT_FRAME.aucInfoElem | include/nic/mac.h:3431 | A | variable part; pointer/OFFSET_OF users only | none needed |
| WMM_ACTION_TSPEC_FRAME.aucInfoElem | include/nic/mac.h:3488 | A | variable part | nic_rx.c table x2 (29; BUILD_BUG_ON) |
| IE_MBSSID.ucSubelements | include/nic/mac.h:3496 | A | variable part; pointer/OFFSET_OF users only | none needed |
| IE_P2P.aucP2PAttributes | include/nic/p2p_mac.h:255 | A | variable part; pointer/OFFSET_OF users only | none needed |
| WSC_ATTRIBUTE.aucBody | include/nic/p2p_mac.h:262 | A | variable part; pointer/OFFSET_OF users only | none needed |
| P2P_PUBLIC_ACTION_FRAME.aucInfoElem | include/nic/p2p_mac.h:298 | A | variable part; pointer/OFFSET_OF users only | none needed |
| P2P_ACTION_FRAME.aucInfoElem | include/nic/p2p_mac.h:316 | A | variable part; pointer/OFFSET_OF users only | none needed |
| GAS_PUBLIC_ACTION_INITIAL_REQUEST_FRAME.aucInfoElem | include/nic/p2p_mac.h:332 | A | variable part; pointer/OFFSET_OF users only | none needed |
| GAS_PUBLIC_ACTION_INITIAL_RESPONSE_FRAME.aucInfoElem | include/nic/p2p_mac.h:351 | A | variable part; pointer/OFFSET_OF users only | none needed |
| GAS_PUBLIC_ACTION_COMEBACK_RESPONSE_FRAME.aucInfoElem | include/nic/p2p_mac.h:385 | A | variable part; pointer/OFFSET_OF users only | none needed |
| P2P_SD_VENDER_SPECIFIC_CONTENT.aucServiceTLV | include/nic/p2p_mac.h:392 | A | variable part; pointer/OFFSET_OF users only | none needed |
| P2P_SERVICE_REQUEST_TLV.aucQueryData | include/nic/p2p_mac.h:399 | A | variable part; pointer/OFFSET_OF users only | none needed |
| P2P_SERVICE_RESPONSE_TLV.aucResponseData | include/nic/p2p_mac.h:407 | A | variable part; pointer/OFFSET_OF users only | none needed |
| P2P_ATTRIBUTE.aucBody | include/nic/p2p_mac.h:414 | A | variable part; pointer/OFFSET_OF users only | none needed |
| P2P_ATTRI_NOA.aucNoADesc | include/nic/p2p_mac.h:423 | A | variable part; pointer/OFFSET_OF users only | none needed |
| CHANNEL_ENTRY_FIELD.aucChannelList | include/nic/p2p_mac.h:435 | A | variable part; pointer/OFFSET_OF users only | none needed |
| EVENT_BSS_ABSENCE_PRESENCE.aucReserved | include/nic/que_mgt.h:559 | C | reserved pad (fixed layout, FW cmd/event) | - |
| EVENT_STA_UPDATE_FREE_QUOTA.aucReserved | include/nic/que_mgt.h:577 | C | reserved pad (fixed layout, FW cmd/event) | - |
| IE_WMM_TSPEC.aucTspecBodyPart | include/nic/que_mgt.h:651 | A | variable part; pointer/OFFSET_OF users only | none needed |
| IE_WMM_HDR.aucBody | include/nic/que_mgt.h:661 | A | variable part; pointer/OFFSET_OF users only | none needed |
| PARAM_VARIABLE_IE.aucData | os/linux/include/gl_wext.h:119 | A | variable part; pointer/OFFSET_OF users only | none needed |
| PARAM_CAPABILITY.arAuthenticationEncryptionSupported (extra, continuation line) | include/wlan_oid.h:675 | A | variable part; struct unused | none needed |
| PARAM_NETWORK_ADDRESS_LIST.arAddress (extra, continuation line) | include/wlan_oid.h:1981 | B | elements are variable-length PARAM_NETWORK_ADDRESS (not indexable); sizeof checks in wlan_p2p.c | - |
