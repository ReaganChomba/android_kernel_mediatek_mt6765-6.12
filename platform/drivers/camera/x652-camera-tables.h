/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * X652 camera slots, power sequences and ID reads, as the working 4.9 kernel has them.
 * V49 = drivers/misc/mediatek/imgsensor/src of the 4.9 tree:
 *   pins, levels, providers       mt6765/camera_hw/imgsensor_cfg_table.h:33-101 (MIPI_SWITCH off)
 *   routing and sequences         mt6765/camera_project/x652_h627/board_power.h:13-49
 *   pinctrl state names           mt6765/camera_hw/gpio/gpio.c:16-67, mclk/mclk.c (cam0..cam4)
 *   supply names                  mt6765/camera_hw/regulator/regulator.c:36-60, offsets :258-271
 *   slot -> sensor                mt6765/camera_project/x652_h627/slot_selection.h + x652_h627_defconfig:7-11
 *   ID reads                      recovered/samsung_open.c:20-110, recovered/main2_lifecycle.c:16-92,
 *                                 recovered/gc5035_open.c:16-55, gc6153_serial_yuv/gc6153_x652.c:15-36
 * camera_hw_test.c checks the routing and sequences against board_power.h itself.
 */
#ifndef X652_CAMERA_TABLES_H
#define X652_CAMERA_TABLES_H

enum x652_pin { X652_NONE, X652_PDN, X652_RST, X652_AVDD, X652_DVDD, X652_DOVDD, X652_AFVDD, X652_MCLK,
		X652_PINS };
#define X652_HIGH 11	/* IMGSENSOR_HW_PIN_STATE_LEVEL_HIGH */

/* Level -> microvolts, regulator.h:29-41. Only 1.2, 1.8 and 2.8 V occur below. */
static const int x652_uv[X652_HIGH] = {
	0, 1000000, 1100000, 1200000, 1210000, 1220000, 1500000, 1800000, 2500000, 2800000, 2900000,
};

/*
 * Provider ids in hw_open order (imgsensor_cfg_table.c:26-31). A pin missing from the routing
 * table stays 0 in 4.9's zeroed table, so it goes to the regulator provider, which ignores
 * everything but AVDD..DOVDD below LEVEL_HIGH (regulator.c:252-256). AFVDD is such a pin.
 */
enum x652_provider { X652_REG, X652_GPIO, X652_CLK };

/* pin_off_delay is not listed: 4.9 waits pin_on_delay before each off step (imgsensor_hw.c:159). */
struct x652_step {
	u8 pin, on, delay_ms, off;
};

struct x652_id {
	u8 addr[2];		/* 8-bit write ids, tried in this order; 7-bit = id >> 1 (imgsensor_i2c.c:233) */
	u8 tries[2];
	u8 reg_bytes;		/* register address width */
	u16 reg_hi, reg_lo;	/* one data byte each */
	bool page;		/* SP250A writes 0x00 to 0xfd before each read pair */
	u16 expect;
	u16 reported;		/* what 4.9 hands to the HAL */
};

struct x652_sensor {
	const char *name;
	struct x652_id id;
	unsigned int steps;
	struct x652_step seq[12];
};

#define SEQ(...) .seq = { __VA_ARGS__ }, \
	.steps = sizeof((struct x652_step[]){ __VA_ARGS__ }) / sizeof(struct x652_step)

static const struct x652_sensor x652_s5k3p9sx = {
	"s5k3p9sx_mipi_raw", { { 0x20, 0x5a }, { 2, 1 }, 2, 0x0000, 0x0001, false, 0x3109, 0x310a },
	SEQ({ 2, 0, 0, 0 }, { 4, 3, 1, 0 }, { 3, 9, 1, 0 }, { 5, 7, 1, 0 }, { 6, 9, 5, 0 },
	    { 2, 11, 1, 0 }, { 7, 11, 0, 0 }),
};
static const struct x652_sensor x652_s5kgd1 = {
	"s5kgd1_mipi_raw", { { 0x5a }, { 2 }, 2, 0x0000, 0x0001, false, 0x0841, 0x0841 },
	SEQ({ 2, 0, 0, 0 }, { 4, 2, 1, 0 }, { 3, 9, 1, 0 }, { 5, 7, 1, 0 }, { 2, 11, 1, 0 },
	    { 7, 11, 0, 0 }),
};
static const struct x652_sensor x652_sp250a = {
	"sp250a_mipi_raw", { { 0x78, 0x7a }, { 2, 2 }, 1, 0x02, 0x03, true, 0x250a, 0x250a },
	SEQ({ 1, 0, 0, 11 }, { 2, 0, 0, 0 }, { 1, 11, 0, 11 }, { 5, 7, 2, 0 }, { 4, 3, 2, 0 },
	    { 3, 9, 7, 0 }, { 7, 11, 0, 0 }, { 1, 0, 15, 11 }, { 7, 11, 0, 0 }, { 2, 11, 15, 0 }),
};
static const struct x652_sensor x652_ov2685 = {
	"ov2685_mipi_raw", { { 0x78, 0x20 }, { 2, 2 }, 2, 0x300a, 0x300b, false, 0x2685, 0x2685 },
	SEQ({ 2, 0, 0, 0 }, { 5, 7, 0, 0 }, { 3, 9, 0, 0 }, { 2, 11, 1, 0 }, { 7, 11, 1, 0 }),
};
static const struct x652_sensor x652_gc5035 = {
	"gc5035_mipi_raw", { { 0x6e, 0x7e }, { 2, 2 }, 1, 0xf0, 0xf1, false, 0x5035, 0x5035 },
	SEQ({ 1, 0, 0, 0 }, { 2, 0, 0, 0 }, { 5, 7, 1, 0 }, { 4, 3, 1, 0 }, { 3, 9, 1, 0 },
	    { 6, 9, 1, 0 }, { 7, 11, 0, 0 }, { 1, 11, 0, 0 }, { 2, 11, 5, 0 }),
};
static const struct x652_sensor x652_gc6153 = {
	"gc6153_serial_yuv", { { 0x80 }, { 2 }, 1, 0xf0, 0xf1, false, 0x6153, 0x6153 },
	SEQ({ 1, 11, 1, 0 }, { 3, 9, 1, 0 }, { 7, 11, 1, 0 }, { 1, 0, 1, 11 }, { 1, 11, 1, 0 },
	    { 1, 0, 1, 0 }),
};
#undef SEQ

