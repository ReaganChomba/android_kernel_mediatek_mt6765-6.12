/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 6.12: 4.9 MT6765 camera ISP behaviour that the MGK isp_4 driver
 * dropped or changed, restored for the stock 4.9 camera HAL. Textually
 * included by camera_isp_4_c.c after IspInfo.
 *
 * "4.9" below is the X652 4.9 tree (commit 01af30d8e):
 *   isp    drivers/misc/mediatek/cameraisp/src/mt6765/camera_isp.c
 *   tsync  drivers/misc/mediatek/timer/timesync/archcounter_timesync.c
 *   dts    arch/arm64/boot/dts/mediatek/mt6765.dts
 */

/*
 * ---- ISP_TRANSFOR_CCU_REG ------------------------------------------------
 * 4.9 (isp:8034-8052) takes an arch-counter tick from the caller and
 * returns it as CLOCK_MONOTONIC in us. The MGK driver instead reads the CCU
 * timestamp and returns {sec, usec} (no CCU on X652 6.12, other layout).
 * The conversion is tsync:21-119, CONFIG_MTK_ARCHCOUNTER_TIMESYNC=y in
 * the 4.9 defconfig (:1776). 13 MHz counter as there (6.12 DT timer
 * clock-frequency = 13000000).
 */
#define X652_FILTER_DATAPOINTS	16
#define X652_FILTER_FREQ	10000000ULL /* 10 ms */

struct x652_moving_average {
	uint64_t last_time;
	int64_t input[X652_FILTER_DATAPOINTS];
	int64_t output;
	uint8_t cnt;
	uint8_t tail;
};

static struct x652_moving_average x652_ma_mono;
static DEFINE_SPINLOCK(x652_ma_lock);

/* arch counter is 13M, mult is 161319385, shift is 21 */
static uint64_t x652_arch_counter_to_ns(uint64_t cyc)
{
	u64 num, max = ULLONG_MAX;
	u32 mult = 161319385;
	u32 shift = 21;
	s64 nsec = 0;

	do_div(max, mult);
	if (cyc > max) {
		num = div64_u64(cyc, max);
		nsec = (((u64) max * mult) >> shift) * num;
		cyc -= num * max;
	}
	nsec += ((u64) cyc * mult) >> shift;
	return nsec;
}

static void x652_moving_average_filter(struct x652_moving_average *filter,
	uint64_t base_time, uint64_t archcounter_time)
{
	int i = 0;
	int32_t avg;
	int64_t ret_avg = 0;

	if (base_time < filter->last_time + X652_FILTER_FREQ)
		return;

	filter->last_time = base_time;

	filter->input[filter->tail++] = base_time - archcounter_time;
	filter->tail &= (X652_FILTER_DATAPOINTS - 1);
	if (filter->cnt < X652_FILTER_DATAPOINTS)
		filter->cnt++;

	for (i = 1, avg = 0; i < filter->cnt; i++)
		avg += (int32_t)(filter->input[i] - filter->input[0]);
	ret_avg = (avg / filter->cnt) + filter->input[0];
	WRITE_ONCE(filter->output, ret_avg);
}

static uint64_t x652_archcounter_timesync_to_monotonic(uint64_t hwclock)
{
	unsigned long flags = 0;
	uint64_t base_time = 0;
	uint64_t archcounter_time = 0;
	uint64_t reslut_time = 0;

	spin_lock(&x652_ma_lock);

	local_irq_save(flags);
	base_time = ktime_to_ns(ktime_get());
	/* 4.9 arch_counter_get_cntvct() */
	archcounter_time = x652_arch_counter_to_ns(__arch_counter_get_cntvct());
	local_irq_restore(flags);

	x652_moving_average_filter(&x652_ma_mono, base_time, archcounter_time);

	reslut_time = x652_arch_counter_to_ns(hwclock) +
		READ_ONCE(x652_ma_mono.output);

	spin_unlock(&x652_ma_lock);
	return reslut_time;
}

