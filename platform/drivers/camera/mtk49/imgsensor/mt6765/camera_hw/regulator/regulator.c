/*
 * Copyright (C) 2017 MediaTek Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See http://www.gnu.org/licenses/gpl-2.0.html for more details.
 */

#include "regulator.h"

#include <linux/rcupdate.h>
#include <linux/sched.h>

static const int regulator_voltage[] = {
	REGULATOR_VOLTAGE_0,
	REGULATOR_VOLTAGE_1000,
	REGULATOR_VOLTAGE_1100,
	REGULATOR_VOLTAGE_1200,
	REGULATOR_VOLTAGE_1210,
	REGULATOR_VOLTAGE_1220,
	REGULATOR_VOLTAGE_1500,
	REGULATOR_VOLTAGE_1800,
	REGULATOR_VOLTAGE_2500,
	REGULATOR_VOLTAGE_2800,
	REGULATOR_VOLTAGE_2900,
};

struct REGULATOR_CTRL regulator_control[REGULATOR_TYPE_MAX_NUM] = {
	{"vcama"},
	{"vcamd"},
	{"vcamio"},
	{"vcamaf"},
	{"vcama_sub"},
	{"vcamd_sub"},
	{"vcamio_sub"},
#ifdef CONFIG_X652_COMPAT
	{"vcamaf_sub"},
#endif
	{"vcama_main2"},
	{"vcamd_main2"},
	{"vcamio_main2"},
#ifdef CONFIG_X652_COMPAT
	{"vcamaf_main2"},
#endif
	{"vcama_sub2"},
	{"vcamd_sub2"},
	{"vcamio_sub2"},
#ifdef CONFIG_X652_COMPAT
	{"vcamaf_sub2"},
	{"vcama_main3"}, {"vcamd_main3"}, {"vcamio_main3"},
#endif
};

static struct REGULATOR reg_instance;

/*
 * X652 6.12: 4.9 armed MT6357 PMIC over-current interrupts for VCAMA/VCAMD/
 * VCAMIO (pmic_register_interrupt_callback / pmic_enable_interrupt, upmu
 * API) and on OC sent SIGTERM/SIGKILL to the camera process and raised an
 * AEE warning (regulator.c 4.9:66-196). Neither the upmu interrupt API nor
 * AEE exists in the 6.12 port, so there is no camera OC handling: only the
 * owner pid bookkeeping is kept. The MT6357 LDO hardware current limit stays.
 */
enum IMGSENSOR_RETURN imgsensor_oc_interrupt(
	enum IMGSENSOR_SENSOR_IDX sensor_idx, bool enable)
{
	gimgsensor.status.oc = 0;

	if (enable) {
		rcu_read_lock();
		reg_instance.pid = current->tgid;
		rcu_read_unlock();
	} else {
		reg_instance.pid = -1;
	}

	return IMGSENSOR_RETURN_SUCCESS;
}

enum IMGSENSOR_RETURN imgsensor_oc_init(void)
{
	gimgsensor.status.oc  = 0;
	gimgsensor.imgsensor_oc_irq_enable = imgsensor_oc_interrupt;
	reg_instance.pid = -1;

	return IMGSENSOR_RETURN_SUCCESS;
}

static enum IMGSENSOR_RETURN regulator_init(void *pinstance)
{
	struct REGULATOR *preg = (struct REGULATOR *)pinstance;
	struct REGULATOR_CTRL    *pregulator_ctrl = regulator_control;
	struct device            *pdevice;
	int i;

	/*
	 * X652 6.12: 4.9 borrowed the "mediatek,camera_hw" node onto the
	 * sensordrv class device for regulator_get(). The bound platform
	 * device already has that node, so its supplies are taken from it,
	 * devm (released when the driver unbinds; 4.9 never put them).
	 * _optional: a supply the DT does not have must stay absent (the
	 * GPIO-switched LDOs), not become a dummy that "enables" nothing.
	 */
	pdevice  = &gpimgsensor_hw_platform_device->dev;

	for (i = 0; i < REGULATOR_TYPE_MAX_NUM; i++, pregulator_ctrl++) {
		preg->pregulator[i] =
		    devm_regulator_get_optional(pdevice,
			pregulator_ctrl->pregulator_type);

		if (IS_ERR_OR_NULL(preg->pregulator[i])) {
			pr_err("regulator[%d]  %s fail!\n",
				i, pregulator_ctrl->pregulator_type);
			preg->pregulator[i] = NULL;
		}

		atomic_set(&preg->enable_cnt[i], 0);
	}

	imgsensor_oc_init();
	return IMGSENSOR_RETURN_SUCCESS;
}
static enum IMGSENSOR_RETURN regulator_release(void *pinstance)
{
	struct REGULATOR *preg = (struct REGULATOR *)pinstance;
	int i;

