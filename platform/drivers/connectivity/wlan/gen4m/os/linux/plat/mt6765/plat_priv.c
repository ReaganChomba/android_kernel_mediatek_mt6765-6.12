/*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License version 2 as
* published by the Free Software Foundation.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
* See http://www.gnu.org/licenses/gpl-2.0.html for more details.
*/

#include <linux/version.h>
/* X652 6.12: cpu_ctrl/topo_ctrl/mtk-pm-qos are 4.19 MTK-only headers, used
 * only by kalBoostCpu() below, which is compiled out from 5.4 on.
 */
#if KERNEL_VERSION(5, 4, 0) > LINUX_VERSION_CODE
#include <cpu_ctrl.h>
#include <topo_ctrl.h>
#endif
#include "gl_os.h"

#if KERNEL_VERSION(5, 4, 0) <= CFG80211_VERSION_CODE
/* kalBoostCpu() compiled out below; weak default in gl_kal.c. */
#elif KERNEL_VERSION(4, 19, 0) <= CFG80211_VERSION_CODE
#include <linux/soc/mediatek/mtk-pm-qos.h>
#define pm_qos_add_request(_req, _class, _value) \
		mtk_pm_qos_add_request(_req, _class, _value)
#define pm_qos_update_request(_req, _value) \
		mtk_pm_qos_update_request(_req, _value)
#define pm_qos_remove_request(_req) \
		mtk_pm_qos_remove_request(_req)
#define pm_qos_request mtk_pm_qos_request
#define PM_QOS_DDR_OPP MTK_PM_QOS_DDR_OPP
#define ppm_limit_data cpu_ctrl_data
#else
#include <linux/pm_qos.h>
#include <helio-dvfsrc-opp.h>
#endif

#include "precomp.h"

#ifdef CONFIG_MTK_EMI
#include <mt_emi_api.h>
#define WIFI_EMI_MEM_OFFSET    0x140000
#define WIFI_EMI_MEM_SIZE      0x130000
#endif

#define MAX_CPU_FREQ (3 * 1024 * 1024) /* in kHZ */
#define MAX_CLUSTER_NUM  3

#if KERNEL_VERSION(5, 4, 0) <= CFG80211_VERSION_CODE || !defined(CONFIG_MTK_CPU_CTRL)
#else
int32_t kalBoostCpu(IN struct ADAPTER *prAdapter,
		    IN uint32_t u4TarPerfLevel,
		    IN uint32_t u4BoostCpuTh)
{
	struct ppm_limit_data freq_to_set[MAX_CLUSTER_NUM];
	int32_t i = 0, i4Freq = -1;
	static struct pm_qos_request wifi_qos_request;
	static u_int8_t fgRequested;

	if (u4TarPerfLevel >= u4BoostCpuTh) {
		if (!fgRequested) {
			fgRequested = 1;
			pm_qos_add_request(&wifi_qos_request,
					   PM_QOS_DDR_OPP,
					   DDR_OPP_0);
		}
		pm_qos_update_request(&wifi_qos_request, DDR_OPP_0);
	} else if (fgRequested) {
		pm_qos_update_request(&wifi_qos_request, DDR_OPP_UNREQ);
		pm_qos_remove_request(&wifi_qos_request);
		fgRequested = 0;
	}
	return 0;
}
#endif

#ifdef CONFIG_MTK_EMI
void kalSetEmiMpuProtection(phys_addr_t emiPhyBase, bool enable)
{
}

