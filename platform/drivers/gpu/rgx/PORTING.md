# GE8320 DDK 1.13@5776728 on the X652 6.12 port

Status: wired into the CI build as `pvrsrvkm.ko`; replaces the DDK 1.10@5130912
port (tag `x652-gpu-ddk1.10-8411cbf`). User decision 2026-12-29: move to 1.13
because it is the drop with a public Android 17 userspace for MT6765
(gralloc 4.0, Vulkan). This is DDK 1.13, not the phone's own 1.10.

## Provenance (commit by commit)

1. `438c8d2` verbatim import: OnePlusOSS/android_kernel_4.19_oneplus_mt6765
   d178aca45689ff6438f0cf803c8a8978fab621bb,
   drivers/gpu/mediatek/gpu_rgx/m1.13ED5776728 (the 4.19 gpu_rgx/Makefile maps
   `doma`, MT6765, to it). 569 files; volcanic, mt6779 and non-MTK system layers
   left out. `SOURCES.1.13` holds every file's sha256 against that path.
2. `055b5f9` the Cubot P50 Linux 7.3 port of the same drop:
   kelexine/android_kernel_cubot_mt6765-7.3 e09014fbab9d09cf92cb09993e1626fd0da63c92,
   same path, the 92 imported files it changed (kCFI release trampolines,
   newer kernel APIs, FOP_UNSIGNED_OFFSET, flexible arrays, OSDeviceMemCopy in
   RGXProcessRequestFreelistsReconstruction, platform_get_irq, 40-bit DMA mask).
3. X652 6.12 changes (next commits), each marked "X652 6.12" in the source:
   - `services/system/rogue/rgx_x652` = the 1.13 `rgx_mtk` (Cubot) with
     `mtk_mfgsys.{c,h}` from the 1.10 port (4.9 power path, fixed clock, no
     GED/gpufreq/SSPM/met; same interface as 1.13 mt6765/mtk_mfgsys.h);
     sysconfig.c passes -EPROBE_DEFER on and checks MTKRGXDeviceInit.
   - `include/config_kernel_user_mt6765.h`: ION options removed (no ION in 6.12).
   - `osfunc.c`: from_timer() below 6.16 (timer_container_of is 6.16+).
   - `allocmem.c`: kmalloc_size_roundup() for the stats PID (1.10 device run 32).
   - BUILD (`platform/ddk/drivers_gpu_rgx.BUILD`): 1.13 Makefile objects minus
     ion_support.o and pvr_ion_stats.o, `-DCONFIG_MACH_MT6765` as the Makefile
     passes, `-fstrict-flex-arrays=1`.

`Makefile` is the 1.13 Makefile (Cubot version), reference only (not copied).

## Firmware (not in this repository)

The driver asks request_firmware() for `rgx.fw.22.87.104.18`, then
`rgx.fw.22.87p.104.18`, then `rgx.fw` (rgxinit.c RGXLoadAndGetFWData), and
for the TQ shaders `rgx.sh.22.87.104.18`, `rgx.sh.22.87p.104.18`, `rgx.sh`
(rgxshader.c PVRSRVTQLoadShaders). They must come from the same 1.13 set as
the userspace.
