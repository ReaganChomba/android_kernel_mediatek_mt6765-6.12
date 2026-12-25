// SPDX-License-Identifier: GPL-2.0
/*
 * X652 (MT6765) MD1 / CCCI stage-1 probe. Read only: this file contains no register,
 * PMIC, clock or memory write, and it requests no interrupt.
 *
 * It binds the donor "mediatek,mddriver" node (donor mt6765.dts:2061-2085), so it must be
 * dropped when the donor ccci_md_all is integrated. It never maps that node's own reg
 * (0x0d0cf000, MD L2SRAM) and reads no MD-side register (0x0dxxxxxx, 0x2xxxxxxx): 4.9
 * md_cd_start() powers MD before any of them, "do NOT touch MD register before this"
 * (eccci/modem_sys1.c:458).
 *
 * Reported at probe (dev_info lines "md: ...") and by sysfs "snapshot":
 *  1. What the stock LK passed. X652 LK writes ccci,modem_info_v2 and atag,mdinfo into
 *     /chosen (stock DT /chosen; board/loader-dt-contract.json /chosen writes; lk.bin
 *     0x2f420-0x2f44e). 4.9 reads both from /chosen (ccci_util_lib_fo.c:1248-1250,
 *     1280-1282); the donor reads ccci,modem_info_v2 from the mddriver node instead
 *     (donor ccci_util_lib_fo.c:819-830), so both places are checked.
 *  2. The /reserved-memory children LK adds for CCCI (mblock-<n>-ccci) against the 4.9
 *     normal-boot layout, and whether the kernel reserved them.
 *  3. If LK loaded an image: a read-only walk of LK's tag list (4.9 find_ccci_tag_inf,
 *     ccci_util_lib_fo.c:328-391) for hdr_count and hdr_tbl_inf (:887-895). 4.9 zeroes
 *     the tag area after parsing (:1286-1291); this probe does not. EMI MPU region 23
 *     (0x78000000-0x7816ffff) gives the AP domain 0 = NO_PROTECTION (pl_lk.txt:3871-3872,
 *     4.9 emi/submodule/mpu_v1.h:23).
 *  4. MD1 power state from always-on AP registers (SPM, INFRACFG_AO bus protection and
 *     srcclkena, TOPCKGEN md1 clock mode), compared with what LK's "[ccci-off]" path
 *     leaves: lk.bin 0x1af78 (calls 0x1ac54 with r0 = 0, the 4.9 MD1 power-down) runs in
 *     normal and in recovery mode (pl_lk.txt:3932, expdb_1:1675).
 *  5. VMODEM through the 6.12 MT6357 regulator (md-vmodem-supply): voltage and enable
 *     state only.
 *
 * lk.bin offsets are file offsets in smoke612_device_20261220/lk_dump_20261222/lk.bin
 * (Thumb-2, position independent). "ours" marks what no source does: bounds and refusals.
 */
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/string.h>

/* Bases checked before mapping (stock DT and merged 6.12 DT agree). */
#define INFRA_AO_BASE		0x10001000	/* infracfg_ao; 4.9 eccci/mt6765/ccci_platform.c:201-202 */
#define TOPCKGEN_BASE		0x10000000	/* 4.9 md_sys1_platform.c:235 "mediatek,topckgen" */
#define SPM_BASE		0x10006000	/* scpsys_clk reg 1: donor mt6765.dts:1198-1204 */
#define SCPSYS_CLK_SPM_IDX	1

/* SPM: 4.9 drivers/clk/mediatek/clk-mt6765-pg.c */
#define SPM_PWR_STATUS		0x180	/* :154 */
#define SPM_PWR_STATUS_2ND	0x184	/* :155 */
#define SPM_MD1_PWR_CON		0x320	/* :163 */
#define SPM_MD_SRAM_ISO_CON	0x394	/* :175 */
#define SPM_MD_EXTRA_PWR_CON	0x398	/* :176 */
#define MD1_PWR_STA		BIT(0)	/* :314 */
#define PWR_RST_B		BIT(0)	/* :140 */
#define PWR_ISO			BIT(1)	/* :141 */
#define PWR_ON			BIT(2)	/* :142 */
#define PWR_ON_2ND		BIT(3)	/* :143 */
#define PWR_CLK_DIS		BIT(4)	/* :144 */
#define MD1_SRAM_PDN		BIT(8)	/* :329 */
#define MD1_PWR_CON_MASK	(PWR_RST_B | PWR_ISO | PWR_ON | PWR_ON_2ND | PWR_CLK_DIS | MD1_SRAM_PDN)

