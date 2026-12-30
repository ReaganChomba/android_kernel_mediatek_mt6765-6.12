// SPDX-License-Identifier: GPL-2.0
/*
 * X652 6.12: the 4.9 MD type / RAT ABI, which the stock Android 9 X652
 * ccci_mdinit (32-bit) speaks. Motorola's 4.19 tree replaced it with
 * ccci_util_md_rat.c (a different MD_CAP bit layout, a WM index and RAT
 * strings in CCCI_IOC_SET_BOOT_DATA), so CCCI_IOC_RELOAD_MD_TYPE,
 * CCCI_IOC_GET_MD_TYPE and the MISC_INFO_SBP_ID wmid of the runtime data
 * would not match what stock mdinit and the X652 modem image expect.
 *
 * Ported from 4.9 drivers/misc/mediatek/ccci_util/ccci_util_lib_fo.c:
 * MD_CAP_* (AP side) and *_AT_MD (MD side) :135-166, compatible_convert()
 * :238-255, ap_rat_bitmap_to_md_bitmap() :257-284, legacy_ubin_rat_map[]
 * :286-317, ubin_md_support_id_to_rat() :319-326, get_modem_support_cap()
 * :1508-1524, set_modem_support_cap() :1534-1550, get_wm_bitmap_for_ubin()
 * :1821-1843, check_md_type() :1896-1916, get_legacy_md_type() :1918-1942.
 * md_support[] starts as 4.9 cal_md_settings() sets it (:1612-1617): the LK
 * option opt_md<n>_support (X652: 9, CONFIG_MTK_MD1_SUPPORT=9).
 *
 * Not ported: the META/ADVMETA boot branches of get/set_modem_support_cap()
 * (meta_md_support[], meta_boot_arguments[]); 6.12 has no get_boot_mode().
 * The X652 6.12 port runs in normal boot only.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/spinlock.h>

#include "ccci_util_log.h"
#include "ccci_util_lib_main.h"

/* Bit map definition at AP side: 0 | 0 | C | Lf | Lt | W | T | G */
#define X49_MD_CAP_ENHANCE	(0x5A << 24)
#define X49_MD_CAP_GSM		(1 << 0)
#define X49_MD_CAP_TDS_CDMA	(1 << 1)
#define X49_MD_CAP_WCDMA	(1 << 2)
#define X49_MD_CAP_TDD_LTE	(1 << 3)
#define X49_MD_CAP_FDD_LTE	(1 << 4)
#define X49_MD_CAP_CDMA2000	(1 << 5)
#define X49_MD_CAP_MASK		(X49_MD_CAP_GSM | X49_MD_CAP_TDS_CDMA | \
				 X49_MD_CAP_WCDMA | X49_MD_CAP_TDD_LTE | \
				 X49_MD_CAP_FDD_LTE | X49_MD_CAP_CDMA2000)

/* Bit map definition at MD side: 0 | 0 | Lf | Lt | W | C | T | G */
#define X49_MD_CAP_GSM_AT_MD		(1 << 0)
#define X49_MD_CAP_TDS_CDMA_AT_MD	(1 << 1)
#define X49_MD_CAP_WCDMA_AT_MD		(1 << 3)
#define X49_MD_CAP_TDD_LTE_AT_MD	(1 << 4)
#define X49_MD_CAP_FDD_LTE_AT_MD	(1 << 5)
#define X49_MD_CAP_CDMA2000_AT_MD	(1 << 2)

#define X49_LEGACY_UBIN_START_ID	(8)
#define X49_LEGACY_UBIN_END_ID		(21)

static const unsigned int ubin_convert_table_src[] = {
	(X49_MD_CAP_GSM | X49_MD_CAP_TDD_LTE | X49_MD_CAP_FDD_LTE | X49_MD_CAP_CDMA2000),
	(X49_MD_CAP_GSM | X49_MD_CAP_WCDMA | X49_MD_CAP_CDMA2000)
};

static const unsigned int ubin_convert_table_des[] = {
	(X49_MD_CAP_GSM | X49_MD_CAP_WCDMA | X49_MD_CAP_TDD_LTE | X49_MD_CAP_FDD_LTE |
	 X49_MD_CAP_CDMA2000),
	(X49_MD_CAP_GSM | X49_MD_CAP_WCDMA | X49_MD_CAP_TDD_LTE | X49_MD_CAP_FDD_LTE |
	 X49_MD_CAP_CDMA2000)
};

