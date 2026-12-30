// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 display: takes over the display path LK leaves running.
 *
 * LK turns the display IOMMU off ("ddp path m4u off"), drives the panel in DSI video
 * mode and scans out OVL0 layer 3 from its video memory, which it also reserves for
 * the kernel (reserved-memory "mblock-*-framebuffer", 0x7ef40000, 0xfb0000). This
 * driver keeps all of that and changes only layer 3: address, format and pitch, so it
 * can offer RGB565 as well as XRGB8888 (TWRP needs RGB565). Buffers come from the DMA
 * API (CMA), so they are physically contiguous and below 4 GiB (32-bit mask; OVL0 reads
 * physical addresses because LK leaves the display IOMMU off). Any size and 8/16/24/32
 * bpp: Android's gralloc (minigbm dumb backend) probes 64x64 at each depth, pads widths
 * to 64 and allocates blobs as width x 1 at 8 bpp. They are shared between processes as
 * dma-bufs through the DRM core's PRIME export and self-import (minigbm requires both).
 * The scanout plane needs a buffer of at least 720x1600, read from its top left. The
 * backlight is the display PWM, written the way LK writes it.
 *
 * First it logs the registers it builds on, and it takes over only if they show the
 * state described above and LK's reservation of its video memory (no-map, exactly the
 * range in x652,lk-video-memory) is in /reserved-memory. Otherwise simpledrm stays.
 *
 * Vsync: layer changes are written in the RDMA0 "frame done" interrupt, in the
 * vertical blanking before the next frame, and page-flip events are sent there. If
 * that interrupt does not arrive at probe, changes are written at once as before.
 *
 * Panel power (panel_power=1, the default): the 4.9 suspend/resume sequence. Off:
 * video stopped (DSI command mode), OVL0_2L/OVL0/RDMA0 stopped, DCS 0x28, 20 ms,
 * 0x10, 270 ms, then the LCD bias off (ENN, 5 ms, ENP). On: mutex, OVL0_2L, OVL0,
 * RDMA0 and DSI0 reset, bias on with the KTD2151 writes, touch and panel reset, the
 * 113-entry init table in command mode ending with 0x11, OVL/RDMA/mutex started,
 * video again, 0x29 at least 120 ms after the 0x11. Unlike 4.9 the DSI stays powered
 * (no ULPS, no clock gating) and nothing is reconfigured, as in the 4.9 ESD recovery.
 * path_reset=0 leaves OVL/RDMA/mutex/DSI running as in device run 23 (three cycles,
 * no errors, picture not checked). The touch driver is told before and after
 * (x652-panel-client.h) because the FT8006P is one chip for screen and touch and
 * shares the reset. With panel_power=0 the output off/on only switches the backlight
 * (device runs 17 and 19: picture right). Device run 18 tried sleep in/out alone
 * through the video-mode command path: the picture came back with black columns at
 * the left; 4.9 never does that. On Android the output goes off and on with the
 * composer's SetPowerMode (drm_hwcomposer: a teardown commit, then a full modeset;
 * see x652_plane_atomic_check).
 *
 * Not included yet: system suspend, the touch gesture mode (bias kept on), more
 * than one layer.
 *
 * Offsets: 4.9 drivers/misc/mediatek/video/mt6765/dispsys (ddp_reg_ovl.h, ddp_reg_dma.h,
 * ddp_reg_mutex.h, ddp_reg_dsi.h, ddp_reg_pq.h) and m4u/mt6765/m4u_reg.h. RDMA
 * interrupt bits and the write-~status acknowledge: 4.9 ddp_irq.c. Layer formats
 * and the opaque setting follow the donor mtk_disp_ovl.c (MT6765: RGB565 is CFMT 0).
 * XBGR8888/ABGR8888 (bytes R,G,B,A) are CFMT 2 with the byte swap: donor
 * OVL_CON_CLRFMT_RGBA8888 | OVL_CON_BYTE_SWAP, and 4.9 ddp_info.h UFMT_RGBA8888
 * (format 2, byteswap 1) written to L_CON BTSW by ddp_ovl.c.
 */
#include <linux/aperture.h>
#include <linux/backlight.h>
#include <linux/bitfield.h>
#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/interrupt.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/sizes.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_connector.h>
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_prime.h>
#include <drm/drm_print.h>
#include <drm/drm_managed.h>
#include <drm/drm_modes.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_simple_kms_helper.h>
#include <drm/drm_vblank.h>

#include "x652-panel-client.h"
#include "x652_panel_pack.h"
#include "x652_panel_init_table.h"

#define WIDTH		720
#define HEIGHT		1600

/* larb0 */
#define LARB_NON_SEC_CON_OVL0	0x380
#define LARB_MMU_EN		BIT(0)
/* OVL0 and OVL0_2L (4.9 ddp_reg_ovl.h:27-96, 312) */
#define OVL_INTEN		0x004
#define OVL_INTSTA		0x008
#define OVL_EN			0x00c
#define OVL_EN_OVL		BIT(0)
#define OVL_EN_HF_FOVL_CK_ON	BIT(10)
#define OVL_RST			0x014
#define OVL_DATAPATH_CON	0x024
#define DP_LAYER_SMI_ID_EN	BIT(0)
#define DP_OUTPUT_NO_RND	BIT(3)
#define DP_GCLAST_EN		BIT(24)
#define DP_OUTPUT_CLAMP		BIT(26)
#define OVL_FLOW_CTRL_DBG	0x240
#define OVL_IDLE		0x3	/* 4.9 ddp_ovl.c:224 */
#define OVL_ROI_SIZE		0x020
#define OVL_SRC_CON		0x02c
#define OVL_L3_EN		BIT(3)
#define OVL_L3_CON		0x090
#define CON_ALPHA		GENMASK(7, 0)
#define CON_AEN			BIT(8)
#define CON_CFMT		GENMASK(15, 12)
#define CON_BTSW		BIT(24)
#define CON_RGB_SWAP		BIT(25)
#define OVL_L3_PITCH		0x0a4
#define PITCH_SRC		GENMASK(15, 0)
#define PITCH_CONST_BLD		BIT(28)
#define OVL_L3_ADDR		0xfa0
/* RDMA0 */
#define RDMA_INT_ENABLE		0x000
#define RDMA_INT_STATUS		0x004
#define RDMA_FRAME_DONE		BIT(2)
#define RDMA_ABNORMAL		BIT(3)
#define RDMA_UNDERFLOW		BIT(4)
#define RDMA_START_IRQS		(BIT(1) | BIT(2) | BIT(3) | BIT(4))	/* 4.9 rdma_start */
#define RDMA_GLOBAL_CON		0x010	/* 4.9 ddp_reg_dma.h:20, fields :130-134 */
#define RDMA_ENGINE_EN		BIT(0)
#define RDMA_SOFT_RESET		BIT(4)
#define RDMA_RESET_STATE	GENMASK(10, 8)
#define RDMA_RESET_IDLE		0x100	/* 4.9 ddp_rdma_ex.c rdma_reset: (GLOBAL_CON & 0x700) */
/* mutex 0, LK's display mutex (4.9 ddp_reg_mutex.h:26-42) */
#define MUTEX0_EN		0x020
#define MUTEX0_RST		0x028
/* DSI0 (4.9 ddp_reg_dsi.h; data IDs ddp_dsi.h) */
#define DSI_START		0x000
#define DSI_START_VIDEO		BIT(0)
#define DSI_VM_CMD_START	BIT(16)
#define DSI_INTSTA		0x00c
#define DSI_COM_CTRL		0x010
#define DSI_RESET		BIT(0)	/* 4.9 ddp_reg_dsi.h:98 DSI_COM_CTRL_REG */
#define DSI_INT_CMD_DONE	BIT(1)
#define DSI_VM_CMD_DONE		BIT(5)
#define DSI_INT_BUSY		BIT(31)
#define DSI_MODE_CTRL		0x014
#define DSI_MODE		GENMASK(1, 0)	/* 0 command, 3 burst video */
#define DSI_MODE_CMD		0
#define DSI_MODE_BURST		3
#define DSI_CMDQ_SIZE		0x060
#define DSI_PHY_LCCON		0x104
#define LC_HS_TX_EN		BIT(0)
#define DSI_CMDQ0		0x200
#define DSI_VM_CMD_CON		0x130
#define VM_CMD_EN		BIT(0)
#define VM_LONG_PKT		BIT(1)
#define VM_TS_VFP_EN		BIT(5)
#define VM_CM_DATA_ID		GENMASK(15, 8)
#define VM_CM_DATA_0		GENMASK(23, 16)
#define VM_CM_DATA_1		GENMASK(31, 24)
#define DSI_DCS_SHORT_0		0x05
#define DSI_DCS_SHORT_1		0x15
/* display PWM */
#define PWM_EN			0x000
#define PWM_COMMIT		0x00c
#define PWM_CON_1		0x01c
#define PWM_DUTY		GENMASK(28, 16)
#define PWM_MAX			1023

