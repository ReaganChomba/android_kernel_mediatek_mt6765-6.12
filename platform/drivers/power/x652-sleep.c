// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652 system suspend ("mem", deep sleep) for MT6765, after the 4.9 SPM suspend path.
 *
 * 6.12 has no MediaTek sleep driver. Without suspend_ops, "mem" means s2idle, and s2idle
 * would put the CPUs in the deepest PSCI state (0x01010005) with nothing told to the SPM
 * or SSPM. This module registers suspend_ops (valid for PM_SUSPEND_MEM only) so "mem" is
 * PM_SUSPEND_MEM and comes here. What enter() does is chosen by the "mode" parameter:
 *
 *   0  off (default): begin() refuses, so a suspend attempt fails before any device is
 *      suspended. Load-time work is read-only: SSPM mailbox tag check, SPM firmware
 *      status SMC, cpuidle state check. Nothing is written.
 *   1  WFI only: devices, interrupts and syscore are suspended as usual, the boot CPU
 *      runs one WFI and returns. No SMC, no SPM. Tests the Linux side (device suspend
 *      and resume, wake interrupts, display/touch resume) with no firmware involved.
 *   2  4.9 SPM suspend, step for step (4.9 references below are under
 *      drivers/misc/mediatek/base/power/spm/mt6765 unless named otherwise):
 *        PM_SUSPEND_PREPARE: SSPM SPM_SUSPEND_PREPARE        (mtk_spm.c:189-215)
 *        enter: firmware status >= 1                         (common/mtk_sleep.c:208-213)
 *               wake_src = GET_PWR_CTRL_ARGS(SUSPEND, WAKE_SRC) (mtk_spm_suspend.c:332-333)
 *               flags 0x80098 / flags1 0, timer sec * 32768   (mtk_spm_suspend.c:73-86,
 *                                                              335-347)
 *               SPM_ARGS(PCM_WDT, 1, 30)                       (mtk_spm_suspend.c:349)
 *               GIC: save, mask every SPI, unmask SPM + edge   (mtk_spm_irq.c:158-171,
 *                    wake interrupts                            ext_gic/mtk-gic-v3-extend.c:174-255)
 *               SSPM SPM_SUSPEND                               (mtk_spm_suspend_process.c
 *                                                              spm_suspend_pre_process)
 *               SUSPEND_ARGS(flags, flags1, timer, resource)   (mtk_spm_suspend.c:124-145)
 *               cpu_pm_enter + PSCI CPU_SUSPEND(0x01010005)    (mtk_spm_suspend.c:102-106,
 *                    through the PSCI cpuidle "suspend" state    cpuidle_v3/mtk_cpuidle.c:262-302)
 *               wake status registers                          (mtk_spm_internal.c:129-162)
 *               SSPM SPM_RESUME                                (spm_suspend_post_process)
 *               edge interrupt replay from SPM_SW_RSV_0       (mtk_spm_irq.c:129-145)
 *               GIC restore, SPM_ARGS(PCM_WDT, 0, 0)          (mtk_spm_irq.c:173-184,
 *                                                              mtk_spm_suspend.c:415-420)
 *        PM_POST_SUSPEND: SSPM SPM_POST_SUSPEND              (mtk_spm.c:216-225)
 *      Mode 2 needs the SPM firmware index (SPM_ARGS(SPMFW_IDX), mtk_spm.c:307,
 *      mtk_spm_dram.c:164-204): from /emi emi_info,dram_type when the boot loader
 *      writes it (LPDDR3 = 2), else the spmfw_idx parameter. The X652 4.9 boot log has
 *      "spm_dram_type_check(175) __spmfw_idx 0x2" (LPDDR3 1866).
 *
 * The CPU enters PSCI CPU_SUSPEND through the PSCI cpuidle driver's own enter callback
 * for its "suspend" state: cpu_pm_enter(), cpu_suspend(0x01010005), cpu_pm_exit(), which
 * is what 4.9 mtk_enter_idle_state(MTK_SUSPEND_MODE) does with arm_cpuidle_suspend().
 * cpu_suspend() and psci_cpu_suspend_enter() are not exported by the GKI kernel.
 *
 * SSPM IPI (4.9 sspm/sspm_mbox.c, sspm_ipi_mbox.c, mt6765/sspm_ipi_define.h): polling
 * only, mailbox 1, pin SPM_SUSPEND (IPI 6, slot 2, 8 words, IN/OUT_IRQ bit 1), one word
 * of return data. 4.9 does BUG_ON on a timeout; here a timeout fails the suspend.
 *
 * Not done (differences from 4.9, see SUSPEND.md): no SYS_CIRQ (edge interrupts other
 * than keypad and MD1 WDT that arrive during sleep are lost), no SSPM PLT_INIT (logger
 * and timesync memory), no MCDI pause (no MCDI on 6.12), no RGU SPM-WDT request, no SCP
 * resource request (resource_usage 0, the 4.9 value while SCP runs at its low clock).
 */
