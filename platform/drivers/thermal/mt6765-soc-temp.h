/* SPDX-License-Identifier: GPL-2.0 */
/*
 * MT6765 temperature sensor calibration and conversion, integer for integer the
 * maths of the X652 4.9 driver (drivers/misc/mediatek/thermal/mt6765/src/mtk_tc.c:
 * tscpu_thermal_cal_prepare, eDataCorrector, tscpu_thermal_cal_prepare_2,
 * raw_to_temperature_roomt, temperature_to_raw_room). No kernel dependencies, so
 * tools/test_ci.py can build it on a host and check it.
 */
#ifndef MT6765_SOC_TEMP_H
#define MT6765_SOC_TEMP_H

#define MT6765_NUM_SENSORS	5
#define MT6765_CAL_WORDS	3

struct mt6765_cal {
	int oe;				/* ADC offset */
	int gain;			/* ADC gain * 10000 */
	int degc;			/* calibration temperature, 0.5 degree C */
	int slope;			/* signed */
	int x_roomt[MT6765_NUM_SENSORS];
	int calibrated;
};

static inline int mt6765_cal_range(int value, int low, int high, int fallback)
{
	return value < low || value > high ? fallback : value;
}

/* word[]: devinfo words 100, 101 and 102 (efuse cell 0x190, 12 bytes). */
static inline void mt6765_cal_init(struct mt6765_cal *cal, const unsigned int *word)
{
	const unsigned int w100 = word[0], w101 = word[1], w102 = word[2];
	int ge = 512, oe = 512, i;
	int vts[MT6765_NUM_SENSORS] = { 260, 260, 260, 260, 260 };

	cal->calibrated = w100 & 1;
	cal->degc = 40;
	cal->slope = 0;
	if (cal->calibrated) {
		ge = mt6765_cal_range((w101 >> 22) & 0x3ff, 265, 758, 512);
		oe = mt6765_cal_range((w101 >> 12) & 0x3ff, 265, 758, 512);
		vts[0] = (w100 >> 17) & 0x1ff;
		vts[1] = (w100 >> 8) & 0x1ff;
		vts[2] = w101 & 0x1ff;
		vts[3] = (w102 >> 23) & 0x1ff;
		vts[4] = (w102 >> 5) & 0x1ff;
		for (i = 0; i < MT6765_NUM_SENSORS; i++)
			vts[i] = mt6765_cal_range(vts[i], -8, 484, 260);
		cal->degc = mt6765_cal_range((w100 >> 1) & 0x3f, 1, 63, 40);
		if (w101 & (1U << 9))		/* id: the slope field is valid */
			cal->slope = (w100 >> 26) & 0x3f;
		if (w100 & (1U << 7))
			cal->slope = -cal->slope;
	}
	cal->oe = oe - 512;
	cal->gain = 10000 + (ge - 512) * 10000 / 4096;
	for (i = 0; i < MT6765_NUM_SENSORS; i++)
		cal->x_roomt[i] = (vts[i] + 3350 - cal->oe) * 10000 / 4096 * 10000 / cal->gain;
}

/* ADC reading to millidegrees C (0.1 degree steps). */
static inline int mt6765_raw_to_mcelsius(const struct mt6765_cal *cal, int sensor, int raw)
{
	int x = (((raw - cal->oe) * 10000) >> 12) * 10000 / cal->gain - cal->x_roomt[sensor];

	x = x * 15 / 18;
	return (cal->degc * 10 / 2 - x * 1000 / (1534 + cal->slope * 10)) * 100;
}

/* Millidegrees C to the ADC threshold of the hardware protection. */
static inline int mt6765_mcelsius_to_raw(const struct mt6765_cal *cal, int sensor, int mcelsius)
{
	int x = (mcelsius - cal->degc * 1000 / 2) * (1534 + cal->slope * 10) / 10 * 18 / 15;

	x = -x / 1000 + cal->x_roomt[sensor] * 10;
	return x * 4096 / 10000 * cal->gain / 100000 + cal->oe;
}

#endif