struct probe_reg {
	const char *block;
	unsigned int offset;
	const char *name;
};

static const struct probe_reg probe_regs[] = {
	{ "larb0", 0x380, "OVL0 port NON_SEC_CON" },
	{ "larb0", 0x384, "OVL0_2L port NON_SEC_CON" },
	{ "larb0", 0x388, "RDMA0 port NON_SEC_CON" },
	{ "larb0", 0x38c, "WDMA0 port NON_SEC_CON" },
	{ "ovl0", 0x004, "INTEN" },
	{ "ovl0", 0x00c, "EN" },
	{ "ovl0", 0x024, "DATAPATH_CON" },
	{ "ovl0", 0x020, "ROI_SIZE" },
	{ "ovl0", 0x02c, "SRC_CON" },
	{ "ovl0", 0x030, "L0_CON" },
	{ "ovl0", 0xf40, "L0_ADDR" },
	{ "ovl0", 0x050, "L1_CON" },
	{ "ovl0", 0xf60, "L1_ADDR" },
	{ "ovl0", 0x070, "L2_CON" },
	{ "ovl0", 0xf80, "L2_ADDR" },
	{ "ovl0", 0x090, "L3_CON" },
	{ "ovl0", 0x098, "L3_SRC_SIZE" },
	{ "ovl0", 0x09c, "L3_OFFSET" },
	{ "ovl0", 0x0a4, "L3_PITCH" },
	{ "ovl0", 0xfa0, "L3_ADDR" },
	{ "ovl0_2l", 0x004, "INTEN" },
	{ "ovl0_2l", 0x00c, "EN" },
	{ "ovl0_2l", 0x024, "DATAPATH_CON" },
	{ "ovl0_2l", 0x02c, "SRC_CON" },
	{ "rdma0", 0x000, "INT_ENABLE" },
	{ "rdma0", 0x004, "INT_STATUS" },
	{ "rdma0", 0x010, "GLOBAL_CON" },
	{ "rdma0", 0x014, "SIZE_CON_0" },
	{ "rdma0", 0x018, "SIZE_CON_1" },
	{ "rdma0", 0x024, "MEM_CON" },
	{ "mutex", 0x000, "INTEN" },
	{ "mutex", 0x004, "INTSTA" },
	{ "mutex", 0x020, "MUTEX0_EN" },
	{ "mutex", 0x02c, "MUTEX0_SOF" },
	{ "mutex", 0x030, "MUTEX0_MOD0" },
	{ "dsi0", 0x000, "START" },
	{ "dsi0", 0x00c, "INTSTA" },
	{ "dsi0", 0x130, "VM_CMD_CON" },
	{ "dsi0", 0x010, "COM_CTRL" },
	{ "dsi0", 0x014, "MODE_CTRL" },
	{ "dsi0", 0x018, "TXRX_CTRL" },
	{ "dsi0", 0x01c, "PSCTRL" },
	{ "dsi0", 0x020, "VSA_NL" },
	{ "dsi0", 0x024, "VBP_NL" },
	{ "dsi0", 0x028, "VFP_NL" },
	{ "dsi0", 0x02c, "VACT_NL" },
	{ "dsi0", 0x050, "HSA_WC" },
	{ "dsi0", 0x054, "HBP_WC" },
	{ "dsi0", 0x058, "HFP_WC" },
	{ "dsi0", 0x008, "INTEN" },
	{ "dsi0", 0x060, "CMDQ_SIZE" },
	{ "dsi0", 0x0a0, "TIME_CON0" },
	{ "dsi0", 0x104, "PHY_LCCON" },
	{ "dsi0", 0x108, "PHY_LD0CON" },
	{ "dsi0", 0x200, "CMDQ0" },
	{ "pwm", 0x000, "EN" },
	{ "pwm", 0x018, "CON_0" },
	{ "pwm", 0x01c, "CON_1" },
};

static const char *const blocks[] = { "larb0", "ovl0", "ovl0_2l", "rdma0", "mutex", "dsi0", "pwm" };

struct x652 {
	struct drm_device drm;
	struct drm_simple_display_pipe pipe;
	struct drm_connector connector;
	struct drm_crtc_funcs crtc_funcs;
	struct drm_plane_helper_funcs plane_helper;
	struct backlight_device *bl;
	void __iomem *regs[ARRAY_SIZE(blocks)];
	void __iomem *ovl, *ovl2l, *pwm, *rdma, *dsi, *mutex;
	bool panel_on;		/* the panel as LK left it: on */
	/* panel power */
	struct gpio_desc *lcm_rst, *enp, *enn, *tp_rst;
	struct i2c_client *bias;
	bool power_ok;		/* all of the above found, in the state LK leaves */
	ktime_t sleep_out;	/* when the 0x11 went out */
	unsigned int no_cmd_done;	/* commands that ended without CMD_DONE */
	u32 lccon;		/* PHY_LCCON before the video stop */
	u32 ovl_inten[2];	/* OVL0, OVL0_2L INTEN before the path stop */
	unsigned int reset_errors;	/* module resets that did not finish */
	bool path_stopped;	/* x652_path_stop ran, start not yet */
	/* vsync */
	spinlock_t irq_lock;	/* pending layer */
	bool vsync, pending, crtc_ready;
	u32 pend_con, pend_pitch, pend_addr;
	unsigned long frames, underflows, abnormal;
	struct completion first_frame;
	phys_addr_t vram;
	atomic_long_t allocated;	/* bytes in buffers */
	struct mutex lock;	/* backlight */
	struct mutex power_lock;	/* panel power off/on and the bias cycle */
	bool blanked;
};

struct x652_bo {
	struct drm_gem_object base;
	void *vaddr;		/* NULL for an imported buffer */
	dma_addr_t paddr;	/* physical: the device has no IOMMU (probe checks) */
	struct sg_table *sgt;	/* imported buffer: the exporter's mapping */
};

static struct x652 *to_x652(struct drm_device *drm)
{
	return container_of(drm, struct x652, drm);
}

static struct x652_bo *to_bo(struct drm_gem_object *obj)
{
	return container_of(obj, struct x652_bo, base);
}

/* ------------------------------------------------------------------ buffers */

static void x652_bo_free(struct drm_gem_object *obj)
{
	struct x652 *d = to_x652(obj->dev);
	struct x652_bo *bo = to_bo(obj);

	if (obj->import_attach) {
		drm_prime_gem_destroy(obj, bo->sgt);
	} else if (bo->vaddr) {
		dma_free_wc(obj->dev->dev, obj->size, bo->vaddr, bo->paddr);
		atomic_long_sub(obj->size, &d->allocated);
	}
	drm_gem_object_release(obj);
	kfree(bo);
}

static int x652_bo_mmap(struct drm_gem_object *obj, struct vm_area_struct *vma)
{
	struct x652_bo *bo = to_bo(obj);

	/* An imported buffer is mapped through its exporter's dma-buf, not through DRM. */
	if (obj->import_attach)
		return -EINVAL;
	/* As drm_gem_dma_mmap(): the DRM file and the dma-buf both pass the fake offset. */
	vma->vm_pgoff -= drm_vma_node_start(&obj->vma_node);
	vm_flags_mod(vma, VM_DONTEXPAND | VM_DONTDUMP, VM_PFNMAP);
	return dma_mmap_wc(obj->dev->dev, vma, bo->vaddr, bo->paddr, obj->size);
}

static const struct vm_operations_struct x652_bo_vm_ops = {
	.open = drm_gem_vm_open,
	.close = drm_gem_vm_close,
};

