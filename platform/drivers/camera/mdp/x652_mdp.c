// SPDX-License-Identifier: GPL-2.0
/*
 * X652 /dev/mtk_cmdq: the GCE (command queue) and MDP engine service of the stock Android 9
 * 64-bit libdpframework.so (MDP blit and the camera P2/DIP path), on 6.12.
 *
 * Why a new driver: the 6.12 MediaTek mdp_drv (drivers/misc/mediatek/mdp) has a different
 * ABI (CMDQ_MAX_ENGINE_COUNT 64, renumbered meta ops: NOP 14 against 11), is not built for
 * mt6765 and needs mmqos/mmdvfs/iommu. The stock library uses the X652 4.9 ABI, so this
 * driver serves exactly the ioctls the library issues (disassembly of libdpframework.so):
 * LOCK/UNLOCK_MUTEX (1, 2), QUERY_USAGE (4), QUERY_DTS (11), NOTIFY_ENGINE (12),
 * ASYNC_EXEC (20), ASYNC_WAIT (21), ALLOC/FREE_READBACK_SLOTS (22, 23) and also READ (24).
 *
 * 4.9 = the X652 4.9 tree (SOURCES):
 *   cmdq/v3/cmdq_x652_mdp.c       meta translation, readback slots, job ids (followed 1:1)
 *   cmdq/v3/cmdq_driver.c:925-1046 ioctl switch (LOCK/UNLOCK_MUTEX: -ENOIOCTLCMD)
 *   cmdq/v3/cmdq_record.c:628-1060, 1282-1446, 1614-1636, 2730-2742, 3500-3530
 *                                 record encodings (wpr, rw_s, poll, wait, read to memory)
 *   drivers/soc/mediatek/mtk-cmdq-helper.c:533-560, 660-700, 780-788, 810-816, 1122-1144
 *                                 helper encodings (write_value_addr, assign, finalize)
 *   drivers/mailbox/mtk-cmdq-mailbox.c:20-80, 140-230, 374-470, 515-647
 *                                 GCE registers, thread reset/start, IRQ
 *   cmdq/v3/cmdq_device.c:257-345, cmdq_helper_ext.c:2115-2131, 2356-2391
 *                                 DT event/subsys tables, subsys lookup
 *   cmdq/v3/cmdq_helper_ext.c (cmdq_core_reset_hw_events) event reset at start
 *   cmdq/v3/mt6765/cmdq_mdp.c:55-990, cmdq_mdp_common.c:2387-2500
 *                                 MDP clocks, DCM bits, engine reset / loop off
 *
 * Differences to 4.9, all of them simplifications that keep the hardware programming:
 * - A job runs on one of three dynamic GCE threads (11-13, stock DT priority 1). A job whose
 *   engines overlap a running or earlier queued job waits for it, as the 4.9 engine-conflict
 *   dispatch does; a job flagged in-order (engine_flag bit 55) never overtakes.
 * - Record variables are thread SPRs (SPR0 = 4.9 CMDQ_SPR_FOR_TEMP, SPR1 value, SPR2 memory
 *   address) instead of CPR slots; each job owns its thread while it runs.
 * - One contiguous command buffer per job (no 4.9 page chain), 32-bit DMA (the GCE takes
 *   32-bit addresses on MT6765, no address shift).
 * - No display client shares WROT0 SRAM (the X652 display does not use the GCE), so
 *   NOTIFY_ENGINE has nothing to lend or reclaim (4.9 cmdq_mdp_lock_res_impl only calls the
 *   display's release callback).
 * - No secure jobs (-EOPNOTSUPP, as 4.9), no WRITE_FD (-EINVAL, as 4.9: M4U off), no prefetch
 *   (only display thread 0 has prefetch_size in the stock DT).
 *
 * M4U: none. The larbs are in physical mode (x652_larb0_physical clears the MDP ports' MMU
 * enable in larb0; x652-smi does larb2/larb3), so the buffer addresses the library writes into
 * MDP/DIP registers are physical; the library takes them from the ion MVA query of
 * ion-compat (contiguous buffers only).
 */
#include <linux/bitmap.h>
#include <linux/atomic.h>
#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/jiffies.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

#include "x652_mdp_abi.h"
#include "x652_mdp_tables.h"

/* GCE registers, 4.9 mtk-cmdq-mailbox.c:20-80 */
#define GCE_CURR_IRQ_STATUS		0x10
#define GCE_THR_SLOT_CYCLES		0x30
#define GCE_SYNC_TOKEN_UPD		0x68
#define GCE_THR_BASE			0x100
#define GCE_THR_SIZE			0x80
#define GCE_THR_WARM_RESET		0x00
#define GCE_THR_ENABLE_TASK		0x04
#define GCE_THR_SUSPEND_TASK		0x08
#define GCE_THR_CURR_STATUS		0x0c
#define GCE_THR_IRQ_STATUS		0x10
#define GCE_THR_IRQ_ENABLE		0x14
#define GCE_THR_CURR_ADDR		0x20
#define GCE_THR_END_ADDR		0x24
#define GCE_THR_WAIT_TOKEN		0x30
#define GCE_THR_CFG			0x40
#define GCE_THR_INST_CYCLES		0x50
#define GCE_THR_SPR			0x60
#define GCE_THR_ENABLED			0x1
#define GCE_THR_DISABLED		0x0
#define GCE_THR_SUSPEND			0x1
#define GCE_THR_RESUME			0x0
#define GCE_THR_STATUS_SUSPENDED	BIT(1)
#define GCE_THR_DO_WARM_RESET		BIT(0)
#define GCE_THR_ACTIVE_SLOT_CYCLES	0x3200
#define GCE_INST_CYCLE_TIMEOUT		0x0
#define GCE_THR_IRQ_DONE		0x1
#define GCE_THR_IRQ_ERROR		0x12
#define GCE_THR_IRQ_EN			(GCE_THR_IRQ_ERROR | GCE_THR_IRQ_DONE)
#define GCE_THR_PRIORITY		0x7
#define GCE_IRQ_MASK			0xffff	/* 16 threads on MT6765 */

/* Instruction codes, 4.9 include/linux/mailbox/mtk-cmdq-mailbox.h:63-89 */
#define CODE_MOVE			0x02	/* = CMDQ_CODE_MASK */
#define CODE_POLL			0x08
#define CODE_JUMP			0x10
#define CODE_WFE			0x20
#define CODE_EOC			0x40
#define CODE_READ_S			0x80
#define CODE_WRITE_S			0x90
#define CODE_WRITE_S_W_MASK		0x91
#define CODE_LOGIC			0xa0
#define LOGIC_ASSIGN			0

/* WFE options, 4.9 mtk-cmdq-mailbox.h:38-41 and cmdq_x652_mdp.h CMDQ_EVENT_* */
#define WFE_WAIT			0x80008001	/* wait for 1, clear */
#define WFE_WAIT_NO_CLEAR		0x00008001
#define WFE_CLEAR			0x80000000
#define WFE_SET				0x80010000
#define WFE_ACQUIRE			0x80018000	/* stock acquire */

#define SPR_TEMP			0	/* 4.9 CMDQ_SPR_FOR_TEMP */
#define SPR_VALUE			1
#define SPR_MEM				2
#define GPR_DEBUG			0x0b	/* 4.9 CMDQ_DATA_REG_DEBUG (R11) */
#define ADDR_LOW_BIT			BIT(1)	/* 4.9 CMDQ_ADDR_LOW_BIT */
#define JUMP_PASS			8	/* 4.9 CMDQ_JUMP_PASS = CMDQ_INST_SIZE */
#define CMDQ_EVENT_MAX			0x3FF	/* 4.9 mtk-cmdq.h:30 */
#define SPECIAL_SUBSYS_ADDR		99	/* 4.9 cmdq_def.h:32 */

/* MT6765 engine bits, 4.9 mt6765/cmdq_engine.h:24-32 */
#define ENG_MDP_CAMIN			3
#define ENG_MDP_RDMA0			4
#define ENG_MDP_CCORR0			5
#define ENG_MDP_RSZ0			6
#define ENG_MDP_RSZ1			7
#define ENG_MDP_TDSHP0			8
#define ENG_MDP_COLOR0			9
#define ENG_MDP_WROT0			10
#define ENG_MDP_WDMA			11
#define ENG_MASK			(BIT_ULL(CMDQ_MAX_ENGINE_COUNT) - 1)

#define X652_INORDER			BIT_ULL(55)	/* cmdq_x652_mdp.c */
#define X652_META_COUNT			0x100000
#define X652_RB_SLOTS			512
#define X652_RB_COUNT			4096
#define X652_MAX_DUMP_REG_COUNT		2048	/* 4.9 CMDQ_MAX_DUMP_REG_COUNT */
#define X652_MAX_CMD_BYTES		SZ_8M
#define X652_TIMEOUT_MS			1000	/* 4.9 CMDQ_DEFAULT_TIMEOUT_MS */
#define X652_THR_NUM			3
static const int x652_thr_ids[X652_THR_NUM] = { 11, 12, 13 };
#define X652_THR_PRIO			1	/* stock DT mboxes: threads 8-15 priority 1 */

