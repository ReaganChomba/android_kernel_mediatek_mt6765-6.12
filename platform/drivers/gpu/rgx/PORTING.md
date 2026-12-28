# GE8320 DDK m1.10ED5130912 on the X652 6.12 port

Status: **ported toward 6.12 and wired into the CI build (pvrsrvkm.ko);
not compiled yet.** `x652-gpu-probe` is no longer built (its source stays);
pvrsrvkm binds the `mediatek,doma` node instead.

## What this is

- DDK: PowerVR Rogue services, `m1.10ED5130912` (PVRVERSION_BUILD 5130912),
  core BVNC 22.87.104.18 (GE8320), the same drop the 4.9 kernel builds for
  `CONFIG_MTK_GPU_VERSION="rgx doma m1.9ED4940716"` (the 4.9
  `gpu_rgx/Makefile` maps `doma` to `m1.10ED5130912`; this is M1.10, not M1.9).
- Origin: 4.9 tree `drivers/misc/mediatek/gpu/gpu_rgx/m1.10ED5130912`
  (android_kernel_mediatek_mt6761-62-4.9, HEAD def237a6e). `SOURCES.4.9`
  holds the sha256 of every imported file against its 4.9 path (4.9 names,
  so `rgx_mtk/...` entries are the pre-move files).
- `Makefile.mt6765-4.9`: the 4.9 Makefile, reference only (not used).
- `Kbuild`: reference 6.12 kbuild for `pvrsrvkm.ko` (134 objects); not copied to CI.
- `../../ddk/drivers_gpu_rgx.BUILD`: kleaf target (wired, see "Wiring").
- Build config: `include/config_kernel_user_mt6765.h` (4.9 user build header,
  `-include`d by every object), minus ION (see below).
- Firmware `rgx.fw` is proprietary and is **not** in this repository. The
  driver asks `request_firmware()` for the BVNC-named file, then the BVpNC
  name, then `RGX_FW_FILENAME` = `rgx.fw` (rgxfwload.c:255-274); it has to be
  installed on the device (Android: `/vendor/firmware/rgx.fw`; recovery/test
  ramdisk: `/lib/firmware/rgx.fw`).

## Build closure (A1 inventory)

The 4.9 mt6765 build (user, `CONFIG_SYNC_FILE=y`, `CONFIG_ARM64=y`,
`CONFIG_EVENT_TRACING=y`) compiles 135 objects; 6.12 compiles 134 of them
(`ion_support.o` dropped). The include closure was 396 files (~210k lines);
387 are dual MIT/GPL-2.0 Imagination files, 9 are MediaTek GPL-2.0 files
(`rgx_mtk/*`, `mtk_pp.h`, `mtk_version.h`). The SYNC_FILE branch is used
(`pvr_sync_file.c`, `pvr_counting_timeline.c`, `pvr_sw_fence.c`,
`pvr_fence.c`, `dma_fence_sync_native_server.c`); `pvr_sync2.c` and
`sync_native_server.c` are not built. `mtk_mfg_counter.o` is mt6799-only.

Changes for 6.12, per compiled file ("unchanged" = byte-identical to 4.9; all
version-dependent edits are behind `LINUX_VERSION_CODE` so the 4.9 path is
kept):

### generated (bridges) (27)

- unchanged: `server_rgxray_bridge.c`, `server_timerquery_bridge.c`, `server_debugmisc_bridge.c`, `server_breakpoint_bridge.c`, `server_cache_bridge.c`, `client_cache_direct_bridge.c`, `server_rgxta3d_bridge.c`, `client_sync_direct_bridge.c`, `server_sync_bridge.c`, `server_srvcore_bridge.c`, `client_devicememhistory_direct_bridge.c`, `server_devicememhistory_bridge.c`, `server_rgxcmp_bridge.c`, `server_rgxhwperf_bridge.c`, `client_htbuffer_direct_bridge.c`, `server_htbuffer_bridge.c`, `server_cmm_bridge.c`, `server_rgxtq_bridge.c`, `client_mm_direct_bridge.c`, `server_mm_bridge.c`, `server_rgxkicksync_bridge.c`, `server_pvrtl_bridge.c`, `client_pvrtl_direct_bridge.c`, `server_regconfig_bridge.c`, `server_rgxsignals_bridge.c`, `server_rgxtq2_bridge.c`, `server_dmabuf_bridge.c`