#include <linux/arm-smccc.h>
#include <linux/cpu_pm.h>
#include <linux/cpuidle.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>
#include <linux/spinlock.h>
#include <linux/suspend.h>

/* include/mt-plat/mtk_secure_api.h:29,64-98 (arm64: | 0x40000000) */
#define SIP_SPM_SUSPEND_ARGS		0xc2000220
#define SIP_SPM_FIRMWARE_STATUS		0xc2000221
#define SIP_SPM_IRQ0_HANDLER		0xc2000222
#define SIP_SPM_ARGS			0xc200022a
#define SIP_SPM_GET_PWR_CTRL_ARGS	0xc200022b

/* mtk_spm_internal.h:86-97 SPM_ARGS sub-commands */
#define SPM_ARGS_SPMFW_IDX		0
#define SPM_ARGS_PCM_WDT		8

/* mtk_spm_internal.h:100-123 commands shared by kernel, SSPM and ATF */
#define SPM_SUSPEND			0
#define SPM_RESUME			1
#define SPM_SUSPEND_PREPARE		8
#define SPM_POST_SUSPEND		9
#define SPM_PWR_CTRL_SUSPEND		17
#define PW_WAKE_SRC			12	/* pwr_ctrl.h pwr_ctrl_enum */

/* sleep_def.h:25-41, mtk_spm_suspend.c:73-86 */
#define SPM_FLAG_DIS_VCORE_DVS		BIT(3)
#define SPM_FLAG_DIS_VCORE_DFS		BIT(4)
#define SPM_FLAG_DIS_ATF_ABORT		BIT(7)
#define SPM_FLAG_SUSPEND_OPTION		BIT(19)
#define SUSPEND_PCM_FLAGS	(SPM_FLAG_DIS_VCORE_DVS | SPM_FLAG_DIS_VCORE_DFS | \
				 SPM_FLAG_DIS_ATF_ABORT | SPM_FLAG_SUSPEND_OPTION)
#define SUSPEND_PCM_FLAGS1	0	/* big buck not SPM-controlled: mtk_spm_internal.c:321-335 */
#define PCM_WDT_SEC		30	/* mtk_spm_internal.h:60 */
#define PCM_TIMER_MAX		(0xffffffffU - PCM_WDT_SEC * 32768U)	/* mtk_spm_internal.h:62 */
#define WAKE_PERIOD_MAX		(36 * 3600)	/* mtk_spm_internal.c:315-316 */

/* mtk_spm_reg.h, SPM_BASE offsets */
#define PCM_REG_DATA_INI	0x028
#define PCM_REG13_DATA		0x134
#define PCM_REG12_EXT_DATA	0x144
#define SPM_IRQ_STA		0x158
#define SPM_WAKEUP_STA		0x15c
#define SPM_WAKEUP_EXT_STA	0x160
#define SUBSYS_IDLE_STA		0x170
#define SRC_REQ_STA		0x17c
#define SPM_BSI_D0_SR		0x41c	/* backup of SPM_WAKEUP_MISC */
#define SPM_BSI_D1_SR		0x420	/* backup of PCM_TIMER_OUT */
#define SPM_BSI_D2_SR		0x424	/* PCM_EVENT_REG_STA */
#define SPM_SW_FLAG		0x600
#define SPM_SW_DEBUG		0x604
#define SPM_SW_RSV_0		0x608	/* backup of PCM_REG12_DATA */
#define WDT_LATCH_SPARE0_FIX	0x780

/* sleep_def.h wake sources used here (mtk_spm_irq_edge.h) */
#define WAKE_SRC_R12_PCM_TIMER	BIT(0)
#define WAKE_SRC_R12_KP_IRQ_B	BIT(2)
#define WAKE_SRC_R12_MD1_WDT_B	BIT(25)

/* SSPM mailboxes: sspm_mbox.c:20-24, sspm_ipi_mbox_layout.h, sspm_ipi_define.h */
#define MBOX_IN_IRQ		0x0
#define MBOX_OUT_IRQ		0x4
#define MBOX_COUNT		3	/* mbox 0, 1 send; mbox 2 receive; mbox 3 unused */
#define IPI_SPM_SUSPEND		6	/* send pin index */
#define IPI_MBOX		1
#define IPI_SLOT		2	/* PINS_OFFSET_SPM_SUSPEND */
#define IPI_WORDS		8	/* PINS_SIZE_SPM_SUSPEND == SPM_D_LEN (mtk_sspm.c) */
#define IPI_IRQ_BIT		(IPI_SPM_SUSPEND - 5)	/* pin - mbox_table[1].start */
#define IPI_RETRIES		2000000	/* sspm_ipi_mbox.c:715, udelay(1) each */

/* GICv3 distributor (ext_gic/mtk-gic-v3-extend.c:174-255: SPIs 32..415) */
#define GICD_ISENABLER		0x100
#define GICD_ICENABLER		0x180
#define GIC_SPI_WORDS		12

struct pin {
	u8 mbox, slot, size;
};