static long x652_isp_ccu_reg_ioctl(unsigned long Param)
{
	uint64_t hwTickCnt, ccu_reg_trans_Time;

	if (copy_from_user(&hwTickCnt, (void *)Param, sizeof(uint64_t)) != 0)
		return -EFAULT;

	ccu_reg_trans_Time = x652_archcounter_timesync_to_monotonic(hwTickCnt);
	do_div(ccu_reg_trans_Time, 1000); /* ns to us */

	if (copy_to_user((void *)Param, &ccu_reg_trans_Time,
	    sizeof(uint64_t)) != 0)
		return -EFAULT;
	return 0;
}

/*
 * ---- DFS and PM QoS ------------------------------------------------------
 * 4.9 (isp:8081-8183) asks mmdvfs for the CAM clock steps and holds one
 * PM_QOS_CAM_FREQ request between ISP_DFS_CTRL on/off. Here the same class
 * is in x652-smi (x652_mmdvfs_*, from the 4.9 mmdvfs_pmqos.c and the
 * mediatek,mmdvfs node: 457/312/228 MHz, highest first, as 4.9 reports
 * them). The stock libimageio_plat_drv needs the real list: CAM_DFS_INIT
 * (0x962c8) keeps the levels in Hz, lowest first, and TwinMgr::configPath
 * (0x89748) rejects a TG throughput above 95% of (1 << tg pixmode) x the
 * highest level ("over max speed:273000000_259350000" when only the
 * 273 MHz boot rate of mm_sel was reported, 2026-12-31 run: 585.6 Mpix/s
 * with 2-pixel mode needs more than 308 MHz). PM QoS bandwidth requests
 * (isp:5244-5279) are not made: no mmqos.
 * If x652-smi has no camera MMDVFS (missing node/clock/regulator), the old
 * answer is kept: the present mm_sel rate as the only level, nothing moves.
 */
/* x652-smi (x652-smi.c, camera MMDVFS); user 0 = ISP */
int x652_mmdvfs_cam_request(unsigned int user, bool on);
int x652_mmdvfs_cam_update(unsigned int user, u32 mhz);
int x652_mmdvfs_cam_steps(u64 *mhz, u32 max, u32 *count);
u32 x652_mmdvfs_cam_freq(void);
#define X652_MMDVFS_CAM_ISP 0
static unsigned int x652_isp_camsys_qos;	/* 4.9 static camsys_qos */

static struct clk *x652_isp_mm_clk;
static struct ISP_PM_QOS_STRUCT G_PM_QOS[ISP_IRQ_TYPE_INT_CAM_B_ST+1];
static u32 PMQoS_BW_value;
static u32 target_clk;

/* the 4.9 struct (4.9 inc/camera_isp.h:595-599) is in inc/camera_isp.h */

static void x652_isp_mm_clk_get(void)
{
	struct device_node *node;
	struct clk *clk;

	node = of_find_compatible_node(NULL, NULL, "mediatek,mmdvfs");
	if (!node) {
		pr_info("x652: no mediatek,mmdvfs node, ISP clock unknown\n");
		return;
	}
	clk = of_clk_get_by_name(node, "mm");
	of_node_put(node);
	if (IS_ERR(clk)) {
		pr_info("x652: mm clock not available (%ld), ISP clock unknown\n",
			PTR_ERR(clk));
		return;
	}
	x652_isp_mm_clk = clk;
}

static void x652_isp_mm_clk_put(void)
{
	if (x652_isp_mm_clk)
		clk_put(x652_isp_mm_clk);
	x652_isp_mm_clk = NULL;
}

static u32 x652_isp_mm_mhz(void)
{
	if (!x652_isp_mm_clk)
		return 0;
	return (u32)(clk_get_rate(x652_isp_mm_clk) / 1000000);
}

/* 4.9 isp:5244-5279 without the PM QoS bandwidth request */
static int ISP_SetPMQOS(unsigned int cmd, unsigned int module)
{
	unsigned int bw_cal = 0;
	int Ret = 0;

	switch (cmd) {
	case 0: {
		G_PM_QOS[module].bw_sum = 0;
		G_PM_QOS[module].fps = 0;
		break;
	}
	case 1: {
		bw_cal = (G_PM_QOS[module].bw_sum * G_PM_QOS[module].fps)
			/ 1000000; /* MByte/s */
		break;
	}
	default:
		pr_err("unsupport cmd:%d", cmd);
		Ret = -1;
		break;
	}

	if (PMQoS_BW_value != bw_cal) {
		pr_info(
			"PM_QoS: module[%d], cmd[%d], bw[%d], fps[%d], total bw = %d MB/s (not requested: no mmqos)\n",
			module, cmd,
			G_PM_QOS[module].bw_sum, G_PM_QOS[module].fps, bw_cal);
		PMQoS_BW_value = bw_cal;
	}

	return Ret;
}

