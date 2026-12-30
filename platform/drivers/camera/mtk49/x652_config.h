/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 6.12: the 4.9 build configuration of the imgsensor, cam_cal and lens
 * ports, forced into every object of their modules (-include). 6.12 has none of these
 * Kconfig symbols; the values are the shipped 4.9 ones (tree 01af30d8e):
 *   arch/arm64/configs/x652_h627_defconfig (line numbers below)
 *   drivers/misc/mediatek/imgsensor/src/Makefile:39-41 (-D<SENSOR> per sensor)
 *   .../camera_project/x652_h627/recovered/Makefile:2 (UINT32_MAX)
 */
#ifndef X652_MTK49_CONFIG_H
#define X652_MTK49_CONFIG_H

#define CONFIG_X652_COMPAT 1					/* :1227 */
#define CONFIG_MTK_CAM_MAX_NUMBER_OF_CAMERA 5			/* :1341 */

/* the 6.12 config carries the donor list; the X652 one replaces it */
#undef CONFIG_CUSTOM_KERNEL_IMGSENSOR
#define CONFIG_CUSTOM_KERNEL_IMGSENSOR \
	"s5k3p9sx_mipi_raw s5kgd1_mipi_raw sp250a_mipi_raw ov2685_mipi_raw gc5035_mipi_raw gc6153_serial_yuv" /* :1311 */
#define CONFIG_CUSTOM_TRAN_KERNEL_MAIN_IMGSENSOR "s5k3p9sx_mipi_raw"	/* :7 */
#define CONFIG_CUSTOM_TRAN_KERNEL_SUB_IMGSENSOR "s5kgd1_mipi_raw"	/* :8 */
#define CONFIG_CUSTOM_TRAN_KERNEL_MAIN2_IMGSENSOR "sp250a_mipi_raw ov2685_mipi_raw" /* :9 */
#define CONFIG_CUSTOM_TRAN_KERNEL_MAIN3_IMGSENSOR "gc5035_mipi_raw"	/* :10 */
#define CONFIG_CUSTOM_TRAN_KERNEL_MAIN4_IMGSENSOR "gc6153_serial_yuv"	/* :11 */
#define CONFIG_CUSTOM_TRAN_KERNEL_SUB2_IMGSENSOR ""			/* :12 */

/* src/Makefile: $(addprefix -D, CONFIG_CUSTOM_KERNEL_IMGSENSOR in upper case) */
#define S5K3P9SX_MIPI_RAW
#define S5KGD1_MIPI_RAW
#define SP250A_MIPI_RAW
#define OV2685_MIPI_RAW
#define GC5035_MIPI_RAW
#define GC6153_SERIAL_YUV

/* recovered/Makefile: ccflags-y += -DUINT32_MAX=0xffffffffU */
#ifndef UINT32_MAX
#define UINT32_MAX 0xffffffffU
#endif

/*
 * Not ported: CCU (CONFIG_MTK_CCU=y in 4.9, :1626; the 6.12 symbol is the
 * unrelated CCU rproc module). imgsensor.c already #undefs
 * CONFIG_MTK_SMI_EXT itself (imgsensor.c:25), so 4.9 never used mmdvfs here.
 */
#undef CONFIG_MTK_CCU
#undef CONFIG_MTK_SMI_EXT

#endif