/* sspm_ipi_define.h:21-63 send_pintable / recv_pintable, in pin order */
static const struct pin send_pins[] = {
	{ 0, 0, 3 }, { 0, 3, 4 }, { 0, 7, 4 }, { 0, 11, 4 }, { 0, 15, 9 },	/* 0-4 */
	{ 1, 0, 2 }, { 1, 2, 8 }, { 1, 10, 5 }, { 1, 15, 7 }, { 1, 22, 4 }, { 1, 26, 4 },
};
static const struct pin recv_pins[] = {
	{ 2, 0, 3 }, { 2, 3, 4 }, { 2, 7, 4 }, { 2, 11, 4 },
};

/* mtk_spm_internal.c:25-58 */
static const char *const wakesrc_str[32] = {
	"PCM_TIMER", "SSPM_WDT_EVENT_B", "KP_IRQ_B", "APWDT_EVENT_B", "APXGPT1_EVENT_B",
	"CONN2AP_SPM_WAKEUP_B", "EINT_EVENT_B", "CONN_WDT_IRQ_B", "CCIF0_EVENT_B",
	"LOWBATTERY_IRQ_B", "SSPM_SPM_IRQ_B", "SCP_IPC_MD2SPM_B", "SCP_WDT_EVENT_B",
	"PCM_WDT_WAKEUP_B", "USB_CDSC_B", "USB_POWERDWN_B", "SYS_TIMER_EVENT_B",
	"EINT_EVENT_SECURE_B", "CCIF1_EVENT_B", "UART0_IRQ_B", "AFE_IRQ_MCU_B",
	"THERM_CTRL_EVENT_B", "SYS_CIRQ_IRQ_B", "MD2AP_PEER_EVENT_B", "CSYSPWREQ_B",
	"MD1_WDT_B", "CLDMA_EVENT_B", "SEJ_WDT_GPT_B", "ALL_SSPM_WAKEUP_B", "CPU_IRQ_B",
	"CPU_WFI_AND_B", "MCUSYS_IDLE_TO_EMI_ALL_B",
};

/* mtk_spm_irq_edge.h: node, interrupt index, R12 bit (0: only unmasked) */
static const struct {
	const char *compatible;
	int index;
	u32 wakesrc;
} edge_list[] = {
	{ "mediatek,infracfg_ao", 0, 0 },
	{ "mediatek,kp", 0, WAKE_SRC_R12_KP_IRQ_B },
	{ "mediatek,mdcldma", 3, WAKE_SRC_R12_MD1_WDT_B },
};

struct wake_status {
	u32 assert_pc, r12, r12_ext, raw_sta, raw_ext_sta, wake_misc, timer_out, r13;
	u32 idle_sta, req_sta, debug_flag, debug_flag1, event_reg, isr, sw_flag;
};

static struct x652_sleep {
	struct device *dev;
	void __iomem *spm;
	void __iomem *gicd;
	void __iomem *mbox_base[MBOX_COUNT];
	void __iomem *mbox_ctrl[MBOX_COUNT];
	int tag_check;			/* 0 ok, < 0 failed or not run */
	long fw_status;			/* SMC FIRMWARE_STATUS at the last check */
	int idle_index;			/* PSCI cpuidle "suspend" state, or < 0 */
	int spm_irq;			/* virq of the sleep node, requested in mode 2 */
	unsigned int spm_hwirq;		/* GIC INTID */
	int edge_irq[ARRAY_SIZE(edge_list)];
	unsigned int edge_hwirq[ARRAY_SIZE(edge_list)];
	int dt_spmfw_idx;		/* from /emi, or -1 */
	bool spmfw_sent;
	bool spm_irq_requested;
	bool prepared;			/* SSPM SPM_SUSPEND_PREPARE acked */
	u32 gic_saved[GIC_SPI_WORDS];
	struct wake_status last;
	u32 last_wake_src;
	int last_ret;
	unsigned int count, fails;
	spinlock_t lock;
} *slp;

static DEFINE_MUTEX(mode_lock);
static int mode;
static int spmfw_idx = -1;
module_param(spmfw_idx, int, 0644);
MODULE_PARM_DESC(spmfw_idx, "SPM firmware index if /emi has no dram type: 0 LP4X-3733, 1 LP4X-3200, 2 LP3-1866 (X652 4.9 log: 2)");
static unsigned int wake_period = 4800;
module_param(wake_period, uint, 0644);
MODULE_PARM_DESC(wake_period, "SPM timer wake-up in s (4.9 X652 get_dynamic_period(): 4800); 0: none");
static unsigned int scp_resource;
module_param(scp_resource, uint, 0644);
MODULE_PARM_DESC(scp_resource, "SUSPEND_ARGS resource_usage (4.9: SCP requests, 0 at its low clock)");

static long sip(u32 fid, unsigned long a0, unsigned long a1, unsigned long a2, unsigned long a3)
{
	struct arm_smccc_res res;

	/* 4.9 mt_secure_call(): x0 = id, x1..x4 = arguments, result in x0 */
	arm_smccc_smc(fid, a0, a1, a2, a3, 0, 0, 0, &res);
	return (long)res.a0;
}

