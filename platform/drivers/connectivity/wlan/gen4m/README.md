# gen4m Wi-Fi driver, CONNAC (MT6765 CONNSYS) over AXI: wlan_drv_gen4m

## Provenance

- Repository: https://github.com/danya2271/kuroneko_r_mt6765 (MT6765, Linux 4.19)
- Commit: 9c94c431cb4bc0b184ab525bc1619c4b35b9782e
- Path: drivers/misc/mediatek/connectivity/wlan/core/gen4m
- The same source built the X652 4.9 Wi-Fi module that associated and passed
  traffic on the phone (`x652/connectivity_calibration_20261211/active-wifi-111050`),
  with the X652 adaptations of
  `mtk_base_source/.../scripts/x652/adapt_wlan_{reserved,init,notifier,address_notifier}_x652.py`.

Imported: what the gen4m Makefile builds for the 4.9 X652 configuration
(`MTK_PLATFORM=mt6765 MTK_COMBO_CHIP=CONNAC WLAN_CHIP_ID=6765
CONFIG_MTK_COMBO_WIFI_HIF=axi MTK_ANDROID_WMT=y`) plus its headers:
`common/ nic/ mgmt/ chips/common/ chips/connac/ include/` (without
`include/chips/coda` and `include/dvt`, which are for other chips and SYSDVT),
`os/version.h`, `os/linux/*.c`, `os/linux/include/`, `os/linux/hif/{axi,common}/`,
`os/linux/plat/mt6765/`. Not imported: other chips/HIFs, `wlan_service/`,
`dvt/`, the other Makefiles, and `os/linux/gl_sec.o.new` (a prebuilt 32-bit
object; no blobs in this repository).

`Makefile.4.9-reference` is the upstream gen4m `Makefile`, unchanged and not
used by any build.

The commit that adds this directory has all 240 files (`os/version.h`, missed
there, was added verbatim later: blob 26273a1d) byte-identical to the
upstream tree (checked against the git blob SHAs of tree
fcf9ae5389ffd0da72d29d0d3de32703ac5f647c). Later commits are the X652 4.9
adaptations and the 6.12 port (`git log -- platform/drivers/connectivity/wlan/gen4m`).
