/* X652 Samsung shutter helpers and feature 3006 gain writes. */
#include "samsung_timing.h"

extern int iWriteRegI2C(uint8_t *, uint16_t, uint16_t);
extern void x652_s5k3p9sx_lock(void);
extern void x652_s5k3p9sx_unlock(void);
extern unsigned long x652_s5k3p9sx_lock_irqsave(void);
extern void x652_s5k3p9sx_unlock_irqrestore(unsigned long);
extern void x652_s5kgd1_lock(void);
extern void x652_s5kgd1_unlock(void);
extern unsigned long x652_s5kgd1_lock_irqsave(void);
extern void x652_s5kgd1_unlock_irqrestore(unsigned long);
extern uint32_t x652_s5k3p9sx_shutter_request, x652_s5kgd1_shutter_request;

struct exposure_io {
    struct x652_samsung_timing *timing;
    uint32_t *shutter_request;
    void (*lock)(void);
    void (*unlock)(void);
    unsigned long (*lock_irqsave)(void);
    void (*unlock_irqrestore)(unsigned long);
    uint16_t (*bus)(void);
};

static uint16_t s5k3p9sx_bus(void)
{
    return x652_s5k3p9sx_address_selector ? 0x20 : 0x5a;
}

static uint16_t s5kgd1_bus(void)
{
    return 0x5a;
}

static const struct exposure_io s5k3p9sx_io = {
    &x652_s5k3p9sx_timing, &x652_s5k3p9sx_shutter_request,
    x652_s5k3p9sx_lock, x652_s5k3p9sx_unlock,
    x652_s5k3p9sx_lock_irqsave, x652_s5k3p9sx_unlock_irqrestore, s5k3p9sx_bus,
};

static const struct exposure_io s5kgd1_io = {
    &x652_s5kgd1_timing, &x652_s5kgd1_shutter_request,
    x652_s5kgd1_lock, x652_s5kgd1_unlock,
    x652_s5kgd1_lock_irqsave, x652_s5kgd1_unlock_irqrestore, s5kgd1_bus,
};

static int write_word(const struct exposure_io *io, uint16_t reg, uint16_t value)
{
    uint8_t payload[] = {reg >> 8, reg, value >> 8, value};
    return iWriteRegI2C(payload, sizeof(payload), io->bus());
}

static uint32_t min32(uint32_t a, uint32_t b)
{
    return a < b ? a : b;
}

static uint32_t max32(uint32_t a, uint32_t b)
{
    return a > b ? a : b;
}

/* AArch64 UDIV yields zero when the timing divisor is zero. */
static uint32_t div32(uint32_t numerator, uint32_t denominator)
{
    return denominator ? numerator / denominator : 0;
}

static int set_shutter(const struct exposure_io *io, uint16_t shutter,
                       uint32_t margin, uint32_t min_shutter)
{
    struct x652_samsung_timing *timing = io->timing;
    unsigned long flags = io->lock_irqsave();
    *io->shutter_request = shutter;
    io->unlock_irqrestore(flags);

    io->lock();
    uint32_t frame = timing->min_frame;
    if (shutter > frame - margin)
        frame = shutter + margin;
    timing->frame = min32(frame, 0xffff);
    io->unlock();

    uint32_t adjusted_fps = 0;
    if (timing->autoflicker) {
        uint16_t fps = div32(10 * div32(timing->clock, timing->line), timing->frame);
        if (fps >= 297 && fps <= 305)
            adjusted_fps = 296;
        else if (fps >= 147 && fps <= 150)
            adjusted_fps = 146;
    }
    if (adjusted_fps) {
        frame = div32(10 * (timing->clock / adjusted_fps), timing->line);
        io->lock();
        timing->frame = min32(max32(frame, timing->min_frame), 0xffff);
        io->unlock();
        write_word(io, 0x0340, timing->frame);
        write_word(io, 0x0342, timing->line);
    } else {
        write_word(io, 0x0340, timing->frame);
    }
    uint16_t exposure = min32(max32(shutter, min_shutter), 0xffff - margin);
    return write_word(io, 0x0202, exposure);
}

int x652_s5k3p9sx_set_shutter(uint32_t shutter)
{
    return set_shutter(&s5k3p9sx_io, shutter, 8, 5);
}

int x652_s5kgd1_set_shutter(uint32_t shutter)
{
    return set_shutter(&s5kgd1_io, shutter, 10, 8);
}

static uint32_t set_gain(const struct exposure_io *io, uint16_t gain, uint16_t limit)
{
    uint16_t clamped = min32(max32(gain, 64), limit);
    io->lock();
    io->unlock();
    write_word(io, 0x0204, clamped >> 1);
    return 0;
}

uint32_t x652_s5k3p9sx_set_gain(uint16_t gain)
{
    return set_gain(&s5k3p9sx_io, gain, 1024);
}

uint32_t x652_s5kgd1_set_gain(uint16_t gain)
{
    return set_gain(&s5kgd1_io, gain, 2048);
}