static long x652_isp_qos_ioctl(unsigned int Cmd, unsigned long Param)
{
	unsigned int DebugFlag[2] = {0};
	long Ret = 0;

	switch (Cmd) {
	case ISP_DFS_CTRL:
	{
		unsigned int dfs_ctrl;

		/* 4.9 isp:8081-8106: the first on adds, the last off removes */
		if (copy_from_user(&dfs_ctrl, (void *)Param,
		    sizeof(unsigned int)) == 0) {
			if (dfs_ctrl == MTRUE) {
				if (++x652_isp_camsys_qos == 1)
					x652_mmdvfs_cam_request(X652_MMDVFS_CAM_ISP, true);
			} else if (x652_isp_camsys_qos) {
				if (--x652_isp_camsys_qos == 0)
					x652_mmdvfs_cam_request(X652_MMDVFS_CAM_ISP, false);
			}
		} else {
			pr_err("ISP_DFS_CTRL copy_from_user failed\n");
			Ret = -EFAULT;
		}
		break;
	}
	case ISP_DFS_UPDATE:
	{
		unsigned int dfs_update;

		if (copy_from_user(&dfs_update, (void *)Param,
		    sizeof(unsigned int)) == 0) {
			x652_mmdvfs_cam_update(X652_MMDVFS_CAM_ISP, dfs_update);
			target_clk = dfs_update;
			pr_debug("Set clock level:%d", dfs_update);
		} else {
			pr_err("ISP_DFS_UPDATE copy_from_user failed");
			Ret = -EFAULT;
		}
		break;
	}
	case ISP_GET_SUPPORTED_ISP_CLOCKS:
	{
		struct ISP_CLK_INFO ispclks;
		u64 freq_steps[ISP_CLK_LEVEL_CNT];
		u32 cnt = 0, lv;

		memset(&ispclks, 0, sizeof(ispclks));
		if (x652_mmdvfs_cam_steps(freq_steps, ISP_CLK_LEVEL_CNT,
		    &cnt) == 0) {
			/* 4.9 isp:8123-8162 */
			if (cnt == 0 || cnt > ISP_CLK_LEVEL_CNT) {
				pr_err("clklevelcnt is exceeded");
				Ret = -EFAULT;
				break;
			}
			ispclks.clklevelcnt = cnt;
			for (lv = 0; lv < cnt; lv++)
				ispclks.clklevel[lv] = (u32)freq_steps[lv];
		} else {
			u32 mhz = x652_isp_mm_mhz();

			if (!mhz) {
				pr_err("get MMDVFS freq steps failed, result: %d\n",
					-ENXIO);
				Ret = -EFAULT;
				break;
			}
			ispclks.clklevelcnt = 1;
			ispclks.clklevel[0] = mhz;
		}
		target_clk = ispclks.clklevel[ispclks.clklevelcnt - 1];
		if (copy_to_user((void *)Param, &ispclks,
		    sizeof(struct ISP_CLK_INFO)) != 0) {
			pr_err("copy_to_user failed");
			Ret = -EFAULT;
		}
		break;
	}
	case ISP_GET_CUR_ISP_CLOCK:
	{
		struct ISP_GET_CLK_INFO getclk;
		u32 cur = x652_mmdvfs_cam_freq();

		/* 4.9 isp:8164-8180: mmdvfs_qos_get_freq(PM_QOS_CAM_FREQ) */
		getclk.curClk = cur ? cur : x652_isp_mm_mhz();
		getclk.targetClk = target_clk;
		if (copy_to_user((void *)Param, &getclk,
		    sizeof(struct ISP_GET_CLK_INFO)) != 0) {
			pr_err("copy_to_user failed");
			Ret = -EFAULT;
		}
		break;
	}
	case ISP_SET_PM_QOS_INFO_49:
	case ISP_SET_PM_QOS_INFO:
	{
		/* both start with the 4.9 fields; the MGK port_bw tail is unused */
		struct ISP_PM_QOS_INFO_STRUCT_49 pm_qos_info;

		if (copy_from_user(&pm_qos_info, (void *)Param,
		    sizeof(pm_qos_info)) != 0) {
			pr_err("ISP_SET_PM_QOS_INFO copy_from_user failed\n");
			Ret = -EFAULT;
			break;
		}
		if (pm_qos_info.module < ISP_IRQ_TYPE_INT_CAM_A_ST ||
		    pm_qos_info.module > ISP_IRQ_TYPE_INT_CAM_B_ST) {
			pr_err("HW_module error:%d", pm_qos_info.module);
			Ret = -EFAULT;
			break;
		}
		G_PM_QOS[pm_qos_info.module].bw_sum = pm_qos_info.bw_value;
		G_PM_QOS[pm_qos_info.module].fps = pm_qos_info.fps/10;
		break;
	}
	case ISP_SET_PM_QOS:
	{
		static int bw_request[ISP_IRQ_TYPE_INT_CAM_B_ST+1];

		if (copy_from_user(DebugFlag, (void *)Param,
		    sizeof(unsigned int) * 2) != 0) {
			pr_err("ISP_SET_PM_QOS copy_from_user failed\n");
			Ret = -EFAULT;
			break;
		}
		if (DebugFlag[1] < ISP_IRQ_TYPE_INT_CAM_A_ST ||
		    DebugFlag[1] > ISP_IRQ_TYPE_INT_CAM_B_ST) {
			pr_err("HW_module error:%d", DebugFlag[1]);
			Ret = -EFAULT;
			break;
		}
		if (DebugFlag[0] == 1) {
			++bw_request[DebugFlag[1]];
			Ret = ISP_SetPMQOS(DebugFlag[0], DebugFlag[1]);
		} else {
			if (bw_request[DebugFlag[1]] == 0)
				break;
			Ret = ISP_SetPMQOS(DebugFlag[0], DebugFlag[1]);
			bw_request[DebugFlag[1]] = 0;
		}
		break;
	}
	default:
		Ret = -EINVAL;
		break;
	}
	return Ret;
}