static const struct drm_gem_object_funcs x652_bo_funcs = {
	.free = x652_bo_free,
	.mmap = x652_bo_mmap,
	.vm_ops = &x652_bo_vm_ops,
};

#define X652_BO_MAX	SZ_64M	/* one buffer; larger than any Android use on this panel */

static int x652_dumb_create(struct drm_file *file, struct drm_device *drm,
			    struct drm_mode_create_dumb *args)
{
	struct x652 *d = to_x652(drm);
	unsigned int cpp = DIV_ROUND_UP(args->bpp, 8);
	struct x652_bo *bo;
	u64 pitch, size;
	int ret;

	if (!cpp || cpp > 4 || !args->width || !args->height)
		return -EINVAL;
	pitch = ALIGN((u64)args->width * cpp, 32);
	size = PAGE_ALIGN(pitch * args->height);
	if (pitch > U32_MAX || size > X652_BO_MAX)
		return -EINVAL;

	bo = kzalloc(sizeof(*bo), GFP_KERNEL);
	if (!bo)
		return -ENOMEM;
	bo->base.funcs = &x652_bo_funcs;
	drm_gem_private_object_init(drm, &bo->base, size);
	/* Zeroed memory (dma_alloc_* always clears it). */
	bo->vaddr = dma_alloc_wc(drm->dev, size, &bo->paddr, GFP_KERNEL | __GFP_NOWARN);
	if (!bo->vaddr) {
		drm_dbg_kms(drm, "no %llu bytes for %ux%u@%u (%ld in use)\n", size, args->width,
			    args->height, args->bpp, atomic_long_read(&d->allocated));
		drm_gem_object_put(&bo->base);
		return -ENOMEM;
	}
	atomic_long_add(size, &d->allocated);
	ret = drm_gem_create_mmap_offset(&bo->base);
	if (!ret) {
		args->pitch = pitch;
		args->size = size;
		ret = drm_gem_handle_create(file, &bo->base, &args->handle);
	}
	drm_gem_object_put(&bo->base);	/* the handle holds it, or it is freed */
	return ret;
}

/*
 * PRIME import of other drivers' dma-bufs (Android: MediaTek gralloc buffers from ION,
 * which drm_hwcomposer imports to scan out SurfaceFlinger's client target, device run 39).
 * OVL0 reads physical addresses, so only a buffer that is one contiguous run below 4 GiB
 * can be shown; anything else is refused, and the composer falls back to composing it.
 */
static struct drm_gem_object *x652_gem_prime_import_sg_table(struct drm_device *drm,
							     struct dma_buf_attachment *attach,
							     struct sg_table *sgt)
{
	size_t size = attach->dmabuf->size;
	dma_addr_t start = sg_dma_address(sgt->sgl);
	struct x652_bo *bo;

	if (drm_prime_get_contiguous_size(sgt) < size || start + size - 1 > DMA_BIT_MASK(32)) {
		drm_dbg_prime(drm, "import of %zu bytes at %pad refused: not one run below 4 GiB\n",
			      size, &start);
		return ERR_PTR(-EINVAL);
	}
	bo = kzalloc(sizeof(*bo), GFP_KERNEL);
	if (!bo)
		return ERR_PTR(-ENOMEM);
	bo->base.funcs = &x652_bo_funcs;
	drm_gem_private_object_init(drm, &bo->base, size);
	bo->paddr = start;
	bo->sgt = sgt;
	return &bo->base;
}

DEFINE_DRM_GEM_FOPS(x652_fops);

static const struct drm_driver x652_driver = {
	.driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC,
	.fops = &x652_fops,
	.dumb_create = x652_dumb_create,
	.gem_prime_import_sg_table = x652_gem_prime_import_sg_table,
	.name = "x652-display",
	.desc = "X652 display on the path LK leaves running",
	.date = "20261222",
	.major = 1,
};

/*
 * Android's minigbm (the Cuttlefish build we ship) picks its buffer backend by DRM driver
 * name and has no fallback for unknown names.  "vkms" is one of its dumb-buffer backends
 * (dumb buffers + PRIME, which this driver provides), so the Android boot loads this module
 * with drm_name=vkms.  Only the reported name changes; the default keeps the real one.
 */
static char *drm_name = "x652-display";
module_param(drm_name, charp, 0444);
MODULE_PARM_DESC(drm_name, "DRM driver name reported to userspace: x652-display (default) or vkms");
static struct drm_driver x652_driver_named;

/* ---------------------------------------------------------------- backlight */

/*
 * LK's order (its log): duty, enable, then commit 1 and 0. bl_power counts
 * (backlight_get_brightness): Android's drm_hwcomposer switches the backlight off
 * by writing 4 (FB_BLANK_POWERDOWN) to bl_power, not 0 to brightness.
 */
static void x652_backlight_apply(struct x652 *d)
{
	unsigned int level = d->blanked ? 0 : backlight_get_brightness(d->bl);
	u32 con1 = readl(d->pwm + PWM_CON_1);

	if (level)
		writel((con1 & ~PWM_DUTY) | FIELD_PREP(PWM_DUTY, level), d->pwm + PWM_CON_1);
	writel(level ? 1 : 0, d->pwm + PWM_EN);
	writel(1, d->pwm + PWM_COMMIT);
	writel(0, d->pwm + PWM_COMMIT);
}

static int x652_backlight_update(struct backlight_device *bl)
{
	struct x652 *d = bl_get_data(bl);

	mutex_lock(&d->lock);
	x652_backlight_apply(d);
	mutex_unlock(&d->lock);
	return 0;
}

static const struct backlight_ops x652_backlight_ops = {
	.update_status = x652_backlight_update,
};

static void x652_blank(struct x652 *d, bool blanked)
{
	mutex_lock(&d->lock);
	d->blanked = blanked;
	x652_backlight_apply(d);
	mutex_unlock(&d->lock);
}

/* -------------------------------------------------------------- panel power */

/*
 * One short DCS packet in video mode, sent in the vertical front porch: 4.9
 * DSI_set_cmdq_V2 (video-mode branch) and DSI_EnableVM_CMD with its cmdq-variant wait.
 */
static int x652_dcs(struct x652 *d, u8 cmd, int param)
{
	u32 con = readl(d->dsi + DSI_VM_CMD_CON), sta;
	int ret;

	con &= ~(VM_LONG_PKT | VM_CM_DATA_ID | VM_CM_DATA_0 | VM_CM_DATA_1);
	con |= VM_CMD_EN | VM_TS_VFP_EN | FIELD_PREP(VM_CM_DATA_0, cmd);
	if (param >= 0)
		con |= FIELD_PREP(VM_CM_DATA_ID, DSI_DCS_SHORT_1) | FIELD_PREP(VM_CM_DATA_1, param);
	else
		con |= FIELD_PREP(VM_CM_DATA_ID, DSI_DCS_SHORT_0);

	writel((u32)~DSI_VM_CMD_DONE, d->dsi + DSI_INTSTA);		/* write 0 to clear */
	writel(con, d->dsi + DSI_VM_CMD_CON);
	writel(readl(d->dsi + DSI_START) & ~DSI_VM_CMD_START, d->dsi + DSI_START);
	writel(readl(d->dsi + DSI_START) | DSI_VM_CMD_START, d->dsi + DSI_START);
	/* 4.9 sets no timeout; three frames at 60 Hz here */
	ret = readl_poll_timeout(d->dsi + DSI_INTSTA, sta, sta & DSI_VM_CMD_DONE, 200, 50000);
	writel((u32)~DSI_VM_CMD_DONE, d->dsi + DSI_INTSTA);
	if (ret)
		dev_err(d->drm.dev, "DCS 0x%02x not sent (VM_CMD_CON 0x%08x, INTSTA 0x%08x)\n",
			cmd, con, readl(d->dsi + DSI_INTSTA));
	return ret;
}

static bool panel_power = true;
module_param(panel_power, bool, 0644);
MODULE_PARM_DESC(panel_power, "Power the panel off and on with the output, as 4.9 (default); 0: backlight only");

static BLOCKING_NOTIFIER_HEAD(x652_panel_chain);

int x652_panel_register_client(struct notifier_block *nb)
{
	return blocking_notifier_chain_register(&x652_panel_chain, nb);
}
EXPORT_SYMBOL_GPL(x652_panel_register_client);