/* Stock .rodata at 0xffffff8008e9d398, indexed by metadata engine IDs (cmdq_x652_mdp.c). */
static const u32 x652_mdp_bases[] = {
	0x14000000, 0x14004000, 0x14005000, 0x14006000, 0x14007000,
	0x14008000, 0x14009000, 0x1400a000, 0x1400f000, 0x14001000,
	0x15000000, 0x15004000, 0x15007000, 0x15020000, 0x15022000,
};

enum {
	CLK_CAM_MDP, CLK_IMG_DL_RELAY, CLK_IMG_DL_ASYNC_TOP,
	CLK_RDMA0, CLK_RSZ0, CLK_RSZ1, CLK_WDMA, CLK_WROT0, CLK_TDSHP, CLK_CCORR,
	CLK_NUM
};

struct x652_rb_slot {
	u32 count, users;
	void *va;
	dma_addr_t pa;
	struct file *owner;
};

struct x652_job {
	struct list_head node;		/* mdp->jobs: submitted, not yet waited */
	struct list_head qnode;		/* mdp->pending */
	u64 id;
	struct file *owner;
	u64 engines;
	bool inorder;
	u32 priority;
	u64 *cmd_va;
	dma_addr_t cmd_pa;
	size_t cmd_size;
	u32 *rv1_va;
	dma_addr_t rv1_pa;
	u32 rv1_count;
	DECLARE_BITMAP(slots, X652_RB_SLOTS);
	unsigned long deadline;
	struct completion done;
	int status;
};

struct x652_mdp;

struct x652_thr {
	struct x652_mdp *mdp;
	int idx;
	void __iomem *base;
	struct x652_job *job;
	atomic_t irq_flag;
	struct work_struct done_work;
	struct delayed_work timeout_work;
};

struct x652_mdp {
	struct device *dev;
	void __iomem *gce;
	phys_addr_t gce_pa;
	int irq;
	struct clk *clk_gce, *clk_gce_timer;
	atomic_t gce_on;
	struct workqueue_struct *wq;
	struct x652_thr thr[X652_THR_NUM];

	struct mutex lock;		/* everything below */
	struct list_head pending;
	struct list_head jobs;
	u64 next_id;
	u32 engine_users[CMDQ_MAX_ENGINE_COUNT];
	unsigned int gce_users;
	struct x652_rb_slot rb[X652_RB_SLOTS];

	struct cmdqDTSDataStruct *dts;

	void __iomem *mmsys, *rdma0, *rsz0, *rsz1, *wdma, *wrot0, *tdshp, *ccorr;
	void __iomem *larb0;	/* SMI larb0 (gce node mediatek,larb), MDP port MMU bits */
	struct clk *clk[CLK_NUM];
	bool eng_on[CMDQ_MAX_ENGINE_COUNT];

	struct miscdevice misc;
};

static struct x652_mdp *x652_mdp;

/* ---------------------------------------------------------------- instruction builder */

struct x652_build {
	struct x652_mdp *mdp;
	u64 *buf;
	u32 n, max;
};

static int emit(struct x652_build *b, u64 inst)
{
	if (b->n >= b->max)
		return -ENOMEM;
	b->buf[b->n++] = inst;
	return 0;
}

/* 4.9 cmdq_pkt_instr_encoder / struct cmdq_instruction (mtk-cmdq-helper.c:43-52) */
static int emit_inst(struct x652_build *b, u8 op, u8 s_op, u8 a_type, u8 b_type,
		     u8 c_type, u16 arg_a, u16 arg_b, u16 arg_c)
{
	return emit(b, (u64)op << 56 | (u64)a_type << 55 | (u64)b_type << 54 |
		    (u64)c_type << 53 | (u64)(s_op & 0x1f) << 48 | (u64)arg_a << 32 |
		    (u64)arg_b << 16 | arg_c);
}

/* 4.9 cmdq_append_command_pkt (cmdq_record.c:628-648) */
static int emit_raw(struct x652_build *b, u8 code, u32 arg_a, u32 arg_b)
{
	return emit(b, (u64)(((u32)code << 24) | arg_a) << 32 | arg_b);
}

/* 4.9 cmdq_pkt_assign_command (helper:780-788), = cmdq_op_assign (record:2730-2742) */
static int emit_assign(struct x652_build *b, u16 reg, u32 value)
{
	return emit_inst(b, CODE_LOGIC, LOGIC_ASSIGN, 1, 0, 0, reg, value >> 16,
			 value & 0xffff);
}

static int emit_wfe(struct x652_build *b, u16 event, u32 option)
{
	return emit_inst(b, CODE_WFE, 0, 0, 0, 0, event, option >> 16, option & 0xffff);
}

/* 4.9 cmdq_core_subsys_from_phys_addr (cmdq_helper_ext.c:2356-2391) */
static s32 x652_subsys(struct x652_mdp *mdp, u32 addr)
{
	const struct SubsysStruct *s = mdp->dts->subsys;
	u32 i;

	for (i = 0; i < CMDQ_SUBSYS_MAX_COUNT; i++) {
		if (s[i].subsysID == -1)
			continue;
		if ((addr & s[i].mask) == s[i].msb)
			return s[i].subsysID;
	}
	if ((addr & (u32)mdp->gce_pa) == (u32)mdp->gce_pa)
		return SPECIAL_SUBSYS_ADDR;
	return -1;
}

/* 4.9 cmdq_append_wpr_command (cmdq_record.c:657-760), used for POLL only */
static int emit_wpr(struct x652_build *b, u8 code, u32 arg_a, u32 arg_b)
{
	s32 subsys = x652_subsys(b->mdp, arg_a);
	u32 new_a, a_type = 0;
	bool gpr = false;
	int ret;

	if (subsys == SPECIAL_SUBSYS_ADDR) {
		gpr = true;
		ret = emit_raw(b, CODE_WFE, CMDQ_SYNC_TOKEN_GPR_SET_4, WFE_WAIT);
		if (!ret)
			ret = emit_raw(b, CODE_MOVE, ((GPR_DEBUG & 0x1f) << 16) | (4 << 21),
				       arg_a);
		if (ret)
			return ret;
		new_a = (GPR_DEBUG & 0x1f) << 16;
		if (arg_a & 0x1)
			new_a |= 0x1;
		a_type = 1;
	} else if (subsys < 0) {
		return -EINVAL;
	} else {
		new_a = (arg_a & 0xffff) | ((subsys & 0x1f) << 16);
	}
	ret = emit_raw(b, code, new_a | ((a_type << 2) << 21), arg_b);
	if (!ret && gpr)
		ret = emit_raw(b, CODE_WFE, CMDQ_SYNC_TOKEN_GPR_SET_4, WFE_SET);
	return ret;
}

/* 4.9 cmdq_append_rw_s_command (cmdq_record.c:766-884); SPRs are never CPRs */
static int emit_rw_s(struct x652_build *b, u8 code, u32 arg_a, u32 arg_b, u32 a_type,
		     u32 b_type)
{
	u32 addr, addr_type, value, value_type, new_a, new_b, type;
	s32 subsys = 0;
	int ret;

	if (code == CODE_WRITE_S || code == CODE_WRITE_S_W_MASK) {
		addr = arg_a;
		addr_type = a_type;
		value = arg_b;
		value_type = b_type;
	} else {
		addr = arg_b;
		addr_type = b_type;
		value = arg_a;
		value_type = a_type;
	}
	if (addr_type == 0) {
		subsys = x652_subsys(b->mdp, addr);
		if (subsys == SPECIAL_SUBSYS_ADDR) {
			ret = emit_raw(b, CODE_LOGIC, (4 << 21) | (LOGIC_ASSIGN << 16) |
				       SPR_TEMP, addr);
			if (ret)
				return ret;
			subsys = 0;
			addr = SPR_TEMP;
			addr_type = 1;
		} else if (subsys < 0) {
			return -EINVAL;
		}
	}
	if (code == CODE_WRITE_S || code == CODE_WRITE_S_W_MASK) {
		new_a = (addr & 0xffff) | ((subsys & 0x1f) << 16);
		new_b = value_type ? value << 16 : value;
		type = (addr_type << 2) | (value_type << 1);
	} else {
		new_a = (value & 0xffff) | ((subsys & 0x1f) << 16);
		new_b = (addr & 0xffff) << 16;
		type = (value_type << 2) | (addr_type << 1);
	}
	return emit_raw(b, code, new_a | (type << 21), new_b);
}

/* 4.9 cmdq_pkt_write_value_addr + cmdq_pkt_store_value (helper:660-700) */
static int op_write(struct x652_build *b, u32 addr, u32 value, u32 mask)
{
	u8 op = CODE_WRITE_S;
	int ret;

	ret = emit_assign(b, SPR_TEMP, addr >> 16);
	if (ret)
		return ret;
	if (mask != 0xffffffff) {
		ret = emit_inst(b, CODE_MOVE, 0, 0, 0, 0, 0, (~mask) >> 16, (~mask) & 0xffff);
		if (ret)
			return ret;
		op = CODE_WRITE_S_W_MASK;
	}
	return emit_inst(b, op, SPR_TEMP, 0, 0, 0, (addr & 0xffff) | ADDR_LOW_BIT,
			 value >> 16, value & 0xffff);
}

/* 4.9 cmdq_op_poll (cmdq_record.c:1344-1359) */
static int op_poll(struct x652_build *b, u32 addr, u32 value, u32 mask)
{
	int ret = emit_raw(b, CODE_MOVE, 0, ~mask);

	return ret ? ret : emit_wpr(b, CODE_POLL, addr | 0x1, value);
}