/* ---- SSPM mailbox (read-only probe, polling IPI) ---- */

static int sspm_tag_check(struct x652_sleep *s, char *why, size_t len)
{
	int i, k, ok_pins = 0, ipi_pin_ok = 1;

	for (i = 0; i < ARRAY_SIZE(send_pins) + ARRAY_SIZE(recv_pins); i++) {
		bool send = i < ARRAY_SIZE(send_pins);
		const struct pin *p = send ? &send_pins[i] : &recv_pins[i - ARRAY_SIZE(send_pins)];
		int j = send ? i : i - ARRAY_SIZE(send_pins);
		/* check_table_tag(): 'M' | mode (1 send, 2 receive) | pin | size */
		u32 want = ('M' << 24) | ((send ? 1 : 2) << 16) | (j << 8) | p->size;
		bool match = true;

		for (k = 0; k < p->size; k++)
			if (readl(s->mbox_base[p->mbox] + 4 * (p->slot + k)) != want)
				match = false;
		if (send && j == IPI_SPM_SUSPEND) {
			/* overwritten by our own data once this module has sent an IPI */
			ipi_pin_ok = match;
			continue;
		}
		if (!match) {
			snprintf(why, len, "mbox %d pin %d slot %d: %#x, want %#x", p->mbox, j,
				 p->slot, readl(s->mbox_base[p->mbox] + 4 * p->slot), want);
			return -ENODEV;
		}
		ok_pins++;
	}
	snprintf(why, len, "%d pins tagged, SPM_SUSPEND pin %s", ok_pins,
		 ipi_pin_ok ? "tagged" : "already used");
	return 0;
}

/* sspm_mbox_send + sspm_mbox_polling, IPI_OPT_POLLING; caller serialises */
static int sspm_command(struct x652_sleep *s, u32 cmd, u32 *ack)
{
	void __iomem *base = s->mbox_base[IPI_MBOX] + 4 * IPI_SLOT;
	void __iomem *ctrl = s->mbox_ctrl[IPI_MBOX];
	u32 bit = BIT(IPI_IRQ_BIT);
	int i;

	if (s->tag_check)
		return -ENODEV;
	if (readl(ctrl + MBOX_OUT_IRQ) & bit)
		return -EBUSY;			/* "out_irq is not clear" */
	/* struct spm_data: cmd, then 7 words; timestamps 0 (no SSPM_TIMESYNC), spm_opt 0 */
	writel(cmd, base);
	for (i = 1; i < IPI_WORDS; i++)
		writel(0, base + 4 * i);
	writel(bit, ctrl + MBOX_IN_IRQ);
	for (i = 0; i < IPI_RETRIES; i++) {
		if (readl(ctrl + MBOX_OUT_IRQ) & bit) {
			writel(bit, ctrl + MBOX_OUT_IRQ);
			*ack = readl(base);
			return (int)*ack < 0 ? -EIO : 0;
		}
		udelay(1);
	}
	return -ETIMEDOUT;
}

/* ---- SPM ---- */

static int dram_spmfw_idx(void)
{
	struct device_node *np = of_find_node_by_path("/emi");
	u32 type;

	/* emi_ctrl_v1.c:213-228 (dram_type & 0xf); mtk_spm_dram.c:164-176 */
	if (!np)
		return -1;
	if (of_property_read_u32(np, "emi_info,dram_type", &type)) {
		of_node_put(np);
		return -1;
	}
	of_node_put(np);
	type &= 0xf;
	if (type == 1)
		return 2;	/* TYPE_LPDDR3: SPMFW_LP3_1CH_1866 (the only LP3 firmware) */
	return -2;		/* LPDDR4/4X: index needs the DRAM rate; use spmfw_idx */
}

static int fw_index(struct x652_sleep *s)
{
	if (s->dt_spmfw_idx >= 0)
		return s->dt_spmfw_idx;
	return spmfw_idx >= 0 && spmfw_idx <= 2 ? spmfw_idx : -1;
}

static void read_wake_status(struct x652_sleep *s, struct wake_status *w)
{
	void __iomem *b = s->spm;

	w->assert_pc = readl(b + PCM_REG_DATA_INI);
	w->r12 = readl(b + SPM_SW_RSV_0);
	w->r12_ext = readl(b + PCM_REG12_EXT_DATA);
	w->raw_sta = readl(b + SPM_WAKEUP_STA);
	w->raw_ext_sta = readl(b + SPM_WAKEUP_EXT_STA);
	w->wake_misc = readl(b + SPM_BSI_D0_SR);
	w->timer_out = readl(b + SPM_BSI_D1_SR);
	w->r13 = readl(b + PCM_REG13_DATA);
	w->idle_sta = readl(b + SUBSYS_IDLE_STA);
	w->req_sta = readl(b + SRC_REQ_STA);
	w->debug_flag = readl(b + SPM_SW_DEBUG);
	w->debug_flag1 = readl(b + WDT_LATCH_SPARE0_FIX);
	w->event_reg = readl(b + SPM_BSI_D2_SR);
	w->isr = readl(b + SPM_IRQ_STA);
	w->sw_flag = readl(b + SPM_SW_FLAG);
}