/* INFRACFG_AO: clk-mt6765-pg.c:181-192, MD1 masks :221-228; eccci/mt6765/cldma_reg.h:28-42 */
#define IFR_PROTECTEN		0x220
#define IFR_PROTECTEN_STA1	0x228
#define IFR_PROTECTEN_1		0x250
#define IFR_PROTECTEN_STA1_1	0x258
#define MD1_PROT_STA1		(BIT(7) | BIT(3) | BIT(4))	/* step1_0 | step2_0 */
#define MD1_PROT_STA1_1		BIT(6)				/* step2_1 */
#define IFR_AP2MD_DUMMY		0x370	/* INFRA_AP2MD_DUMMY_REG, bit 0 */
#define IFR_MD_SRCCLKENA	0xf0c	/* INFRA_AO_MD_SRCCLKENA */
#define MD_SRCCLKENA_FIELD	0xff	/* md_sys1_platform.c:1211-1212 (on: 0x21), :1277 (off) */

/* TOPCKGEN CLK_MODE bits 8/9: md_sys1_platform.c:1181-1182 (on clears), :1288-1290 (off sets) */
#define TOPCK_CLK_MODE		0x000
#define TOPCK_MD1_CLK_GATED	(BIT(8) | BIT(9))

/* MD boot status in AP INFRACFG (scpsys_clk reg 3 = 0x1020e000): modem_reg_base.h:123-125 */
#define SCPSYS_CLK_INFRACFG_IDX	3
#define INFRACFG_BASE		0x1020e000
#define MD1_BOOT_STATS0		0x300
#define MD1_BOOT_STATS1		0x304

/* LK info: 4.9 ccci_util_lib_fo.c:64-98, 117-125 */
#define MAX_LK_INFO_SIZE	0x10000
#define CCCI_TAG_NAME_LEN_V2	64
#define CCCI_LK_INFO_VER_V2	2
#define MAX_MD_NUM_AT_LK	4
#define LK_INFO_V2_LEN		48	/* struct _ccci_lk_info_v2, 8-byte aligned; stock /chosen: 12 cells */
#define ATAG_MDINFO_DATA	0x41000806	/* :600 */
#define LK_TAG_MAX		64	/* ours; stock LK reports 0x1c (pl_lk.txt:3928) */

/* 4.9 vmd1_pmic_setting_on(): VMODEM vosel 0x30 = 0.8 V (pmic/mt6357/v1/pmic.c:41-58);
 * LK "latch VMODEM 800000 uV" (expdb_1_12bee03.log:52, pl_lk.txt:53). */
#define VMODEM_4_9_UV		800000

struct lk_tag_v2 {			/* struct _ccci_tag_v2, :93-98 */
	char name[CCCI_TAG_NAME_LEN_V2];
	__le32 data_offset;
	__le32 data_size;
	__le32 next_tag_offset;
};

struct lk_md_info {			/* struct _modem_info, :117-125 */
	__le64 base;
	__le32 size;
	u8 md_id;
	u8 err;
	u8 md_type;
	u8 ver;
	__le32 reserved[2];
};
static_assert(sizeof(struct lk_md_info) == 24);

/* 4.9 normal-boot carve-outs: LK pl_lk.txt:4258-4262, stock DT reserved-memory, board/loader-reservations.json:6-33 */
static const struct {
	u64 base, size;
	bool no_map;
} ccci_stock[] = {
	{ 0x78000000, 0x00170000, true },	/* AP-MD share memory; holds LK's tag list */
	{ 0xae000000, 0x10000000, false },	/* MD1 ROM/RAM (LK map:1) */
	{ 0x7c000000, 0x01600000, true },	/* CCB data buffer */
};

#define MD_REGIONS		4

