# X652 Microtrust TEEI 280 on Linux 6.12

The phone's own 4.9 TEE driver (`drivers/misc/mediatek/teei/280`, 4.9 tree
01af30d8e; sha256 of every imported file in `SOURCES.49`), built as one module
`x652-teei.ko` (DDK target `drivers/tee/x652_teei280:x652-teei`). Not OP-TEE and
not Trustonic: the secure OS is the stock Soter 280 and nothing here changes how
the normal world talks to it. SMC function ids (`tz_driver/include/nt_smc_call.h`),
the inline `smc #0` calls (`common/include/teei_secure_api.h`), the boot hand-shake
(`teei_client_main.c` `init_teei_framework`), notify queues, shared buffers and
the private TEE core ABI of `/dev/tee0` (`common/include/tee.h`; it reuses the
OP-TEE message layout `tee/soter/optee_msg.h` because Microtrust's soter backend
does, as in 4.9) are the 4.9 code unchanged.

Every 6.12 change is marked `X652 6.12` in the source:

| 4.9 | 6.12 |
|---|---|
| objects linked into vmlinux, 6 initcalls | one module; `x652_teei.c` runs the initcalls in 4.9 order; `EXPORT_SYMBOL`s and per-file `MODULE_*` dropped |
| `RESERVEDMEM_OF_DECLARE(microtrust,shared_mem)` | `of_reserved_mem_lookup()` of the same node at init (`tee/soter/core.c`) |
| `ioremap_cache()` of the soter shared memory | `memremap(MEMREMAP_WB)` |
| `set_fs(KERNEL_DS)` around in-kernel `/dev/tee0` ioctls (`tee_client_api.c`, used by `load_ut_drv`/`tz_load_drv_by_str` and tz_dcih) | the calling task is marked for the same window, `tee_core.c` copies with `memcpy` only for marked tasks (`tee/x652_kds.h`) |
| `__close_fd(current->files, fd)` | `close_fd(fd)` |
| `register_cpu_notifier` (CPU_DOWN_PREPARE only) | `cpuhp_setup_state_nocalls(CPUHP_AP_ONLINE_DYN, ...)` teardown calls the same callback |
| `mutex_lock(&pm_mutex)` (`ut_pm_mutex_lock`) | `lock_system_sleep()`/`unlock_system_sleep()` (the same system sleep mutex, 4.9 `include/linux/suspend.h:411,441-445`) |
| `__flush_dcache_area()` | the same `dc civac` loop inline (`teei_id.h`) |
| `GFP_DMA` (4.9 arm64 ZONE_DMA = below 4 GiB, `arch/arm64/mm/init.c:87-96`) | `GFP_DMA32` (6.12 config has no ZONE_DMA, only ZONE_DMA32) |
| `do_gettimeofday`, `get_monotonic_boottime`, `struct timeval/timespec` | `ktime_get_real_ts64`, `ktime_get_boottime_ts64`, `timespec64` (same int seconds/usec written to the secure OS) |
| `class_create(THIS_MODULE, n)`, `vma->vm_flags |=`, `int remove()`, dma-buf `kmap` ops | 6.12 forms |
| `MICROTRUST_TZ_DRIVER_MTK_BOOTPROF=y` (`log_boot`) | no bootprof in 6.12: footprints go to the kernel log |
| `<asm/unaligned.h>`, `DEFINE_KTHREAD_WORKER()` | `<linux/unaligned.h>`, `kthread_init_worker()` before the switch thread is created |
| zero-length `params[0]` (optee_msg.h), `data[0]` (tz_log.h) | flexible `[]` (same layout): GKI has `UBSAN_BOUNDS`+`UBSAN_TRAP`, which traps on indexing a `[0]` array (soter/call.c:231) |
| implicit `void *`/`unsigned long` conversions (backward_driver.c:204, set_soter_version) | explicit casts (clang rejects them) |

Not built (as in the X652 4.9 build): TUI (`utr_tui_cmd.c`, `ut_tui`), test drivers
(`capi_proxy.c`, `tests`, `ut_tester`), `tz_socket`.

Load: manual only. Do not load `x652-teei-probe` (same `microtrust,utos` node) or
the upstream `tee.ko` (same class/chrdev name `tee`). Nothing calls the secure OS
until `teei_daemon` issues `TEEI_CONFIG_IOCTL_INIT_TEEI` on `/dev/teei_config`.