static const unsigned int legacy_ubin_rat_map[] = {
	/* ultg */
	(X49_MD_CAP_FDD_LTE | X49_MD_CAP_TDD_LTE | X49_MD_CAP_TDS_CDMA | X49_MD_CAP_GSM),
	/* ulwg */
	(X49_MD_CAP_FDD_LTE | X49_MD_CAP_TDD_LTE | X49_MD_CAP_WCDMA | X49_MD_CAP_GSM),
	/* ulwtg */
	(X49_MD_CAP_FDD_LTE | X49_MD_CAP_TDD_LTE | X49_MD_CAP_WCDMA | X49_MD_CAP_TDS_CDMA |
	 X49_MD_CAP_GSM),
	/* ulwcg */
	(X49_MD_CAP_FDD_LTE | X49_MD_CAP_TDD_LTE | X49_MD_CAP_WCDMA | X49_MD_CAP_CDMA2000 |
	 X49_MD_CAP_GSM),
	/* ulwctg */
	(X49_MD_CAP_FDD_LTE | X49_MD_CAP_TDD_LTE | X49_MD_CAP_WCDMA | X49_MD_CAP_CDMA2000 |
	 X49_MD_CAP_TDS_CDMA | X49_MD_CAP_GSM),
	/* ulttg */
	(X49_MD_CAP_TDD_LTE | X49_MD_CAP_TDS_CDMA | X49_MD_CAP_GSM),
	/* ulfwg */
	(X49_MD_CAP_FDD_LTE | X49_MD_CAP_WCDMA | X49_MD_CAP_GSM),
	/* ulfwcg */
	(X49_MD_CAP_FDD_LTE | X49_MD_CAP_WCDMA | X49_MD_CAP_CDMA2000 | X49_MD_CAP_GSM),
	/* ulctg */
	(X49_MD_CAP_FDD_LTE | X49_MD_CAP_TDD_LTE | X49_MD_CAP_CDMA2000 | X49_MD_CAP_TDS_CDMA |
	 X49_MD_CAP_GSM),
	/* ultctg */
	(X49_MD_CAP_TDD_LTE | X49_MD_CAP_CDMA2000 | X49_MD_CAP_TDS_CDMA | X49_MD_CAP_GSM),
	/* ultwg */
	(X49_MD_CAP_TDD_LTE | X49_MD_CAP_WCDMA | X49_MD_CAP_GSM),
	/* ultwcg */
	(X49_MD_CAP_TDD_LTE | X49_MD_CAP_WCDMA | X49_MD_CAP_CDMA2000 | X49_MD_CAP_GSM),
	/* ulftg */
	(X49_MD_CAP_FDD_LTE | X49_MD_CAP_TDS_CDMA | X49_MD_CAP_GSM),
	/* ulfctg */
	(X49_MD_CAP_FDD_LTE | X49_MD_CAP_CDMA2000 | X49_MD_CAP_TDS_CDMA | X49_MD_CAP_GSM)
};

static DEFINE_SPINLOCK(md_support_lock);
static unsigned int md_support[MAX_MD_NUM_AT_LK];
static bool md_support_init[MAX_MD_NUM_AT_LK];

static unsigned int compatible_convert(unsigned int src_rat)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(ubin_convert_table_src); i++) {
		if (ubin_convert_table_src[i] == src_rat) {
			CCCI_UTIL_INF_MSG("ccci rat convert from 0x%x to 0x%x\r\n",
				src_rat, ubin_convert_table_des[i]);
			return ubin_convert_table_des[i];
		}
	}
	return src_rat;
}

static unsigned int ap_rat_bitmap_to_md_bitmap(unsigned int rat_cfg)
{
	unsigned int md_rat_cfg = 0;

	if (rat_cfg & X49_MD_CAP_GSM)
		md_rat_cfg |= X49_MD_CAP_GSM_AT_MD;
	if (rat_cfg & X49_MD_CAP_TDS_CDMA)
		md_rat_cfg |= X49_MD_CAP_TDS_CDMA_AT_MD;
	if (rat_cfg & X49_MD_CAP_WCDMA)
		md_rat_cfg |= X49_MD_CAP_WCDMA_AT_MD;
	if (rat_cfg & X49_MD_CAP_TDD_LTE)
		md_rat_cfg |= X49_MD_CAP_TDD_LTE_AT_MD;
	if (rat_cfg & X49_MD_CAP_FDD_LTE)
		md_rat_cfg |= X49_MD_CAP_FDD_LTE_AT_MD;
	if (rat_cfg & X49_MD_CAP_CDMA2000)
		md_rat_cfg |= X49_MD_CAP_CDMA2000_AT_MD;

	return md_rat_cfg;
}

