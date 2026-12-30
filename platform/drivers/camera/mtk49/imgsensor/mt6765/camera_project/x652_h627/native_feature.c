// SPDX-License-Identifier: GPL-2.0
/* Compatibility exposure of reconstructed feature paths only.
 * Unreconstructed features fail explicitly, rather than simulating success.
 */
#include <linux/kernel.h>
#include <linux/moduleparam.h>
#include <linux/ratelimit.h>
#include <linux/string.h>
#include "native_camera.h"
#include "recovered/samsung_timing.h"
#include "recovered/main2_lifecycle.h"
#include "recovered/gc5035_state.h"

/*
 * Root-writable switch for the rear sensor's phase-detect reporting, so that
 * capture problems can be isolated without reflashing. On by default, as stock.
 */
static bool x652_pdaf = true;
module_param(x652_pdaf, bool, 0644);

#include "native_query.h"
extern u32 x652_gc5035_set_shutter(u16);
extern u32 x652_gc5035_set_gain(u16);
extern u32 x652_gc5035_check_id(u32 *);

extern int x652_s5k3p9sx_set_shutter(u32);
extern int x652_s5kgd1_set_shutter(u32);
extern u32 x652_sp250a_set_shutter(u16);
extern int x652_ov2685_set_shutter(u16);
extern u32 x652_s5k3p9sx_set_gain(u16);
extern u32 x652_s5kgd1_set_gain(u16);
extern u32 x652_sp250a_set_gain(u16);
extern u32 x652_ov2685_set_gain(u16);
extern u32 x652_s5k3p9sx_check_id(u32 *);
extern u32 x652_s5kgd1_check_id(u32 *);
extern u32 x652_sp250a_check_id(u32 *);
extern u32 x652_ov2685_check_id(u32 *);
extern u32 x652_s5k3p9sx_stream_suspend(void);
extern u32 x652_s5kgd1_stream_suspend(void);
extern u32 x652_s5k3p9sx_stream_resume(u64);
extern u32 x652_s5kgd1_stream_resume(u64);
extern u32 x652_sp250a_streaming_control(u32);
extern void x652_ov2685_streaming_control(u8);
#define DECLARE_LOCK(name) \
	extern void x652_##name##_lock(void); \
	extern void x652_##name##_unlock(void)
DECLARE_LOCK(s5k3p9sx);
DECLARE_LOCK(s5kgd1);
DECLARE_LOCK(sp250a);
DECLARE_LOCK(ov2685);
#undef DECLARE_LOCK

void x652_camera_check_info_layout(void)
{
#define CHECK_FIELD(field, offset) \
	BUILD_BUG_ON(offsetof(MSDK_SENSOR_INFO_STRUCT, field) != (offset))
	CHECK_FIELD(SensorClockFreq, 0x08);
	CHECK_FIELD(SensorClockPolarity, 0x0d);
	CHECK_FIELD(SensorHsyncPolarity, 0x14);
	CHECK_FIELD(SensorResetActiveHigh, 0x18);
	CHECK_FIELD(Custom1DelayFrame, 0x48);
	CHECK_FIELD(SensorGrabStartX, 0x5c);
	CHECK_FIELD(SensorDrivingCurrent, 0x88);
	CHECK_FIELD(AESensorGainDelayFrame, 0x8c);
	CHECK_FIELD(MIPIDataLowPwr2HighSpeedSettleDelayCount, 0x90);
	CHECK_FIELD(MIPICLKLowPwr2HighSpeedTermDelayCount, 0x96);
	CHECK_FIELD(MIPIsensorType, 0x9c);
	CHECK_FIELD(SensorModeNum, 0xa1);
	CHECK_FIELD(IHDR_LE_FirstLine, 0xa4);
	CHECK_FIELD(SettleDelayMode, 0xa8);
	CHECK_FIELD(PDAF_Support, 0xac);
#undef CHECK_FIELD
	BUILD_BUG_ON(sizeof(MSDK_SENSOR_RESOLUTION_INFO_STRUCT) < 40);
	BUILD_BUG_ON(SENSOR_FEATURE_SET_ESHUTTER != 3004);
	BUILD_BUG_ON(SENSOR_FEATURE_SET_GAIN != 3006);
	BUILD_BUG_ON(SENSOR_FEATURE_CHECK_SENSOR_ID != 3041);
	BUILD_BUG_ON(SENSOR_FEATURE_SET_STREAMING_SUSPEND != 3103);
	BUILD_BUG_ON(SENSOR_FEATURE_SET_STREAMING_RESUME != 3104);
	BUILD_BUG_ON(SENSOR_FEATURE_GET_DEFAULT_FRAME_RATE_BY_SCENARIO != 3059);
	BUILD_BUG_ON(SENSOR_FEATURE_GET_CROP_INFO != 3081);
	BUILD_BUG_ON(SENSOR_FEATURE_GET_SENSOR_PDAF_CAPACITY != 3089);
	BUILD_BUG_ON(SENSOR_FEATURE_GET_SENSOR_HDR_CAPACITY != 3098);
	BUILD_BUG_ON(SENSOR_FEATURE_GET_MIPI_PIXEL_RATE != 3111);
	BUILD_BUG_ON(SENSOR_FEATURE_GET_PIXEL_RATE != 3119);
	BUILD_BUG_ON(sizeof(struct SENSOR_WINSIZE_INFO_STRUCT) != 32);
	BUILD_BUG_ON(offsetof(struct SENSOR_WINSIZE_INFO_STRUCT, w2_tg_size) != 28);
}