/* 4.9 cmdq_op_read_reg with mask ~0 (cmdq_record.c:3500-3530) */
static int op_read_reg(struct x652_build *b, u32 addr, u32 spr)
{
	return emit_rw_s(b, CODE_READ_S, spr, addr, 1, 0);
}

/* 4.9 cmdq_op_read_reg_to_mem (cmdq_record.c:1614-1636) */
static int op_read_reg_to_mem(struct x652_build *b, dma_addr_t pa, u32 addr)
{
	int ret = op_read_reg(b, addr, SPR_VALUE);

	if (!ret)
		ret = emit_assign(b, SPR_MEM, (u32)pa);
	if (!ret)
		ret = emit_rw_s(b, CODE_WRITE_S, SPR_MEM, SPR_VALUE, 1, 1);
	return ret;
}

/* 4.9 cmdq_op_write_reg with a variable and mask ~0 (cmdq_record.c:1282-1303) */
static int op_write_reg_var(struct x652_build *b, u32 addr, u32 spr)
{
	return emit_rw_s(b, CODE_WRITE_S, addr, spr, 0, 1);
}

/* 4.9 cmdq_pkt_finalize (helper:1122-1144) */
static int op_finalize(struct x652_build *b)
{
	int ret = emit_inst(b, CODE_EOC, 0, 0, 0, 0, 0, 0, 1);

	return ret ? ret : emit_inst(b, CODE_JUMP, 0, 0, 0, 0, 0, 0, JUMP_PASS);
}

/* 4.9 cmdq_get_event_op_id (cmdq_record.c:1384-1400) */
static s32 x652_event(struct x652_mdp *mdp, u32 event)
{
	s32 v;

	if (event >= CMDQ_SYNC_TOKEN_MAX)
		return -EINVAL;
	v = mdp->dts->eventTable[event];
	return v < 0 ? -EINVAL : v;
}

/* cmdq_x652_mdp.c x652_hw_reg */
static u32 x652_hw_reg(struct x652_mdp *mdp, u16 engine, u16 offset)
{
	u32 base;

	if (engine >= ARRAY_SIZE(x652_mdp_bases) || offset > 0x1000)
		return 0;
	base = x652_mdp_bases[engine];
	offset &= ~3;
	if (base == (u32)mdp->gce_pa && offset != 0x90)
		return 0;
	return base + offset;
}

/* Caller holds mdp->lock; the job keeps the slot until it is freed (cmdq_x652_mdp.c). */
static dma_addr_t x652_read_id(struct x652_mdp *mdp, struct file *owner, u32 id,
			       struct x652_job *job, u32 **va)
{
	u32 slot = id >> 16, offset = id & 0xffff;
	struct x652_rb_slot *s;

	if (slot >= X652_RB_SLOTS)
		return 0;
	s = &mdp->rb[slot];
	if (!s->va || s->owner != owner || offset >= s->count)
		return 0;
	if (job && !test_and_set_bit(slot, job->slots))
		s->users++;
	if (va)
		*va = (u32 *)s->va + offset;
	return s->pa + offset * sizeof(u32);
}

/* cmdq_x652_mdp.c x652_translate */
static int x652_translate(struct x652_build *b, struct x652_job *job,
			  const struct op_meta *meta)
{
	struct x652_mdp *mdp = b->mdp;
	u32 reg = x652_hw_reg(mdp, meta->engine, meta->offset), from;
	dma_addr_t pa;
	s32 event;
	int ret;

	switch (meta->op) {
	case CMDQ_MOP_WRITE:
	case CMDQ_MOP_WRITE_SEC:
		return reg ? op_write(b, reg, meta->value,
				      meta->op == CMDQ_MOP_WRITE ? meta->mask : ~0U) : -EINVAL;
	case CMDQ_MOP_READ:
		if (!reg)
			return -EINVAL;
		mutex_lock(&mdp->lock);
		pa = x652_read_id(mdp, job->owner, meta->readback_id, job, NULL);
		mutex_unlock(&mdp->lock);
		return pa ? op_read_reg_to_mem(b, pa, reg) : -EINVAL;
	case CMDQ_MOP_POLL:
		return reg ? op_poll(b, reg, meta->value, meta->mask) : -EINVAL;
	case CMDQ_MOP_WAIT:
	case CMDQ_MOP_WAIT_NO_CLEAR:
	case CMDQ_MOP_CLEAR:
	case CMDQ_MOP_SET:
		event = x652_event(mdp, meta->event);
		if (event < 0)
			return -EINVAL;
		return emit_wfe(b, event, meta->op == CMDQ_MOP_WAIT ? WFE_WAIT :
				meta->op == CMDQ_MOP_WAIT_NO_CLEAR ? WFE_WAIT_NO_CLEAR :
				meta->op == CMDQ_MOP_CLEAR ? WFE_CLEAR : WFE_SET);
	case CMDQ_MOP_ACQUIRE:
		if (meta->event >= CMDQ_SYNC_TOKEN_MAX)
			return -EINVAL;
		event = mdp->dts->eventTable[meta->event];
		if (event < 0 || event >= CMDQ_EVENT_MAX)
			return -EINVAL;
		return emit_wfe(b, event, WFE_ACQUIRE);
	case CMDQ_MOP_WRITE_FD:
		/* Stock port table is all zero; CONFIG_MTK_IOMMU_V2=n (cmdq_x652_mdp.c). */
		return -EINVAL;
	case CMDQ_MOP_WRITE_FROM_REG:
		from = x652_hw_reg(mdp, meta->from_engine, meta->from_offset);
		if (!reg || !from)
			return -EINVAL;
		ret = op_read_reg(b, from, SPR_VALUE);
		return ret ? ret : op_write_reg_var(b, reg, SPR_VALUE);
	case CMDQ_MOP_NOP:
		return 0;
	default:
		return -EINVAL;
	}
}

/* ---------------------------------------------------------------- MDP clocks and reset */

static void x652_set_bits(void __iomem *reg, u32 bits)
{
	writel(readl(reg) | bits, reg);
}

static void x652_clk(struct x652_mdp *mdp, int id, bool on)
{
	struct clk *c = mdp->clk[id];

	if (!c)
		return;
	if (on) {
		if (clk_prepare_enable(c))
			dev_err(mdp->dev, "clock %d enable failed\n", id);
	} else {
		clk_disable_unprepare(c);
	}
}

/* 4.9 mt6765/cmdq_mdp.c cmdq_mdp_enable_clock (CMDQ_MDP_COLOR is not defined for mt6765) */
static void x652_eng_clock(struct x652_mdp *mdp, int eng, bool on)
{
	if (mdp->eng_on[eng] == on)
		return;
	switch (eng) {
	case ENG_MDP_CAMIN:
		x652_clk(mdp, CLK_CAM_MDP, on);
		x652_clk(mdp, CLK_IMG_DL_RELAY, on);
		x652_clk(mdp, CLK_IMG_DL_ASYNC_TOP, on);
		break;
	case ENG_MDP_RDMA0:
		x652_clk(mdp, CLK_RDMA0, on);
		if (on)
			x652_set_bits(mdp->rdma0 + 0x0, BIT(4));	/* DCM_EN */
		break;
	case ENG_MDP_RSZ0:
		x652_clk(mdp, CLK_RSZ0, on);
		break;
	case ENG_MDP_RSZ1:
		x652_clk(mdp, CLK_RSZ1, on);
		break;
	case ENG_MDP_WDMA:
		x652_clk(mdp, CLK_WDMA, on);
		if (on)
			x652_set_bits(mdp->wdma + 0x8, BIT(31));	/* DCM_EN */
		break;
	case ENG_MDP_WROT0:
		x652_clk(mdp, CLK_WROT0, on);
		if (on)
			x652_set_bits(mdp->wrot0 + 0x7c, BIT(16));	/* DCM_EN */
		break;
	case ENG_MDP_TDSHP0:
		x652_clk(mdp, CLK_TDSHP, on);
		break;
	case ENG_MDP_CCORR0:
		x652_clk(mdp, CLK_CCORR, on);
		break;
	default:
		return;
	}
	mdp->eng_on[eng] = on;
}

/* 4.9 cmdqMdpClockOn order */
static void x652_mdp_clock_on(struct x652_mdp *mdp, u64 flags)
{
	static const int order[] = { ENG_MDP_CAMIN, ENG_MDP_RDMA0, ENG_MDP_CCORR0,
		ENG_MDP_RSZ0, ENG_MDP_RSZ1, ENG_MDP_TDSHP0, ENG_MDP_WROT0, ENG_MDP_WDMA };
	int i;

	for (i = 0; i < ARRAY_SIZE(order); i++)
		if (flags & BIT_ULL(order[i]))
			x652_eng_clock(mdp, order[i], true);
}

/* 4.9 cmdq_mdp_loop_reset_impl (10 ms poll) */
static int x652_loop_reset_impl(void __iomem *reset, u32 write, void __iomem *state,
				u32 mask, u32 value)
{
	u32 v;

	writel(write, reset);
	return readl_poll_timeout(state, v, (v & mask) == value, 10, 10000);
}