struct md_region {
	char name[32];
	u64 base, size;
	bool no_map, kernel, stock;
};

struct md_probe {
	struct device *dev;
	void __iomem *spm, *infra_ao, *topck;
	struct regulator *vmodem;
	/* LK info, parsed once at probe */
	const char *v2_where;
	int v2_len;
	u64 lk_base;
	u32 lk_size, lk_flag;
	s32 lk_err, lk_ver, lk_tags, lk_md_err[MAX_MD_NUM_AT_LK];
	int mdinfo_len;
	u32 mdinfo_size, mdinfo_tag;
	u8 mdinfo[4];
	char mode[16], md1_support[8];
	struct md_region region[MD_REGIONS];
	int regions, regions_seen;
	char tags[256];
	u32 boot_status_dt;
};

static u32 le32_at(const u8 *p)
{
	__le32 v;

	memcpy(&v, p, sizeof(v));
	return le32_to_cpu(v);
}

static u32 spm(struct md_probe *m, u32 off) { return readl(m->spm + off); }
static u32 ifr(struct md_probe *m, u32 off) { return readl(m->infra_ao + off); }

/* /chosen ccci,modem_info_v2 as 4.9 lk_info_parsing_v2() reads it (memcpy of LK's LE struct, :1069) */
static void parse_lk_info(struct md_probe *m)
{
	struct device_node *chosen = of_find_node_by_path("/chosen");
	const u8 *p = NULL;
	int len = 0, i;

	m->v2_where = "absent";
	if (chosen)
		p = of_get_property(chosen, "ccci,modem_info_v2", &len);
	if (p) {
		m->v2_where = "chosen";
	} else {
		p = of_get_property(m->dev->of_node, "ccci,modem_info_v2", &len);
		if (p)
			m->v2_where = "mddriver";
	}
	m->v2_len = p ? len : -1;
	if (p && len >= LK_INFO_V2_LEN) {
		m->lk_base = (u64)le32_at(p + 4) << 32 | le32_at(p);
		m->lk_size = le32_at(p + 8);
		m->lk_err = (s32)le32_at(p + 12);
		m->lk_ver = (s32)le32_at(p + 16);
		m->lk_tags = (s32)le32_at(p + 20);
		m->lk_flag = le32_at(p + 24);
		for (i = 0; i < MAX_MD_NUM_AT_LK; i++)
			m->lk_md_err[i] = (s32)le32_at(p + 28 + 4 * i);
	}

	/* atag,mdinfo: <size (3 words), ATAG_MDINFO_DATA, u8[4]> (4.9 parse_meta_boot_arguments, :604-631) */
	p = chosen ? of_get_property(chosen, "atag,mdinfo", &len) : NULL;
	m->mdinfo_len = p ? len : -1;
	if (p && len >= 12) {
		m->mdinfo_size = le32_at(p);
		m->mdinfo_tag = le32_at(p + 4);
		memcpy(m->mdinfo, p + 8, sizeof(m->mdinfo));
	}
	of_node_put(chosen);
}

/* /firmware/android, written by LK (loader-dt-contract.json /firmware/android). serialno is never read. */
static void parse_android(struct md_probe *m)
{
	struct device_node *np = of_find_node_by_path("/firmware/android");
	const char *s;

	strscpy(m->mode, "(absent)", sizeof(m->mode));
	strscpy(m->md1_support, "(absent)", sizeof(m->md1_support));
	if (!np)
		return;
	if (!of_property_read_string(np, "mode", &s))
		strscpy(m->mode, s, sizeof(m->mode));
	if (!of_property_read_string(np, "opt_md1_support", &s))
		strscpy(m->md1_support, s, sizeof(m->md1_support));
	of_node_put(np);
}

