/* X652 GC5035 control at 0xffffff80086e3dac. */
#include "gc5035_state.h"
extern int iWriteRegI2C(uint8_t *, uint16_t, uint16_t);
extern unsigned long x652_gc5035_lock_irqsave(void);
extern void x652_gc5035_unlock_irqrestore(unsigned long);
extern uint32_t x652_gc5035_gain_ratio; /* 0xffffff80097ca1e0 */

#include "gc5035_mode_programs.inc"

struct gc5035_mode {
    uint32_t clock;
    uint32_t line;
    uint32_t frame;
    const uint8_t (*registers)[2];
    size_t count;
};

#define GC5035_MODE(clock, line, frame, program) \
    {clock, line, frame, program, sizeof(program) / sizeof((program)[0])}

static const struct gc5035_mode modes[] = {
    GC5035_MODE( 87600000, 1460, 2008, gc5035_preview),
    GC5035_MODE(175200000, 2920, 2008, gc5035_capture),
    GC5035_MODE( 87600000, 1460, 2008, gc5035_preview),
    GC5035_MODE(175200000, 1896, 1536, gc5035_high_speed),
    GC5035_MODE( 87600000, 1460, 2008, gc5035_slim),
};
static const struct gc5035_mode capture_240 =
    GC5035_MODE(141600000, 2920, 2008, gc5035_capture_240);

static void gc5035_write(uint8_t register_number, uint8_t value)
{
    uint8_t data[] = {register_number, value};
    uint16_t bus = x652_gc5035_address_selector ? 0x7e : 0x6e;
    iWriteRegI2C(data, sizeof(data), bus);
}

uint32_t x652_gc5035_control(uint32_t scenario)
{
    int supported = scenario <= 4;
    const struct gc5035_mode *mode = &modes[supported ? scenario : 0];

    x652_gc5035_lock();
    x652_gc5035_unlock();
    x652_gc5035_lock();
    if (scenario == 1 && x652_gc5035_current_fps == 240)
        mode = &capture_240;
    x652_gc5035_timing.clock = mode->clock;
    x652_gc5035_timing.line = mode->line;
    x652_gc5035_timing.frame = mode->frame;
    x652_gc5035_timing.min_frame = mode->frame;
    x652_gc5035_timing.flag_10 = 1;
    x652_gc5035_unlock();

    if (scenario == 1)
        mode = x652_gc5035_current_fps == 240 ? &capture_240 : &modes[1];
    for (size_t i = 0; i < mode->count; ++i)
        gc5035_write(mode->registers[i][0], mode->registers[i][1]);
    return supported ? 0 : 4;
}

static uint32_t div32(uint32_t numerator, uint32_t denominator)
{
    return denominator ? numerator / denominator : 0;
}

uint32_t x652_gc5035_set_shutter(uint16_t shutter)
{
    struct x652_gc5035_timing *timing = &x652_gc5035_timing;
    unsigned long flags = x652_gc5035_lock_irqsave();
    x652_gc5035_unlock_irqrestore(flags);
    x652_gc5035_lock();
    uint32_t frame = timing->min_frame;
    if (shutter > frame - 16)
        frame = shutter + 16;
    timing->frame = frame < 0x3fff ? frame : 0x3fff;
    x652_gc5035_unlock();

    uint16_t rate = div32(10 * div32(timing->clock, timing->line), timing->frame);
    if (timing->flag_10) {
        if (rate >= 297 && rate <= 305)
            rate = 296;
        else if (rate >= 147 && rate <= 150)
            rate = 146;
    }
    frame = div32(10 * div32(timing->clock, rate), timing->line);
    x652_gc5035_lock();
    if (frame < timing->min_frame)
        frame = timing->min_frame;
    timing->frame = frame < 0x3fff ? frame : 0x3fff;
    x652_gc5035_unlock();

    if (shutter < 4)
        shutter = 4;
    if (shutter > 0x3fef)
        shutter = 0x3fef;
    frame = timing->frame;
    gc5035_write(0xfe, 0);
    gc5035_write(0x41, (frame >> 8) & 0x3f);
    gc5035_write(0x42, frame & 0xfc);
    x652_gc5035_gain_ratio = ((uint32_t)shutter << 8) / (shutter & 0x3ffc);
    gc5035_write(0xfe, 0);
    gc5035_write(0x03, shutter >> 8);
    gc5035_write(0x04, shutter & 0xfc);
    return 0;
}

uint32_t x652_gc5035_set_gain(uint16_t gain)
{
    /* Compiled rows at 0xffffff8008e8f3dc, each with one padding byte. */
    static const struct {
        uint16_t threshold;
        uint8_t code;
    } analog[] = {
        {256, 0}, {302, 1}, {358, 2}, {425, 3}, {502, 8}, {599, 9},
        {717, 10}, {845, 11}, {998, 12}, {1203, 13}, {1434, 14},
        {1710, 15}, {1997, 16}, {2355, 17}, {2816, 18}, {3318, 19},
        {3994, 20},
    };
    uint16_t scaled = gain << 2;
    if (scaled < 256)
        scaled = 256;
    if (scaled > 4096)
        scaled = 4096;
    size_t level = sizeof(analog) / sizeof(analog[0]) - 1;
    while (scaled < analog[level].threshold)
        --level;

    gc5035_write(0xfe, 0);
    gc5035_write(0xb6, analog[level].code);
    uint32_t digital = x652_gc5035_gain_ratio * scaled / analog[level].threshold;
    gc5035_write(0xb1, (digital >> 8) & 0x0f);
    gc5035_write(0xb2, digital & 0xfc);
    return 0;
}