int x652_panel_unregister_client(struct notifier_block *nb)
{
	return blocking_notifier_chain_unregister(&x652_panel_chain, nb);
}
EXPORT_SYMBOL_GPL(x652_panel_unregister_client);

static void x652_rmw(void __iomem *reg, u32 mask, u32 val)
{
	writel((readl(reg) & ~mask) | val, reg);
}

/* Physical levels, as the 4.9 pinctrl states out0/out1. */
static void x652_pin(struct gpio_desc *g, int level)
{
	gpiod_direction_output_raw(g, level);
}

static int x652_dsi_idle(struct x652 *d, u64 timeout_us)
{
	u32 sta;

	return readl_poll_timeout(d->dsi + DSI_INTSTA, sta, !(sta & DSI_INT_BUSY), 10, timeout_us);
}

/*
 * One packet in command mode: 4.9 DSI_set_cmdq_V2 with force_update=1: wait not busy,
 * fill the queue and CMDQ_SIZE, DSI_START 0 then 1, wait not busy (dsi_wait_not_busy:
 * BUSY, about 100 ms). 6.12: CMD_DONE is cleared before and counted after, only as a
 * diagnostic; 4.9 waits for BUSY alone.
 */
static int x652_cmd(struct x652 *d, u8 cmd, u8 count, const u8 *param)
{
	u32 w[X652_CMDQ_WORDS];	/* 512 bytes; the table needs at most 6 words */
	unsigned int n, i;
	int ret;

	n = x652_dsi_pack(cmd, count, param, w);
	if (!n)
		return -EINVAL;
	ret = x652_dsi_idle(d, 100 * USEC_PER_MSEC);
	if (ret)
		goto err;
	for (i = 0; i < n; i++)
		writel(w[i], d->dsi + DSI_CMDQ0 + 4 * i);
	writel(n, d->dsi + DSI_CMDQ_SIZE);
	writel((u32)~DSI_INT_CMD_DONE, d->dsi + DSI_INTSTA);	/* write 0 to clear */
	x652_rmw(d->dsi + DSI_START, DSI_START_VIDEO, 0);
	x652_rmw(d->dsi + DSI_START, DSI_START_VIDEO, DSI_START_VIDEO);
	ret = x652_dsi_idle(d, 100 * USEC_PER_MSEC);
	if (ret)
		goto err;
	if (!(readl(d->dsi + DSI_INTSTA) & DSI_INT_CMD_DONE))
		d->no_cmd_done++;
	writel((u32)~DSI_INT_CMD_DONE, d->dsi + DSI_INTSTA);
	return 0;
err:
	dev_err(d->drm.dev, "command 0x%02x (%u bytes) not sent: INTSTA 0x%08x MODE 0x%08x\n",
		cmd, count, readl(d->dsi + DSI_INTSTA), readl(d->dsi + DSI_MODE_CTRL));
	return ret;
}

/* 4.9 ddp_dsi_stop, video branch: DSI_START 0, command mode, wait not busy (1 s), HS clock off. */
static int x652_video_stop(struct x652 *d)
{
	int ret;

	d->lccon = readl(d->dsi + DSI_PHY_LCCON);	/* restored by x652_video_start */
	x652_rmw(d->dsi + DSI_START, DSI_START_VIDEO, 0);
	x652_rmw(d->dsi + DSI_MODE_CTRL, DSI_MODE, DSI_MODE_CMD);
	ret = x652_dsi_idle(d, USEC_PER_SEC);
	if (ret)
		return ret;
	x652_rmw(d->dsi + DSI_PHY_LCCON, LC_HS_TX_EN, 0);
	/* 6.12: 4.9 also writes INTEN = 0 and INTSTA = 0; this driver uses no DSI interrupt. */
	return 0;
}

/*
 * 4.9 ddp_dsi_start (mode, HS clock on) and ddp_dsi_trigger (DSI_START 0 then 1).
 * 6.12: PHY_LCCON gets back the value it had before the stop (LK's; 4.9 sets
 * LC_HS_TX_EN = 1); the trigger's MMSYS_MISC = 0x14 write is left out (LK's value stays).
 */
static void x652_video_start(struct x652 *d)
{
	x652_rmw(d->dsi + DSI_MODE_CTRL, DSI_MODE, DSI_MODE_BURST);
	writel(d->lccon | LC_HS_TX_EN, d->dsi + DSI_PHY_LCCON);
	x652_rmw(d->dsi + DSI_START, DSI_START_VIDEO, 0);
	x652_rmw(d->dsi + DSI_START, DSI_START_VIDEO, DSI_START_VIDEO);
}

/*
 * The rest of the 4.9 display path around the DSI: LK's path is mutex 0 with OVL0_2L,
 * OVL0, RDMA0, PWM0 and DSI0 (MUTEX0_MOD0 0x00090380, bits as 4.9 ddp_mutex.c
 * module_mutex_map; the PQ blocks and RSZ0 are not in it). 4.9 primary_display_suspend
 * stops that path before the panel's DCS (dpmgr_path_stop, last module first), and
 * primary_display_resume resets it (dpmgr_path_reset: mutex, then each module in
 * order), sends the init table, starts it (dpmgr_path_start) and triggers it
 * (dpmgr_path_trigger: mutex enable, then DSI start). So the first frame after a wake
 * starts with empty module FIFOs. Without a reconfiguration in between, as 4.9 ESD
 * recovery does it (disp_recovery.c primary_display_esd_recovery: stop, reset, panel,
 * start, trigger; dpmgr_path_config only for a changed partial ROI): the resets keep
 * the module settings. path_reset=0 leaves these blocks running, as device run 23.
 */
static bool path_reset = true;
module_param(path_reset, bool, 0644);
MODULE_PARM_DESC(path_reset, "Stop and reset OVL/RDMA/mutex/DSI with the panel power, as 4.9 (default on)");

/* 4.9 ddp_ovl.c ovl_stop */
static void x652_ovl_stop(void __iomem *ovl, u32 *inten)
{
	*inten = readl(ovl + OVL_INTEN);	/* 6.12: put back by x652_ovl_start */
	writel(0, ovl + OVL_INTEN);
	x652_rmw(ovl + OVL_EN, OVL_EN_OVL, 0);
	writel(0, ovl + OVL_INTSTA);
}

/*
 * 4.9 ddp_ovl.c ovl_reset: RST 1, 0, then up to 2000 x 10 us for FLOW_CTRL_DBG & 3.
 * (4.9 reads the register once before its wait loop; here it is read on each poll.)
 */
static int x652_ovl_reset(void __iomem *ovl)
{
	u32 v;

	writel(1, ovl + OVL_RST);
	writel(0, ovl + OVL_RST);
	return readl_poll_timeout(ovl + OVL_FLOW_CTRL_DBG, v, v & OVL_IDLE, 10, 20000);
}

/*
 * 4.9 ddp_ovl.c ovl_start. 6.12: INTEN gets back the value it had before the stop
 * (LK's; 4.9 writes 0x61e0) because no OVL interrupt is handled here.
 */
static void x652_ovl_start(void __iomem *ovl, u32 inten)
{
	x652_rmw(ovl + OVL_EN, OVL_EN_OVL, OVL_EN_OVL);
	x652_rmw(ovl + OVL_EN, OVL_EN_HF_FOVL_CK_ON, OVL_EN_HF_FOVL_CK_ON);
	writel(inten, ovl + OVL_INTEN);
	x652_rmw(ovl + OVL_DATAPATH_CON, DP_LAYER_SMI_ID_EN | DP_OUTPUT_NO_RND | DP_GCLAST_EN |
		 DP_OUTPUT_CLAMP, DP_LAYER_SMI_ID_EN | DP_GCLAST_EN | DP_OUTPUT_CLAMP);
}

/* 4.9 ddp_rdma_ex.c rdma_stop: engine off, interrupts off, status 0. */
static void x652_rdma_stop(struct x652 *d)
{
	x652_rmw(d->rdma + RDMA_GLOBAL_CON, RDMA_ENGINE_EN, 0);
	writel(0, d->rdma + RDMA_INT_ENABLE);
	writel(0, d->rdma + RDMA_INT_STATUS);
}

