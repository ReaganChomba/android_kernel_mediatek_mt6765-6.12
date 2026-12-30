/* X652 Samsung open and scenario control, with ELF-derived burst tables. */
#include <linux/stddef.h>
#include <linux/types.h>
#include "samsung_timing.h"

extern int iReadRegI2C(uint8_t *, uint16_t, uint8_t *, uint16_t, uint16_t);
extern int iWriteRegI2C(uint8_t *, uint16_t, uint16_t);
extern int iBurstWriteReg_multi(uint8_t *, uint32_t, uint16_t, uint16_t, uint16_t);
extern void __const_udelay(unsigned long);
extern void x652_s5k3p9sx_lock(void);
extern void x652_s5k3p9sx_unlock(void);
extern void x652_s5kgd1_lock(void);
extern void x652_s5kgd1_unlock(void);

#include "samsung_init_tables.inc"
#include "samsung_mode_tables.inc"

#define PAIR_COUNT(table) (sizeof(table) / sizeof((table)[0]))

static uint16_t s5k3p9sx_bus(void)
{
    return x652_s5k3p9sx_address_selector ? 0x20 : 0x5a;
}

static uint16_t s5kgd1_bus(void)
{
    return 0x5a;
}

static uint8_t sensor_read(uint16_t (*bus)(void), uint16_t reg)
{
    uint8_t command[] = {reg >> 8, reg};
    uint8_t value = 0;
    iReadRegI2C(command, sizeof(command), &value, 1, bus());
    return value;
}

static uint16_t sensor_id(uint16_t (*bus)(void))
{
    uint16_t high = sensor_read(bus, 0);
    return (high << 8) | sensor_read(bus, 1);
}

static void write_word(uint16_t (*bus)(void), uint16_t reg, uint16_t value)
{
    uint8_t payload[] = {reg >> 8, reg, value >> 8, value};
    iWriteRegI2C(payload, sizeof(payload), bus());
}

static void write_table(uint16_t (*bus)(void), const uint16_t table[][2], size_t count)
{
    uint8_t payload[1020];
    size_t used = 0;
    for (size_t i = 0; i < count; ++i) {
        uint16_t reg = table[i][0];
        uint16_t value = table[i][1];
        payload[used++] = reg >> 8;
        payload[used++] = reg;
        payload[used++] = value >> 8;
        payload[used++] = value;
        if (used == sizeof(payload) || i + 1 == count) {
            iBurstWriteReg_multi(payload, used, bus(), 4, 1000);
            used = 0;
        }
    }
}

static void set_frame_timing(struct x652_samsung_timing *timing,
    uint32_t clock, uint32_t frame, uint32_t line)
{
    timing->clock = clock;
    timing->frame = frame;
    timing->line = line;
    timing->min_frame = frame;
    timing->autoflicker = 0;
}

static int s5k3p9sx_matches(unsigned alternate_retries)
{
    for (int selector = 1; selector >= 0; --selector) {
        x652_s5k3p9sx_lock();
        x652_s5k3p9sx_address_selector = selector;
        x652_s5k3p9sx_unlock();
        unsigned attempts = selector ? 2 : alternate_retries;
        for (unsigned retry = 0; retry < attempts; ++retry) {
            if (sensor_id(s5k3p9sx_bus) == 0x3109)
                return 1;
        }
    }
    return 0;
}

static int s5kgd1_matches(void)
{
    x652_s5kgd1_lock();
    x652_s5kgd1_unlock();
    return sensor_id(s5kgd1_bus) == 0x0841 || sensor_id(s5kgd1_bus) == 0x0841;
}

uint32_t x652_s5k3p9sx_check_id(uint32_t *id)
{
    *id = s5k3p9sx_matches(1) ? 0x310a : UINT32_MAX;
    return 0;
}

uint32_t x652_s5kgd1_check_id(uint32_t *id)
{
    *id = s5kgd1_matches() ? 0x0841 : UINT32_MAX;
    return 0;
}

uint32_t x652_s5k3p9sx_open(void)
{
    if (!s5k3p9sx_matches(2))
        return 16;
    write_word(s5k3p9sx_bus, 0x6028, 0x4000);
    write_word(s5k3p9sx_bus, 0, 0x1000);
    write_word(s5k3p9sx_bus, 0, 0x3109);
    write_word(s5k3p9sx_bus, 0x6010, 1);
    __const_udelay(12885000);
    write_table(s5k3p9sx_bus, s5k3p9sx_initial, PAIR_COUNT(s5k3p9sx_initial));
    x652_s5k3p9sx_lock();
    set_frame_timing(&x652_s5k3p9sx_timing, 560000000, 2196, 8496);
    x652_s5k3p9sx_timing.fps = 300;
    x652_s5k3p9sx_mode = 0;
    x652_s5k3p9sx_unlock();
    return 0;
}