static size_t wake_names(u32 r12, char *buf, size_t len)
{
	size_t n = 0;
	int i;

	buf[0] = '\0';
	for (i = 0; i < 32; i++)
		if (r12 & BIT(i))
			n += scnprintf(buf + n, len - n, " %s", wakesrc_str[i]);
	return n;
}

/* 4.9 mtk_spm_irq.c spm_irq0_handler: acknowledge through ATF */
static irqreturn_t spm_irq0(int irq, void *data)
{
	struct x652_sleep *s = data;
	unsigned long flags;
	u32 isr;

	spin_lock_irqsave(&s->lock, flags);
	isr = readl(s->spm + SPM_IRQ_STA);
	sip(SIP_SPM_IRQ0_HANDLER, isr, 0, 0, 0);
	spin_unlock_irqrestore(&s->lock, flags);
	dev_info_ratelimited(s->dev, "SPM IRQ0 %#x\n", isr);
	return IRQ_HANDLED;
}

static void gic_mask_for_sleep(struct x652_sleep *s)
{
	int i;

	for (i = 0; i < GIC_SPI_WORDS; i++) {
		s->gic_saved[i] = readl(s->gicd + GICD_ISENABLER + 4 * (i + 1));
		writel(~0U, s->gicd + GICD_ICENABLER + 4 * (i + 1));
	}
	mb();
	/* mt_irq_unmask_for_sleep_ex(): the SPM interrupt and the edge wake interrupts */
	writel(BIT(s->spm_hwirq % 32), s->gicd + GICD_ISENABLER + 4 * (s->spm_hwirq / 32));
	for (i = 0; i < ARRAY_SIZE(edge_list); i++)
		if (s->edge_hwirq[i] >= 32)
			writel(BIT(s->edge_hwirq[i] % 32),
			       s->gicd + GICD_ISENABLER + 4 * (s->edge_hwirq[i] / 32));
	mb();
}

static void gic_restore(struct x652_sleep *s)
{
	int i;

	/* 4.9 only sets the saved bits again; also clear the ones enabled for sleep */
	for (i = 0; i < GIC_SPI_WORDS; i++) {
		u32 now = readl(s->gicd + GICD_ISENABLER + 4 * (i + 1));

		writel(now & ~s->gic_saved[i], s->gicd + GICD_ICENABLER + 4 * (i + 1));
		writel(s->gic_saved[i], s->gicd + GICD_ISENABLER + 4 * (i + 1));
	}
	mb();
}

static int idle_enter(struct x652_sleep *s)
{
	struct cpuidle_driver *drv = cpuidle_get_driver();
	int idx = s->idle_index;

	if (!drv || idx <= 0 || idx >= drv->state_count || !drv->states[idx].enter ||
	    strcmp(drv->states[idx].name, "suspend"))
		return -ENODEV;
	/* psci_enter_idle_state(): cpu_pm_enter, cpu_suspend(0x01010005), cpu_pm_exit */
	return drv->states[idx].enter(NULL, drv, idx) == idx ? 0 : -EIO;
}