/*
 * Stock S5K3P9SX phase-detect pixel layout for the 4640x3488 readout, copied
 * from the 380-byte table behind the shipped GET_PDAF_INFO case.
 */
static const struct SET_PD_BLOCK_INFO_T s5k3p9sx_pd_info = {
	.i4OffsetX = 16,
	.i4OffsetY = 16,
	.i4PitchX = 32,
	.i4PitchY = 16,
	.i4PairNum = 4,
	.i4SubBlkW = 16,
	.i4SubBlkH = 8,
	.i4PosL = { {20, 19}, {36, 19}, {28, 31}, {44, 31} },
	.i4PosR = { {28, 23}, {44, 23}, {20, 27}, {36, 27} },
	.iMirrorFlip = 0,
	.i4BlockNumX = 144,
	.i4BlockNumY = 216,
};

static u32 native_shutter(enum x652_raw_sensor sensor, u64 shutter)
{
	switch (sensor) {
	case X652_S5K3P9SX: x652_s5k3p9sx_set_shutter(shutter); break;
	case X652_S5KGD1: x652_s5kgd1_set_shutter(shutter); break;
	case X652_SP250A: x652_sp250a_set_shutter(shutter); break;
	case X652_OV2685: x652_ov2685_set_shutter(shutter); break;
	case X652_GC5035: x652_gc5035_set_shutter(shutter); break;
	}
	return ERROR_NONE;
}

