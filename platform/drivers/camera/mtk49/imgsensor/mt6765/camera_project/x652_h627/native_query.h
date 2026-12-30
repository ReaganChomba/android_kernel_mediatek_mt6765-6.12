/* SPDX-License-Identifier: GPL-2.0 */
#include "native_query_tables.h"

static u32 x652_camera_query(enum x652_raw_sensor sensor,
	MSDK_SENSOR_FEATURE_ENUM feature, u8 *data, u32 *len)
{
	u64 address;
	u32 scenario, value, mode;
	void *output;

	/* imgsensor.c replaces argument[1] with its allocated kernel pointer.
	 * Never dereference the userspace address or replace native copy-back. */
	if (*len < 16)
		return ERROR_INVALID_PARA;
	memcpy(&scenario, data, sizeof(scenario));
	memcpy(&address, data + 8, sizeof(address));
	output = (void *)(uintptr_t)address;
	if (!output)
		return ERROR_INVALID_PARA;
	mode = scenario < x652_mode_count[sensor] ? scenario : 0;
	switch (feature) {
	case SENSOR_FEATURE_GET_DEFAULT_FRAME_RATE_BY_SCENARIO:
		/* Stock leaves the output unchanged for an unsupported scenario. */
		if (scenario >= x652_mode_count[sensor])
			return ERROR_NONE;
		value = x652_fps[sensor][scenario];
		break;
	case SENSOR_FEATURE_GET_CROP_INFO:
		memcpy(output, &x652_crop[sensor][mode], sizeof(x652_crop[0][0]));
		return ERROR_NONE;
	case SENSOR_FEATURE_GET_MIPI_PIXEL_RATE:
		value = x652_mipi_rate[sensor][mode];
		break;
	case SENSOR_FEATURE_GET_PIXEL_RATE:
		value = x652_pixel_rate[sensor][mode];
		break;
	case SENSOR_FEATURE_GET_SENSOR_PDAF_CAPACITY:
		if (sensor != X652_S5K3P9SX)
			return ERROR_NONE;
		value = x652_pdaf && (scenario == 1 || scenario == 2);
		break;
	case SENSOR_FEATURE_GET_SENSOR_HDR_CAPACITY:
		/* All five stock callbacks leave this query untouched. */
		return ERROR_NONE;
	default:
		return ERROR_SENSOR_FEATURE_NOT_IMPLEMENT;
	}
	memcpy(output, &value, sizeof(value));
	return ERROR_NONE;
}
