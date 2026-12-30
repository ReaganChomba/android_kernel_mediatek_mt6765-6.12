// SPDX-License-Identifier: GPL-2.0
/* Native callbacks for the recovered X652 auxiliary brightness sensor.
 * This deliberately preserves the stock no-op resolution/control callbacks;
 * GC6153 is not advertised as an ordinary image-producing RAW sensor.
 */
#include <linux/kernel.h>
#include "kd_camera_typedef.h"
#include "kd_imgsensor.h"
#include "kd_imgsensor_define.h"
#include "kd_imgsensor_errcode.h"

extern int iReadRegI2CTiming(u8 *, u16, u8 *, u16, u16, u16);
extern int iWriteRegI2CTiming(u8 *, u16, u16, u16);

static u16 gc6153_read(u8 reg)
{
	u8 value = 0;
	int ret = iReadRegI2CTiming(&reg, 1, &value, 1, 0x80, 400);

	return ret < 0 ? (u16)ret : value;
}

static void gc6153_id(u32 *out)
{
	unsigned int i;

	for (i = 0; i < 2; i++) {
		u16 high = gc6153_read(0xf0);
		u16 low = gc6153_read(0xf1);

		*out = ((u32)high << 8) | low;
		if (*out == 0x6153)
			return;
	}
	*out = ~0U;
}

static u32 gc6153_open(void)
{
	static const u8 init[][2] = {
#include "gc6153_init.inc"
	};
	u32 id;
	unsigned int i;

	gc6153_id(&id);
	if (id != 0x6153)
		return ERROR_SENSOR_CONNECT_FAIL;
	for (i = 0; i < ARRAY_SIZE(init); i++) {
		u8 transfer[] = { init[i][0], init[i][1] };

		iWriteRegI2CTiming(transfer, sizeof(transfer), 0x80, 400);
	}
	pr_info("X652 GC6153 brightness %d\n", (s16)gc6153_read(0x93));
	return ERROR_NONE;
}

static u32 gc6153_info(enum MSDK_SCENARIO_ID_ENUM scenario,
		MSDK_SENSOR_INFO_STRUCT *info, MSDK_SENSOR_CONFIG_STRUCT *config)
{
	info->SensorClockFreq = 24;
	info->SensorClockPolarity = 1;
	info->SensorClockFallingPolarity = 1;
	info->SensorClockRisingCount = 0;
	info->SensorClockFallingCount = 2;
	info->SensorClockDividCount = 3;
	info->SensorPixelClockCount = 3;
	info->SensorDataLatchCount = 2;
	info->SensorDrivingCurrent = 1;
	info->SensorMasterClockSwitch = 0;
	return ERROR_NONE;
}

static u32 gc6153_resolution(MSDK_SENSOR_RESOLUTION_INFO_STRUCT *resolution)
{
	return ERROR_NONE;
}

static u32 gc6153_feature(MSDK_SENSOR_FEATURE_ENUM feature, u8 *data, u32 *len)
{
	u8 page[] = { 0xfe, 0 };
	u32 value;

	switch ((u32)feature) {
	case 3037:
	case 4000:
		iWriteRegI2CTiming(page, sizeof(page), 0x80, 400);
		value = (s16)gc6153_read(0x93);
		memcpy(data, &value, sizeof(value));
		break;
	case 3041:
		gc6153_id(&value);
		memcpy(data, &value, sizeof(value));
		break;
	}
	return ERROR_NONE;
}

static u32 gc6153_control(enum MSDK_SCENARIO_ID_ENUM scenario,
		MSDK_SENSOR_EXPOSURE_WINDOW_STRUCT *window,
		MSDK_SENSOR_CONFIG_STRUCT *config)
{
	return ERROR_NONE;
}

static u32 gc6153_close(void)
{
	return ERROR_NONE;
}

static struct SENSOR_FUNCTION_STRUCT gc6153_ops = {
	.SensorOpen = gc6153_open,
	.SensorGetInfo = gc6153_info,
	.SensorGetResolution = gc6153_resolution,
	.SensorFeatureControl = gc6153_feature,
	.SensorControl = gc6153_control,
	.SensorClose = gc6153_close,
};

u32 GC6153_SERIAL_YUV_SensorInit(struct SENSOR_FUNCTION_STRUCT **out)
{
	if (out)
		*out = &gc6153_ops;
	return ERROR_NONE;
}