/*
 * ---- ISP_ION_IMPORT / ISP_ION_FREE / ISP_ION_FREE_BY_HWMODULE -------------
 * 4.9 ENABLE_KEEP_ION_HANDLE (isp:729-768, 6866-6997, 8277-8505): the HAL
 * hands in the fd of each CAM_A/CAM_B write-DMA buffer so the buffer stays
 * alive while the hardware writes it; the last release drops what is left.
 * The MGK driver dropped these ioctls. Same table, counts and errors, with
 * a dma-buf reference in place of the 4.9 ion handle (no ion on 6.12).
 */
MODULE_IMPORT_NS(DMA_BUF);

#define _ion_keep_max_   (64)/*32*/
static signed int G_WRDMA_IonCt[2][_dma_max_wr_*_ion_keep_max_] = { {0}, {0} };
static signed int G_WRDMA_IonFd[2][_dma_max_wr_*_ion_keep_max_] = { {0}, {0} };
static struct dma_buf *G_WRDMA_IonHnd[2][_dma_max_wr_*_ion_keep_max_]
			= { {NULL}, {NULL} };
/* protect G_WRDMA_IonHnd & G_WRDMA_IonFd */
static spinlock_t SpinLock_IonHnd[2][_dma_max_wr_];

struct T_ION_TBL {
	enum ISP_DEV_NODE_ENUM node;
	signed int *pIonCt;
	signed int *pIonFd;
	struct dma_buf **pIonHnd;
	spinlock_t *pLock;
};