/* 4.9 ddp_rdma_ex.c rdma_reset: SOFT_RESET 1, wait, SOFT_RESET 0, wait; 10000 x 10 us each. */
static int x652_rdma_reset(struct x652 *d)
{
	u32 v;
	int ret;

	x652_rmw(d->rdma + RDMA_GLOBAL_CON, RDMA_SOFT_RESET, RDMA_SOFT_RESET);
	ret = readl_poll_timeout(d->rdma + RDMA_GLOBAL_CON, v,
				 (v & RDMA_RESET_STATE) != RDMA_RESET_IDLE, 10, 100000);
	x652_rmw(d->rdma + RDMA_GLOBAL_CON, RDMA_SOFT_RESET, 0);
	return readl_poll_timeout(d->rdma + RDMA_GLOBAL_CON, v,
				  (v & RDMA_RESET_STATE) == RDMA_RESET_IDLE, 10, 100000) ?: ret;
}

/* 4.9 ddp_rdma_ex.c rdma_start: frame start/end, abnormal and underflow interrupts, engine on. */
static void x652_rdma_start(struct x652 *d)
{
	writel(RDMA_START_IRQS, d->rdma + RDMA_INT_ENABLE);
	x652_rmw(d->rdma + RDMA_GLOBAL_CON, RDMA_ENGINE_EN, RDMA_ENGINE_EN);
}

/* After x652_video_stop (4.9 ddp_dsi_stop is the first in dpmgr_path_stop): RDMA0, OVL0, OVL0_2L. */
static void x652_path_stop(struct x652 *d)
{
	if (!path_reset)
		return;
	x652_rdma_stop(d);
	x652_ovl_stop(d->ovl, &d->ovl_inten[0]);
	x652_ovl_stop(d->ovl2l, &d->ovl_inten[1]);
	d->path_stopped = true;
}

/* 4.9 dpmgr_path_reset: mutex 0 reset, then OVL0_2L, OVL0, RDMA0, DSI0 (DSI_Reset). */
static void x652_path_reset(struct x652 *d)
{
	if (!d->path_stopped)
		return;
	writel(1, d->mutex + MUTEX0_RST);
	writel(0, d->mutex + MUTEX0_RST);
	if (x652_ovl_reset(d->ovl2l)) {
		d->reset_errors++;
		dev_err(d->drm.dev, "OVL0_2L reset: not idle\n");
	}
	if (x652_ovl_reset(d->ovl)) {
		d->reset_errors++;
		dev_err(d->drm.dev, "OVL0 reset: not idle\n");
	}
	if (x652_rdma_reset(d)) {
		d->reset_errors++;
		dev_err(d->drm.dev, "RDMA0 reset timeout (GLOBAL_CON 0x%08x)\n",
			readl(d->rdma + RDMA_GLOBAL_CON));
	}
	x652_rmw(d->dsi + DSI_COM_CTRL, DSI_RESET, DSI_RESET);
	x652_rmw(d->dsi + DSI_COM_CTRL, DSI_RESET, 0);
}

/* 4.9 dpmgr_path_start (OVL0_2L, OVL0, RDMA0; DSI0 in x652_video_start) and the mutex enable of dpmgr_path_trigger. */
static void x652_path_start(struct x652 *d)
{
	if (!d->path_stopped)
		return;
	x652_ovl_start(d->ovl2l, d->ovl_inten[1]);
	x652_ovl_start(d->ovl, d->ovl_inten[0]);
	x652_rdma_start(d);
	writel(1, d->mutex + MUTEX0_EN);
	d->path_stopped = false;
}

/* 4.9 lcm_resume_power + lcm_init_power. I2C errors are logged and ignored, as 4.9. */
static int x652_bias_on(struct x652 *d)
{
	static const u8 regs[][2] = { { 0x00, 0x14 }, { 0x01, 0x14 }, { 0x03, 0x33 }, { 0xff, 0x80 } };
	int i, errors = 0;

	x652_pin(d->enn, 0);
	usleep_range(2000, 2500);
	x652_pin(d->enp, 0);
	usleep_range(6000, 6500);
	x652_pin(d->enp, 1);
	usleep_range(5000, 5500);
	x652_pin(d->enn, 1);
	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		if (i2c_smbus_write_byte_data(d->bias, regs[i][0], regs[i][1]) < 0)
			errors++;
		usleep_range(1000, 1500);
	}
	return errors;
}

/* 4.9 lcm_resume: touch and panel reset, 5 ms apart, 20 ms after; then the table. */
static int x652_reset_and_init(struct x652 *d)
{
	const u8 *p = x652_init_table, *end = p + sizeof(x652_init_table);
	int ret = 0;

	x652_pin(d->tp_rst, 0);
	usleep_range(5000, 5500);
	x652_pin(d->lcm_rst, 0);
	usleep_range(5000, 5500);
	x652_pin(d->tp_rst, 1);
	usleep_range(5000, 5500);
	x652_pin(d->lcm_rst, 1);
	msleep(20);
	while (p < end && !ret) {
		ret = x652_cmd(d, p[0], p[1], p + 2);
		p += 2 + p[1];
	}
	d->sleep_out = ktime_get();	/* the last entry is 0x11 */
	usleep_range(5000, 5500);
	return ret;
}

/* Power on; on a failed table the reset and table are tried once more. Video always restarts. */
static void x652_panel_on(struct x652 *d)
{
	ktime_t t0 = ktime_get();
	s64 since;
	int bias, ret;
	bool stopped;

	stopped = d->path_stopped;
	x652_path_reset(d);		/* 4.9 resume: path reset before the panel */
	bias = x652_bias_on(d);
	ret = x652_reset_and_init(d);
	if (ret) {
		dev_warn(d->drm.dev, "panel init failed (%d), once more\n", ret);
		ret = x652_reset_and_init(d);
	}
	x652_path_start(d);		/* OVL0_2L, OVL0, RDMA0, mutex; then DSI */
	x652_video_start(d);
	since = ktime_ms_delta(ktime_get(), d->sleep_out);
	if (since < 120)
		msleep(120 - since);
	x652_dcs(d, 0x29, -1);		/* video mode: the existing VM-command path */
	msleep(20);
	d->panel_on = true;
	blocking_notifier_call_chain(&x652_panel_chain, X652_PANEL_ON_POST, NULL);
	dev_info(d->drm.dev, "panel on: %sbias (%d I2C errors), reset, %d commands %s, %u without CMD_DONE, %svideo, 0x29 (%lld ms)\n",
		 stopped ? "path reset, " : "", bias, X652_INIT_ENTRIES, ret ? "FAILED" : "sent",
		 d->no_cmd_done, stopped ? "path start, " : "", ktime_ms_delta(ktime_get(), t0));
	if (d->reset_errors)
		dev_warn(d->drm.dev, "%u module resets did not finish so far\n", d->reset_errors);
}

static void x652_panel_off(struct x652 *d)
{
	ktime_t t0 = ktime_get();
	int ret;

	if (!panel_power || !d->power_ok || !d->panel_on)
		return;
	blocking_notifier_call_chain(&x652_panel_chain, X652_PANEL_OFF_PRE, NULL);
	ret = x652_video_stop(d);
	if (ret) {
		/* DSI did not go idle: video again, the panel stays on as it was. */
		x652_video_start(d);
		blocking_notifier_call_chain(&x652_panel_chain, X652_PANEL_ON_POST, NULL);
		dev_err(d->drm.dev, "panel off: DSI not idle (INTSTA 0x%08x), panel left on\n",
			readl(d->dsi + DSI_INTSTA));
		return;
	}
	x652_path_stop(d);			/* 4.9 dpmgr_path_stop after the DSI */
	ret = x652_cmd(d, 0x28, 0, NULL);	/* 4.9 suspend_setting */
	if (!ret) {
		msleep(20);
		ret = x652_cmd(d, 0x10, 0, NULL);
	}
	if (ret) {
		/* The panel may have taken 0x28: bring it back the 4.9 resume way. */
		dev_err(d->drm.dev, "panel off: DCS failed, powering the panel on again\n");
		x652_panel_on(d);
		return;
	}
	msleep(120 + 150);			/* suspend_setting 120 ms, lcm_suspend 150 ms */
	x652_pin(d->enn, 0);			/* lcm_suspend_power */
	usleep_range(5000, 5500);
	x652_pin(d->enp, 0);
	d->panel_on = false;
	blocking_notifier_call_chain(&x652_panel_chain, X652_PANEL_OFF_POST, NULL);
	dev_info(d->drm.dev, "panel off: video stopped, %s0x28 0x10, bias off (%lld ms)\n",
		 d->path_stopped ? "path stopped, " : "", ktime_ms_delta(ktime_get(), t0));
}

