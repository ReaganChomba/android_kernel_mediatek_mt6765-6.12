# WMT Bluetooth char device (bt_drv)

`/dev/stpbt` (major 192): HCI over STP/BTIF for the MT6765 CONNSYS BT core
(soc1_0). Consumer of the X652 WMT (`../wmt`): `open()` = `mtk_wcn_wmt_func_on(WMTDRV_TYPE_BT)`,
`release()` = func off, `write()`/`writev()` = one STP BT packet (`mtk_wcn_stp_send_data(...,
BT_TASK_INDX)`), `read()`/`poll()` = the STP BT rx queue. The payload is H4: the
packet-type byte (01 command, 02 ACL, 03 SCO, 04 event) followed by the HCI packet; the
driver's own whole-chip-reset event is `04 10 01 00` (HCI_EVT_HW_ERROR in
`stp_chrdev_bt.c`). Ioctls (magic 0xb0): `COMBO_IOCTL_FW_ASSERT` 0x4004b000 (plus the
stock one-byte alias 0x4001b000), `COMBO_IOCTL_BT_SET_PSM` 0x4001b001,
`COMBO_IOCTL_BT_IC_HW_VER`/`FW_VER`.

## Provenance

- Repository: https://github.com/danya2271/kuroneko_r_mt6765 (MT6765, Linux 4.19)
- Commit: 9c94c431cb4bc0b184ab525bc1619c4b35b9782e
- Path: drivers/misc/mediatek/connectivity/bt/mt66xx/legacy
- Taken from the X652 4.9 reference build tree
  (`x652/connectivity_calibration_20261211/adaptation-check/connectivity/bt/mt66xx/legacy`,
  identical to the pinned upstream checkout in
  `x652/connectivity_module_rebuild_20261202/upstream/kuroneko_r_mt6765`). The X652 4.9
  build (`scripts/x652/build_connectivity_reference.sh` of the 4.9 tree) compiled it as
  `bt_drv.ko` after `scripts/x652/adapt_radio_x652.py`, which adds the stock one-byte
  assert ioctl alias.
- Imported: `stp_chrdev_bt.c`, `bt.h`, and (second import, after CI run 52824443408
  failed modpost because `CONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH` is set in the 6.12 config)
  `fw_log_bt.c` (`/dev/fw_log_bt`, the EMI firmware-log node; it is in the stock module).
  Not imported: `dbg_bt.c` (`/proc/driver/bt_dbg`, not in the stock module), `init.bt_drv.rc`.
- `Makefile.4.9-reference` is that Makefile, unchanged, not used by any build.

The first commit that adds this directory has the files byte-identical to:

```
4ee4977c3eacd45cf011d689f41727102441bca153e234e867b42c97715f9ae0  stp_chrdev_bt.c
c06016020fe28f086a4d7d88b45e2b26a307d26be00b4d488ed5774a1ef12922  bt.h
2844e35f5bd29976ae1b163b521aeec23e5fed1bd75009799050632ebb6a4dbd  Makefile (as Makefile.4.9-reference)
```

`fw_log_bt.c` was added byte-identical to
`4e14e9a29e18a14a4ba2dbf39a228d4a53f3ea07919592d04dee96341d6dbfb0` and changed for 6.12 in
the same commit (`class_create(name)`, `__poll_t`/`EPOLL*`, file-local fops, ioctl
handlers and wait queue made `static`).

Later commits are 6.12 changes (`git log -- platform/drivers/connectivity/bt`).

## Stock X652 module (behaviour reference)

`/vendor/lib/modules/bt_drv.ko` of the stock vendor (sha256 cea50b67..., vermagic
`4.9.117+`, `depends=wmt_drv`): objects `stp_chrdev_bt.c` + `fw_log_bt.c`; its strings carry
`[MTK-BT] %s: ...` printks at info/warn/err level (the reference `bt.h` compiles every
`BT_LOG_PRT_*` to nothing), no `bt_dbg` proc entry, no PM notifier, no pm_qos. Imports:
`mtk_wcn_stp_{send_data,receive_data,is_rxqueue_empty,is_ready,set_bluez,register_event_cb}`,
`mtk_wcn_wmt_{func_on,func_off,msgcb_reg,msgcb_unreg,assert,psm_ctrl,ic_info_get}` and
`connsys_log_*` (fw_log_bt). Stock init (`init.bt_drv.rc`): `insmod bt_drv.ko` on
`vendor.connsys.driver.ready=yes`.