static int spm_suspend(struct x652_sleep *s)
{
	struct wake_status w;
	u32 timer, ack = 0, wake_src;
	unsigned int sec = min(wake_period, (unsigned int)WAKE_PERIOD_MAX);
	char names[160];
	int ret, i;

	s->fw_status = sip(SIP_SPM_FIRMWARE_STATUS, 0, 0, 0, 0);
	if (s->fw_status < 1) {		/* -1 not init, 0 not loaded, 1 loaded, 2 kicked */
		dev_err(s->dev, "SPM firmware is not ready (%ld)\n", s->fw_status);
		return -EPERM;
	}
	wake_src = sip(SIP_SPM_GET_PWR_CTRL_ARGS, SPM_PWR_CTRL_SUSPEND, PW_WAKE_SRC, 0, 0);
	timer = sec ? sec * 32768U : PCM_TIMER_MAX;	/* __spm_get_pcm_timer_val() */
	sip(SIP_SPM_ARGS, SPM_ARGS_PCM_WDT, 1, PCM_WDT_SEC, 0);

	spin_lock(&s->lock);
	gic_mask_for_sleep(s);
	pr_info("[SPM] sec = %u, wakesrc = 0x%x (1)(1)\n", sec, wake_src);
	ret = sspm_command(s, SPM_SUSPEND, &ack);
	if (ret) {
		dev_err(s->dev, "SSPM SPM_SUSPEND: %d (ack %#x); not sleeping\n", ret, ack);
		gic_restore(s);
		spin_unlock(&s->lock);
		sip(SIP_SPM_ARGS, SPM_ARGS_PCM_WDT, 0, 0, 0);
		return ret;
	}
	sip(SIP_SPM_SUSPEND_ARGS, SUSPEND_PCM_FLAGS, SUSPEND_PCM_FLAGS1, timer, scp_resource);

	ret = idle_enter(s);

	read_wake_status(s, &w);
	i = sspm_command(s, SPM_RESUME, &ack);
	if (i)
		dev_err(s->dev, "SSPM SPM_RESUME: %d (ack %#x)\n", i, ack);
	/* cpu_pm_callback_wakeup_src_restore(): edge interrupts that woke the SPM */
	for (i = 0; i < ARRAY_SIZE(edge_list); i++)
		if (edge_list[i].wakesrc && (w.r12 & edge_list[i].wakesrc) && s->edge_irq[i] > 0)
			irq_set_irqchip_state(s->edge_irq[i], IRQCHIP_STATE_PENDING, true);
	gic_restore(s);
	s->last = w;
	s->last_wake_src = wake_src;
	spin_unlock(&s->lock);
	sip(SIP_SPM_ARGS, SPM_ARGS_PCM_WDT, 0, 0, 0);

	wake_names(w.r12, names, sizeof(names));
	if (w.assert_pc)
		pr_info("[SPM] PCM ASSERT AT 0x%x (suspend), r13 = 0x%x, debug_flag = 0x%x 0x%x\n",
			w.assert_pc, w.r13, w.debug_flag, w.debug_flag1);
	pr_info("[SPM] suspend wake up by%s, timer_out = %u, r13 = 0x%x, debug_flag = 0x%x 0x%x, r12 = 0x%x, r12_ext = 0x%x, raw_sta = 0x%x, idle_sta = 0x%x, req_sta = 0x%x, event_reg = 0x%x, isr = 0x%x, raw_ext_sta = 0x%x, wake_misc = 0x%x, pcm_flag = 0x%x, enter %d\n",
		names, w.timer_out, w.r13, w.debug_flag, w.debug_flag1, w.r12, w.r12_ext,
		w.raw_sta, w.idle_sta, w.req_sta, w.event_reg, w.isr, w.raw_ext_sta,
		w.wake_misc, w.sw_flag, ret);
	return ret;
}

/* ---- suspend_ops ---- */

static int x652_valid(suspend_state_t state)
{
	return state == PM_SUSPEND_MEM;
}

static int x652_begin(suspend_state_t state)
{
	if (!READ_ONCE(mode))
		return -EPERM;		/* mode 0: refuse before devices are touched */
	return 0;
}

static int x652_enter(suspend_state_t state)
{
	struct x652_sleep *s = slp;
	int m = READ_ONCE(mode), ret;

	if (m == 1) {
		dsb(sy);
		wfi();		/* any pending or enabled interrupt ends it */
		ret = 0;
	} else if (m == 2) {
		ret = spm_suspend(s);
	} else {
		ret = -EPERM;
	}
	s->last_ret = ret;
	if (ret)
		s->fails++;
	else
		s->count++;
	return ret;
}

static const struct platform_suspend_ops x652_suspend_ops = {
	.valid = x652_valid,
	.begin = x652_begin,
	.enter = x652_enter,
};

static int x652_pm_notify(struct notifier_block *nb, unsigned long event, void *unused)
{
	struct x652_sleep *s = slp;
	unsigned long flags;
	u32 ack = 0;
	int ret;

	if (READ_ONCE(mode) != 2)
		return NOTIFY_DONE;
	if (event == PM_SUSPEND_PREPARE) {
		spin_lock_irqsave(&s->lock, flags);
		ret = sspm_command(s, SPM_SUSPEND_PREPARE, &ack);
		spin_unlock_irqrestore(&s->lock, flags);
		if (ret) {
			dev_err(s->dev, "SSPM SPM_SUSPEND_PREPARE: %d (ack %#x)\n", ret, ack);
			return notifier_from_errno(ret);
		}
		s->prepared = true;
	} else if (event == PM_POST_SUSPEND && s->prepared) {
		spin_lock_irqsave(&s->lock, flags);
		ret = sspm_command(s, SPM_POST_SUSPEND, &ack);
		spin_unlock_irqrestore(&s->lock, flags);
		if (ret)
			dev_err(s->dev, "SSPM SPM_POST_SUSPEND: %d (ack %#x)\n", ret, ack);
		s->prepared = false;
	}
	return NOTIFY_OK;
}

static struct notifier_block x652_pm_nb = { .notifier_call = x652_pm_notify };