uint32_t x652_s5kgd1_open(void)
{
    if (!s5kgd1_matches())
        return 16;

    write_word(s5kgd1_bus, 0x0100, 0);
    write_word(s5kgd1_bus, 0x6028, 0x4000);
    write_word(s5kgd1_bus, 0, 0x0010);
    write_word(s5kgd1_bus, 0, 0x0841);
    write_word(s5kgd1_bus, 0x6010, 1);
    for (unsigned i = 0; i < 24; ++i)
        __const_udelay(4295000);
    write_table(s5kgd1_bus, s5kgd1_initial, PAIR_COUNT(s5kgd1_initial));
    x652_s5kgd1_lock();
    x652_s5kgd1_open_word = 976;
    set_frame_timing(&x652_s5kgd1_timing, 1144000000, 2624, 14528);
    x652_s5kgd1_timing.fps = 300;
    x652_s5kgd1_unlock();
    return 0;
}

struct s5k3p9sx_mode {
    uint32_t frame;
    uint32_t line;
    const uint16_t (*program)[2];
};

static const struct s5k3p9sx_mode s5k3p9sx_modes[] = {
    {2196, 8496, s5k3p9sx_preview},
    {3668, 5088, s5k3p9sx_capture_300},
    {2196, 8496, s5k3p9sx_video},
    { 917, 5088, s5k3p9sx_high_speed},
    {1833, 5088, s5k3p9sx_slim},
    {3084, 6048, s5k3p9sx_custom1},
    {3668, 5088, s5k3p9sx_preview},
    {3668, 5088, s5k3p9sx_preview},
    {3668, 5088, s5k3p9sx_preview},
    {3668, 5088, s5k3p9sx_preview},
};

static struct s5k3p9sx_mode s5k3p9sx_capture_mode(uint16_t fps)
{
    if (fps == 300)
        return s5k3p9sx_modes[1];
    if (fps == 240)
        return (struct s5k3p9sx_mode){4585, 5088, s5k3p9sx_capture_240};
    return (struct s5k3p9sx_mode){7337, 5088, s5k3p9sx_capture_150};
}

uint32_t x652_s5k3p9sx_control(uint32_t scenario)
{
    int supported = scenario < PAIR_COUNT(s5k3p9sx_modes);
    uint32_t mode = supported ? scenario : 0;

    x652_s5k3p9sx_lock();
    x652_s5k3p9sx_unlock();
    x652_s5k3p9sx_lock();
    struct s5k3p9sx_mode timing = mode == 1 ?
        s5k3p9sx_capture_mode(x652_s5k3p9sx_timing.fps) : s5k3p9sx_modes[mode];
    x652_s5k3p9sx_mode = mode + 1;
    set_frame_timing(&x652_s5k3p9sx_timing, 560000000, timing.frame, timing.line);
    x652_s5k3p9sx_unlock();

    if (mode == 1)
        timing = s5k3p9sx_capture_mode(x652_s5k3p9sx_timing.fps);
    write_table(s5k3p9sx_bus, timing.program, PAIR_COUNT(s5k3p9sx_preview));
    if (mode < 5) {
        x652_s5k3p9sx_lock();
        x652_s5k3p9sx_unlock();
        write_word(s5k3p9sx_bus, 0x0101, 0);
    }
    return supported ? 0 : 4;
}

uint32_t x652_s5kgd1_control(uint32_t scenario)
{
    int supported = scenario <= 5;
    uint32_t mode = supported ? scenario : 0;
    uint32_t frame = 2624;
    uint32_t line = 14528;
    const uint16_t (*program)[2] = s5kgd1_preview;
    size_t count = PAIR_COUNT(s5kgd1_preview);

    x652_s5kgd1_lock();
    x652_s5kgd1_unlock();
    x652_s5kgd1_lock();
    if (mode == 1) {
        int alternate = x652_s5kgd1_timing.fps == 200;
        frame = alternate ? 6074 : 5118;
        line = alternate ? 9392 : 17168;
        program = s5kgd1_capture;
        count = PAIR_COUNT(s5kgd1_capture);
    } else if (mode == 5) {
        frame = 5075;
        line = 9392;
        program = s5kgd1_custom1;
        count = PAIR_COUNT(s5kgd1_custom1);
    }
    set_frame_timing(&x652_s5kgd1_timing, 1144000000, frame, line);
    x652_s5kgd1_unlock();

    write_table(s5kgd1_bus, program, count);
    uint8_t orientation[] = {1, 1, sensor_read(s5kgd1_bus, 0x0101) & 0xfc};
    iWriteRegI2C(orientation, sizeof(orientation), s5kgd1_bus());
    return supported ? 0 : 4;
}