/* 4.9 cmdq_mdp_loop_reset / cmdq_mdp_loop_off */
static int x652_loop_reset(struct x652_mdp *mdp, int eng, void __iomem *reset,
			   void __iomem *state, u32 mask, u32 value, bool poll_init, bool off)
{
	int r1, r2 = 0;

	if (!mdp->eng_on[eng])
		return 0;
	r1 = x652_loop_reset_impl(reset, 0x1, state, mask, value);
	if (poll_init)
		r2 = x652_loop_reset_impl(reset, 0x0, state, mask, 0x0);
	else
		writel(0x0, reset);
	if (off)
		x652_eng_clock(mdp, eng, false);
	if (r1 || r2) {
		dev_err(mdp->dev, "engine %d reset failed (%d %d)\n", eng, r1, r2);
		return -EFAULT;
	}
	return 0;
}

/* 4.9 cmdq_mdp_reset_with_mmsys */
static void x652_reset_with_mmsys(struct x652_mdp *mdp, u64 engines)
{
	static const int bits[32] = {
		[0] = ENG_MDP_RDMA0, [1] = ENG_MDP_CCORR0, [2] = ENG_MDP_RSZ0,
		[3] = ENG_MDP_RSZ1, [4] = ENG_MDP_TDSHP0, [5] = ENG_MDP_WROT0,
		[6] = ENG_MDP_WDMA, [23] = ENG_MDP_CAMIN,
	};
	u32 reset = 0;
	int i;

	for (i = 0; i < 32; i++)
		if (bits[i] && (engines & BIT_ULL(bits[i])))
			reset |= BIT(i);
	if (!reset)
		return;
	writel(~reset, mdp->mmsys + 0x140);	/* MMSYS_SW0_RST_B, 0 = reset */
	writel(~0U, mdp->mmsys + 0x140);
}

static void x652_rsz_reset(void __iomem *base)
{
	writel(0x0, base);
	writel(0x10000, base);
	writel(0x0, base);
}

static void x652_tdshp_reset(void __iomem *base)
{
	writel(0x0, base + 0x100);
	writel(0x2, base + 0x100);
	writel(0x0, base + 0x100);
}

/* 4.9 cmdqMdpClockOff */
static void x652_mdp_clock_off(struct x652_mdp *mdp, u64 flags)
{
	if (flags & BIT_ULL(ENG_MDP_WDMA))
		x652_loop_reset(mdp, ENG_MDP_WDMA, mdp->wdma + 0x00c, mdp->wdma + 0x0a0,
				0x3ff, 0x1, false, true);
	if (flags & BIT_ULL(ENG_MDP_WROT0))
		x652_loop_reset(mdp, ENG_MDP_WROT0, mdp->wrot0 + 0x010, mdp->wrot0 + 0x014,
				0x1, 0x1, true, true);
	if ((flags & BIT_ULL(ENG_MDP_TDSHP0)) && mdp->eng_on[ENG_MDP_TDSHP0]) {
		x652_tdshp_reset(mdp->tdshp);
		x652_eng_clock(mdp, ENG_MDP_TDSHP0, false);
	}
	if ((flags & BIT_ULL(ENG_MDP_CCORR0)) && mdp->eng_on[ENG_MDP_CCORR0])
		x652_eng_clock(mdp, ENG_MDP_CCORR0, false);
	if ((flags & BIT_ULL(ENG_MDP_RSZ1)) && mdp->eng_on[ENG_MDP_RSZ1]) {
		x652_rsz_reset(mdp->rsz1);
		x652_eng_clock(mdp, ENG_MDP_RSZ1, false);
	}
	if ((flags & BIT_ULL(ENG_MDP_RSZ0)) && mdp->eng_on[ENG_MDP_RSZ0]) {
		x652_rsz_reset(mdp->rsz0);
		x652_eng_clock(mdp, ENG_MDP_RSZ0, false);
	}
	if (flags & BIT_ULL(ENG_MDP_RDMA0))
		x652_loop_reset(mdp, ENG_MDP_RDMA0, mdp->rdma0 + 0x008, mdp->rdma0 + 0x408,
				0x7ff00, 0x100, false, true);
	if ((flags & BIT_ULL(ENG_MDP_CAMIN)) && mdp->eng_on[ENG_MDP_CAMIN]) {
		x652_reset_with_mmsys(mdp, BIT_ULL(ENG_MDP_CAMIN));
		x652_eng_clock(mdp, ENG_MDP_CAMIN, false);
	}
}

/* 4.9 cmdqMdpResetEng (mout bits: ISP 4, CCORR 5, COLOR 6, RDMA0 7, PRZ0 8, PRZ1 9) */
static void x652_mdp_reset_eng(struct x652_mdp *mdp, u64 flags)
{
	void __iomem *mout = mdp->mmsys + 0x048;
	u64 again = 0;
	u32 old, bits = 0;

	old = readl(mout);
	if (flags & BIT_ULL(ENG_MDP_RDMA0)) {
		bits |= BIT(7);
		if (x652_loop_reset(mdp, ENG_MDP_RDMA0, mdp->rdma0 + 0x8, mdp->rdma0 + 0x408,
				    0x7ff00, 0x100, false, false))
			again |= BIT_ULL(ENG_MDP_RDMA0);
	}
	if (flags & BIT_ULL(ENG_MDP_RSZ0)) {
		bits |= BIT(8);
		if (mdp->eng_on[ENG_MDP_RSZ0])
			x652_rsz_reset(mdp->rsz0);
	}
	if (flags & BIT_ULL(ENG_MDP_RSZ1)) {
		bits |= BIT(9);
		if (mdp->eng_on[ENG_MDP_RSZ1])
			x652_rsz_reset(mdp->rsz1);
	}
	if ((flags & BIT_ULL(ENG_MDP_TDSHP0)) && mdp->eng_on[ENG_MDP_TDSHP0])
		x652_tdshp_reset(mdp->tdshp);
	if (flags & BIT_ULL(ENG_MDP_COLOR0))
		bits |= BIT(6);
	if ((flags & BIT_ULL(ENG_MDP_WROT0)) &&
	    x652_loop_reset(mdp, ENG_MDP_WROT0, mdp->wrot0 + 0x010, mdp->wrot0 + 0x014,
			    0x1, 0x1, true, false))
		again |= BIT_ULL(ENG_MDP_WROT0);
	if ((flags & BIT_ULL(ENG_MDP_WDMA)) &&
	    x652_loop_reset(mdp, ENG_MDP_WDMA, mdp->wdma + 0x00c, mdp->wdma + 0x0a0,
			    0x3ff, 0x1, false, false))
		again |= BIT_ULL(ENG_MDP_WDMA);
	if (flags & BIT_ULL(ENG_MDP_CAMIN))
		x652_reset_with_mmsys(mdp, BIT_ULL(ENG_MDP_CAMIN));
	if ((flags & BIT_ULL(ENG_MDP_CCORR0)) && mdp->eng_on[ENG_MDP_CCORR0]) {
		writel(0x1, mdp->ccorr + 0x04);
		writel(0x0, mdp->ccorr + 0x04);
	}
	if (again) {
		dev_err(mdp->dev, "reset failed engines 0x%llx, reset with MMSYS_SW0_RST_B\n",
			again);
		x652_reset_with_mmsys(mdp, again);
	}
	writel(old & ~bits, mout);
	writel(old | bits, mout);
	writel(old & ~bits, mout);
}

/* ---------------------------------------------------------------- GCE */

static int x652_gce_get(struct x652_mdp *mdp)
{
	int ret;

	if (mdp->gce_users++)
		return 0;
	ret = clk_prepare_enable(mdp->clk_gce);
	if (!ret && mdp->clk_gce_timer) {
		ret = clk_prepare_enable(mdp->clk_gce_timer);
		if (ret)
			clk_disable_unprepare(mdp->clk_gce);
	}
	if (ret) {
		mdp->gce_users--;
		return ret;
	}
	atomic_set(&mdp->gce_on, 1);
	return 0;
}

static void x652_gce_put(struct x652_mdp *mdp)
{
	if (--mdp->gce_users)
		return;
	atomic_set(&mdp->gce_on, 0);
	synchronize_irq(mdp->irq);
	if (mdp->clk_gce_timer)
		clk_disable_unprepare(mdp->clk_gce_timer);
	clk_disable_unprepare(mdp->clk_gce);
}

/* 4.9 mailbox cmdq_thread_reset */
static int x652_thr_reset(struct x652_mdp *mdp, struct x652_thr *t)
{
	u32 v;

	writel(GCE_THR_DO_WARM_RESET, t->base + GCE_THR_WARM_RESET);
	if (readl_poll_timeout_atomic(t->base + GCE_THR_WARM_RESET, v,
				      !(v & GCE_THR_DO_WARM_RESET), 0, 10)) {
		dev_err(mdp->dev, "reset GCE thread %d failed\n", t->idx);
		return -EFAULT;
	}
	writel(GCE_THR_ACTIVE_SLOT_CYCLES, mdp->gce + GCE_THR_SLOT_CYCLES);
	return 0;
}