	for (i = 0; i < REGULATOR_TYPE_MAX_NUM; i++) {
		if (preg->pregulator[i] != NULL) {
			for (; atomic_read(&preg->enable_cnt[i]) > 0; ) {
				regulator_disable(preg->pregulator[i]);
				atomic_dec(&preg->enable_cnt[i]);
			}
		}
	}
	return IMGSENSOR_RETURN_SUCCESS;
}

static enum IMGSENSOR_RETURN regulator_set(
	void *pinstance,
	enum IMGSENSOR_SENSOR_IDX   sensor_idx,
	enum IMGSENSOR_HW_PIN       pin,
	enum IMGSENSOR_HW_PIN_STATE pin_state)
{
	struct regulator     *pregulator;
	struct REGULATOR     *preg = (struct REGULATOR *)pinstance;
	enum   REGULATOR_TYPE reg_type_offset;
	atomic_t	*enable_cnt;


	if (pin > IMGSENSOR_HW_PIN_DOVDD   ||
		pin < IMGSENSOR_HW_PIN_AVDD    ||
		pin_state < IMGSENSOR_HW_PIN_STATE_LEVEL_0 ||
		pin_state >= IMGSENSOR_HW_PIN_STATE_LEVEL_HIGH)
		return IMGSENSOR_RETURN_ERROR;

	reg_type_offset = (sensor_idx == IMGSENSOR_SENSOR_IDX_MAIN)
		? REGULATOR_TYPE_MAIN_VCAMA
		: (sensor_idx == IMGSENSOR_SENSOR_IDX_SUB)
		? REGULATOR_TYPE_SUB_VCAMA
		: (sensor_idx == IMGSENSOR_SENSOR_IDX_MAIN2)
		? REGULATOR_TYPE_MAIN2_VCAMA
#ifdef CONFIG_X652_COMPAT
		: (sensor_idx == IMGSENSOR_SENSOR_IDX_MAIN4)
		? REGULATOR_TYPE_MAIN3_VCAMA
#endif
		: REGULATOR_TYPE_SUB2_VCAMA;

	pregulator =
		preg->pregulator[reg_type_offset + pin - IMGSENSOR_HW_PIN_AVDD];

	enable_cnt =
	    preg->enable_cnt + (reg_type_offset + pin - IMGSENSOR_HW_PIN_AVDD);

	if (pregulator) {
		if (pin_state != IMGSENSOR_HW_PIN_STATE_LEVEL_0) {

			if (regulator_set_voltage(
				pregulator,
				regulator_voltage[
				    pin_state - IMGSENSOR_HW_PIN_STATE_LEVEL_0],
				regulator_voltage[
				 pin_state - IMGSENSOR_HW_PIN_STATE_LEVEL_0])) {

				pr_err(
				    "[regulator]fail to regulator_set_voltage, powertype:%d powerId:%d\n",
				    pin,
				    regulator_voltage[
				   pin_state - IMGSENSOR_HW_PIN_STATE_LEVEL_0]);
			}
			if (regulator_enable(pregulator)) {
				pr_err(
				    "[regulator]fail to regulator_enable, powertype:%d powerId:%d\n",
				    pin,
				    regulator_voltage[
				   pin_state - IMGSENSOR_HW_PIN_STATE_LEVEL_0]);

				return IMGSENSOR_RETURN_ERROR;
			}
			atomic_inc(enable_cnt);
		} else {
			if (regulator_is_enabled(pregulator)) {
				/*pr_debug("[regulator]%d is enabled\n", pin);*/

				if (regulator_disable(pregulator)) {
					pr_err(
					    "[regulator]fail to regulator_disable, powertype: %d\n",
					    pin);
					return IMGSENSOR_RETURN_ERROR;
				}
			}
			atomic_dec(enable_cnt);
		}
	} else {
		pr_err("regulator == NULL %d %d %d\n",
		    reg_type_offset,
		    pin,
		    IMGSENSOR_HW_PIN_AVDD);
	}

	return IMGSENSOR_RETURN_SUCCESS;
}

static struct IMGSENSOR_HW_DEVICE device = {
	.pinstance = (void *)&reg_instance,
	.init      = regulator_init,
	.set       = regulator_set,
	.release   = regulator_release,
	.id        = IMGSENSOR_HW_ID_REGULATOR
};

enum IMGSENSOR_RETURN imgsensor_hw_regulator_open(
	struct IMGSENSOR_HW_DEVICE **pdevice)
{
	*pdevice = &device;
	return IMGSENSOR_RETURN_SUCCESS;
}