struct x652_slot {
	const char *bus;		/* compatible of the 4.9 I2C client node; its parent is the bus */
	u8 route[X652_PINS];
	const char *state[8];		/* gpio.c order: PDN H/L, RST H/L, VCAMA H/L, VCAMD H/L */
	const char *mclk[2];		/* on, off */
	const char *supply[3];		/* AVDD, DVDD, DOVDD */
	const struct x652_sensor *sensor[2];
};

#define X652_SLOTS 5
#define GP X652_GPIO
static const struct x652_slot x652_slots[X652_SLOTS] = {
	{ "mediatek,camera_main",
	  { [X652_MCLK] = X652_CLK, [X652_AVDD] = GP, [X652_DOVDD] = X652_REG, [X652_DVDD] = GP,
	    [X652_PDN] = GP, [X652_RST] = GP },
	  { "cam0_pnd1", "cam0_pnd0", "cam0_rst1", "cam0_rst0", "cam0_vcama_on", "cam0_vcama_off",
	    "cam0_vcamd_on", "cam0_vcamd_off" },
	  { "cam0_mclk_on", "cam0_mclk_off" }, { "vcama", "vcamd", "vcamio" }, { &x652_s5k3p9sx } },
	{ "mediatek,camera_sub",
	  { [X652_MCLK] = X652_CLK, [X652_AVDD] = X652_REG, [X652_DOVDD] = X652_REG, [X652_DVDD] = GP,
	    [X652_PDN] = GP, [X652_RST] = GP },
	  { "cam1_pnd1", "cam1_pnd0", "cam1_rst1", "cam1_rst0", "cam1_vcama_on", "cam1_vcama_off",
	    "cam1_vcamd_on", "cam1_vcamd_off" },
	  { "cam1_mclk_on", "cam1_mclk_off" }, { "vcama_sub", "vcamd_sub", "vcamio_sub" }, { &x652_s5kgd1 } },
	{ "mediatek,camera_main_two",
	  { [X652_MCLK] = X652_CLK, [X652_AVDD] = X652_REG, [X652_DOVDD] = X652_REG, [X652_DVDD] = GP,
	    [X652_PDN] = GP, [X652_RST] = GP },
	  { "cam2_pnd1", "cam2_pnd0", "cam2_rst1", "cam2_rst0", "cam2_vcama_on", "cam2_vcama_off" },
	  { "cam2_mclk_on", "cam2_mclk_off" }, { "vcama_main2", "vcamd_main2", "vcamio_main2" },
	  { &x652_sp250a, &x652_ov2685 } },
	{ "mediatek,camera_sub_two",
	  { [X652_MCLK] = X652_CLK, [X652_AVDD] = X652_REG, [X652_DOVDD] = X652_REG, [X652_DVDD] = X652_REG,
	    [X652_PDN] = GP, [X652_RST] = GP },
	  { "cam3_pnd1", "cam3_pnd0", "cam3_rst1", "cam3_rst0" },
	  { "cam3_mclk_on", "cam3_mclk_off" }, { "vcama_sub2", "vcamd_sub2", "vcamio_sub2" }, { &x652_gc5035 } },
	{ "mediatek,camera_main_three",
	  { [X652_MCLK] = X652_CLK, [X652_AVDD] = X652_REG, [X652_DOVDD] = X652_REG, [X652_DVDD] = X652_REG,
	    [X652_PDN] = GP, [X652_RST] = GP },
	  { "cam4_pnd1", "cam4_pnd0" },
	  { "cam4_mclk_on", "cam4_mclk_off" }, { "vcama_main3", "vcamd_main3", "vcamio_main3" }, { &x652_gc6153 } },
};
#undef GP

#endif