/* 4.9 mailbox cmdq_thread_suspend + cmdq_thread_disable */
static void x652_thr_stop(struct x652_mdp *mdp, struct x652_thr *t)
{
	u32 v;

	writel(GCE_THR_SUSPEND, t->base + GCE_THR_SUSPEND_TASK);
	if ((readl(t->base + GCE_THR_ENABLE_TASK) & GCE_THR_ENABLED) &&
	    readl_poll_timeout_atomic(t->base + GCE_THR_CURR_STATUS, v,
				      v & GCE_THR_STATUS_SUSPENDED, 0, 10))
		dev_err(mdp->dev, "suspend GCE thread %d failed\n", t->idx);
	x652_thr_reset(mdp, t);
	writel(GCE_THR_DISABLED, t->base + GCE_THR_ENABLE_TASK);
}

static void x652_thr_dump(struct x652_mdp *mdp, struct x652_thr *t, const char *why)
{
	struct x652_job *job = t->job;
	u32 pc = readl(t->base + GCE_THR_CURR_ADDR);
	u32 i = (pc - (u32)job->cmd_pa) / 8;
	u64 inst = 0;

	if (pc >= (u32)job->cmd_pa && i < job->cmd_size / 8)
		inst = job->cmd_va[i];
	dev_err(mdp->dev,
		"job %llu %s: thread %d pc 0x%08x (inst %u of %zu: 0x%016llx) end 0x%08x status 0x%x wait 0x%x irq 0x%x engines 0x%llx\n",
		job->id, why, t->idx, pc, i, job->cmd_size / 8, inst,
		readl(t->base + GCE_THR_END_ADDR), readl(t->base + GCE_THR_CURR_STATUS),
		readl(t->base + GCE_THR_WAIT_TOKEN), readl(t->base + GCE_THR_IRQ_STATUS),
		job->engines);
}

static void x652_job_account(struct x652_mdp *mdp, struct x652_job *job, int delta)
{
	unsigned long e;
	u64 engines = job->engines;

	for_each_set_bit(e, (unsigned long *)&engines, CMDQ_MAX_ENGINE_COUNT)
		mdp->engine_users[e] += delta;
}

static void x652_schedule(struct x652_mdp *mdp);

/* Caller holds mdp->lock. */
static void x652_job_finish(struct x652_mdp *mdp, struct x652_thr *t, int status)
{
	struct x652_job *job = t->job;

	cancel_delayed_work(&t->timeout_work);
	if (status)
		x652_mdp_reset_eng(mdp, job->engines);
	x652_thr_stop(mdp, t);
	x652_mdp_clock_off(mdp, job->engines);
	x652_gce_put(mdp);
	t->job = NULL;
	job->status = status;
	x652_job_account(mdp, job, -1);
	complete_all(&job->done);
}

/*
 * Physical mode for the MDP ports of larb0 (4.9 mt6765-larb-port.h: MDP_RDMA0 4, MDP_WDMA0 5,
 * MDP_WROT0 6): clear F_SMI_MMU_EN, NON_SEC_CON bit 0, as 4.9 _m4u_config_port(virt = 0)
 * (m4u/mt6765/m4u_hw.c:1082). LK clears it only for the display ports; larb2/larb3 came out
 * of power-on with it set on every port (device run 2026-12-31 20:01). larb0 is in the DIS
 * domain, which the display and x652-smi keep powered, with its SMI clocks on.
 */
#define X652_LARB_NON_SEC_CON(p)	(0x380 + ((p) << 2))

static void x652_larb0_physical(struct x652_mdp *mdp)
{
	static const unsigned int ports[] = { 4, 5, 6 };
	unsigned int i, set = 0;

	if (!mdp->larb0)
		return;
	for (i = 0; i < ARRAY_SIZE(ports); i++) {
		void __iomem *reg = mdp->larb0 + X652_LARB_NON_SEC_CON(ports[i]);
		u32 v = readl(reg);

		if (v & BIT(0)) {
			writel(v & ~BIT(0), reg);
			set |= BIT(ports[i]);
		}
	}
	if (set)
		dev_info(mdp->dev, "larb0: MMU bit was set on MDP ports %#x, cleared\n", set);
}

/* 4.9 mailbox cmdq_task_exec, empty thread branch. Caller holds mdp->lock. */
static int x652_job_start(struct x652_mdp *mdp, struct x652_thr *t, struct x652_job *job)
{
	int ret = x652_gce_get(mdp);

	if (ret)
		return ret;
	x652_mdp_clock_on(mdp, job->engines);
	x652_larb0_physical(mdp);
	t->job = job;
	atomic_set(&t->irq_flag, 0);
	if (x652_thr_reset(mdp, t)) {
		x652_job_finish(mdp, t, -EFAULT);
		return 0;
	}
	writel(GCE_INST_CYCLE_TIMEOUT, t->base + GCE_THR_INST_CYCLES);
	writel(X652_THR_PRIO & GCE_THR_PRIORITY, t->base + GCE_THR_CFG);
	writel((u32)(job->cmd_pa + job->cmd_size), t->base + GCE_THR_END_ADDR);
	writel((u32)job->cmd_pa, t->base + GCE_THR_CURR_ADDR);
	writel(GCE_THR_IRQ_EN, t->base + GCE_THR_IRQ_ENABLE);
	job->deadline = jiffies + msecs_to_jiffies(X652_TIMEOUT_MS);
	writel(GCE_THR_ENABLED, t->base + GCE_THR_ENABLE_TASK);
	queue_delayed_work(mdp->wq, &t->timeout_work, msecs_to_jiffies(X652_TIMEOUT_MS));
	return 0;
}

/*
 * Start queued jobs in order. A job waits while its engines overlap a running job or an
 * earlier queued job; an in-order job also waits for every earlier queued job.
 * Caller holds mdp->lock.
 */
static void x652_schedule(struct x652_mdp *mdp)
{
	struct x652_job *job, *tmp;
	bool earlier_waiting = false;
	u64 blocked = 0;
	int i;

	for (i = 0; i < X652_THR_NUM; i++)
		if (mdp->thr[i].job)
			blocked |= mdp->thr[i].job->engines;
	list_for_each_entry_safe(job, tmp, &mdp->pending, qnode) {
		struct x652_thr *t = NULL;

		if ((job->engines & blocked) || (job->inorder && earlier_waiting)) {
			blocked |= job->engines;
			earlier_waiting = true;
			continue;
		}
		for (i = 0; i < X652_THR_NUM; i++) {
			if (!mdp->thr[i].job) {
				t = &mdp->thr[i];
				break;
			}
		}
		if (!t)
			return;
		list_del_init(&job->qnode);
		if (x652_job_start(mdp, t, job)) {
			job->status = -EIO;
			x652_job_account(mdp, job, -1);
			complete_all(&job->done);
			continue;
		}
		if (t->job == job)
			blocked |= job->engines;
	}
}

static void x652_done_work(struct work_struct *work)
{
	struct x652_thr *t = container_of(work, struct x652_thr, done_work);
	struct x652_mdp *mdp = t->mdp;
	int flag;

	mutex_lock(&mdp->lock);
	flag = atomic_xchg(&t->irq_flag, 0);
	if (t->job && flag) {
		if (flag & GCE_THR_IRQ_ERROR) {
			x652_thr_dump(mdp, t, "instruction error");
			x652_job_finish(mdp, t, -EFAULT);
		} else {
			x652_job_finish(mdp, t, 0);
		}
		x652_schedule(mdp);
	}
	mutex_unlock(&mdp->lock);
}

static void x652_timeout_work(struct work_struct *work)
{
	struct x652_thr *t = container_of(to_delayed_work(work), struct x652_thr,
					  timeout_work);
	struct x652_mdp *mdp = t->mdp;

	mutex_lock(&mdp->lock);
	if (t->job && !atomic_read(&t->irq_flag)) {
		if (time_before(jiffies, t->job->deadline)) {
			queue_delayed_work(mdp->wq, &t->timeout_work,
					   t->job->deadline - jiffies);
		} else {
			x652_thr_dump(mdp, t, "timeout");
			x652_job_finish(mdp, t, -ETIMEDOUT);
			x652_schedule(mdp);
		}
	}
	mutex_unlock(&mdp->lock);
}

/* 4.9 mailbox cmdq_irq_handler + cmdq_thread_irq_handler (status part) */
static irqreturn_t x652_gce_irq(int irq, void *data)
{
	struct x652_mdp *mdp = data;
	irqreturn_t ret = IRQ_NONE;
	u32 status, flag;
	int i;

	if (!atomic_read(&mdp->gce_on))
		return IRQ_NONE;
	status = readl(mdp->gce + GCE_CURR_IRQ_STATUS) & GCE_IRQ_MASK;
	if (status == GCE_IRQ_MASK)
		return IRQ_NONE;
	for (i = 0; i < X652_THR_NUM; i++) {
		struct x652_thr *t = &mdp->thr[i];

		if (status & BIT(t->idx))
			continue;
		flag = readl(t->base + GCE_THR_IRQ_STATUS);
		writel(~flag, t->base + GCE_THR_IRQ_STATUS);
		ret = IRQ_HANDLED;
		if (!(readl(t->base + GCE_THR_ENABLE_TASK) & GCE_THR_ENABLED))
			continue;
		if (flag & (GCE_THR_IRQ_ERROR | GCE_THR_IRQ_DONE)) {
			atomic_or(flag, &t->irq_flag);
			queue_work(mdp->wq, &t->done_work);
		}
	}
	return ret;
}

/* ---------------------------------------------------------------- jobs and ioctls */