### services/system/rgx_x652 (3)

- `sysconfig.c` - moved from rgx_mtk; IRQ via platform_get_irq() (of_device_alloc gives no IRQ resource); MTKRGXDeviceInit result checked (-EPROBE_DEFER passed on); no ION heaps
- `mtk_mfgsys.c` - NEW (replaces rgx_mtk/mt6765/mtk_mfgsys.c): x652-gpu-probe power sequence, fixed clock, no GED/gpufreq/met/SSPM
- `mtk_pp.c` - moved; sched/clock.h; proc_ops (>=5.6); AEE path compiled out

### services/system/common (8)

- unchanged: `vz_vmm_pvz.c`, `vz_vmm_vm.c`, `vz_physheap_common.c`, `vmm_type_stub.c`, `vmm_pvz_server.c`, `vz_support.c`, `vz_physheap_generic.c`, `vmm_pvz_client.c`

### services/system/common/env/linux (2)

- unchanged: `interrupt_support.c`, `dma_support.c`

### services/server/devices/rgx (28)

- unchanged: `rgxutils.c`, `rgxray.c`, `rgxhwperf.c`, `rgxfwimageutils.c`, `rgxfwutils.c`, `rgxmem.c`, `rgxccb.c`, `rgxmmuinit.c`, `rgxtransfer.c`, `rgxbreakpoint.c`, `rgxmipsmmuinit.c`, `rgxinit.c`, `rgxsignals.c`, `rgxlayer_impl.c`, `rgxtimecorr.c`, `rgxtdmtransfer.c`, `rgxbvnc.c`, `rgxdebug.c`, `rgxta3d.c`, `rgxkicksync.c`, `rgxsrvinit.c`, `rgxregconfig.c`, `rgxcompute.c`, `rgxstartstop.c`, `rgxpower.c`, `rgxsyncutils.c`, `debugmisc_server.c`, `rgxtimerquery.c`

### services/server/devices/rgx/env/linux/km (1)

- unchanged: `rgxfwload.c`

### services/server/common (28)

- `cache_km.c` - #error unless CACHEFLUSH_NO_KMRBF_USING_UMVA (defined for MT6765, so the old user-VA path stays out)
- unchanged: `power.c`, `physmem_tdsecbuf.c`, `info_page_km.c`, `devicemem_server.c`, `tlstream.c`, `physmem_hostmem.c`, `pvrsrv_pool.c`, `htbserver.c`, `tlintern.c`, `mmu_common.c`, `pvr_notifier.c`, `pvrsrv_bridge_init.c`, `devicemem_history_server.c`, `physmem.c`, `tlserver.c`, `physheap.c`, `handle.c`, `srvcore.c`, `process_stats.c`, `connection_server.c`, `pmr.c`, `devicemem_heapcfg.c`, `sync_server.c`, `sync_checkpoint.c`, `lists.c`, `physmem_lma.c`, `pvrsrv.c`

### services/server/env/linux (20)