/* Every /reserved-memory child named *ccci*; reg must be 2+2 cells (loader-dt-contract.json). */
static void parse_regions(struct md_probe *m)
{
	struct device_node *parent = of_find_node_by_path("/reserved-memory"), *child;
	struct reserved_mem *rmem;
	struct md_region *r;
	struct resource res;
	size_t i;

	if (!parent)
		return;
	for_each_child_of_node(parent, child) {
		if (!strstr(child->full_name, "ccci"))
			continue;
		m->regions_seen++;
		if (m->regions >= MD_REGIONS || of_address_to_resource(child, 0, &res))
			continue;
		r = &m->region[m->regions++];
		strscpy(r->name, child->full_name, sizeof(r->name));
		r->base = res.start;
		r->size = resource_size(&res);
		r->no_map = of_property_read_bool(child, "no-map");
		rmem = of_reserved_mem_lookup(child);
		r->kernel = rmem && rmem->base == r->base && rmem->size == r->size;
		for (i = 0; i < ARRAY_SIZE(ccci_stock); i++)
			if (r->base == ccci_stock[i].base && r->size == ccci_stock[i].size &&
			    r->no_map == ccci_stock[i].no_map)
				r->stock = true;
	}
	of_node_put(parent);
}

/*
 * Read-only walk of LK's tag list, only inside a kernel-reserved no-map ccci region (ours).
 * Tag layout and walk: 4.9 find_ccci_tag_inf(), ccci_util_lib_fo.c:355-391 (offsets are from
 * the list base). hdr_tbl_inf records: md_mem_info_parsing(), :887-899.
 */
static void walk_tags(struct md_probe *m)
{
	struct lk_md_info rec[MAX_MD_NUM_AT_LK];
	const struct md_region *r = NULL;
	u32 off = 0, doff, dsz, next, hdr_count = 0, nrec = 0, walked = 0;
	bool have_count = false;
	struct lk_tag_v2 t;
	void __iomem *p;
	size_t n = 0;
	__le32 v;
	int i;

	if (!m->lk_base) {
		strscpy(m->tags, m->lk_err ? "skipped: LK load error" : "skipped: LK reports no image",
			sizeof(m->tags));
		return;
	}
	if (m->lk_ver != CCCI_LK_INFO_VER_V2 || m->lk_size < sizeof(t) || m->lk_size > MAX_LK_INFO_SIZE ||
	    m->lk_tags <= 0 || m->lk_tags > LK_TAG_MAX) {
		scnprintf(m->tags, sizeof(m->tags), "refused: ver %d size %#x tags %d out of range",
			  m->lk_ver, m->lk_size, m->lk_tags);
		return;
	}
	for (i = 0; i < m->regions; i++)
		if (m->region[i].kernel && m->region[i].no_map && m->lk_base >= m->region[i].base &&
		    m->lk_base + m->lk_size <= m->region[i].base + m->region[i].size)
			r = &m->region[i];
	if (!r) {
		strscpy(m->tags, "refused: tag list not inside a kernel-reserved no-map ccci region",
			sizeof(m->tags));
		return;
	}
	p = ioremap(m->lk_base, m->lk_size);	/* 4.9 :1105-1106 maps MAX_LK_INFO_SIZE; ours maps lk_size only */
	if (!p) {
		strscpy(m->tags, "refused: ioremap failed", sizeof(m->tags));
		return;
	}
	for (i = 0; i < m->lk_tags; i++) {
		if (off > m->lk_size - sizeof(t))
			break;
		memcpy_fromio(&t, p + off, sizeof(t));
		t.name[sizeof(t.name) - 1] = '\0';
		doff = le32_to_cpu(t.data_offset);
		dsz = le32_to_cpu(t.data_size);
		next = le32_to_cpu(t.next_tag_offset);
		if (doff > m->lk_size || dsz > m->lk_size - doff)
			break;
		walked++;
		if (!strcmp(t.name, "hdr_count") && dsz >= sizeof(v)) {
			memcpy_fromio(&v, p + doff, sizeof(v));
			hdr_count = le32_to_cpu(v);
			have_count = true;
		} else if (!strcmp(t.name, "hdr_tbl_inf")) {
			nrec = min_t(u32, dsz, sizeof(rec)) / sizeof(rec[0]);
			memcpy_fromio(rec, p + doff, nrec * sizeof(rec[0]));
		}
		off = next;
	}
	iounmap(p);
	n = scnprintf(m->tags, sizeof(m->tags), "walked %u/%d in %s, hdr_count %s%u", walked,
		      m->lk_tags, r->name, have_count ? "" : "(none) ", hdr_count);
	for (i = 0; i < (int)min(nrec, hdr_count); i++)
		n += scnprintf(m->tags + n, sizeof(m->tags) - n,
			       "; md_id %u base %#llx size %#x errno %d type %u ver %u",
			       rec[i].md_id, (unsigned long long)le64_to_cpu(rec[i].base),
			       le32_to_cpu(rec[i].size), (s8)rec[i].err, rec[i].md_type, rec[i].ver);
}