static void x652_job_free(struct x652_mdp *mdp, struct x652_job *job)
{
	unsigned long slot;

	mutex_lock(&mdp->lock);
	for_each_set_bit(slot, job->slots, X652_RB_SLOTS)
		mdp->rb[slot].users--;
	mutex_unlock(&mdp->lock);
	if (job->cmd_va)
		dma_free_coherent(mdp->dev, job->cmd_size, job->cmd_va, job->cmd_pa);
	if (job->rv1_va)
		dma_free_coherent(mdp->dev, job->rv1_count * sizeof(u32), job->rv1_va,
				  job->rv1_pa);
	kfree(job);
}

static int x652_read_values(struct x652_mdp *mdp, struct file *file,
			    struct mdp_read_readback *req)
{
	u32 *ids, *values, *va, i;
	int ret = 0;

	if (!req->count)
		return 0;
	if (req->count > X652_MAX_DUMP_REG_COUNT)
		return -EINVAL;
	ids = memdup_user(u64_to_user_ptr(req->ids), req->count * sizeof(*ids));
	if (IS_ERR(ids))
		return PTR_ERR(ids);
	values = kcalloc(req->count, sizeof(*values), GFP_KERNEL);
	if (!values) {
		kfree(ids);
		return -ENOMEM;
	}
	mutex_lock(&mdp->lock);
	for (i = 0; i < req->count; i++) {
		if (!x652_read_id(mdp, file, ids[i], NULL, &va)) {
			ret = -EINVAL;
			break;
		}
		values[i] = READ_ONCE(*va);
	}
	mutex_unlock(&mdp->lock);
	if (!ret && copy_to_user(u64_to_user_ptr(req->ret_values), values,
				 req->count * sizeof(*values)))
		ret = -EFAULT;
	kfree(values);
	kfree(ids);
	return ret;
}

static int x652_build_job(struct x652_mdp *mdp, struct x652_job *job,
			  const struct mdp_submit *req)
{
	struct x652_build b = { .mdp = mdp };
	struct op_meta *metas;
	struct hw_meta *hw = NULL;
	u64 max;
	u32 i, reg;
	int ret;

	/* at most 5 instructions per meta (POLL through a GPR), 4 per read_v1, 2 to end */
	max = (u64)req->meta_count * 5 + (u64)req->read_count_v1 * 4 + 2;
	if (max * sizeof(u64) > X652_MAX_CMD_BYTES)
		return -ENOMEM;
	metas = kvmalloc_array(req->meta_count, sizeof(*metas), GFP_KERNEL);
	b.buf = kvmalloc_array(max, sizeof(u64), GFP_KERNEL);
	b.max = max;
	if (!metas || !b.buf) {
		ret = -ENOMEM;
		goto out;
	}
	if (copy_from_user(metas, u64_to_user_ptr(req->metas),
			   req->meta_count * sizeof(*metas))) {
		ret = -EFAULT;
		goto out;
	}
	for (i = 0; i < req->meta_count; i++) {
		ret = x652_translate(&b, job, &metas[i]);
		if (ret) {
			dev_dbg(mdp->dev, "meta %u op %u engine %u offset 0x%x: %d\n", i,
				metas[i].op, metas[i].engine, metas[i].offset, ret);
			goto out;
		}
	}
	if (req->read_count_v1) {
		/* cmdq_x652_mdp.c x652_read_v1 */
		hw = memdup_user(u64_to_user_ptr(req->hw_metas_read_v1),
				 req->read_count_v1 * sizeof(*hw));
		if (IS_ERR(hw)) {
			ret = PTR_ERR(hw);
			hw = NULL;
			goto out;
		}
		job->rv1_count = req->read_count_v1;
		job->rv1_va = dma_alloc_coherent(mdp->dev, job->rv1_count * sizeof(u32),
						 &job->rv1_pa, GFP_KERNEL);
		if (!job->rv1_va) {
			ret = -ENOMEM;
			goto out;
		}
		for (i = 0; i < req->read_count_v1; i++) {
			reg = x652_hw_reg(mdp, hw[i].engine, hw[i].offset);
			ret = reg ? op_read_reg_to_mem(&b, job->rv1_pa + i * sizeof(u32), reg)
				  : -EINVAL;
			if (ret)
				goto out;
		}
	}
	ret = op_finalize(&b);
	if (ret)
		goto out;
	job->cmd_size = b.n * sizeof(u64);
	job->cmd_va = dma_alloc_coherent(mdp->dev, job->cmd_size, &job->cmd_pa, GFP_KERNEL);
	if (!job->cmd_va) {
		ret = -ENOMEM;
		goto out;
	}
	memcpy(job->cmd_va, b.buf, job->cmd_size);
	ret = 0;
out:
	kfree(hw);
	kvfree(b.buf);
	kvfree(metas);
	return ret;
}

/* cmdq_x652_mdp.c x652_submit */
static int x652_submit(struct x652_mdp *mdp, struct file *file, unsigned long arg)
{
	struct mdp_submit req;
	struct x652_job *job;
	int ret;

	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	if (!req.meta_count || req.meta_count > X652_META_COUNT ||
	    req.read_count_v1 > X652_MAX_DUMP_REG_COUNT)
		return -EINVAL;
	/* No secure execution on the X652 (cmdq_x652_mdp.c). */
	if (req.secData.is_secure)
		return -EOPNOTSUPP;
	job = kzalloc(sizeof(*job), GFP_KERNEL);
	if (!job)
		return -ENOMEM;
	INIT_LIST_HEAD(&job->node);
	INIT_LIST_HEAD(&job->qnode);
	init_completion(&job->done);
	job->owner = file;
	job->engines = req.engine_flag & ~X652_INORDER & ENG_MASK;
	job->inorder = !!(req.engine_flag & X652_INORDER);
	job->priority = req.priority;
	/* prop_addr/prop_size carry PM QoS hints; there is no mmqos/mmdvfs here. */
	ret = x652_build_job(mdp, job, &req);
	if (ret) {
		x652_job_free(mdp, job);
		return ret;
	}
	mutex_lock(&mdp->lock);
	if (!mdp->next_id)
		mdp->next_id++;
	job->id = mdp->next_id++;
	req.job_id = job->id;
	if (copy_to_user((void __user *)arg, &req, sizeof(req))) {
		mutex_unlock(&mdp->lock);
		x652_job_free(mdp, job);
		return -EFAULT;
	}
	list_add_tail(&job->node, &mdp->jobs);
	list_add_tail(&job->qnode, &mdp->pending);
	x652_job_account(mdp, job, 1);
	x652_schedule(mdp);
	mutex_unlock(&mdp->lock);
	return 0;
}

/* cmdq_x652_mdp.c x652_wait */
static int x652_wait(struct x652_mdp *mdp, struct file *file, unsigned long arg)
{
	struct x652_job *job, *found = NULL;
	struct mdp_wait req;
	int ret;

	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	mutex_lock(&mdp->lock);
	list_for_each_entry(job, &mdp->jobs, node) {
		if (job->id == req.job_id && job->owner == file) {
			found = job;
			list_del_init(&job->node);
			break;
		}
	}
	mutex_unlock(&mdp->lock);
	if (!found)
		return -EFAULT;
	/* Bounded: a running job ends by its 1 s timeout at the latest. */
	wait_for_completion(&found->done);
	ret = found->status;
	if (!ret && req.read_v1_result.count != found->rv1_count)
		ret = -ENOMEM;
	if (!ret && req.read_v1_result.count &&
	    copy_to_user(u64_to_user_ptr(req.read_v1_result.ret_values), found->rv1_va,
			 req.read_v1_result.count * sizeof(u32)))
		ret = -EFAULT;
	if (!ret)
		ret = x652_read_values(mdp, file, &req.read_result);
	x652_job_free(mdp, found);
	return ret;
}

/* cmdq_x652_mdp.c x652_slots */
static int x652_slots(struct x652_mdp *mdp, struct file *file, unsigned int cmd,
		      unsigned long arg)
{
	struct mdp_readback req;
	struct x652_rb_slot *s;
	u32 slot;
	int ret = 0;

	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	mutex_lock(&mdp->lock);
	if (cmd == CMDQ_IOCTL_ALLOC_READBACK_SLOTS) {
		if (!req.count || req.count > X652_RB_COUNT) {
			ret = -EINVAL;
			goto out;
		}
		for (slot = 0; slot < X652_RB_SLOTS && mdp->rb[slot].va; slot++)
			;
		if (slot == X652_RB_SLOTS) {
			ret = -ENOMEM;
			goto out;
		}
		s = &mdp->rb[slot];
		s->va = dma_alloc_coherent(mdp->dev, req.count * sizeof(u32), &s->pa,
					   GFP_KERNEL);
		if (!s->va) {
			ret = -ENOMEM;
			goto out;
		}
		s->count = req.count;
		s->owner = file;
		req.start_id = slot << 16;
		if (copy_to_user((void __user *)arg, &req, sizeof(req))) {
			dma_free_coherent(mdp->dev, s->count * sizeof(u32), s->va, s->pa);
			memset(s, 0, sizeof(*s));
			ret = -EFAULT;
		}
	} else {
		slot = req.start_id >> 16;
		ret = -EINVAL;
		if (slot >= X652_RB_SLOTS)
			goto out;
		s = &mdp->rb[slot];
		if (s->owner != file || !s->va)
			goto out;
		if (s->users) {
			ret = -EBUSY;
			goto out;
		}
		dma_free_coherent(mdp->dev, s->count * sizeof(u32), s->va, s->pa);
		memset(s, 0, sizeof(*s));
		ret = 0;
	}
out:
	mutex_unlock(&mdp->lock);
	return ret;
}