/*
 * Wake: only if this driver powered the panel off. If panel_power was switched off
 * while the panel was off, it still comes back on.
 */
static void x652_panel_wake(struct x652 *d)
{
	if (d->power_ok && !d->panel_on)
		x652_panel_on(d);
}

/*
 * LCD bias power cycle for the touch driver: 4.9 fts_x652.c x652_fts_esd_work, when
 * the chip's register 0xc8 reads 1: ENN low, 5 ms, ENP low, 6 ms, ENP high, 5 ms, ENN
 * high (disp_dts_gpio_select_state on the LCD bias states; no KTD2151 writes there).
 * The caller then writes 1 to the chip's register 0xc9. Only while the panel is on
 * with its power lines found at probe; -EBUSY while a panel off/on is running (the
 * touch driver asks again at its next check, and a trylock cannot deadlock with the
 * panel events, which wait for that check).
 */
static struct x652 *x652_power_dev;	/* set at probe if power_ok */

int x652_panel_bias_cycle(void)
{
	struct x652 *d = READ_ONCE(x652_power_dev);
	int ret = 0;

	if (!d)
		return -ENODEV;
	if (!mutex_trylock(&d->power_lock))
		return -EBUSY;
	if (!d->panel_on) {
		ret = -EAGAIN;
		goto out;
	}
	x652_pin(d->enn, 0);
	msleep(5);
	x652_pin(d->enp, 0);
	msleep(6);
	x652_pin(d->enp, 1);
	msleep(5);
	x652_pin(d->enn, 1);
	dev_info(d->drm.dev, "LCD bias power cycle for the touch chip\n");
out:
	mutex_unlock(&d->power_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(x652_panel_bias_cycle);

static void x652_power_dev_clear(void *data)
{
	WRITE_ONCE(x652_power_dev, NULL);
}

/* Probe: take the lines as they are; use them only if LK's state is what 4.9 leaves. */
static void x652_put_i2c(void *client)
{
	put_device(&((struct i2c_client *)client)->dev);
}

static void x652_power_probe(struct x652 *d, struct device *dev)
{
	struct { struct gpio_desc **g; const char *con; enum gpiod_flags flags; } lines[] = {
		{ &d->lcm_rst, "reset", GPIOD_ASIS },
		{ &d->enp, "enp", GPIOD_ASIS },
		{ &d->enn, "enn", GPIOD_ASIS },
		/* shared with the touch driver, which must also ask for it non-exclusively */
		{ &d->tp_rst, "touch-reset", GPIOD_ASIS | GPIOD_FLAGS_BIT_NONEXCLUSIVE },
	};
	struct device_node *np;
	const char *why = NULL;
	int i;

	for (i = 0; i < ARRAY_SIZE(lines); i++) {
		*lines[i].g = devm_gpiod_get_optional(dev, lines[i].con, lines[i].flags);
		if (IS_ERR_OR_NULL(*lines[i].g)) {
			*lines[i].g = NULL;
			why = why ?: lines[i].con;
			continue;
		}
		dev_info(dev, "panel power: %s %s, level %d\n", lines[i].con,
			 gpiod_get_direction(*lines[i].g) ? "input" : "output",
			 gpiod_get_raw_value_cansleep(*lines[i].g));
		/* LK leaves bias on and both resets released: all high, outputs */
		if (gpiod_get_direction(*lines[i].g) || gpiod_get_raw_value_cansleep(*lines[i].g) != 1)
			why = why ?: lines[i].con;
	}
	np = of_find_compatible_node(NULL, NULL, "mediatek,i2c_lcd_bias");
	if (np) {
		d->bias = of_find_i2c_device_by_node(np);
		of_node_put(np);
	}
	if (!d->bias || devm_add_action_or_reset(dev, x652_put_i2c, d->bias)) {
		d->bias = NULL;
		why = why ?: "LCD bias I2C device";
	}
	/* the video state this code stops and restarts: burst video, started (run 18 dump) */
	if ((readl(d->dsi + DSI_MODE_CTRL) & DSI_MODE) != DSI_MODE_BURST ||
	    !(readl(d->dsi + DSI_START) & DSI_START_VIDEO))
		why = why ?: "DSI0 not in started burst video mode";
	d->power_ok = !why;
	if (d->power_ok && !devm_add_action_or_reset(dev, x652_power_dev_clear, NULL))
		WRITE_ONCE(x652_power_dev, d);
	dev_info(dev, "panel power %s%s%s\n", d->power_ok ? "available" : "not available: ",
		 why ?: "", panel_power ? "" : " (off, panel_power=0)");
}

/* ------------------------------------------------------------------- output */

static const u32 x652_formats[] = { DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888,
				     DRM_FORMAT_XBGR8888, DRM_FORMAT_ABGR8888, DRM_FORMAT_RGB565 };

/*
 * Timings: 4.9 lcm ft8006p_hdp_dsi_vdo_tm_tm_x652 (HFP 85, HSA 14, HBP 95; VFP 130,
 * VSA 8, VBP 120), size in mm from its physical_width/height. LK programs the real
 * clocks and this driver never changes them; the clock here only gives the mode its
 * measured refresh rate, 60.5 Hz (device run 16: 120 vblanks in 1982 ms), which
 * Android takes as the display's vsync period: 914 x 1858 x 60.54 Hz = 102808 kHz.
 */
static const struct drm_display_mode x652_mode = {
	.type = DRM_MODE_TYPE_DRIVER,
	.clock = 102808,
	.hdisplay = WIDTH,
	.hsync_start = WIDTH + 85,
	.hsync_end = WIDTH + 85 + 14,
	.htotal = WIDTH + 85 + 14 + 95,
	.vdisplay = HEIGHT,
	.vsync_start = HEIGHT + 130,
	.vsync_end = HEIGHT + 130 + 8,
	.vtotal = HEIGHT + 130 + 8 + 120,
	.width_mm = 68,
	.height_mm = 151,
};

static int x652_get_modes(struct drm_connector *connector)
{
	return drm_connector_helper_get_modes_fixed(connector, &x652_mode);
}

static const struct drm_connector_helper_funcs x652_connector_helper = {
	.get_modes = x652_get_modes,
};

static const struct drm_connector_funcs x652_connector_funcs = {
	.reset = drm_atomic_helper_connector_reset,
	.fill_modes = drm_helper_probe_single_connector_modes,
	.destroy = drm_connector_cleanup,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

static void x652_write_layer(struct x652 *d, u32 con, u32 pitch, u32 addr)
{
	u32 keep_con = readl(d->ovl + OVL_L3_CON) & ~(CON_ALPHA | CON_AEN | CON_CFMT | CON_BTSW | CON_RGB_SWAP);
	u32 keep_pitch = readl(d->ovl + OVL_L3_PITCH) & ~(PITCH_SRC | PITCH_CONST_BLD);

	writel(keep_con | con, d->ovl + OVL_L3_CON);
	writel(keep_pitch | pitch, d->ovl + OVL_L3_PITCH);
	writel(addr, d->ovl + OVL_L3_ADDR);
}

/*
 * Layer 3, opaque as in the donor: alpha enabled at 255 and constant blending.
 * With vsync the registers are written in the next frame-done interrupt.
 */
static void x652_show(struct x652 *d, struct drm_framebuffer *fb)
{
	u32 format = fb->format->format;
	u32 cfmt = format == DRM_FORMAT_RGB565 ? 0 : 2;
	u32 con = FIELD_PREP(CON_ALPHA, 0xff) | CON_AEN | FIELD_PREP(CON_CFMT, cfmt);
	u32 pitch = PITCH_CONST_BLD | fb->pitches[0];
	u32 addr = to_bo(fb->obj[0])->paddr + fb->offsets[0];
	unsigned long flags;

	if (format == DRM_FORMAT_XBGR8888 || format == DRM_FORMAT_ABGR8888)
		con |= CON_BTSW;

	if (!d->vsync) {
		x652_write_layer(d, con, pitch, addr);
		return;
	}
	spin_lock_irqsave(&d->irq_lock, flags);
	d->pend_con = con;
	d->pend_pitch = pitch;
	d->pend_addr = addr;
	d->pending = true;
	spin_unlock_irqrestore(&d->irq_lock, flags);
}

static irqreturn_t x652_irq(int irq, void *data)
{
	struct x652 *d = data;
	u32 status = readl(d->rdma + RDMA_INT_STATUS);

	if (!status)
		return IRQ_NONE;
	writel(~status, d->rdma + RDMA_INT_STATUS);
	if (status & RDMA_UNDERFLOW)
		dev_err_ratelimited(d->drm.dev, "RDMA0 underflow, %lu so far\n", ++d->underflows);
	if (status & RDMA_ABNORMAL)
		dev_err_ratelimited(d->drm.dev, "RDMA0 abnormal, %lu so far\n", ++d->abnormal);
	if (!(status & RDMA_FRAME_DONE))
		return IRQ_HANDLED;

	/* Frame done: the vertical blanking before the next frame starts. */
	spin_lock(&d->irq_lock);
	if (d->pending) {
		x652_write_layer(d, d->pend_con, d->pend_pitch, d->pend_addr);
		d->pending = false;
	}
	spin_unlock(&d->irq_lock);
	if (!d->frames++)
		complete(&d->first_frame);
	if (READ_ONCE(d->crtc_ready))
		drm_crtc_handle_vblank(&d->pipe.crtc);
	return IRQ_HANDLED;
}

static int x652_check(struct drm_simple_display_pipe *pipe, struct drm_plane_state *plane,
		      struct drm_crtc_state *crtc)
{
	struct drm_framebuffer *fb = plane->fb;

	if (!fb)
		return 0;
	if (fb->width < WIDTH || fb->height < HEIGHT || plane->src_x || plane->src_y ||
	    fb->pitches[0] > PITCH_SRC || fb->offsets[0] + (size_t)fb->pitches[0] * HEIGHT >
	    fb->obj[0]->size)
		return -EINVAL;
	return 0;
}

/*
 * The simple pipe's plane check with can_update_disabled = true. Android 17's
 * drm_hwcomposer turns the display off (SetPowerMode OFF) with a teardown commit:
 * CRTC ACTIVE = 0, MODE_ID = 0, connector CRTC_ID = 0, and the plane left as it is,
 * still on the CRTC with its framebuffer. The simple pipe's own check
 * (drm_simple_kms_plane_atomic_check, can_update_disabled = false) rejects that
 * with "Cannot update plane of a disabled CRTC", so the off commit failed with
 * -EINVAL, x652_disable never ran and the panel stayed on. A plane on a disabled
 * CRTC is not visible (empty clip) and x652_update writes nothing while the CRTC
 * is inactive. Everything accepted before is accepted the same way.
 */
static int x652_plane_atomic_check(struct drm_plane *plane, struct drm_atomic_state *state)
{
	struct drm_simple_display_pipe *pipe = container_of(plane, struct drm_simple_display_pipe, plane);
	struct drm_plane_state *plane_state = drm_atomic_get_new_plane_state(state, plane);
	struct drm_crtc_state *crtc_state = drm_atomic_get_new_crtc_state(state, &pipe->crtc);
	int ret;

	ret = drm_atomic_helper_check_plane_state(plane_state, crtc_state, DRM_PLANE_NO_SCALING,
						  DRM_PLANE_NO_SCALING, false, true);
	if (ret || !plane_state->visible)
		return ret;
	return x652_check(pipe, plane_state, crtc_state);
}

/* With vsync the event goes out at the vblank that shows the frame; else at once. */
static void x652_send_event(struct drm_simple_display_pipe *pipe)
{
	struct x652 *d = to_x652(pipe->crtc.dev);
	struct drm_crtc *crtc = &pipe->crtc;
	struct drm_pending_vblank_event *event = crtc->state->event;

	if (!event)
		return;
	crtc->state->event = NULL;
	spin_lock_irq(&crtc->dev->event_lock);
	if (d->vsync && crtc->state->active && drm_crtc_vblank_get(crtc) == 0)
		drm_crtc_arm_vblank_event(crtc, event);
	else
		drm_crtc_send_vblank_event(crtc, event);
	spin_unlock_irq(&crtc->dev->event_lock);
}

static void x652_enable(struct drm_simple_display_pipe *pipe, struct drm_crtc_state *crtc,
			struct drm_plane_state *plane)
{
	struct x652 *d = to_x652(pipe->crtc.dev);

	mutex_lock(&d->power_lock);
	x652_panel_wake(d);
	mutex_unlock(&d->power_lock);
	if (plane->fb)
		x652_show(d, plane->fb);
	if (d->vsync)
		drm_crtc_vblank_on(&pipe->crtc);
	x652_blank(d, false);
	x652_send_event(pipe);
}

static void x652_disable(struct drm_simple_display_pipe *pipe)
{
	struct x652 *d = to_x652(pipe->crtc.dev);

	x652_blank(d, true);
	if (d->vsync)
		drm_crtc_vblank_off(&pipe->crtc);
	mutex_lock(&d->power_lock);
	x652_panel_off(d);
	mutex_unlock(&d->power_lock);
}

static void x652_update(struct drm_simple_display_pipe *pipe, struct drm_plane_state *old)
{
	struct drm_plane_state *plane = pipe->plane.state;

	if (plane->fb && plane->crtc && plane->crtc->state->active)
		x652_show(to_x652(pipe->crtc.dev), plane->fb);
	x652_send_event(pipe);
}

/*
 * A flip without an event cannot be waited for. TWRP 3.7 (Android 9 minui) flips
 * like that and flips again at once, which a nonblocking commit answers with
 * -EBUSY while the previous flip waits for its vblank (device run 16). Such flips
 * are blocking commits here: they wait for the previous flip and for the vblank.
 */
static int x652_page_flip(struct drm_crtc *crtc, struct drm_framebuffer *fb,
			  struct drm_pending_vblank_event *event, u32 flags,
			  struct drm_modeset_acquire_ctx *ctx)
{
	if (event)
		return drm_atomic_helper_page_flip(crtc, fb, event, flags, ctx);
	return drm_atomic_helper_update_plane(crtc->primary, crtc, fb, 0, 0, WIDTH, HEIGHT,
					      0, 0, WIDTH << 16, HEIGHT << 16, ctx);
}

/* The frame-done interrupt stays on; the vblank core decides whom to tell. */
static int x652_enable_vblank(struct drm_simple_display_pipe *pipe)
{
	return 0;
}

static void x652_disable_vblank(struct drm_simple_display_pipe *pipe)
{
}

static const struct drm_simple_display_pipe_funcs x652_pipe_funcs = {
	.check = x652_check,
	.enable = x652_enable,
	.disable = x652_disable,
	.update = x652_update,
	.enable_vblank = x652_enable_vblank,
	.disable_vblank = x652_disable_vblank,
};

static const struct drm_mode_config_funcs x652_mode_config_funcs = {
	.fb_create = drm_gem_fb_create,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

/* -------------------------------------------------------------------- probe */

static int x652_map(struct x652 *d, struct platform_device *pdev)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(blocks); i++) {
		struct resource *res = platform_get_resource_byname(pdev, IORESOURCE_MEM, blocks[i]);

		if (!res || resource_size(res) < SZ_4K)
			return dev_err_probe(&pdev->dev, -EINVAL, "no %s registers\n", blocks[i]);
		/* Not requested: the donor display nodes describe the same blocks. */
		d->regs[i] = devm_ioremap(&pdev->dev, res->start, resource_size(res));
		if (!d->regs[i])
			return -ENOMEM;
	}
	d->ovl = d->regs[1];
	d->ovl2l = d->regs[2];
	d->rdma = d->regs[3];
	d->mutex = d->regs[4];
	d->dsi = d->regs[5];
	d->pwm = d->regs[6];
	return 0;
}

static u32 x652_read(struct x652 *d, const char *block, unsigned int offset)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(blocks); i++)
		if (!strcmp(blocks[i], block))
			return readl(d->regs[i] + offset);
	return 0;
}