/* State lk.bin 0x1af78 leaves when MD1 is not efused (0x1af7a-0x1af84): count of matching checks. */
static int lk_off_checks(struct md_probe *m, int *total)
{
	int ok = 0;

	*total = 7;
	/* 0x1ad1c-0x1ad26: waits for PWR_STATUS and PWR_STATUS_2ND bit 0 clear */
	ok += !((spm(m, SPM_PWR_STATUS) | spm(m, SPM_PWR_STATUS_2ND)) & MD1_PWR_STA);
	/* 0x1acee/0x1acf6/0x1ad06/0x1ad0e/0x1ad16/0x1ad34: CLK_DIS, ISO, SRAM_PDN set; ON, ON_2ND, RST_B clear */
	ok += (spm(m, SPM_MD1_PWR_CON) & MD1_PWR_CON_MASK) == (PWR_ISO | PWR_CLK_DIS | MD1_SRAM_PDN);
	/* 0x1ace2: MD_EXTRA_PWR_CON |= 1; 0x1acfe: MD_SRAM_ISO_CON &= ~1 */
	ok += (spm(m, SPM_MD_EXTRA_PWR_CON) & BIT(0)) && !(spm(m, SPM_MD_SRAM_ISO_CON) & BIT(0));
	/* 0x1ac7a-0x1aca0: PROTECTEN_SET 0x80 then 0x18, acks in STA1 */
	ok += (ifr(m, IFR_PROTECTEN_STA1) & MD1_PROT_STA1) == MD1_PROT_STA1;
	/* 0x1acb2-0x1acba: PROTECTEN_1_SET 0x40, ack in STA1_1 */
	ok += !!(ifr(m, IFR_PROTECTEN_STA1_1) & MD1_PROT_STA1_1);
	/* 0x1af96-0x1afaa: TOPCKGEN 0x10000000 |= 0x300 */
	ok += (readl(m->topck + TOPCK_CLK_MODE) & TOPCK_MD1_CLK_GATED) == TOPCK_MD1_CLK_GATED;
	/* 0x1afae-0x1afb4: 0x10001f0c &= ~0xff ("src clk ena = 0x1006300", pl_lk.txt:3932) */
	ok += !(ifr(m, IFR_MD_SRCCLKENA) & MD_SRCCLKENA_FIELD);
	return ok;
}

static const char *lk_image(struct md_probe *m)
{
	if (m->v2_len < LK_INFO_V2_LEN)
		return "unknown (no lk_info_v2)";
	if (!m->lk_base)
		return m->lk_err ? "load error" : "not loaded";	/* 4.9 ccci_util_lib_fo.c:1083-1094 */
	return "loaded";
}