static long x652_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct x652_mdp *mdp = x652_mdp;
	struct cmdqUsageInfoStruct usage;
	struct mdp_read_readback rr;
	int i;

	BUILD_BUG_ON(sizeof(struct op_meta) != 16);
	BUILD_BUG_ON(sizeof(struct hw_meta) != 4);
	BUILD_BUG_ON(sizeof(struct mdp_submit) != 328);
	BUILD_BUG_ON(offsetof(struct mdp_submit, job_id) != 64);
	BUILD_BUG_ON(offsetof(struct mdp_submit, secData) != 72);
	BUILD_BUG_ON(sizeof(struct mdp_wait) != 48);
	BUILD_BUG_ON(sizeof(struct mdp_readback) != 8);
	BUILD_BUG_ON(sizeof(struct mdp_read_readback) != 24);
	BUILD_BUG_ON(sizeof(struct cmdqDTSDataStruct) != 6032);
	BUILD_BUG_ON(sizeof(struct cmdqUsageInfoStruct) != 220);
	BUILD_BUG_ON(CMDQ_IOCTL_ASYNC_EXEC != 0x41487814);
	BUILD_BUG_ON(CMDQ_IOCTL_ASYNC_WAIT != 0x80307815);
	BUILD_BUG_ON(CMDQ_IOCTL_QUERY_DTS != 0x5790780b);
	BUILD_BUG_ON(CMDQ_IOCTL_QUERY_USAGE != 0x40dc7804);

	switch (cmd) {
	case CMDQ_IOCTL_QUERY_USAGE:
		mutex_lock(&mdp->lock);
		for (i = 0; i < CMDQ_MAX_ENGINE_COUNT; i++)
			usage.count[i] = mdp->engine_users[i];
		mutex_unlock(&mdp->lock);
		return copy_to_user((void __user *)arg, &usage, sizeof(usage)) ? -EFAULT : 0;
	case CMDQ_IOCTL_QUERY_DTS:
		return copy_to_user((void __user *)arg, mdp->dts, sizeof(*mdp->dts)) ?
			-EFAULT : 0;
	case CMDQ_IOCTL_NOTIFY_ENGINE:
		/* 4.9 cmdq_mdp_lock_resource: only the display lends WROT0 SRAM; none here. */
		return 0;
	case CMDQ_IOCTL_ASYNC_EXEC:
		return x652_submit(mdp, file, arg);
	case CMDQ_IOCTL_ASYNC_WAIT:
		return x652_wait(mdp, file, arg);
	case CMDQ_IOCTL_ALLOC_READBACK_SLOTS:
	case CMDQ_IOCTL_FREE_READBACK_SLOTS:
		return x652_slots(mdp, file, cmd, arg);
	case CMDQ_IOCTL_READ_READBACK_SLOTS:
		if (copy_from_user(&rr, (void __user *)arg, sizeof(rr)))
			return -EFAULT;
		return x652_read_values(mdp, file, &rr);
	case CMDQ_IOCTL_LOCK_MUTEX:
	case CMDQ_IOCTL_UNLOCK_MUTEX:
	default:
		/* 4.9 cmdq_driver.c: no MUTEX ioctls in the 64-bit path */
		return -ENOIOCTLCMD;
	}
}

static int x652_open(struct inode *inode, struct file *file)
{
	return x652_mdp ? 0 : -ENODEV;
}

/* cmdq_x652_mdp.c x652_mdp_release: queued jobs are dropped, running ones awaited */
static int x652_release(struct inode *inode, struct file *file)
{
	struct x652_mdp *mdp = x652_mdp;
	struct x652_job *job, *tmp, *found;
	u32 slot;

	mutex_lock(&mdp->lock);
	list_for_each_entry_safe(job, tmp, &mdp->pending, qnode) {
		if (job->owner != file)
			continue;
		list_del_init(&job->qnode);
		job->status = -ECANCELED;
		x652_job_account(mdp, job, -1);
		complete_all(&job->done);
	}
	mutex_unlock(&mdp->lock);
	for (;;) {
		found = NULL;
		mutex_lock(&mdp->lock);
		list_for_each_entry(job, &mdp->jobs, node) {
			if (job->owner == file) {
				found = job;
				list_del_init(&job->node);
				break;
			}
		}
		mutex_unlock(&mdp->lock);
		if (!found)
			break;
		wait_for_completion(&found->done);
		x652_job_free(mdp, found);
	}
	mutex_lock(&mdp->lock);
	for (slot = 0; slot < X652_RB_SLOTS; slot++) {
		struct x652_rb_slot *s = &mdp->rb[slot];

		if (s->owner != file || !s->va)
			continue;
		dma_free_coherent(mdp->dev, s->count * sizeof(u32), s->va, s->pa);
		memset(s, 0, sizeof(*s));
	}
	mutex_unlock(&mdp->lock);
	return 0;
}

static const struct file_operations x652_fops = {
	.owner = THIS_MODULE,
	.open = x652_open,
	.release = x652_release,
	.unlocked_ioctl = x652_ioctl,
};

/* ---------------------------------------------------------------- probe */

/* 4.9 cmdq_core_init_dts_data + cmdq_dev_init_event_table + cmdq_dev_init_subsys */
static void x652_init_dts(struct x652_mdp *mdp, struct device_node *np)
{
	struct cmdqDTSDataStruct *d = mdp->dts;
	struct device_node *mutex;
	struct resource res;
	u32 i, v, s[3];

	for (i = 0; i < CMDQ_SYNC_TOKEN_MAX; i++)
		d->eventTable[i] = i <= CMDQ_MAX_HW_EVENT_COUNT ?
			CMDQ_SYNC_TOKEN_INVALID - 1 - (s32)i : (s32)i;
	for (i = 0; i < x652_cmdq_events_count; i++) {
		const struct cmdq_event_table *e = &x652_cmdq_events[i];

		if (e->event == CMDQ_MAX_HW_EVENT_COUNT)
			break;
		if (e->event < CMDQ_MAX_HW_EVENT_COUNT &&
		    !of_property_read_u32(np, e->dts_name, &v))
			d->eventTable[e->event] = v;
	}
	for (i = 0; i < x652_cmdq_subsys_count && i < CMDQ_SUBSYS_MAX_COUNT; i++) {
		const struct cmdq_subsys_dts_name *n = &x652_cmdq_subsys[i];

		if (!n->name) {
			d->subsys[i].subsysID = -1;
			continue;
		}
		if (of_property_read_u32_array(np, n->name, s, 3)) {
			d->subsys[i].subsysID = -1;
			continue;
		}
		d->subsys[i].msb = s[0] & s[2];
		d->subsys[i].subsysID = s[1];
		d->subsys[i].mask = s[2];
		strscpy(d->subsys[i].grpName, n->group, CMDQ_SUBSYS_GRPNAME_MAX);
	}
	mutex = of_parse_phandle(np, "mm-mutex", 0);
	if (!mutex)
		mutex = of_parse_phandle(np, "mm_mutex", 0);
	if (mutex && !of_address_to_resource(mutex, 0, &res))
		d->MDPBaseAddress[0] = res.start;
	else
		dev_err(mdp->dev, "no mm_mutex address\n");
	of_node_put(mutex);
}

/* 4.9 cmdq_core_reset_hw_events: clear every table event, set the resource tokens */
static void x652_reset_events(struct x652_mdp *mdp)
{
	static const u16 set[] = { CMDQ_SYNC_TOKEN_GPR_SET_0, CMDQ_SYNC_TOKEN_GPR_SET_1,
		CMDQ_SYNC_TOKEN_GPR_SET_2, CMDQ_SYNC_TOKEN_GPR_SET_3, CMDQ_SYNC_TOKEN_GPR_SET_4,
		CMDQ_SYNC_RESOURCE_WROT0, CMDQ_SYNC_RESOURCE_WROT1, CMDQ_SYNC_SECURE_WSM_LOCK };
	u32 i;
	s32 v;

	for (i = 0; i < x652_cmdq_events_count; i++) {
		if (x652_cmdq_events[i].event >= CMDQ_SYNC_TOKEN_MAX)
			continue;
		v = mdp->dts->eventTable[x652_cmdq_events[i].event];
		if (v > 0)
			writel(CMDQ_SYNC_TOKEN_MAX & v, mdp->gce + GCE_SYNC_TOKEN_UPD);
	}
	for (i = 0; i < ARRAY_SIZE(set); i++)
		writel(BIT(16) | set[i], mdp->gce + GCE_SYNC_TOKEN_UPD);
	for (i = 0; i < 16; i++)	/* CMDQ_SYNC_TOKEN_APPEND_THR(i) */
		writel(BIT(16) | (CMDQ_SYNC_TOKEN_APPEND_THR0 + i),
		       mdp->gce + GCE_SYNC_TOKEN_UPD);
}

