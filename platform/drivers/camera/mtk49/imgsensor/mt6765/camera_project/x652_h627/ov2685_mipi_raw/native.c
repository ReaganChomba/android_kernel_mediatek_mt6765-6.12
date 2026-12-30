// SPDX-License-Identifier: GPL-2.0
/* X652 recovered sensor routines bound to the selected MTK framework. */
#include "../native_camera.h"
static u32 native_info(enum MSDK_SCENARIO_ID_ENUM scenario,
	MSDK_SENSOR_INFO_STRUCT *info, MSDK_SENSOR_CONFIG_STRUCT *config)
{
	x652_camera_check_info_layout();
	return x652_ov2685_get_info(scenario, info, config);
}
static u32 native_resolution(MSDK_SENSOR_RESOLUTION_INFO_STRUCT *resolution)
{
	return x652_ov2685_get_resolution(resolution);
}
static u32 native_control(enum MSDK_SCENARIO_ID_ENUM scenario,
	MSDK_SENSOR_EXPOSURE_WINDOW_STRUCT *window,
	MSDK_SENSOR_CONFIG_STRUCT *config)
{
	return x652_ov2685_control(scenario);
}
static u32 native_feature(MSDK_SENSOR_FEATURE_ENUM feature, u8 *data, u32 *len)
{
	return x652_camera_feature(X652_OV2685, feature, data, len);
}
static struct SENSOR_FUNCTION_STRUCT native_ops = {
	.SensorOpen = x652_ov2685_open,
	.SensorGetInfo = native_info,
	.SensorGetResolution = native_resolution,
	.SensorFeatureControl = native_feature,
	.SensorControl = native_control,
	.SensorClose = x652_ov2685_close,
};
u32 OV2685_MIPI_RAW_SensorInit(struct SENSOR_FUNCTION_STRUCT **out)
{
	if (out)
		*out = &native_ops;
	return ERROR_NONE;
}