static int snapshot(struct md_probe *m, char *buf, size_t size)
{
	u32 sta = spm(m, SPM_PWR_STATUS), sta2 = spm(m, SPM_PWR_STATUS_2ND);
	bool md_on = (sta & MD1_PWR_STA) && (sta2 & MD1_PWR_STA);
	int i, ok, total, uv = -ENODEV, en = -ENODEV;
	size_t n;

	n = scnprintf(buf, size,
		"lk: modem_info_v2 %s len %d base %#llx size %#x err %d ver %d tags %d flag %#x ld_errno %d %d %d %d: %s\n",
		m->v2_where, m->v2_len, (unsigned long long)m->lk_base, m->lk_size, m->lk_err, m->lk_ver,
		m->lk_tags, m->lk_flag, m->lk_md_err[0], m->lk_md_err[1], m->lk_md_err[2],
		m->lk_md_err[3], lk_image(m));
	n += scnprintf(buf + n, size - n,
		"lk: atag,mdinfo len %d size %u tag %#x (%s) val %02x %02x %02x %02x; android mode %s opt_md1_support %s\n",
		m->mdinfo_len, m->mdinfo_size, m->mdinfo_tag,
		m->mdinfo_tag == ATAG_MDINFO_DATA ? "ok" : "unexpected", m->mdinfo[0], m->mdinfo[1],
		m->mdinfo[2], m->mdinfo[3], m->mode, m->md1_support);
	n += scnprintf(buf + n, size - n, "resv: %d ccci carve-out(s)\n", m->regions_seen);
	for (i = 0; i < m->regions; i++)
		n += scnprintf(buf + n, size - n, "resv: %s [%#llx +%#llx] %s kernel=%s stock=%s\n",
			       m->region[i].name, (unsigned long long)m->region[i].base,
			       (unsigned long long)m->region[i].size, m->region[i].no_map ? "no-map" : "map",
			       m->region[i].kernel ? "reserved" : "NOT-reserved",
			       m->region[i].stock ? "yes" : "no");
	n += scnprintf(buf + n, size - n, "tags: %s\n", m->tags);
	n += scnprintf(buf + n, size - n,
		"spm: pwr_status %#x 2nd %#x md1 %s md1_pwr_con %#x md_sram_iso_con %#x md_extra_pwr_con %#x\n",
		sta, sta2, md_on ? "on" : ((sta | sta2) & MD1_PWR_STA) ? "partial" : "off",
		spm(m, SPM_MD1_PWR_CON), spm(m, SPM_MD_SRAM_ISO_CON), spm(m, SPM_MD_EXTRA_PWR_CON));
	n += scnprintf(buf + n, size - n,
		"infra: protecten %#x sta1 %#x protecten_1 %#x sta1_1 %#x md1_prot %s ap2md_dummy %#x md_srcclkena %#x\n",
		ifr(m, IFR_PROTECTEN), ifr(m, IFR_PROTECTEN_STA1), ifr(m, IFR_PROTECTEN_1),
		ifr(m, IFR_PROTECTEN_STA1_1),
		((ifr(m, IFR_PROTECTEN_STA1) & MD1_PROT_STA1) == MD1_PROT_STA1 &&
		 (ifr(m, IFR_PROTECTEN_STA1_1) & MD1_PROT_STA1_1)) ? "set" : "partly-or-not-set",
		ifr(m, IFR_AP2MD_DUMMY), ifr(m, IFR_MD_SRCCLKENA));
	n += scnprintf(buf + n, size - n, "topck: clk_mode %#x md1_clk %s\n", readl(m->topck + TOPCK_CLK_MODE),
		       (readl(m->topck + TOPCK_CLK_MODE) & TOPCK_MD1_CLK_GATED) == TOPCK_MD1_CLK_GATED ?
		       "gated" : "not-gated");
	if (md_on) {
		/* Only with MD1 powered (ours); 4.9 reads 3 times and keeps the 3rd (md_sys1_platform.c:383-396) */
		struct device_node *np = of_parse_phandle(m->dev->of_node, "clocks", 0);
		struct resource res;
		void __iomem *b = NULL;
		u32 s0 = 0, s1 = 0;

		if (np && !of_address_to_resource(np, SCPSYS_CLK_INFRACFG_IDX, &res) &&
		    res.start == INFRACFG_BASE)
			b = of_iomap(np, SCPSYS_CLK_INFRACFG_IDX);
		of_node_put(np);
		if (b) {
			readl(b + MD1_BOOT_STATS0);
			readl(b + MD1_BOOT_STATS0);
			s0 = readl(b + MD1_BOOT_STATS0);
			readl(b + MD1_BOOT_STATS1);
			readl(b + MD1_BOOT_STATS1);
			s1 = readl(b + MD1_BOOT_STATS1);
			iounmap(b);
		}
		n += scnprintf(buf + n, size - n, "boot_status: %s %#x %#x (donor DT expects %#x after MD boot)\n",
			       b ? "read" : "unmapped", s0, s1, m->boot_status_dt);
	} else {
		n += scnprintf(buf + n, size - n, "boot_status: not read (MD1 off)\n");
	}
	if (!IS_ERR_OR_NULL(m->vmodem)) {
		uv = regulator_get_voltage(m->vmodem);
		en = regulator_is_enabled(m->vmodem);
	}
	n += scnprintf(buf + n, size - n, "vmodem: %d uV enabled %d (4.9 sets %d uV)\n", uv, en,
		       VMODEM_4_9_UV);
	ok = lk_off_checks(m, &total);
	n += scnprintf(buf + n, size - n, "verdict: lk image %s, md1 %s, lk-off state %d/%d, vmodem %s\n",
		       lk_image(m), md_on ? "on" : "off", ok, total,
		       uv == VMODEM_4_9_UV ? "as 4.9" : "differs");
	return n;
}