- `km_apphint.c` - includes kernel_compatibility.h (strlcpy shim)
- `pvr_gputrace.c` - unchanged; uses include/trace/events/gpu.h (copied from 4.9; ACK 6.12 has none) with one-arg __assign_str
- `trace_events.c` - unchanged; rogue_trace_events.h one-arg __assign_str
- `physmem_osmem_linux.c` - shrinker_alloc/register/free (>=6.7); vmap(VM_MAP, prot) replaces vm_map_ram(prot) (>=5.8)
- `osfunc.c` - ktime_get_raw_ns (>=5.0); ioremap_nocache -> ioremap (>=5.6); mmap_write_lock + vm_flags_set (>=6.3) + vmf_insert_mixed; GED OwnerLog only with PVRSRV_USE_BRIDGE_LOCK (off)
- `pvr_bridge_k.c` - drmP.h split (>=5.5)
- `osfunc_arm64.c` - X652_USE_DMA_SYNC_API: dma_sync_single_for_{device,cpu} (get_dma_ops() is NULL on dma-direct, dcache_*_poc not exported); set/way flush kept
- `physmem_dmabuf.c` - MODULE_IMPORT_NS(DMA_BUF); *_unlocked attach/map/vmap; iosys_map; whole-buffer vmap replaces dma_buf_kmap; 2-arg .attach; no kmap ops; #error on 5.11-5.17
- `pmr_os.c` - vm_flags_set (>=6.3); vmf_insert_mixed
- `pvr_debugfs.c` - debugfs_create_dir returns ERR_PTR (>=5.0): warn and run without debugfs
- unchanged: `pdump.c`, `event.c`, `osmmap_stub.c`, `handle_idr.c`, `pvr_debug.c`, `allocmem.c`, `htb_debug.c`, `module_common.c`, `osconnection_server.c`, `dma_fence_sync_native_server.c`

### services/shared/devices/rgx (2)

- unchanged: `rgx_hwperf_table.c`, `rgx_compat_bvnc.c`

### services/shared/common (9)

- unchanged: `devicemem_utils.c`, `hash.c`, `ra.c`, `sync.c`, `uniq_key_splay_tree.c`, `tlclient.c`, `devicemem.c`, `htbuffer.c`, `mem_utils.c`

### kernel/drivers/staging/imgtec (6)

- `pvr_drm.c` - drmP.h split (>=5.5); drm_mode_config_init return checked (>=5.8); DRM_UNLOCKED gone (6.12) -> PVR_DRM_UNLOCKED 0
- `pvr_platform_drv.c` - drmP.h split; drm_dev_unref -> drm_dev_put; .remove returns void (>=6.11); error path deinit; MODULE_SOFTDEP("pre: x652-display")
- `pvr_sync_file.c` - two-arg access_ok; strscpy
- `pvr_sw_fence.c` - u64 seqno printed with %llu; strlcpy -> strscpy
- `pvr_fence.c` - strlcpy -> strscpy; u64 seqno; local DMA_FENCE_WARN/ERR; flush_scheduled_work -> __flush_workqueue(system_wq) (>=5.19); trace header one-arg __assign_str (>=6.10)
- unchanged: `pvr_counting_timeline.c`

### Headers changed

- `include/config_kernel_user_mt6765.h`: `SUPPORT_ION`,
  `PVR_ANDROID_ION_HEADER`, `PVR_ANDROID_ION_PRIV_HEADER` removed (ION is gone
  since 5.11; the only users were the per-connection ION client and
  `ion_support.c`). Everything else as in 4.9 (HW APM, `MTK_CONFIG_OF`,
  `ENABLE_COMMON_DVFS` which only turns the GPU util lock into a spinlock,
  native fence sync, GPU trace events, `PVR_DRM_NAME "pvr"`). `PVR_DVFS` and
  `PVRSRV_USE_BRIDGE_LOCK` stay undefined, as in 4.9.
- `include/trace/events/gpu.h`: the 4.9 Android tracepoint header
  (`gpu_sched_switch`, `gpu_job_enqueue`); ACK 6.12 has no such file (only
  `gpu_mem.h`). One-arg `__assign_str` for >= 6.10.
- `kernel/.../kernel_compatibility.h`: `strlcpy()` (removed in 6.8) mapped to
  a private copy of the 4.9 `lib/string.c` implementation, because callers
  use its return value. Checked in WSL userspace (truncation, short copy,
  size 0).
- `kernel/.../pvr_drv.h`, `pvr_fence.h`, `pvr_fence_trace.h`,
  `services/server/env/linux/pvr_uaccess.h` (two-arg `access_ok`),
  `rogue_trace_events.h` (one-arg `__assign_str`).
