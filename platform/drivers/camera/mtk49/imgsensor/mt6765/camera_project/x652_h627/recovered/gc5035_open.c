/* X652 GC5035 open. The formerly missing calibration call boundaries are
 * supplied by gc5035_otp_native.c, recovered from the same stock binary.
 */
#include <linux/string.h>
#include "gc5035_state.h"

extern int iReadRegI2C(uint8_t *, uint16_t, uint8_t *, uint16_t, uint16_t);
extern int iWriteRegI2C(uint8_t *, uint16_t, uint16_t);
extern int x652_gc5035_otp_read_group(uint32_t, uint8_t *, uint16_t);
extern uint8_t x652_gc5035_otp_state[58]; /* 0xffffff8009a8c390 through 0x...3c9 */
extern void x652_gc5035_parse_otp(void);
extern void x652_gc5035_apply_otp(void);

#include "gc5035_init_program.inc"

static uint16_t write_id(void)
{
    return x652_gc5035_address_selector ? 0x7e : 0x6e;
}

static uint8_t read_register(uint8_t reg)
{
    uint8_t value = 0;
    iReadRegI2C(&reg, 1, &value, 1, write_id());
    return value;
}

static void write_register(uint8_t reg, uint8_t value)
{
    uint8_t payload[] = {reg, value};
    iWriteRegI2C(payload, sizeof(payload), write_id());
}

static void close_otp_session(void)
{
    write_register(0xfe, 2);
    write_register(0x67, 0);
    write_register(0xfe, 0);
    write_register(0xfa, 0);
}

static int find_id(void)
{
    for (uint8_t bank = 0; bank < 2; ++bank) {
        x652_gc5035_lock();
        x652_gc5035_address_selector = bank;
        x652_gc5035_unlock();
        for (unsigned retry = 0; retry < 2; ++retry) {
            uint16_t high = read_register(0xf0);
            if (((high << 8) | read_register(0xf1)) == 0x5035)
                return 1;
        }
    }
    return 0;
}

/* Feature 3041 runs a distinct OTP setup and always reparses after an ID hit. */
uint32_t x652_gc5035_check_id(uint32_t *id)
{
    static const uint8_t setup[][2] = {
        {0xfc, 0x01}, {0xf4, 0x40}, {0xf5, 0xe9}, {0xf6, 0x14},
        {0xf8, 0x49}, {0xf9, 0x82}, {0xfa, 0x00}, {0xfc, 0x81},
        {0xfe, 0x00}, {0x36, 0x01}, {0xd3, 0x87}, {0x36, 0x00},
        {0x33, 0x00}, {0xf7, 0x01}, {0xfc, 0x8e}, {0xfe, 0x00},
        {0xee, 0x30}, {0xfa, 0x10}, {0xf5, 0xe9}, {0xfe, 0x02},
        {0x67, 0xc0}, {0x59, 0x3f}, {0x55, 0x80}, {0x65, 0x80},
        {0x66, 0x03}, {0xfe, 0x00},
    };
    if (!find_id()) {
        *id = UINT32_MAX;
        return 0;
    }
    *id = 0x5035;
    memset(x652_gc5035_otp_state, 0, sizeof(x652_gc5035_otp_state));
    for (size_t i = 0; i < sizeof(setup) / sizeof(setup[0]); ++i)
        write_register(setup[i][0], setup[i][1]);
    x652_gc5035_otp_read_group(0x20, x652_gc5035_otp_state, 9);
    x652_gc5035_parse_otp();
    close_otp_session();
    return 0;
}

uint32_t x652_gc5035_open(void)
{
    if (!find_id())
        return 16;
    for (size_t i = 0; i < sizeof(gc5035_initial) / sizeof(gc5035_initial[0]); ++i)
        write_register(gc5035_initial[i][0], gc5035_initial[i][1]);

    uint8_t tag[9] = {0};
    x652_gc5035_otp_read_group(0x20, tag, sizeof(tag));
    if (memcmp(tag, x652_gc5035_otp_state, sizeof(tag))) {
        memset(x652_gc5035_otp_state + sizeof(tag), 0,
               sizeof(x652_gc5035_otp_state) - sizeof(tag));
        memcpy(x652_gc5035_otp_state, tag, sizeof(tag));
        x652_gc5035_parse_otp();
    }

    /* Conditions observed at the calibration application branch points. */
    if (x652_gc5035_otp_state[10] == 1 ||
        (x652_gc5035_otp_state[46] & 1) || (x652_gc5035_otp_state[14] & 1))
        x652_gc5035_apply_otp();

    close_otp_session();
    x652_gc5035_lock();
    x652_gc5035_timing.clock = 87600000;
    x652_gc5035_timing.line = 1460;
    x652_gc5035_timing.frame = 2008;
    x652_gc5035_timing.min_frame = 2008;
    x652_gc5035_timing.flag_10 = 0;
    x652_gc5035_current_fps = 300;
    x652_gc5035_unlock();
    return 0;
}
