/* X652 routing and power recipes from recovered_camera/source/imgsensor_board.c.
 * Native MTK declarations are used; provider/recipe layouts are not cast.
 */
_Static_assert(IMGSENSOR_HW_PIN_MCLK == 7, "X652 MCLK pin encoding");
_Static_assert(IMGSENSOR_HW_PIN_STATE_LEVEL_HIGH == 11, "X652 pin levels");
_Static_assert(IMGSENSOR_HW_ID_REGULATOR == 0, "X652 regulator provider");
_Static_assert(IMGSENSOR_HW_ID_GPIO == 1, "X652 GPIO provider");
_Static_assert(IMGSENSOR_HW_ID_MCLK == 2, "X652 MCLK provider");
_Static_assert(IMGSENSOR_SENSOR_IDX_NONE == 6, "X652 five-slot sentinel");
_Static_assert(sizeof(struct IMGSENSOR_HW_CFG) == 0x68, "X652 route record");
_Static_assert(sizeof(struct IMGSENSOR_HW_POWER_SEQ) == 0xf8,
	       "X652 power record");
struct IMGSENSOR_HW_CFG imgsensor_custom_config[] = {
    { 0, 0, {{2, 7}, {1, 3}, {0, 5}, {1, 4}, {1, 1}, {1, 2}, {-1, 0}} },
    { 1, 1, {{2, 7}, {0, 3}, {0, 5}, {1, 4}, {1, 1}, {1, 2}, {-1, 0}} },
    { 2, 2, {{2, 7}, {0, 3}, {0, 5}, {1, 4}, {1, 1}, {1, 2}, {-1, 0}} },
    { 3, 3, {{2, 7}, {0, 3}, {0, 5}, {0, 4}, {1, 1}, {1, 2}, {-1, 0}} },
    { 4, 4, {{2, 7}, {0, 3}, {0, 5}, {0, 4}, {1, 1}, {1, 2}, {-1, 0}} },
    { 6, 0, {{0, 0}} },
};

/* No populated platform-level recipes in the recovered target. */
struct IMGSENSOR_HW_POWER_SEQ platform_power_sequence[] = { { NULL } };
struct IMGSENSOR_HW_POWER_SEQ sensor_power_sequence[] = {
    { "s5k3p9sx_mipi_raw", {
        {2,0,0,0,0}, {4,3,1,0,0}, {3,9,1,0,0}, {5,7,1,0,0},
        {6,9,5,0,0}, {2,11,1,0,0}, {7,11,0,0,0},
    } },
    { "s5kgd1_mipi_raw", {
        {2,0,0,0,0}, {4,2,1,0,0}, {3,9,1,0,0}, {5,7,1,0,0},
        {2,11,1,0,0}, {7,11,0,0,0},
    } },
    { "sp250a_mipi_raw", {
        {1,0,0,11,0}, {2,0,0,0,0}, {1,11,0,11,0}, {5,7,2,0,0},
        {4,3,2,0,0}, {3,9,7,0,0}, {7,11,0,0,0}, {1,0,15,11,0},
        {7,11,0,0,0}, {2,11,15,0,0},
    } },
    { "gc5035_mipi_raw", {
        {1,0,0,0,0}, {2,0,0,0,0}, {5,7,1,0,0}, {4,3,1,0,0},
        {3,9,1,0,0}, {6,9,1,0,0}, {7,11,0,0,0}, {1,11,0,0,0}, {2,11,5,0,0},
    } },
    { "gc6153_serial_yuv", {
        {1,11,1,0,0}, {3,9,1,0,1}, {7,11,1,0,0},
        {1,0,1,11,0}, {1,11,1,0,0}, {1,0,1,0,0},
    } },
    { "ov2685_mipi_raw", {
        {2,0,0,0,0}, {5,7,0,0,0}, {3,9,0,0,0}, {2,11,1,0,1}, {7,11,1,0,0},
    } },
    { 0 },
};
