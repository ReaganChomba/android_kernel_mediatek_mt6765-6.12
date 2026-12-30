# WMT Wi-Fi char device adaptor (wmt_chrdev_wifi)

`/dev/wmtWifi` (written "1"/"0" by the Wi-Fi HAL, `WR-BUF:NVRAM` by
wlan_assistant) and `/dev/fw_log_wifi`. Consumer of the X652 WMT
(`../../wmt`), provider of `register_set_p2p_mode_handler`,
`register_file_buf_handler`, `wifi_reset_start/end`, ... for gen4m.

## Provenance

- Repository: https://github.com/danya2271/kuroneko_r_mt6765 (MT6765, Linux 4.19)
- Commit: 9c94c431cb4bc0b184ab525bc1619c4b35b9782e
- Path: drivers/misc/mediatek/connectivity/wlan/adaptor
- Taken from the X652 4.9 reference build tree
  (`x652/connectivity_calibration_20261211/adaptation-check/connectivity/wlan/adaptor`);
  the X652 4.9 adaptation scripts do not change these files, so they are the
  pinned files. The 4.9 modules built from them (WMT/adaptor 48ccbac57) ran
  Wi-Fi on the phone on 2026-12-11.
- Imported: the objects its Makefile builds without conninfra
  (`ADAPTOR_OPTS` unset): `wmt_cdev_wifi.c`, `fw_log_wifi.c`
  (CONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH), `fw_log_wifi.h`. Not imported:
  `wifi_pwr_on.[ch]` (CONNAC2X2_SOC3_0 / conninfra only), `init.wlan_drv.rc`.
- `Makefile.4.9-reference` is that Makefile, unchanged, not used by any build.

The first commit that adds this directory has the files byte-identical to:

```
6631687bea852564d2333e6a7e4956e4fdc3194955c5e1ce82e80a11f998caf4  wmt_cdev_wifi.c
022045f8327804b91fc32711c3e7adb2983a0ea3b5491ef7053ee31694e02186  fw_log_wifi.c
b414ea8335a480a9e2bca332fa3573655bf9f9a56345186ec116642cd14f466f  fw_log_wifi.h
b34e18ca53ebafbf85052a02c611a9d7f65c76eef216d10991a8f4f9e9d6ce8d  Makefile (as Makefile.4.9-reference)
```

Later commits are 6.12 changes (`git log -- platform/drivers/connectivity/wlan/adaptor`).