static unsigned int ubin_md_support_id_to_rat(int md_support_id)
{
	if (md_support_id < X49_LEGACY_UBIN_START_ID)
		return 0;
	if (md_support_id > X49_LEGACY_UBIN_END_ID)
		return 0;
	return legacy_ubin_rat_map[md_support_id - X49_LEGACY_UBIN_START_ID];
}

int get_modem_support_cap(int md_id)
{
	char name[30];
	int val;
	unsigned long flags;

	if (md_id < 0 || md_id >= MAX_MD_NUM_AT_LK)
		return -1;
	spin_lock_irqsave(&md_support_lock, flags);
	if (!md_support_init[md_id]) {
		spin_unlock_irqrestore(&md_support_lock, flags);
		/* 4.9 cal_md_settings(): opt_md<n>_support from LK */
		snprintf(name, sizeof(name), "opt_md%d_support", md_id + 1);
		val = ccci_get_opt_val(name);
		spin_lock_irqsave(&md_support_lock, flags);
		if (!md_support_init[md_id]) {
			md_support[md_id] = val > 0 ? (unsigned int)val : 0;
			md_support_init[md_id] = true;
		}
	}
	val = (int)md_support[md_id];
	spin_unlock_irqrestore(&md_support_lock, flags);
	return val;
}
EXPORT_SYMBOL(get_modem_support_cap);

int set_modem_support_cap(int md_id, int new_val)
{
	unsigned long flags;

	if (md_id < 0 || md_id >= MAX_MD_NUM_AT_LK)
		return -1;
	CCCI_UTIL_INF_MSG("md%d: new mdtype(/wmid):0x%x\n", md_id + 1, new_val);
	spin_lock_irqsave(&md_support_lock, flags);
	md_support[md_id] = (unsigned int)new_val;
	md_support_init[md_id] = true;
	spin_unlock_irqrestore(&md_support_lock, flags);
	return 0;
}
EXPORT_SYMBOL(set_modem_support_cap);

unsigned int get_wm_bitmap_for_ubin(void)
{
	unsigned int rat_cfg = 0;
	int md_support_val;

	md_support_val = get_modem_support_cap(MD_SYS1);

	if (md_support_val < 0)
		goto _get_wm_id_done;

	if ((md_support_val & X49_MD_CAP_ENHANCE) == X49_MD_CAP_ENHANCE) {
		rat_cfg = (unsigned int)(md_support_val & X49_MD_CAP_MASK);
		goto _get_wm_id_done;
	}

	rat_cfg = ubin_md_support_id_to_rat(md_support_val);

_get_wm_id_done:
	rat_cfg = compatible_convert(rat_cfg);
	return ap_rat_bitmap_to_md_bitmap(rat_cfg);
}
EXPORT_SYMBOL(get_wm_bitmap_for_ubin);

int check_md_type(int data)
{
	unsigned int val = (unsigned int)data;
	int i;

	/* check ap view md type */
	if (val >= X49_LEGACY_UBIN_START_ID && val <= X49_LEGACY_UBIN_END_ID)
		return val;
	/* check md view md type */
	if ((val >> 8) == (X49_MD_CAP_ENHANCE >> 8)) {
		val &= X49_MD_CAP_MASK;
		val = compatible_convert(val);
		for (i = 0; i < ARRAY_SIZE(legacy_ubin_rat_map); i++) {
			if (val == legacy_ubin_rat_map[i])
				return X49_LEGACY_UBIN_START_ID + i;
		}
	}
	return 0;
}
EXPORT_SYMBOL(check_md_type);

int get_legacy_md_type(int md_id)
{
	int img_type;
	unsigned int val;
	int i;

	img_type = get_md_img_type(md_id);
	if (img_type < X49_LEGACY_UBIN_START_ID) /* Not ubin */
		return img_type;

	val = (unsigned int)get_modem_support_cap(md_id);
	if ((val & X49_MD_CAP_ENHANCE) == X49_MD_CAP_ENHANCE) {
		val &= X49_MD_CAP_MASK;
		val = compatible_convert(val);
		for (i = 0; i < ARRAY_SIZE(legacy_ubin_rat_map); i++) {
			if (val == legacy_ubin_rat_map[i])
				return X49_LEGACY_UBIN_START_ID + i;
		}
		return 0;
	}
	return val;
}
EXPORT_SYMBOL(get_legacy_md_type);