static ssize_t snapshot_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return snapshot(dev_get_drvdata(dev), buf, PAGE_SIZE);
}
static DEVICE_ATTR_RO(snapshot);

static struct attribute *md_attrs[] = { &dev_attr_snapshot.attr, NULL };
ATTRIBUTE_GROUPS(md);

/* of_iomap of a phandle target's reg[idx] after checking its base (ours); no request: others own them */
static void __iomem *map_checked(struct device *dev, const char *prop, int idx, phys_addr_t want)
{
	struct device_node *np = of_parse_phandle(dev->of_node, prop, 0);
	void __iomem *base = NULL;
	struct resource res;

	if (np && !of_address_to_resource(np, idx, &res) && res.start == want &&
	    resource_size(&res) >= 0x1000)
		base = of_iomap(np, idx);
	else
		dev_err(dev, "md: %s reg %d is not %pa\n", prop, idx, &want);
	of_node_put(np);
	return base;
}

static void md_unmap(struct md_probe *m)
{
	if (m->spm)
		iounmap(m->spm);
	if (m->infra_ao)
		iounmap(m->infra_ao);
	if (m->topck)
		iounmap(m->topck);
}

static int md_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct md_probe *m;
	char *buf, *s, *line;

	m = devm_kzalloc(dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	m->dev = dev;
	m->vmodem = devm_regulator_get_optional(dev, "md-vmodem");
	if (PTR_ERR(m->vmodem) == -EPROBE_DEFER)
		return -EPROBE_DEFER;
	/* ccci-infracfg/ccci-topckgen: donor mt6765.dts:2082-2083; SPM via the MD1 clock provider */
	m->infra_ao = map_checked(dev, "ccci-infracfg", 0, INFRA_AO_BASE);
	m->topck = map_checked(dev, "ccci-topckgen", 0, TOPCKGEN_BASE);
	m->spm = map_checked(dev, "clocks", SCPSYS_CLK_SPM_IDX, SPM_BASE);
	if (!m->infra_ao || !m->topck || !m->spm) {
		md_unmap(m);
		return -ENODEV;
	}
	of_property_read_u32(dev->of_node, "mediatek,boot-status-value", &m->boot_status_dt);
	parse_lk_info(m);
	parse_android(m);
	parse_regions(m);
	walk_tags(m);
	platform_set_drvdata(pdev, m);

	buf = kmalloc(PAGE_SIZE, GFP_KERNEL);
	if (buf) {
		snapshot(m, buf, PAGE_SIZE);
		for (s = buf; (line = strsep(&s, "\n")) && *line; )
			dev_info(dev, "md: %s\n", line);
		kfree(buf);
	}
	return 0;
}

static void md_remove(struct platform_device *pdev)
{
	md_unmap(platform_get_drvdata(pdev));
}

static const struct of_device_id md_ids[] = {
	{ .compatible = "mediatek,mddriver" },
	{ }
};
MODULE_DEVICE_TABLE(of, md_ids);

static struct platform_driver md_driver = {
	.probe = md_probe,
	.remove = md_remove,
	.driver = {
		.name = "x652-md-probe",
		.of_match_table = md_ids,
		.dev_groups = md_groups,
	},
};
module_platform_driver(md_driver);
MODULE_DESCRIPTION("X652 MT6765 MD1/CCCI stage-1 probe (read only)");
MODULE_LICENSE("GPL");