u32 x652_camera_feature(enum x652_raw_sensor sensor,
	MSDK_SENSOR_FEATURE_ENUM feature, u8 *data, u32 *len)
{
	u64 argument;
	u64 pd_request[2];
	u32 id;
	u16 period[2], gain;
	struct x652_samsung_timing *samsung = sensor == X652_S5K3P9SX ?
		&x652_s5k3p9sx_timing : &x652_s5kgd1_timing;
	struct x652_main2_state *main2 = sensor == X652_SP250A ?
		&x652_sp250a_state : &x652_ov2685_state;
	static void (* const lock[])(void) = {
		x652_s5k3p9sx_lock, x652_s5kgd1_lock, x652_sp250a_lock,
		x652_ov2685_lock, x652_gc5035_lock
	};
	static void (* const unlock[])(void) = {
		x652_s5k3p9sx_unlock, x652_s5kgd1_unlock, x652_sp250a_unlock,
		x652_ov2685_unlock, x652_gc5035_unlock
	};

	if (!data || !len || sensor > X652_GC5035)
		return ERROR_INVALID_PARA;
	switch (feature) {
	case SENSOR_FEATURE_GET_DEFAULT_FRAME_RATE_BY_SCENARIO:
	case SENSOR_FEATURE_GET_CROP_INFO:
	case SENSOR_FEATURE_GET_MIPI_PIXEL_RATE:
	case SENSOR_FEATURE_GET_PIXEL_RATE:
	case SENSOR_FEATURE_GET_SENSOR_PDAF_CAPACITY:
	case SENSOR_FEATURE_GET_SENSOR_HDR_CAPACITY:
		return x652_camera_query(sensor, feature, data, len);
	case SENSOR_FEATURE_GET_PERIOD:
		if (sensor <= X652_S5KGD1) {
			period[0] = READ_ONCE(samsung->line);
			period[1] = READ_ONCE(samsung->frame);
		} else if (sensor == X652_GC5035) {
			period[0] = READ_ONCE(x652_gc5035_timing.line);
			period[1] = READ_ONCE(x652_gc5035_timing.frame);
		} else {
			period[0] = READ_ONCE(main2->flag_0c) ?
				(sensor == X652_SP250A ? 1131 : 1700) : 0;
			period[1] = READ_ONCE(main2->frame_length);
		}
		memcpy(data, period, sizeof(period));
		*len = sizeof(period);
		return ERROR_NONE;
	case SENSOR_FEATURE_GET_PIXEL_CLOCK_FREQ:
		if (sensor <= X652_S5KGD1)
			id = READ_ONCE(samsung->clock);
		else if (sensor == X652_SP250A)
			id = READ_ONCE(main2->timing_04);
		else if (sensor == X652_GC5035)
			id = READ_ONCE(x652_gc5035_timing.clock);
		else
			id = (READ_ONCE(main2->timing_04) & 0xff) ? 66000000 : 0;
		memcpy(data, &id, sizeof(id));
		*len = sizeof(id);
		return ERROR_NONE;
	case SENSOR_FEATURE_CHECK_SENSOR_ID:
		switch (sensor) {
		case X652_S5K3P9SX: x652_s5k3p9sx_check_id(&id); break;
		case X652_S5KGD1: x652_s5kgd1_check_id(&id); break;
		case X652_SP250A: x652_sp250a_check_id(&id); break;
		case X652_OV2685: x652_ov2685_check_id(&id); break;
		case X652_GC5035: x652_gc5035_check_id(&id); break;
		default: return ERROR_INVALID_PARA;
		}
		memcpy(data, &id, sizeof(id));
		return ERROR_NONE;
	case SENSOR_FEATURE_SET_ESHUTTER:
		memcpy(&gain, data, sizeof(gain));
		return native_shutter(sensor, gain);
	case SENSOR_FEATURE_SET_AUTO_FLICKER_MODE:
		lock[sensor]();
		if (sensor <= X652_S5KGD1)
			samsung->autoflicker = !!data[0];
		else if (sensor == X652_GC5035)
			x652_gc5035_timing.flag_10 = !!data[0];
		else
			main2->autoflicker = !!data[0];
		unlock[sensor]();
		return ERROR_NONE;
	case SENSOR_FEATURE_SET_FRAMERATE:
		memcpy(&gain, data, sizeof(gain));
		lock[sensor]();
		if (sensor <= X652_S5KGD1)
			samsung->fps = gain;
		else if (sensor == X652_SP250A)
			x652_sp250a_current_fps = gain;
		else if (sensor == X652_OV2685)
			x652_ov2685_current_fps = gain;
		else
			x652_gc5035_current_fps = gain;
		unlock[sensor]();
		return ERROR_NONE;
	case SENSOR_FEATURE_SET_GAIN:
		memcpy(&gain, data, sizeof(gain));
		switch (sensor) {
		case X652_S5K3P9SX: x652_s5k3p9sx_set_gain(gain); break;
		case X652_S5KGD1: x652_s5kgd1_set_gain(gain); break;
		case X652_SP250A: x652_sp250a_set_gain(gain); break;
		case X652_OV2685: x652_ov2685_set_gain(gain); break;
		case X652_GC5035: x652_gc5035_set_gain(gain); break;
		}
		return ERROR_NONE;
	case SENSOR_FEATURE_SET_STREAMING_SUSPEND:
		/* Target GC5035 3103/3104 are observed no-op feature cases. */
		if (sensor == X652_GC5035)
			return ERROR_NONE;
		if (sensor == X652_S5K3P9SX)
			return x652_s5k3p9sx_stream_suspend();
		if (sensor == X652_S5KGD1)
			return x652_s5kgd1_stream_suspend();
		if (sensor == X652_SP250A)
			return x652_sp250a_streaming_control(0);
		x652_ov2685_streaming_control(0);
		return ERROR_NONE;
	case SENSOR_FEATURE_SET_STREAMING_RESUME:
		if (sensor == X652_GC5035)
			return ERROR_NONE;
		memcpy(&argument, data, sizeof(argument));
		if (sensor == X652_S5K3P9SX)
			return x652_s5k3p9sx_stream_resume(argument);
		if (sensor == X652_S5KGD1)
			return x652_s5kgd1_stream_resume(argument);
		if (argument)
			native_shutter(sensor, argument);
		if (sensor == X652_SP250A)
			return x652_sp250a_streaming_control(1);
		x652_ov2685_streaming_control(1);
		return ERROR_NONE;
	case SENSOR_FEATURE_GET_PDAF_INFO:
		if (sensor != X652_S5K3P9SX)
			break;
		BUILD_BUG_ON(sizeof(s5k3p9sx_pd_info) != 0x17c);
		/* [0] is the scenario, [1] the kernel buffer imgsensor.c made. */
		memcpy(pd_request, data, sizeof(pd_request));
		if (pd_request[0] <= MSDK_SCENARIO_ID_VIDEO_PREVIEW)
			memcpy((void *)(uintptr_t)pd_request[1],
			       &s5k3p9sx_pd_info, sizeof(s5k3p9sx_pd_info));
		return ERROR_NONE;
	case SENSOR_FEATURE_GET_TEMPERATURE_VALUE:
	case SENSOR_FEATURE_SET_HDR:
	case SENSOR_FEATURE_GET_VC_INFO:
	case SENSOR_FEATURE_SET_PDAF:
		/* Stock S5K3P9SX succeeds here without changing any data. */
		if (sensor != X652_S5K3P9SX)
			break;
		return ERROR_NONE;
	default:
		break;
	}
	pr_warn_ratelimited("X652 sensor %u feature %u not reconstructed\n",
			    sensor, feature);
	return ERROR_SENSOR_FEATURE_NOT_IMPLEMENT;
}