void kalSetDrvEmiMpuProtection(phys_addr_t emiPhyBase, uint32_t offset,
			       uint32_t size)
{
	struct emi_region_info_t region_info;

	DBGLOG(INIT, INFO, "emiPhyBase: 0x%x, offset: %u, size: %u\n",
			emiPhyBase, offset, size);

	/*set MPU for EMI share Memory */
	region_info.start = emiPhyBase + offset;
	region_info.end = emiPhyBase + offset + size - 1;
	region_info.region = 29;
	SET_ACCESS_PERMISSION(region_info.apc, LOCK, FORBIDDEN, FORBIDDEN,
			      FORBIDDEN, FORBIDDEN, FORBIDDEN, FORBIDDEN,
			      FORBIDDEN, FORBIDDEN, FORBIDDEN, FORBIDDEN,
			      FORBIDDEN, FORBIDDEN, FORBIDDEN, NO_PROTECTION,
			      FORBIDDEN, NO_PROTECTION);
	emi_mpu_set_protection(&region_info);
}
#else /* !CONFIG_MTK_EMI */
/*
 * X652 6.12: there is no mt_emi_api / CONFIG_MTK_EMI provider, so the two
 * functions above are rebuilt here from the 4.9 sources, with the same
 * region, range and permissions:
 *  - kalSetEmiMpuProtection(): empty on 4.9 MT6765 (above).
 *  - kalSetDrvEmiMpuProtection(): region 29 over the Wi-Fi reservation,
 *    domains 0 (AP) and 2 (CONNSYS) NO_PROTECTION, all other domains
 *    FORBIDDEN, LOCK. The stock X652 wlan_drv_gen4m.ko (4.9) builds exactly
 *    this request (region 29, apc[0] 0x80b6da28, apc[1] 0x00b6db6d) and
 *    passes it to the 4.9 kernel's emi_mpu_set_protection()
 *    (drivers/misc/mediatek/emi/submodule/mpu_v1.c:213), which issues one
 *    MTK_SIP_KERNEL_EMIMPU_SET SMC per domain group, group 1 first
 *    (start = addr >> 16 | region << 24, end = end >> 16 | group << 24;
 *    include/mt-plat/mtk_secure_api.h:121,199; EMI_MPU_ALIGN_BITS 16,
 *    16 domains = 2 groups: emi/mt6765/mt_emi_api.h:18-20). The SMC calls
 *    are the 4.9 ATF interface (same ATF on X652 under 6.12).
 * Hardening only: the region is read back first (MTK_SIP_KERNEL_EMIMPU_READ,
 * mpu_v1.c mpu_show) and never changed if it is already locked or already in
 * use for another range; nothing else of the EMI MPU is touched.
 * wlan_drv_gen4m.ko x652_emi_mpu=0 skips it (test switch).
 */
#include <linux/arm-smccc.h>

#define X652_SIP_EMIMPU_READ	0xC2000261	/* 0x82000261 | AARCH64 bit */
#define X652_SIP_EMIMPU_SET	0xC2000262	/* 0x82000262 | AARCH64 bit */
#define X652_EMI_DRAM_OFFSET	0x40000000ULL	/* mt_emi_api.h DRAM_OFFSET */
#define X652_EMI_ALIGN_BITS	16
#define X652_EMI_MPU_SA(r)	(0x100 + (r) * 4)	/* emi/mt6765/mt_emi.h */
#define X652_EMI_MPU_EA(r)	(0x200 + (r) * 4)
#define X652_EMI_MPU_APC(r, g)	(0x300 + (r) * 4 + (g) * 0x100)
#define X652_WIFI_MPU_REGION	29
#define X652_WIFI_MPU_APC0	0x80b6da28U	/* LOCK, d0/d2 NO_PROTECTION */
#define X652_WIFI_MPU_APC1	0x00b6db6dU	/* d8..d15 FORBIDDEN */

static bool x652_emi_mpu = true;
module_param(x652_emi_mpu, bool, 0444);
MODULE_PARM_DESC(x652_emi_mpu,
		 "Lock EMI MPU region 29 over the Wi-Fi reservation as 4.9 (default 1)");

static unsigned long x652_emimpu_smc(unsigned long fid, unsigned long a0,
				     unsigned long a1, unsigned long a2)
{
	struct arm_smccc_res res;

	arm_smccc_smc(fid, a0, a1, a2, 0, 0, 0, 0, &res);
	return res.a0;
}

void kalSetEmiMpuProtection(phys_addr_t emiPhyBase, bool enable)
{
}