- Removed: `services/system/include/ion_support.h`,
  `rgx_mtk/ion_support.c`, `rgx_mtk/mtk_ion_support.h`,
  `rgx_mtk/mt6765/mtk_mfg_counter.h`, `rgx_mtk/mt6765/mtk_mfgsys.{c,h}`
  (replaced, see below). `rgx_mtk/` became `rgx_x652/`.

## MediaTek glue: required vs optional

| 4.9 glue | Needed to boot the GPU? | 6.12 state |
| --- | --- | --- |
| MTCMOS (MFG_ASYNC, MFG), bus protection, HW APM, mfg clock mux | required | done in `rgx_x652/mtk_mfgsys.c`, same register sequence as the tested `x652-gpu-probe.c` |
| Clock selection | required | fixed clock: TOP_MFGPLL only if Vcore 0.8 V is granted and the rate is in (0, 650 MHz], else clk26m; module param `main_clk`. Core clock given to the DDK = `clk_get_rate(clk_mux)` |
| Vcore (`dvfsrc-vcore` supply) | required for MFGPLL | requested at 800 mV (min 650 mV) while powered |
| gpufreq / OPP table / DVFS (`mtk_gpufreq`, `PVR_DVFS`) | optional | not ported; no frequency scaling |
| GED (`ged_log`, `ged_dvfs`, `/proc/ged`, GED hooks) | optional for the kernel | not ported; OwnerLog only exists with the bridge lock (off) |
| MTK memory-usage hooks (`mtk_get_gpu_memory_usage_fp`, `mtk_dump_gpu_memory_usage_fp`) | optional | storage kept, nothing reads it |
| met, SSPM, AEE, hibernation, `mtk_gpu_utility` HAL | optional | not ported (AEE path compiled out in `mtk_pp.c`) |
| ION heaps | no | dropped; buffers come through dma-buf import |
| `mtk_pp` ring buffer, `/proc/gpulog` | optional | kept (proc_ops) |

## Wiring (done)

1. `tools/provider_gate.py` `copy_port_tree`: copies the regular files of
   `platform/drivers/gpu/rgx` with their layout next to the generated
   BUILD.bazel; refuses symlinks, binaries (`.fw`, `.bin`, `.ko`, `.o`, `.a`,
   `.so`), overwrites and empty trees. `Kbuild`, `Makefile.mt6765-4.9`,
   `PORTING.md` and `SOURCES.4.9` are excluded (kleaf generates its own
   Kbuild).
2. `manifests/platform.json`: addition
   `kernel_device_modules-6.12/drivers/gpu/rgx/BUILD.bazel` from
   `platform/ddk/drivers_gpu_rgx.BUILD`; provider
   `//kernel_device_modules-6.12/drivers/gpu/rgx:pvrsrvkm.mgk_64_k612.6.12.user`
   (out `pvrsrvkm.ko`), also in `platform/ddk/root.BUILD`.
3. `x652-gpu-probe` removed from the manifest and `root.BUILD`;
   `board/x652/providers.json` `mfg_doma` points at
   `rgx_x652/sysinfo.h` (where `SYS_RGX_OF_COMPATIBLE` is defined).
   `tools/board_x652.py` `gate_gpu` checks `mtk_mfgsys.c` constants and HWAPM
   table against the 4.9 values, the compatible, BVNC header, `rgx.fw` name,
   no ION, and no firmware file in the tree.
4. Load order: `providers.json` `"load_after": {"pvrsrvkm": ["x652-display"]}`
   orders `modules.load` (module_closure, ordering only, no dependency), and
   `pvr_platform_drv.c` has `MODULE_SOFTDEP("pre: x652-display")`, so the
   display keeps `/dev/dri/card0` (pvr registers a second DRM device, name
   `pvr`, `DRIVER_MODESET | DRIVER_RENDER`).
5. Firmware: the stock `vendor/firmware/rgx.fw` (1335296 bytes, built from
   m1.10ED5130912) is workspace-only; install it on the test image at test
   time (`/lib/firmware/rgx.fw` in recovery, `/vendor/firmware/rgx.fw` in
   Android). Never commit it.

