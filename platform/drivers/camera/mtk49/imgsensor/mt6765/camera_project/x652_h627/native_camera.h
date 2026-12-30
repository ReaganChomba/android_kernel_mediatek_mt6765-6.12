/* Native callback signatures; no casts of recovered function tables. */
#ifndef X652_NATIVE_CAMERA_H
#define X652_NATIVE_CAMERA_H
#include "kd_camera_typedef.h"
#include "kd_imgsensor.h"
#include "kd_imgsensor_define.h"
#include "kd_imgsensor_errcode.h"
enum x652_raw_sensor {
	X652_S5K3P9SX, X652_S5KGD1, X652_SP250A, X652_OV2685, X652_GC5035
};
u32 x652_gc5035_open(void);
u32 x652_gc5035_close(void);
u32 x652_gc5035_get_info(u32, void *, void *);
u32 x652_gc5035_get_resolution(void *);
u32 x652_gc5035_control(u32);
u32 x652_camera_feature(enum x652_raw_sensor, MSDK_SENSOR_FEATURE_ENUM, u8 *, u32 *);
void x652_camera_check_info_layout(void);
u32 x652_s5k3p9sx_open(void);
u32 x652_s5k3p9sx_close(void);
u32 x652_s5k3p9sx_get_info(u32, void *, void *);
u32 x652_s5k3p9sx_get_resolution(void *);
u32 x652_s5k3p9sx_control(u32);
u32 x652_s5kgd1_open(void);
u32 x652_s5kgd1_close(void);
u32 x652_s5kgd1_get_info(u32, void *, void *);
u32 x652_s5kgd1_get_resolution(void *);
u32 x652_s5kgd1_control(u32);
u32 x652_sp250a_open(void);
u32 x652_sp250a_close(void);
u32 x652_sp250a_get_info(u32, void *, void *);
u32 x652_sp250a_get_resolution(void *);
u32 x652_sp250a_control(u32);
u32 x652_ov2685_open(void);
u32 x652_ov2685_close(void);
u32 x652_ov2685_get_info(u32, void *, void *);
u32 x652_ov2685_get_resolution(void *);
u32 x652_ov2685_control(u32);
#endif