static struct T_ION_TBL gION_TBL[ISP_DEV_NODE_NUM] = {
	{ISP_DEV_NODE_NUM, NULL, NULL, NULL, NULL},
	{ISP_DEV_NODE_NUM, NULL, NULL, NULL, NULL},
	{ISP_DEV_NODE_NUM, NULL, NULL, NULL, NULL},
	{ISP_DEV_NODE_NUM, NULL, NULL, NULL, NULL},
	{ISP_CAM_A_IDX, (signed int *)G_WRDMA_IonCt[0],
	 (signed int *)G_WRDMA_IonFd[0],
	 (struct dma_buf **)G_WRDMA_IonHnd[0],
	 (spinlock_t *)SpinLock_IonHnd[0]},
	{ISP_CAM_B_IDX, (signed int *)G_WRDMA_IonCt[1],
	 (signed int *)G_WRDMA_IonFd[1],
	 (struct dma_buf **)G_WRDMA_IonHnd[1],
	 (spinlock_t *)SpinLock_IonHnd[1]},
	{ISP_DEV_NODE_NUM, NULL, NULL, NULL, NULL},
	{ISP_DEV_NODE_NUM, NULL, NULL, NULL, NULL},
	{ISP_DEV_NODE_NUM, NULL, NULL, NULL, NULL},
	{ISP_DEV_NODE_NUM, NULL, NULL, NULL, NULL},
	{ISP_DEV_NODE_NUM, NULL, NULL, NULL, NULL},
	{ISP_DEV_NODE_NUM, NULL, NULL, NULL, NULL}
};

/* 4.9 isp probe 9656-9663 */
static void x652_isp_ion_lock_init(void)
{
	int i, n;

	for (i = 0; i < ISP_DEV_NODE_NUM; i++) {
		if (gION_TBL[i].node != ISP_DEV_NODE_NUM) {
			for (n = 0; n < _dma_max_wr_; n++)
				spin_lock_init(&(gION_TBL[i].pLock[n]));
		}
	}
}

static struct dma_buf *ISP_ion_import_handle(int fd)
{
	struct dma_buf *handle;

	if (fd == -1) {
		pr_err("invalid ion fd!\n");
		return NULL;
	}

	handle = dma_buf_get(fd);	/* 4.9: ion_import_dma_buf_fd() */
	if (IS_ERR(handle)) {
		pr_err("import ion handle failed!\n");
		return NULL;
	}

	if (IspInfo.DebugMask & ISP_DBG_ION_CTRL)
		pr_info("[ion_import_hd] Hd(0x%p)\n", handle);
	return handle;
}

static void ISP_ion_free_handle(struct dma_buf *handle)
{
	if (!handle)
		return;

	if (IspInfo.DebugMask & ISP_DBG_ION_CTRL)
		pr_info("[ion_free_hd] Hd(0x%p)\n", handle);

	dma_buf_put(handle);		/* 4.9: ion_free() */
}

static void ISP_ion_free_handle_by_module(unsigned int module)
{
	int i, j;
	signed int nFd;
	struct dma_buf *p_IonHnd;
	struct T_ION_TBL *ptbl = &gION_TBL[module];

	if (IspInfo.DebugMask & ISP_DBG_ION_CTRL)
		pr_info("[ion_free_hd_by_module]%d\n", module);

	for (i = 0; i < _dma_max_wr_; i++) {
		unsigned int jump = i*_ion_keep_max_;

		for (j = 0; j < _ion_keep_max_ ; j++) {
			spin_lock(&(ptbl->pLock[i]));
			/* */
			if (ptbl->pIonFd[jump + j] == 0) {
				spin_unlock(&(ptbl->pLock[i]));
				continue;
			}
			nFd = ptbl->pIonFd[jump + j];
			p_IonHnd = ptbl->pIonHnd[jump + j];
			/* */
			ptbl->pIonFd[jump + j] = 0;
			ptbl->pIonHnd[jump + j] = NULL;
			ptbl->pIonCt[jump + j] = 0;
			spin_unlock(&(ptbl->pLock[i]));
			/* */
			if (IspInfo.DebugMask & ISP_DBG_ION_CTRL) {
				pr_info(
					"ion_free: dev(%d)dma(%d)j(%d)fd(%d)Hnd(0x%p)\n",
					module, i, j, nFd, p_IonHnd);
			}
			/*can't in spin_lock*/
			ISP_ion_free_handle(p_IonHnd);
		}
	}
}

/* 4.9 isp release 9339-9345 */
static void x652_isp_ion_free_all(void)
{
	int i;

	for (i = 0; i < ISP_DEV_NODE_NUM; i++) {
		if (gION_TBL[i].node != ISP_DEV_NODE_NUM)
			ISP_ion_free_handle_by_module(i);
	}
}