## Device tree

Stock 4.9 node: `mfg_doma@13000000`, compatible `mediatek,doma`, reg
`0x13000000 0x80000`, `interrupts = <0 0x103 8>`, `interrupt-names = "RGX"`,
`clock-frequency = <0x21f98280>`; `mfg_cfg@13ffe000` (`mediatek,mfgcfg`,
`syscon`). The 6.12 board already has this node with clocks
(`clk_mux`=TOP_MFG_SEL, `clk_main_parent`=TOP_MFGPLL, `clk_sub_parent`=clk26m),
three scpsys power domains (not auto-attached because there are several;
`mtk_mfgsys.c` refuses to run if `dev->pm_domain` is set), the
`dvfsrc-vcore` supply and the IRQ through sysirq. No DT change is needed for
pvrsrvkm; `x652-gpu-probe` already uses the same properties.

## Blockers and open questions

Blockers (cannot be resolved without a CI build or the phone):
1. **Never compiled.** No kernel compile is allowed locally; the first CI
   build will find errors that grep cannot (types, prototypes, clang
   warnings promoted to errors if the build sets `-Werror`; the DDK passes
   `-Wno-error` last as in 4.9).
2. **KMI / exported symbols.** The module needs, among others:
   `dma_sync_single_for_{device,cpu}`, `shrinker_alloc/register/free`,
   `vmap/vunmap`, `vmf_insert_mixed`, `dma_buf_*` (DMA_BUF namespace),
   `split_page`, `__flush_workqueue`, `system_wq`, `sync_file_*`,
   `dma_fence_*`, `trace_set_clr_event`, `kill_pid`, `find_vpid`,
   `request_firmware`, `drm_dev_alloc/register/put`, `drmm_mode_config_init`.
   Whether the CI vmlinux symbol list (KMI trimming) exports all of them is
   unknown; `modpost` in CI will list the missing ones.
3. **Firmware on the test image.** Stock `vendor/firmware/rgx.fw` is
   confirmed (1335296 bytes, m1.10ED5130912; libsrv_um.so reports
   1.10@5130912); it must be put on the test image at test time.

Open questions (assumptions taken, to confirm):
- `CONFIG_DEBUG_FS` is not set explicitly in ACK `gki_defconfig`; without it
  pvr_debugfs.c logs a warning and the DDK runs without debugfs.
- DMA address == physical address assumed (no IOMMU, no `dma-ranges` on
  `mfg_doma`), and the GPU is not cache-coherent (as in 4.9).
- The 4.9 arm64 global cache flush by set/way (`dc cisw`) is kept; on 6.12
  this is architecturally weak with multiple clusters. Kept as 4.9 behaviour.
- 4.9 sw-fence reference leak in `SyncSWTimelineFenceCreateKM` kept as is;
  `dma_fence_chain` / `dma_fence_array` inputs are not flattened (same as 4.9).
- Stock userspace (the vendor GLES/Vulkan libs for this DDK) may open
  `/proc/ged` (libged); GED is not ported. Unknown until userspace runs.
- `mtk_dump_gpu_memory_usage_fp`: 4.9 HAL declares it `void (*)(void)`
  (mtk_gpu_utility.c:452), the DDK header `bool (*)(void)`; kept as the DDK
  declares it, nothing calls it.
- Kleaf `ddk_module` handling of `includes` for a module's own sources and of
  `$(location ...)` inside `copts` for `-include` needs the first CI build.

## Smallest next CI gate

Build in CI (pvrsrvkm.ko produced, closure/depmod clean), then on the phone in TWRP:
`insmod pvrsrvkm.ko` in place of `x652-gpu-probe.ko` -> probe ok,
`MTKRGXDeviceInit` power on/off ok and the core clock printed; on first
device open (or with `rgx.fw` present at driver init) the firmware loads
from `/lib/firmware`, the FW boots, and the BVNC 22.87.104.18 is printed in
dmesg. No rendering in this gate.