void kalSetDrvEmiMpuProtection(phys_addr_t emiPhyBase, uint32_t offset,
			       uint32_t size)
{
	const unsigned int r = X652_WIFI_MPU_REGION;
	unsigned long long start = (unsigned long long)emiPhyBase + offset;
	unsigned long long end = start + size - 1;
	unsigned long sa, ea, apc0, apc1, want_sa, want_ea, ret1, ret0;

	if (!x652_emi_mpu) {
		pr_warn("X652 EMI MPU: region %u not set (x652_emi_mpu=0)\n", r);
		return;
	}
	if (!size || start < X652_EMI_DRAM_OFFSET || end < start ||
	    end > 0xffffffffULL ||
	    (start & ((1ULL << X652_EMI_ALIGN_BITS) - 1)) ||
	    ((end + 1) & ((1ULL << X652_EMI_ALIGN_BITS) - 1))) {
		pr_err("X652 EMI MPU: bad range 0x%llx-0x%llx, region %u not set\n",
		       start, end, r);
		return;
	}
	want_sa = (start - X652_EMI_DRAM_OFFSET) >> X652_EMI_ALIGN_BITS;
	want_ea = (end - X652_EMI_DRAM_OFFSET) >> X652_EMI_ALIGN_BITS;

	sa = x652_emimpu_smc(X652_SIP_EMIMPU_READ, X652_EMI_MPU_SA(r), 0, 0);
	ea = x652_emimpu_smc(X652_SIP_EMIMPU_READ, X652_EMI_MPU_EA(r), 0, 0);
	apc0 = x652_emimpu_smc(X652_SIP_EMIMPU_READ, X652_EMI_MPU_APC(r, 0), 0, 0);
	apc1 = x652_emimpu_smc(X652_SIP_EMIMPU_READ, X652_EMI_MPU_APC(r, 1), 0, 0);
	pr_info("X652 EMI MPU: region %u before: sa 0x%lx ea 0x%lx apc0 0x%lx apc1 0x%lx\n",
	       r, sa, ea, apc0, apc1);
	if (sa == want_sa && ea == want_ea && apc0 == X652_WIFI_MPU_APC0 &&
	    apc1 == X652_WIFI_MPU_APC1) {
		pr_info("X652 EMI MPU: region %u already set\n", r);
		return;
	}
	/* Not readable (SMC_UNK 0xffffffff / -1), locked, or already used for
	 * another range (any permission bits set): keep it as it is.
	 */
	if ((u32)sa == 0xffffffffU || (u32)apc0 == 0xffffffffU || apc0 || apc1) {
		pr_err("X652 EMI MPU: region %u in use or not readable, left unchanged\n", r);
		return;
	}

	/* Same order as 4.9 emi_mpu_set_protection(): group 1, then group 0
	 * (the group-0 word carries the lock bit).
	 */
	ret1 = x652_emimpu_smc(X652_SIP_EMIMPU_SET,
			       (start >> X652_EMI_ALIGN_BITS) | (r << 24),
			       (end >> X652_EMI_ALIGN_BITS) | (1UL << 24),
			       X652_WIFI_MPU_APC1);
	ret0 = x652_emimpu_smc(X652_SIP_EMIMPU_SET,
			       (start >> X652_EMI_ALIGN_BITS) | (r << 24),
			       (end >> X652_EMI_ALIGN_BITS) | (0UL << 24),
			       X652_WIFI_MPU_APC0);
	sa = x652_emimpu_smc(X652_SIP_EMIMPU_READ, X652_EMI_MPU_SA(r), 0, 0);
	ea = x652_emimpu_smc(X652_SIP_EMIMPU_READ, X652_EMI_MPU_EA(r), 0, 0);
	apc0 = x652_emimpu_smc(X652_SIP_EMIMPU_READ, X652_EMI_MPU_APC(r, 0), 0, 0);
	apc1 = x652_emimpu_smc(X652_SIP_EMIMPU_READ, X652_EMI_MPU_APC(r, 1), 0, 0);
	pr_info("X652 EMI MPU: region %u 0x%llx-0x%llx set ret %ld/%ld, after: sa 0x%lx ea 0x%lx apc0 0x%lx apc1 0x%lx (%s)\n",
	       r, start, end, (long)ret1, (long)ret0, sa, ea, apc0, apc1,
	       (sa == want_sa && ea == want_ea && apc0 == X652_WIFI_MPU_APC0 &&
		apc1 == X652_WIFI_MPU_APC1) ? "ok" : "MISMATCH");
}
#endif