static long x652_isp_ion_ioctl(unsigned int Cmd, unsigned long Param)
{
	struct ISP_DEV_ION_NODE_STRUCT IonNode;
	struct T_ION_TBL *ptbl = NULL;
	struct dma_buf *handle;
	struct dma_buf *p_IonHnd;
	unsigned int jump, module;
	long Ret = 0;
	int i;

	switch (Cmd) {
	case ISP_ION_IMPORT:
		if (copy_from_user(&IonNode, (void *)Param,
		    sizeof(struct ISP_DEV_ION_NODE_STRUCT)) != 0) {
			pr_err("[ion import]copy_from_user failed\n");
			Ret = -EFAULT;
			break;
		}
		if (IonNode.devNode >= ISP_DEV_NODE_NUM) {
			pr_err(
				"[ISP_ION_IMPORT]devNode should be smaller than ISP_DEV_NODE_NUM");
			Ret = -EFAULT;
			break;
		}

		ptbl = &gION_TBL[IonNode.devNode];
		if (ptbl->node != IonNode.devNode) {
			pr_err("ion_import: devNode not support(%d)!\n",
				IonNode.devNode);
			Ret = -EFAULT;
			break;
		}
		if (IonNode.dmaPort < 0 ||
		    IonNode.dmaPort >= _dma_max_wr_) {
			pr_err("ion_import: dmaport error:%d(0~%d)\n",
				IonNode.dmaPort, _dma_max_wr_);
			Ret = -EFAULT;
			break;
		}
		jump = IonNode.dmaPort*_ion_keep_max_;
		if (IonNode.memID <= 0) {
			pr_err("ion_import: dma(%d)invalid ion fd(%d)\n",
				IonNode.dmaPort, IonNode.memID);
			Ret = -EFAULT;
			break;
		}
		spin_lock(&(ptbl->pLock[IonNode.dmaPort]));
		/* check if memID is exist */
		for (i = 0; i < _ion_keep_max_; i++) {
			if (ptbl->pIonFd[jump + i] == IonNode.memID)
				break;
		}
		spin_unlock(&(ptbl->pLock[IonNode.dmaPort]));
		if (i < _ion_keep_max_) {
			if (IspInfo.DebugMask & ISP_DBG_ION_CTRL) {
				pr_info(
					"ion_import: already exist: dev(%d)dma(%d)i(%d)fd(%d)Hnd(0x%p)\n",
					IonNode.devNode, IonNode.dmaPort, i,
					IonNode.memID, ptbl->pIonHnd[jump + i]);
			}
			/* User might allocate a big memory and divide it
			 * into many buffers with the same fd.
			 */
			ptbl->pIonCt[jump + i]++;
			break;
		}
		handle = ISP_ion_import_handle(IonNode.memID);
		if (!handle) {
			Ret = -EFAULT;
			break;
		}
		spin_lock(&(ptbl->pLock[IonNode.dmaPort]));
		for (i = 0; i < _ion_keep_max_; i++) {
			if (ptbl->pIonFd[jump + i] == 0) {
				ptbl->pIonFd[jump + i] = IonNode.memID;
				ptbl->pIonHnd[jump + i] = handle;
				ptbl->pIonCt[jump + i]++;

				if (IspInfo.DebugMask & ISP_DBG_ION_CTRL) {
					pr_info(
						"ion_import: dev(%d)dma(%d)i(%d)fd(%d)Hnd(0x%p)\n",
						IonNode.devNode,
						IonNode.dmaPort, i,
						IonNode.memID, handle);
				}
				break;
			}
		}
		spin_unlock(&(ptbl->pLock[IonNode.dmaPort]));
		if (i == _ion_keep_max_) {
			pr_err(
				"ion_import: dma(%d)no empty space in list(%d_%d)\n",
				IonNode.dmaPort, IonNode.memID, _ion_keep_max_);
			/*can't in spin_lock*/
			ISP_ion_free_handle(handle);
			Ret = -EFAULT;
		}
		break;
	case ISP_ION_FREE:
		if (copy_from_user(&IonNode, (void *)Param,
		    sizeof(struct ISP_DEV_ION_NODE_STRUCT)) != 0) {
			pr_err("[ion free]copy_from_user failed\n");
			Ret = -EFAULT;
			break;
		}
		if (IonNode.devNode >= ISP_DEV_NODE_NUM) {
			pr_err(
				"[ISP_ION_FREE]devNode should be smaller than ISP_DEV_NODE_NUM");
			Ret = -EFAULT;
			break;
		}

		ptbl = &gION_TBL[IonNode.devNode];
		if (ptbl->node != IonNode.devNode) {
			pr_err("ion_free: devNode not support(%d)!\n",
				IonNode.devNode);
			Ret = -EFAULT;
			break;
		}
		if (IonNode.dmaPort < 0 ||
		    IonNode.dmaPort >= _dma_max_wr_) {
			pr_err("ion_free: dmaport error:%d(0~%d)\n",
				IonNode.dmaPort, _dma_max_wr_);
			Ret = -EFAULT;
			break;
		}
		jump = IonNode.dmaPort*_ion_keep_max_;
		if (IonNode.memID <= 0) {
			pr_err("ion_free: invalid ion fd(%d)\n",
				IonNode.memID);
			Ret = -EFAULT;
			break;
		}

		/* check if memID is exist */
		spin_lock(&(ptbl->pLock[IonNode.dmaPort]));
		for (i = 0; i < _ion_keep_max_; i++) {
			if (ptbl->pIonFd[jump + i] == IonNode.memID)
				break;
		}
		if (i == _ion_keep_max_) {
			spin_unlock(&(ptbl->pLock[IonNode.dmaPort]));
			pr_err(
				"ion_free: can't find ion: dev(%d)dma(%d)fd(%d) in list\n",
				IonNode.devNode, IonNode.dmaPort,
				IonNode.memID);
			Ret = -EFAULT;
			break;
		}
		/* the fd may back several buffers: free on the last user */
		if (--ptbl->pIonCt[jump + i] > 0) {
			spin_unlock(&(ptbl->pLock[IonNode.dmaPort]));
			if (IspInfo.DebugMask & ISP_DBG_ION_CTRL) {
				pr_info(
					"ion_free: user ct(%d): dev(%d)dma(%d)i(%d)fd(%d)\n",
					ptbl->pIonCt[jump + i],
					IonNode.devNode,
					IonNode.dmaPort, i,
					IonNode.memID);
			}
			break;
		} else if (ptbl->pIonCt[jump + i] < 0) {
			spin_unlock(&(ptbl->pLock[IonNode.dmaPort]));
			pr_err(
				"ion_free: free more than import (%d):dev(%d)dma(%d)i(%d)fd(%d)\n",
					ptbl->pIonCt[jump + i],
					IonNode.devNode,
					IonNode.dmaPort, i,
					IonNode.memID);
			Ret = -EFAULT;
			break;
		}

		if (IspInfo.DebugMask & ISP_DBG_ION_CTRL) {
			pr_info(
				"ion_free: dev(%d)dma(%d)i(%d)fd(%d)Hnd(0x%p)Ct(%d)\n",
				IonNode.devNode, IonNode.dmaPort, i,
				IonNode.memID,
				ptbl->pIonHnd[jump + i],
				ptbl->pIonCt[jump + i]);
		}

		p_IonHnd = ptbl->pIonHnd[jump + i];
		ptbl->pIonFd[jump + i] = 0;
		ptbl->pIonHnd[jump + i] = NULL;
		spin_unlock(&(ptbl->pLock[IonNode.dmaPort]));
		/* can't in spin_lock*/
		ISP_ion_free_handle(p_IonHnd);
		break;
	case ISP_ION_FREE_BY_HWMODULE:
		if (copy_from_user(&module, (void *)Param,
		    sizeof(unsigned int)) != 0) {
			pr_err("[ion free by module]copy_from_user failed\n");
			Ret = -EFAULT;
			break;
		}
		if (module >= ISP_DEV_NODE_NUM) {
			pr_err(
				"[ISP_ION_FREE_BY_HWMODULE]module should be smaller than ISP_DEV_NODE_NUM");
			Ret = -EFAULT;
			break;
		}
		if (gION_TBL[module].node != module) {
			pr_err("module error(%d)\n", module);
			Ret = -EFAULT;
			break;
		}

		ISP_ion_free_handle_by_module(module);
		break;
	default:
		Ret = -EINVAL;
		break;
	}
	return Ret;
}