static struct device_node *x652_ref(struct device_node *np, const char *a, const char *b)
{
	struct device_node *n = of_parse_phandle(np, a, 0);

	if (!n && b)
		n = of_parse_phandle(np, b, 0);
	return n;
}

static void __iomem *x652_map_ref(struct x652_mdp *mdp, struct device_node *np,
				  const char *a, const char *b, int clk_id)
{
	struct device_node *n = x652_ref(np, a, b);
	void __iomem *va;

	if (!n) {
		dev_err(mdp->dev, "no %s node\n", a);
		return NULL;
	}
	va = of_iomap(n, 0);
	if (clk_id >= 0) {
		mdp->clk[clk_id] = of_clk_get(n, 0);
		if (IS_ERR(mdp->clk[clk_id])) {
			dev_err(mdp->dev, "%s: no clock (%ld)\n", a, PTR_ERR(mdp->clk[clk_id]));
			mdp->clk[clk_id] = NULL;
		}
	}
	of_node_put(n);
	return va;
}

static void x652_put_resources(struct x652_mdp *mdp)
{
	void __iomem *maps[] = { mdp->mmsys, mdp->rdma0, mdp->rsz0, mdp->rsz1, mdp->wdma,
				 mdp->wrot0, mdp->tdshp, mdp->ccorr, mdp->larb0 };
	int i;

	for (i = 0; i < CLK_NUM; i++)
		if (mdp->clk[i])
			clk_put(mdp->clk[i]);
	for (i = 0; i < ARRAY_SIZE(maps); i++)
		if (maps[i])
			iounmap(maps[i]);
}

/* 4.9 mt6765/cmdq_mdp.c cmdq_mdp_init_module_clk / _base_VA */
static int x652_init_mdp(struct x652_mdp *mdp, struct device_node *np)
{
	static const char *const camin[] = { "CAM_MDP", "IMG_DL_RELAY", "IMG_DL_ASYNC_TOP" };
	struct device_node *cfg;
	int i;

	mdp->mmsys = x652_map_ref(mdp, np, "mmsys-config", "mmsys_config", -1);
	mdp->rdma0 = x652_map_ref(mdp, np, "mdp_rdma0", NULL, CLK_RDMA0);
	mdp->rsz0 = x652_map_ref(mdp, np, "mdp_rsz0", NULL, CLK_RSZ0);
	mdp->rsz1 = x652_map_ref(mdp, np, "mdp_rsz1", NULL, CLK_RSZ1);
	mdp->wdma = x652_map_ref(mdp, np, "mdp_wdma0", NULL, CLK_WDMA);
	mdp->wrot0 = x652_map_ref(mdp, np, "mdp_wrot0", NULL, CLK_WROT0);
	mdp->tdshp = x652_map_ref(mdp, np, "mdp_tdshp0", NULL, CLK_TDSHP);
	mdp->ccorr = x652_map_ref(mdp, np, "mdp_ccorr0", NULL, CLK_CCORR);
	mdp->larb0 = x652_map_ref(mdp, np, "mediatek,larb", NULL, -1);	/* optional */
	if (!mdp->mmsys || !mdp->rdma0 || !mdp->rsz0 || !mdp->rsz1 || !mdp->wdma ||
	    !mdp->wrot0 || !mdp->tdshp || !mdp->ccorr)
		return -ENODEV;
	/* CAM_MDP/IMG_DL_*: 6.12 mdpsys_config node, stock mmsys_config node */
	cfg = x652_ref(np, "mdpsys_config", NULL);
	for (i = 0; i < ARRAY_SIZE(camin); i++) {
		struct clk *c = cfg ? of_clk_get_by_name(cfg, camin[i]) : ERR_PTR(-ENOENT);

		if (IS_ERR(c)) {
			struct device_node *m = x652_ref(np, "mmsys-config", "mmsys_config");

			c = m ? of_clk_get_by_name(m, camin[i]) : ERR_PTR(-ENOENT);
			of_node_put(m);
		}
		if (IS_ERR(c)) {
			dev_err(mdp->dev, "no %s clock (%ld)\n", camin[i], PTR_ERR(c));
			c = NULL;
		}
		mdp->clk[CLK_CAM_MDP + i] = c;
	}
	of_node_put(cfg);
	return 0;
}

static int x652_mdp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct x652_mdp *mdp;
	struct resource *res;
	int irq, i, ret, events = 0;

	mdp = devm_kzalloc(dev, sizeof(*mdp), GFP_KERNEL);
	if (!mdp)
		return -ENOMEM;
	mdp->dev = dev;
	mutex_init(&mdp->lock);
	INIT_LIST_HEAD(&mdp->pending);
	INIT_LIST_HEAD(&mdp->jobs);
	mdp->next_id = 1;
	mdp->dts = devm_kzalloc(dev, sizeof(*mdp->dts), GFP_KERNEL);
	if (!mdp->dts)
		return -ENOMEM;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res)
		return -ENODEV;
	mdp->gce_pa = res->start;
	/* not requested: gce_mbox@10238000 describes the same registers */
	mdp->gce = devm_ioremap(dev, res->start, resource_size(res));
	if (!mdp->gce)
		return -ENOMEM;
	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	mdp->irq = irq;
	mdp->clk_gce = devm_clk_get(dev, "GCE");
	if (IS_ERR(mdp->clk_gce))
		return dev_err_probe(dev, PTR_ERR(mdp->clk_gce), "GCE clock\n");
	mdp->clk_gce_timer = devm_clk_get_optional(dev, "GCE_TIMER");
	if (IS_ERR(mdp->clk_gce_timer))
		return dev_err_probe(dev, PTR_ERR(mdp->clk_gce_timer), "GCE_TIMER clock\n");
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	x652_init_dts(mdp, np);
	for (i = 0; i < CMDQ_MAX_HW_EVENT_COUNT; i++)
		if (mdp->dts->eventTable[i] >= 0)
			events++;
	ret = x652_init_mdp(mdp, np);
	if (ret)
		goto err_res;

	mdp->wq = alloc_workqueue("x652_mdp", WQ_UNBOUND | WQ_HIGHPRI | WQ_MEM_RECLAIM, 0);
	if (!mdp->wq) {
		ret = -ENOMEM;
		goto err_res;
	}
	for (i = 0; i < X652_THR_NUM; i++) {
		struct x652_thr *t = &mdp->thr[i];

		t->mdp = mdp;
		t->idx = x652_thr_ids[i];
		t->base = mdp->gce + GCE_THR_BASE + GCE_THR_SIZE * t->idx;
		INIT_WORK(&t->done_work, x652_done_work);
		INIT_DELAYED_WORK(&t->timeout_work, x652_timeout_work);
	}

	mutex_lock(&mdp->lock);
	ret = x652_gce_get(mdp);
	if (!ret) {
		x652_reset_events(mdp);
		for (i = 0; i < X652_THR_NUM; i++)
			x652_thr_stop(mdp, &mdp->thr[i]);
		x652_gce_put(mdp);
	}
	mutex_unlock(&mdp->lock);
	if (ret)
		goto err_wq;

	ret = devm_request_irq(dev, irq, x652_gce_irq, IRQF_SHARED, "x652_gce", mdp);
	if (ret)
		goto err_wq;

	platform_set_drvdata(pdev, mdp);
	x652_mdp = mdp;
	mdp->misc.minor = MISC_DYNAMIC_MINOR;
	mdp->misc.name = "mtk_cmdq";
	mdp->misc.fops = &x652_fops;
	ret = misc_register(&mdp->misc);
	if (ret) {
		x652_mdp = NULL;
		goto err_wq;
	}
	dev_info(dev, "GCE 0x%pa irq %d, %d HW events from DT, threads %d-%d, mm_mutex 0x%x\n",
		 &mdp->gce_pa, irq, events, x652_thr_ids[0], x652_thr_ids[X652_THR_NUM - 1],
		 mdp->dts->MDPBaseAddress[0]);
	return 0;

err_wq:
	destroy_workqueue(mdp->wq);
err_res:
	x652_put_resources(mdp);
	return ret;
}

static void x652_mdp_remove(struct platform_device *pdev)
{
	struct x652_mdp *mdp = platform_get_drvdata(pdev);

	/* misc_deregister waits for no new opens; open files hold the module */
	int i;

	misc_deregister(&mdp->misc);
	x652_mdp = NULL;
	for (i = 0; i < X652_THR_NUM; i++) {
		cancel_delayed_work_sync(&mdp->thr[i].timeout_work);
		cancel_work_sync(&mdp->thr[i].done_work);
	}
	destroy_workqueue(mdp->wq);
	x652_put_resources(mdp);
}

static const struct of_device_id x652_mdp_of_match[] = {
	{ .compatible = "mediatek,mdp" },	/* pinned 6.12 mt6765.dts gce@10238000 */
	{ .compatible = "mediatek,gce" },	/* stock 4.9 DT gce@10238000 */
	{ }
};

static struct platform_driver x652_mdp_driver = {
	.probe = x652_mdp_probe,
	.remove = x652_mdp_remove,
	.driver = {
		.name = "x652-mdp",
		.of_match_table = x652_mdp_of_match,
	},
};
module_platform_driver(x652_mdp_driver);

MODULE_DESCRIPTION("X652 GCE/MDP service for the stock libdpframework (/dev/mtk_cmdq)");
MODULE_LICENSE("GPL");
