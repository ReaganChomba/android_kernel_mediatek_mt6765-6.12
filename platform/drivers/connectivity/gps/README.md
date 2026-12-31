# WMT GPS char device (gps_drv)

`/dev/stpgps` (major 191): the GNSS data link between `mnld` and the MT6765 CONNSYS GPS core
(soc1_0), carried over STP/BTIF by the X652 WMT (`../wmt`). `open()` =
`mtk_wcn_wmt_func_on(WMTDRV_TYPE_GPS)`, `release()` = func off, `write()` = one STP GPS packet
(`mtk_wcn_stp_send_data(..., GPS_TASK_INDX)`), `read()` = the STP GPS rx queue (blocking or
O_NONBLOCK; there is no `poll`, as in the stock module). Ioctls are plain numbers (no `_IO`
encoding): 7/8 IC HW/FW version, 6 WMT HW version, 10 RTC flag, 11 co-clock flag,
12 trigger FW assert, 13 WMT reset status (-888 resetting, -889 reset done), 14/15 take/give the
`gpswakelock`, 16 LNA pin, 17 FW control (`mtk_wmt_gps_mcu_ctrl`).

Same module, two more nodes (as the stock module):

- `/dev/gps_emi` (dynamic major): `mnld` opens it and issues ioctls 1..3; in the stock module
  these only log and return 0 (see below).
- `/dev/fw_log_gps` (dynamic major): the CONNSYS EMI GPS firmware log ring (connsys_log, type 2).

## Provenance

- Repository: https://github.com/danya2271/kuroneko_r_mt6765 (MT6765, Linux 4.19)
- Commit: 9c94c431cb4bc0b184ab525bc1619c4b35b9782e
- Path: drivers/misc/mediatek/connectivity/gps (legacy WMT path; `data_link/` is the
  CONNAC2 MT6885/MT6893 driver and is not used by MT6765)
- Taken from the pinned checkout used by the X652 4.9 connectivity reference build
  (`x652/connectivity_module_rebuild_20261202/upstream/kuroneko_r_mt6765`; the same files are in
  `x652/connectivity_calibration_20261211/adaptation-check/connectivity/gps`). The X652 4.9
  build (`scripts/x652/build_connectivity_reference.sh`) compiled it as `gps_drv.ko` with
  `GPS_SRC_FOLDER := $(src)` and `scripts/x652/adapt_radio_x652.py` (return-0
  `gps_emi_mpu_set_region_protection`, stock `.text+0x1704`). GPS was never loaded on 4.9.
- Imported: `stp_chrdev_gps.c`, `gps.h`, `gps_emi.c`, `fw_log_gps.c`. Not imported:
  `stp_chrdev_gps2.c` (L5, MT6833), `gps_mt3337.c` (external MT3337), `gps_dl_module.c`,
  `data_link/`, `lna_ctrl/` (CONNAC2 / L5 only), `init.gps_drv.rc`.
- `Makefile.4.9-reference` is the upstream Makefile, unchanged, not used by any build.

The first commit that adds this directory has the files byte-identical to:

```
4578346b103d0667736e341ac36a46f915a96e8436606dae40434d9491f70c01  stp_chrdev_gps.c
af4b535793da068a45aa36f56c73a97d1ebe3ebc89551e6d77ea2b5d6273a295  gps.h
84172f87c54f86a0ca0cf20eda1f604ad0b7a79b801c209dd4a41deb35beaebf  gps_emi.c
c65cab81754b0efc82093cc34707a7c4f952951e38295554517f52c076dcb23e  fw_log_gps.c
28008a913d638faeda50be627f2a9a4fa17abe4ec767d06858f2de558103d351  Makefile (as Makefile.4.9-reference)
```

Later commits are 6.12 changes and stock-behaviour corrections
(`git log -- platform/drivers/connectivity/gps`).

## Stock X652 module (behaviour reference)

`/vendor/lib/modules/gps_drv.ko` of the stock vendor (57,408 bytes, sha256 75affa8f...,
vermagic `4.9.117+`, `depends=wmt_drv`; the capture's `gps_drv.ko.bak`): objects
`stp_chrdev_gps.c` + `gps_emi.c` + `fw_log_gps.c`. It is an older revision of the same driver:

- `GPS_unlocked_ioctl` jump table covers cmd 0..17 only (`.text+0x9e8`: `cmp w20,#0x11`);
  everything else returns -EFAULT. So stock has `COMBO_IOC_GPS_HWVER` (6,
  `mtk_wcn_wmt_hwver_get`, reference: `#if 0`) and `COMBO_IOC_GPS_FWCTL` (17, `GPS_fwctl`;
  reference: `GPS_FWCTL_IOCTL_SUPPORT` off), and has no HW suspend/resume (18/19) and no
  reset listener (20).
- `COMBO_IOC_WMT_STATUS` clears `rstflag` when it reports -889 (`.text+0xbd4`: `str wzr`).
- `GPS_open` (`.text+0xe10`): func on, msgcb, STP ready -> event cb, wake lock,
  `dvfsrc_enable_dvfs_freq_hopping(1)` ("mt6765/61 GPS desense solution on"),
  `fgGps_fwctl_ready = 1`, FW log on if requested. `GPS_close` mirrors it.
- `gps_emi_unlocked_ioctl` (`.text+0x1b28`): cmd 1 `IOCTL_MNL_IMAGE_FILE_TO_MEM`, 2, 3 only
  log; every cmd returns 0. `mtk_wcn_consys_gps_emi_init` (which would zero the GPS EMI window
  at CONNSYS EMI + 0x281000, size 0x17e000, and copy `MNL.bin` into it) has no caller in the
  stock module, and the stock `MNL.bin` is 128 zero bytes. `gps_emi` has no mmap.
- fops: `GPS_fops` = read, write, unlocked/compat ioctl, open, release (no poll, no owner);
  `gps_emi` and `fw_log_gps` fops as the reference.
- Imports `dvfsrc_enable_dvfs_freq_hopping` (4.9 `drivers/devfreq/helio-dvfsrc-mt6765.c:583-623`:
  SPM DDR frequency-hopping command while GPS is on, a GPS desense workaround).
