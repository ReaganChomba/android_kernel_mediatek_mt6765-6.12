// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 display: takes over the display path LK leaves running.
 *
 * LK turns the display IOMMU off ("ddp path m4u off"), drives the panel in DSI video
 * mode and scans out OVL0 layer 3 from its video memory, which it also reserves for
 * the kernel (reserved-memory "mblock-*-framebuffer", 0x7ef40000, 0xfb0000). This
 * driver keeps all of that and changes only layer 3: address, format and pitch, so it
 * can offer RGB565 as well as XRGB8888 (TWRP needs RGB565). Buffers are fixed slots in
 * the same video memory, so they are contiguous and below 4 GiB. The backlight is the
 * display PWM, written the way LK writes it.
 *
 * First it logs the registers it builds on, and it takes over only if they show the
 * state described above and LK's reservation of its video memory (no-map, exactly the
 * range in x652,lk-video-memory) is in /reserved-memory. Otherwise simpledrm stays.
 *
 * Vsync: layer changes are written in the RDMA0 "frame done" interrupt, in the
 * vertical blanking before the next frame, and page-flip events are sent there. If
 * that interrupt does not arrive at probe, changes are written at once as before.
 *
 * Panel sleep: when the output is turned off the backlight goes off and the panel gets
 * DCS display off (0x28) and sleep in (0x10); when it is turned on again, sleep out
 * (0x11) and display on (0x29), with the waits of the 4.9 panel driver (20 and 120 ms
 * after 0x28 and 0x10; 0x29 at least 120 ms after 0x11). The commands are short DCS
 * packets sent in video mode through the DSI "VM command" registers, the way 4.9 sends
 * its 0x29 after resume (ddp_dsi.c DSI_set_cmdq_V2 and DSI_EnableVM_CMD, waiting for
 * VM_CMD_DONE as its cmdq variant does). Unlike 4.9 the video stream, the DSI clocks,
 * the LCD bias and the panel/touch reset stay as they are, so the panel keeps its
 * registers and the touch firmware stays loaded; 4.9 instead stops video, powers the
 * panel down and resends its init table.
 *
 * Off by default (panel_sleep=1 turns it on): in device run 18 every wake left two thin
 * black columns with flickering edges at the left of the picture, the same after each
 * wake, until the next boot. 4.9 never wakes the panel this way; the 4.9 path (power
 * off, init table, sleep out in command mode) is not implemented yet. With it off the
 * output off/on only switches the backlight, as in run 17, where TWRP looked right.
 *
 * Not included yet: full panel power-off, more than one layer.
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
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#include <drm/drm_atomic_helper.h>
#include <drm/drm_connector.h>
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_managed.h>
#include <drm/drm_modes.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_simple_kms_helper.h>
#include <drm/drm_vblank.h>

#define WIDTH		720
#define HEIGHT		1600

/* larb0 */
#define LARB_NON_SEC_CON_OVL0	0x380
#define LARB_MMU_EN		BIT(0)
/* OVL0 */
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
/* DSI0 (4.9 ddp_reg_dsi.h; data IDs ddp_dsi.h) */
#define DSI_START		0x000
#define DSI_VM_CMD_START	BIT(16)
#define DSI_INTSTA		0x00c
#define DSI_VM_CMD_DONE		BIT(5)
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
	{ "ovl0", 0x00c, "EN" },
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
	{ "ovl0_2l", 0x00c, "EN" },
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
	struct backlight_device *bl;
	void __iomem *regs[ARRAY_SIZE(blocks)];
	void __iomem *ovl, *pwm, *rdma, *dsi;
	bool panel_on;		/* the panel as LK left it: on */
	/* vsync */
	spinlock_t irq_lock;	/* pending layer */
	bool vsync, pending, crtc_ready;
	u32 pend_con, pend_pitch, pend_addr;
	unsigned long frames, underflows, abnormal;
	struct completion first_frame;
	phys_addr_t vram;
	void *vram_map;
	size_t slot_size;
	unsigned int slots;
	unsigned long used;
	struct mutex lock;	/* slots, backlight */
	bool blanked;
};

struct x652_bo {
	struct drm_gem_object base;
	unsigned int slot;
	phys_addr_t paddr;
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

	mutex_lock(&d->lock);
	clear_bit(bo->slot, &d->used);
	mutex_unlock(&d->lock);
	drm_gem_object_release(obj);
	kfree(bo);
}