/* Mode 2 is armed only if every check passes; SPMFW_IDX is sent once, here. */
static int arm_spm(struct x652_sleep *s)
{
	int idx = fw_index(s), ret;

	if (s->tag_check)
		return dev_err_probe(s->dev, -ENODEV, "mode 2: SSPM mailbox check failed\n");
	if (s->idle_index <= 0)
		return dev_err_probe(s->dev, -ENODEV, "mode 2: no PSCI cpuidle \"suspend\" state\n");
	if (!s->gicd || !s->spm_hwirq)
		return dev_err_probe(s->dev, -ENODEV, "mode 2: GIC or SPM interrupt missing\n");
	if (idx < 0)
		return dev_err_probe(s->dev, -EINVAL, "mode 2: SPM firmware index unknown; set spmfw_idx\n");
	s->fw_status = sip(SIP_SPM_FIRMWARE_STATUS, 0, 0, 0, 0);
	if (s->fw_status < 1)
		return dev_err_probe(s->dev, -EPERM, "mode 2: SPM firmware status %ld\n", s->fw_status);
	if (!s->spm_irq_requested) {
		/* 4.9 mtk_spm_irq_register(): IRQF_NO_SUSPEND, level as in the DT */
		ret = request_irq(s->spm_irq, spm_irq0, IRQF_NO_SUSPEND, "SPM", s);
		if (ret)
			return dev_err_probe(s->dev, ret, "mode 2: SPM interrupt\n");
		s->spm_irq_requested = true;
	}
	if (!s->spmfw_sent) {
		sip(SIP_SPM_ARGS, SPM_ARGS_SPMFW_IDX, idx, 0, 0);
		s->spmfw_sent = true;
		dev_info(s->dev, "SPMFW_IDX %d sent\n", idx);
	} else if (idx != spmfw_idx && s->dt_spmfw_idx < 0) {
		dev_warn(s->dev, "SPMFW_IDX already sent; a new value needs a reboot\n");
	}
	return 0;
}

static int mode_set(const char *val, const struct kernel_param *kp)
{
	int m, ret;

	ret = kstrtoint(val, 0, &m);
	if (ret || m < 0 || m > 2)
		return -EINVAL;
	mutex_lock(&mode_lock);
	if (!slp) {
		ret = m ? -ENODEV : 0;	/* before probe: only 0 */
	} else {
		ret = m == 2 ? arm_spm(slp) : 0;
	}
	if (!ret) {
		WRITE_ONCE(mode, m);
		if (slp)
			dev_info(slp->dev, "mode %d\n", m);
	}
	mutex_unlock(&mode_lock);
	return ret;
}

static const struct kernel_param_ops mode_ops = {
	.set = mode_set,
	.get = param_get_int,
};
module_param_cb(mode, &mode_ops, &mode, 0644);
MODULE_PARM_DESC(mode, "0 off (suspend refused), 1 WFI only, 2 4.9 SPM suspend");

static int status_get(char *buf, const struct kernel_param *kp)
{
	struct x652_sleep *s = slp;
	char names[160];

	if (!s)
		return sysfs_emit(buf, "not probed\n");
	wake_names(s->last.r12, names, sizeof(names));
	return sysfs_emit(buf,
			  "mode %d, tags %s, fw_status %ld, spmfw %d (dt %d, sent %d), idle index %d, spm hwirq %u\n"
			  "suspends %u ok, %u failed, last %d, wake_src %#x\n"
			  "last: r12 %#x (%s ), timer_out %u, assert_pc %#x, r13 %#x, debug %#x %#x, event %#x, isr %#x\n",
			  READ_ONCE(mode), s->tag_check ? "bad" : "ok", s->fw_status, fw_index(s),
			  s->dt_spmfw_idx, s->spmfw_sent, s->idle_index, s->spm_hwirq,
			  s->count, s->fails, s->last_ret, s->last_wake_src, s->last.r12, names,
			  s->last.timer_out, s->last.assert_pc, s->last.r13, s->last.debug_flag,
			  s->last.debug_flag1, s->last.event_reg, s->last.isr);
}

static const struct kernel_param_ops status_ops = { .get = status_get };
module_param_cb(status, &status_ops, NULL, 0444);
MODULE_PARM_DESC(status, "read-only report");

/* ---- probe ---- */

/* of_iomap() lifetime tied to dev; no request_mem_region (shared blocks: SPM, GIC, SSPM) */
static void __iomem *map_reg(struct device *dev, struct device_node *np, int index)
{
	struct resource res;

	if (index < 0 || of_address_to_resource(np, index, &res))
		return NULL;
	return devm_ioremap(dev, res.start, resource_size(&res));
}

static unsigned int gic_intid(int virq)
{
	struct irq_data *d = irq_get_irq_data(virq);

	if (!d)
		return 0;
	while (d->parent_data)	/* sysirq -> GIC */
		d = d->parent_data;
	return d->hwirq;
}

