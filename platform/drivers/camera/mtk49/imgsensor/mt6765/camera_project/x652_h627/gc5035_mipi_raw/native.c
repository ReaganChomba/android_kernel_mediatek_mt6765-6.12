// SPDX-License-Identifier: GPL-2.0
#include "../native_camera.h"
static u32 native_info(enum MSDK_SCENARIO_ID_ENUM scenario,
	MSDK_SENSOR_INFO_STRUCT *info, MSDK_SENSOR_CONFIG_STRUCT *config)
{
	x652_camera_check_info_layout();
	return x652_gc5035_get_info(scenario, info, config);
}
static u32 native_resolution(MSDK_SENSOR_RESOLUTION_INFO_STRUCT *resolution)
{
	return x652_gc5035_get_resolution(resolution);
}
static u32 native_control(enum MSDK_SCENARIO_ID_ENUM scenario,
	MSDK_SENSOR_EXPOSURE_WINDOW_STRUCT *window,
	MSDK_SENSOR_CONFIG_STRUCT *config)
{
	return x652_gc5035_control(scenario);
}
static u32 native_feature(MSDK_SENSOR_FEATURE_ENUM feature, u8 *data, u32 *len)
{
	return x652_camera_feature(X652_GC5035, feature, data, len);
}
static struct SENSOR_FUNCTION_STRUCT native_ops = {
	.SensorOpen = x652_gc5035_open,
	.SensorGetInfo = native_info,
	.SensorGetResolution = native_resolution,
	.SensorFeatureControl = native_feature,
	.SensorControl = native_control,
	.SensorClose = x652_gc5035_close,
};
u32 GC5035_MIPI_RAW_SensorInit(struct SENSOR_FUNCTION_STRUCT **out)
{
	if (out)
		*out = &native_ops;
	return ERROR_NONE;
}