/* The /reserved-memory node LK adds for its video memory, if there is one. */
static bool x652_lk_reserved(struct device *dev, const struct resource *want)
{
	struct device_node *parent = of_find_node_by_path("/reserved-memory"), *child;
	struct resource res;
	bool found = false;

	for_each_available_child_of_node(parent, child) {
		if (of_address_to_resource(child, 0, &res))
			continue;
		if (res.start <= want->end && want->start <= res.end)
			dev_info(dev, "reserved %pOFn %pR%s\n", child, &res,
				 of_property_read_bool(child, "no-map") ? " no-map" : "");
		if (res.start == want->start && res.end == want->end &&
		    of_property_read_bool(child, "no-map"))
			found = true;
	}
	of_node_put(parent);
	return found;
}

/* Log LK's state, and say why the driver cannot take over, if it cannot. */
static const char *x652_lk_state(struct x652 *d, struct device *dev, size_t vram_size)
{
	u32 addr;
	int i;

	for (i = 0; i < ARRAY_SIZE(probe_regs); i++)
		dev_info(dev, "%s+0x%03x %s = 0x%08x\n", probe_regs[i].block, probe_regs[i].offset,
			 probe_regs[i].name, x652_read(d, probe_regs[i].block, probe_regs[i].offset));

	if (x652_read(d, "larb0", LARB_NON_SEC_CON_OVL0) & LARB_MMU_EN)
		return "OVL0 reads through the IOMMU";
	if (x652_read(d, "ovl0", OVL_ROI_SIZE) != (HEIGHT << 16 | WIDTH))
		return "OVL0 area is not 720x1600";
	if (!(x652_read(d, "ovl0", OVL_SRC_CON) & OVL_L3_EN))
		return "layer 3 is off";
	addr = x652_read(d, "ovl0", OVL_L3_ADDR);
	if (addr < d->vram || addr >= d->vram + vram_size)
		return "layer 3 is outside the video memory";
	return NULL;
}