static int x652_bo_mmap(struct drm_gem_object *obj, struct vm_area_struct *vma)
{
	struct x652_bo *bo = to_bo(obj);
	unsigned long first = vma->vm_pgoff - drm_vma_node_start(&obj->vma_node);
	unsigned long size = vma->vm_end - vma->vm_start;

	if ((first << PAGE_SHIFT) + size > obj->size)
		return -EINVAL;
	vm_flags_set(vma, VM_PFNMAP | VM_IO | VM_DONTEXPAND | VM_DONTDUMP);
	vma->vm_page_prot = pgprot_writecombine(vm_get_page_prot(vma->vm_flags));
	return remap_pfn_range(vma, vma->vm_start, (bo->paddr >> PAGE_SHIFT) + first, size,
			       vma->vm_page_prot);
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

static int x652_dumb_create(struct drm_file *file, struct drm_device *drm,
			    struct drm_mode_create_dumb *args)
{
	struct x652 *d = to_x652(drm);
	unsigned int cpp = DIV_ROUND_UP(args->bpp, 8), slot;
	struct x652_bo *bo;
	size_t size;
	int ret;

	if ((cpp != 2 && cpp != 4) || !args->width || args->width > WIDTH ||
	    !args->height || args->height > HEIGHT)
		return -EINVAL;
	args->pitch = ALIGN(args->width * cpp, 32);
	size = PAGE_ALIGN((size_t)args->pitch * args->height);
	if (size > d->slot_size)
		return -EINVAL;

	mutex_lock(&d->lock);
	slot = find_first_zero_bit(&d->used, d->slots);
	if (slot < d->slots)
		set_bit(slot, &d->used);
	mutex_unlock(&d->lock);
	if (slot >= d->slots)
		return -ENOMEM;

	bo = kzalloc(sizeof(*bo), GFP_KERNEL);
	if (!bo) {
		clear_bit(slot, &d->used);
		return -ENOMEM;
	}
	bo->slot = slot;
	bo->paddr = d->vram + (phys_addr_t)slot * d->slot_size;
	bo->base.funcs = &x652_bo_funcs;
	drm_gem_private_object_init(drm, &bo->base, size);
	ret = drm_gem_create_mmap_offset(&bo->base);
	if (!ret) {
		memset(d->vram_map + (size_t)slot * d->slot_size, 0, size);
		args->size = size;
		ret = drm_gem_handle_create(file, &bo->base, &args->handle);
	}
	drm_gem_object_put(&bo->base);	/* the handle holds it, or it is freed */
	return ret;
}

DEFINE_DRM_GEM_FOPS(x652_fops);

static const struct drm_driver x652_driver = {
	.driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC,
	.fops = &x652_fops,
	.dumb_create = x652_dumb_create,
	.name = "x652-display",
	.desc = "X652 display on the path LK leaves running",
	.date = "20261222",
	.major = 1,
};

/* ---------------------------------------------------------------- backlight */

/* LK's order (its log): duty, enable, then commit 1 and 0. */
static void x652_backlight_apply(struct x652 *d)
{
	unsigned int level = d->blanked ? 0 : d->bl->props.brightness;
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

/* -------------------------------------------------------------- panel sleep */

static bool panel_sleep;
module_param(panel_sleep, bool, 0644);
MODULE_PARM_DESC(panel_sleep, "Put the panel to sleep (DCS 0x28/0x10) when the output is off (leaves artefacts, run 18)");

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

/* 4.9 lcm suspend_setting: 0x28, 20 ms, 0x10, 120 ms. */
static void x652_panel_sleep(struct x652 *d)
{
	ktime_t t0 = ktime_get();

	if (!panel_sleep || !d->panel_on)
		return;
	if (x652_dcs(d, 0x28, -1))
		return;
	msleep(20);
	if (x652_dcs(d, 0x10, -1))
		return;
	msleep(120);
	d->panel_on = false;
	dev_info(d->drm.dev, "panel asleep (%lld ms)\n", ktime_ms_delta(ktime_get(), t0));
}

/* Sleep out, then display on at least 120 ms later (4.9 lcm_display_on), then 20 ms. */
static void x652_panel_wake(struct x652 *d)
{
	ktime_t t0 = ktime_get();

	if (d->panel_on)
		return;
	if (x652_dcs(d, 0x11, -1))
		return;
	msleep(120);
	if (x652_dcs(d, 0x29, -1))
		return;
	msleep(20);
	d->panel_on = true;
	dev_info(d->drm.dev, "panel awake (%lld ms)\n", ktime_ms_delta(ktime_get(), t0));
}

/* ------------------------------------------------------------------- output */

static const u32 x652_formats[] = { DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888,
				     DRM_FORMAT_XBGR8888, DRM_FORMAT_ABGR8888, DRM_FORMAT_RGB565 };

/* Size in mm: 4.9 lcm ft8006p_hdp_dsi_vdo_tm_tm_x652 physical_width/height. */
static const struct drm_display_mode x652_mode = {
	DRM_SIMPLE_MODE(WIDTH, HEIGHT, 68, 151),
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
	if (fb->width != WIDTH || fb->height != HEIGHT || plane->src_x || plane->src_y ||
	    fb->pitches[0] > PITCH_SRC || fb->offsets[0] + (size_t)fb->pitches[0] * HEIGHT >
	    fb->obj[0]->size)
		return -EINVAL;
	return 0;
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

	x652_panel_wake(d);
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
	x652_panel_sleep(d);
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
	d->rdma = d->regs[3];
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

	d = devm_drm_dev_alloc(dev, &x652_driver, struct x652, drm);
	if (IS_ERR(d))
		return PTR_ERR(d);
	mutex_init(&d->lock);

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

	/* Hold the display clocks before simpledrm lets go of them. */
	ret = devm_clk_bulk_get_all_enable(dev, &clks);
	if (ret < 0)
		return dev_err_probe(dev, ret, "clocks\n");

	d->vram_map = devm_memremap(dev, vram.start, resource_size(&vram), MEMREMAP_WC);
	if (IS_ERR(d->vram_map))
		return PTR_ERR(d->vram_map);
	d->slot_size = PAGE_ALIGN((size_t)WIDTH * 4 * HEIGHT);
	d->slots = min_t(size_t, resource_size(&vram) / d->slot_size, BITS_PER_LONG);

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
	d->drm.mode_config.min_width = d->drm.mode_config.max_width = WIDTH;
	d->drm.mode_config.min_height = d->drm.mode_config.max_height = HEIGHT;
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
	drm_mode_config_reset(&d->drm);
	WRITE_ONCE(d->crtc_ready, d->vsync);

	platform_set_drvdata(pdev, d);
	ret = drm_dev_register(&d->drm, 0);
	if (ret)
		return ret;
	dev_info(dev, "took over from LK: %u buffers of %zu KiB, backlight %d of %d, %lu frames so far\n",
		 d->slots, d->slot_size >> 10, props.brightness, PWM_MAX, d->frames);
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