/* The PSCI cpuidle state named "suspend" with arm,psci-suspend-param 0x01010005. */
static int find_idle_state(struct device *dev)
{
	struct device_node *cpu = of_get_cpu_node(0, NULL), *st;
	struct cpuidle_driver *drv;
	u32 param = 0;
	int i, idx = -ENODEV;

	if (!cpu)
		return -ENODEV;
	for (i = 0; (st = of_parse_phandle(cpu, "cpu-idle-states", i)); i++) {
		bool hit = of_node_name_eq(st, "suspend") &&
			   !of_property_read_u32(st, "arm,psci-suspend-param", &param) &&
			   param == 0x01010005;

		of_node_put(st);
		if (hit) {
			idx = i + 1;	/* state 0 is WFI (ARM_CPUIDLE_WFI_STATE) */
			break;
		}
	}
	of_node_put(cpu);
	if (idx < 0)
		return idx;
	get_cpu();
	drv = cpuidle_get_driver();	/* this CPU's; every CPU has the same states */
	put_cpu();
	if (!drv || idx >= drv->state_count || strcmp(drv->states[idx].name, "suspend")) {
		dev_warn(dev, "cpuidle state %d is not \"suspend\" (%s)\n", idx,
			 drv && idx < drv->state_count ? drv->states[idx].name : "none");
		return -ENODEV;
	}
	return idx;
}

static int x652_sleep_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np;
	struct x652_sleep *s;
	char why[96];
	int i, ret;

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->dev = dev;
	spin_lock_init(&s->lock);
	/* the SPM block is shared with scpsys/syscon users: map, do not request */
	s->spm = map_reg(dev, dev->of_node, 0);
	if (!s->spm)
		return dev_err_probe(dev, -ENOMEM, "SPM registers\n");
	s->spm_irq = irq_of_parse_and_map(dev->of_node, 0);
	if (s->spm_irq > 0)
		s->spm_hwirq = gic_intid(s->spm_irq);

	np = of_find_compatible_node(NULL, NULL, "arm,gic-v3");
	if (np) {
		s->gicd = map_reg(dev, np, 0);
		of_node_put(np);
	}
	for (i = 0; i < ARRAY_SIZE(edge_list); i++) {
		np = of_find_compatible_node(NULL, NULL, edge_list[i].compatible);
		if (!np)
			continue;
		s->edge_irq[i] = irq_of_parse_and_map(np, edge_list[i].index);
		if (s->edge_irq[i] > 0)
			s->edge_hwirq[i] = gic_intid(s->edge_irq[i]);
		of_node_put(np);
	}

	s->tag_check = -ENODEV;
	np = of_find_compatible_node(NULL, NULL, "mediatek,sspm");
	if (np) {
		for (i = 0; i < MBOX_COUNT; i++) {
			char name[16];
			int k;

			snprintf(name, sizeof(name), "mbox%d_base", i);
			k = of_property_match_string(np, "reg-names", name);
			s->mbox_base[i] = map_reg(dev, np, k);
			snprintf(name, sizeof(name), "mbox%d_ctrl", i);
			k = of_property_match_string(np, "reg-names", name);
			s->mbox_ctrl[i] = map_reg(dev, np, k);
			if (!s->mbox_base[i] || !s->mbox_ctrl[i])
				break;
		}
		of_node_put(np);
		if (i == MBOX_COUNT)
			s->tag_check = sspm_tag_check(s, why, sizeof(why));
		else
			snprintf(why, sizeof(why), "mailbox %d not in the DT", i);
	} else {
		snprintf(why, sizeof(why), "no mediatek,sspm node");
	}

	s->fw_status = sip(SIP_SPM_FIRMWARE_STATUS, 0, 0, 0, 0);
	s->dt_spmfw_idx = dram_spmfw_idx();
	s->idle_index = find_idle_state(dev);

	ret = register_pm_notifier(&x652_pm_nb);
	if (ret)
		return ret;
	platform_set_drvdata(pdev, s);
	mutex_lock(&mode_lock);
	slp = s;
	mutex_unlock(&mode_lock);
	suspend_set_ops(&x652_suspend_ops);	/* "mem" = PM_SUSPEND_MEM, refused in mode 0 */

	dev_info(dev, "SSPM mailbox %s (%s), SPM firmware status %ld, DRAM spmfw %d, cpuidle \"suspend\" %d, SPM INTID %u, edge INTIDs %u %u %u; mode 0\n",
		 s->tag_check ? "NOT usable" : "ok", why, s->fw_status, s->dt_spmfw_idx,
		 s->idle_index, s->spm_hwirq, s->edge_hwirq[0], s->edge_hwirq[1], s->edge_hwirq[2]);
	return 0;
}

static const struct of_device_id x652_sleep_of_match[] = {
	{ .compatible = "mediatek,sleep" },
	{ }
};
MODULE_DEVICE_TABLE(of, x652_sleep_of_match);

static struct platform_driver x652_sleep_driver = {
	.driver = {
		.name = "x652-sleep",
		.of_match_table = x652_sleep_of_match,
		.suppress_bind_attrs = true,	/* suspend_ops cannot be taken back */
	},
	.probe = x652_sleep_probe,
};

static int __init x652_sleep_init(void)
{
	return platform_driver_register(&x652_sleep_driver);
}
module_init(x652_sleep_init);
/* No module_exit: suspend_set_ops() has no unregister, so the module stays loaded. */

MODULE_DESCRIPTION("X652 MT6765 system suspend (4.9 SPM path)");
MODULE_LICENSE("GPL");