static int x652_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct backlight_properties props = { .type = BACKLIGHT_RAW, .max_brightness = PWM_MAX };
	struct resource vram = { .flags = IORESOURCE_MEM };
	u64 range[2];
	struct clk_bulk_data *clks;
	const char *refuse;
	struct x652 *d;
	int ret;

	x652_driver_named = x652_driver;
	if (!strcmp(drm_name, "vkms"))
		x652_driver_named.name = "vkms";
	else if (strcmp(drm_name, x652_driver.name))
		dev_warn(dev, "drm_name \"%s\" not known, using %s\n", drm_name, x652_driver.name);
	d = devm_drm_dev_alloc(dev, &x652_driver_named, struct x652, drm);
	if (IS_ERR(d))
		return PTR_ERR(d);
	mutex_init(&d->lock);
	mutex_init(&d->power_lock);

	ret = x652_map(d, pdev);
	if (ret)
		return ret;
	ret = of_property_read_u64_array(dev->of_node, "x652,lk-video-memory", range, 2);
	if (ret || !range[1])
		return dev_err_probe(dev, ret ?: -EINVAL, "no x652,lk-video-memory\n");
	vram.start = range[0];
	vram.end = range[0] + range[1] - 1;
	d->vram = vram.start;
	d->panel_on = true;

	refuse = x652_lk_state(d, dev, resource_size(&vram));
	if (!refuse && !x652_lk_reserved(dev, &vram))
		refuse = "LK did not reserve its video memory";
	if (refuse) {
		dev_err(dev, "not taking over from LK: %s\n", refuse);
		return -ENODEV;
	}
	x652_power_probe(d, dev);

	/* Hold the display clocks before simpledrm lets go of them. */
	ret = devm_clk_bulk_get_all_enable(dev, &clks);
	if (ret < 0)
		return dev_err_probe(dev, ret, "clocks\n");

	/* OVL0 takes 32-bit physical addresses: no IOMMU between, nothing above 4 GiB. */
	if (device_iommu_mapped(dev))
		return dev_err_probe(dev, -EINVAL, "an IOMMU is attached; OVL0 reads physical addresses\n");
	ret = dma_coerce_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return dev_err_probe(dev, ret, "32-bit DMA mask\n");

	/*
	 * Vsync: frame done, abnormal and underflow (LK enables these and frame start).
	 * Used only if a frame-done interrupt arrives within 100 ms (60 Hz panel).
	 */
	spin_lock_init(&d->irq_lock);
	init_completion(&d->first_frame);
	ret = platform_get_irq_optional(pdev, 0);
	if (ret > 0) {
		writel(RDMA_FRAME_DONE | RDMA_ABNORMAL | RDMA_UNDERFLOW, d->rdma + RDMA_INT_ENABLE);
		ret = devm_request_irq(dev, ret, x652_irq, 0, "x652-display", d);
	}
	if (!ret && wait_for_completion_timeout(&d->first_frame, msecs_to_jiffies(100)))
		d->vsync = !drm_vblank_init(&d->drm, 1);
	dev_info(dev, "vsync %s (%d)\n", d->vsync ? "on" : "off, changes are written at once", ret);

	ret = aperture_remove_conflicting_devices(vram.start, resource_size(&vram), "x652-display");
	if (ret)
		return ret;

	props.brightness = FIELD_GET(PWM_DUTY, readl(d->pwm + PWM_CON_1));
	if (!(readl(d->pwm + PWM_EN) & 1))
		props.brightness = 0;
	d->bl = devm_backlight_device_register(dev, "x652-backlight", dev, d, &x652_backlight_ops,
					       &props);
	if (IS_ERR(d->bl))
		return PTR_ERR(d->bl);

	ret = drmm_mode_config_init(&d->drm);
	if (ret)
		return ret;
	/* Framebuffers may be larger than the panel (padded widths); the plane check limits scanout. */
	d->drm.mode_config.min_width = 1;
	d->drm.mode_config.min_height = 1;
	d->drm.mode_config.max_width = 8192;
	d->drm.mode_config.max_height = 8192;
	d->drm.mode_config.preferred_depth = 24;
	d->drm.mode_config.funcs = &x652_mode_config_funcs;

	ret = drm_connector_init(&d->drm, &d->connector, &x652_connector_funcs,
				 DRM_MODE_CONNECTOR_DSI);
	if (ret)
		return ret;
	drm_connector_helper_add(&d->connector, &x652_connector_helper);
	ret = drm_simple_display_pipe_init(&d->drm, &d->pipe, &x652_pipe_funcs, x652_formats,
					   ARRAY_SIZE(x652_formats), NULL, &d->connector);
	if (ret)
		return ret;
	d->crtc_funcs = *d->pipe.crtc.funcs;
	d->crtc_funcs.page_flip = x652_page_flip;
	d->pipe.crtc.funcs = &d->crtc_funcs;
	d->plane_helper = *d->pipe.plane.helper_private;
	d->plane_helper.atomic_check = x652_plane_atomic_check;
	drm_plane_helper_add(&d->pipe.plane, &d->plane_helper);
	drm_mode_config_reset(&d->drm);
	WRITE_ONCE(d->crtc_ready, d->vsync);

	platform_set_drvdata(pdev, d);
	ret = drm_dev_register(&d->drm, 0);
	if (ret)
		return ret;
	dev_info(dev, "took over from LK: DMA buffers, mode %dx%d@%d, backlight %d of %d, %lu frames so far\n",
		 WIDTH, HEIGHT, drm_mode_vrefresh(&x652_mode),
		 props.brightness, PWM_MAX, d->frames);
	return 0;
}

static void x652_remove(struct platform_device *pdev)
{
	struct x652 *d = platform_get_drvdata(pdev);

	drm_dev_unplug(&d->drm);
	drm_atomic_helper_shutdown(&d->drm);
}

static void x652_shutdown(struct platform_device *pdev)
{
	drm_atomic_helper_shutdown(&((struct x652 *)platform_get_drvdata(pdev))->drm);
}

static const struct of_device_id x652_of_match[] = {
	{ .compatible = "x652,display" },
	{ }
};
MODULE_DEVICE_TABLE(of, x652_of_match);

static struct platform_driver x652_platform_driver = {
	.probe = x652_probe,
	.remove = x652_remove,
	.shutdown = x652_shutdown,
	.driver = {
		.name = "x652-display",
		.of_match_table = x652_of_match,
	},
};
module_platform_driver(x652_platform_driver);

MODULE_DESCRIPTION("X652 display on the path LK leaves running");
MODULE_LICENSE("GPL");
