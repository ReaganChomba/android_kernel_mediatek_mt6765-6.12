/* SP250A and OV2685 candidate open/control and probe slices from X652. */
#include <linux/types.h>
#include "main2_lifecycle.h"

extern int iReadRegI2C(uint8_t *, uint16_t, uint8_t *, uint16_t, uint16_t);
extern int iWriteRegI2C(uint8_t *, uint16_t, uint16_t);
extern void __const_udelay(unsigned long);
extern unsigned long x652_sp250a_lock_irqsave(void);
extern void x652_sp250a_unlock_irqrestore(unsigned long);
extern unsigned long x652_ov2685_lock_irqsave(void);
extern void x652_ov2685_unlock_irqrestore(unsigned long);
extern uint32_t x652_sp250a_shutter_request; /* 0xffffff80097ca0b0 */

#include "main2_register_programs.inc"

static uint16_t sp250a_bus(void)
{
    return x652_sp250a_state.address_selector ? 0x7a : 0x78;
}

static uint16_t ov2685_bus(void)
{
    return x652_ov2685_state.address_selector ? 0x20 : 0x78;
}

static void sp250a_write(uint8_t reg, uint8_t value)
{
    uint8_t data[] = {reg, value};
    iWriteRegI2C(data, sizeof(data), sp250a_bus());
}

static int ov2685_write(uint16_t reg, uint8_t value)
{
    uint8_t data[] = {reg >> 8, reg, value};
    return iWriteRegI2C(data, sizeof(data), ov2685_bus());
}

static void ov2685_program(const uint8_t program[][3], size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        uint8_t data[] = {program[i][0], program[i][1], program[i][2]};
        iWriteRegI2C(data, sizeof(data), ov2685_bus());
    }
}

static uint8_t sp250a_read(uint8_t reg)
{
    uint8_t value = 0;
    iReadRegI2C(&reg, 1, &value, 1, sp250a_bus());
    return value;
}

static uint8_t ov2685_read(uint8_t reg)
{
    uint8_t command[] = {0x30, reg};
    uint8_t value = 0;
    iReadRegI2C(command, sizeof(command), &value, 1, ov2685_bus());
    return value;
}

static bool sp250a_matches(void)
{
    for (uint8_t address = 0; address < 2; ++address) {
        x652_sp250a_lock();
        x652_sp250a_state.address_selector = address;
        x652_sp250a_unlock();
        for (unsigned retry = 0; retry < 2; ++retry) {
            sp250a_write(0xfd, 0);
            uint8_t high = sp250a_read(2);
            uint8_t low = sp250a_read(3);
            if (((high << 8) | low) == 0x250a)
                return true;
        }
    }
    return false;
}

static bool ov2685_matches(void)
{
    for (uint8_t address = 0; address < 2; ++address) {
        x652_ov2685_lock();
        x652_ov2685_state.address_selector = address;
        x652_ov2685_unlock();
        for (unsigned retry = 0; retry < 2; ++retry) {
            uint8_t high = ov2685_read(0x0a);
            uint8_t low = ov2685_read(0x0b);
            if (((high << 8) | low) == 0x2685)
                return true;
        }
    }
    return false;
}

/* Feature 3041 uses the output word to signal a match. */
uint32_t x652_sp250a_check_id(uint32_t *id)
{
    *id = sp250a_matches() ? 0x250a : UINT32_MAX;
    return 0;
}

uint32_t x652_ov2685_check_id(uint32_t *id)
{
    *id = ov2685_matches() ? 0x2685 : UINT32_MAX;
    return 0;
}

static void main2_timing(struct x652_main2_state *state, uint8_t mode,
    uint32_t timing, uint32_t frame)
{
    state->mode = mode;
    state->timing_04 = timing;
    state->frame_length = frame;
    state->flag_0c = 1;
    state->min_frame_length = frame;
    state->autoflicker = 0;
}

static void sp250a_init(void)
{
    for (size_t i = 0; i < sizeof(sp250a_initial) / sizeof(sp250a_initial[0]); ++i)
        sp250a_write(sp250a_initial[i][0], sp250a_initial[i][1]);
}

uint32_t x652_sp250a_open(void)
{
    if (!sp250a_matches())
        return 16;
    sp250a_init();
    x652_sp250a_lock();
    main2_timing(&x652_sp250a_state, 0, 42000000, 1229);
    x652_sp250a_current_fps = 300;
    x652_sp250a_unlock();
    return 0;
}

uint32_t x652_ov2685_open(void)
{
    if (!ov2685_matches())
        return 16;
    ov2685_program(ov2685_initial, sizeof(ov2685_initial) / sizeof(ov2685_initial[0]));
    x652_ov2685_lock();
    main2_timing(&x652_ov2685_state, 0, 1, 1294);
    x652_ov2685_current_fps = 300;
    x652_ov2685_unlock();
    return 0;
}

uint32_t x652_sp250a_control(uint32_t scenario)
{
    bool supported = scenario <= 6;
    uint32_t mode = supported ? scenario : 0;

    x652_sp250a_lock();
    x652_sp250a_unlock();
    x652_sp250a_lock();
    main2_timing(&x652_sp250a_state, mode + 1, mode == 4 ? 84000000 : 42000000,
                 mode == 6 ? 1547 : 1229);
    x652_sp250a_unlock();
    if (mode < 5) {
        sp250a_init();
    } else {
        sp250a_write(0xfd, 1);
        sp250a_write(5, mode == 6 ? 1 : 0);
        sp250a_write(6, mode == 6 ? 0x3e : 0);
    }
    return supported ? 0 : 4;
}

uint32_t x652_ov2685_control(uint32_t scenario)
{
    bool supported = scenario <= 6;
    uint32_t mode = supported ? scenario : 0;

    x652_ov2685_lock();
    x652_ov2685_unlock();
    x652_ov2685_lock();
    main2_timing(&x652_ov2685_state, mode + 1, 1, 1294);
    x652_ov2685_unlock();
    ov2685_program(ov2685_preview, sizeof(ov2685_preview) / sizeof(ov2685_preview[0]));
    if (mode == 1) {
        for (unsigned i = 0; i < 100; ++i)
            __const_udelay(4295000);
    }
    return supported ? 0 : 4;
}

uint32_t x652_sp250a_set_shutter(uint16_t shutter)
{
    unsigned long flags = x652_sp250a_lock_irqsave();
    x652_sp250a_shutter_request = shutter;
    x652_sp250a_unlock_irqrestore(flags);
    sp250a_write(0xfd, 1);
    sp250a_write(0x03, shutter >> 8);
    sp250a_write(0x04, shutter);
    sp250a_write(0x01, 1);
    return 0;
}

uint32_t x652_sp250a_set_gain(uint16_t gain)
{
    if (gain < 64 || gain > 960)
        return 0;

    uint8_t value = gain >> 2;
    bool high = value >= 0x80 && x652_sp250a_shutter_request >= 0x0b8d;
    sp250a_write(0xfd, 2);
    sp250a_write(0x1f, high ? 0x00 : 0x02);
    sp250a_write(0x20, high ? 0x04 : 0x00);
    sp250a_write(0x21, high ? 0xb0 : 0x02);
    sp250a_write(0x28, high ? 0x03 : 0x00);
    sp250a_write(0x29, high ? 0x22 : 0x03);
    sp250a_write(0xfd, 1);
    sp250a_write(0x24, value < 0xa0 ? value : 0xa0);
    sp250a_write(0x01, 1);
    return 0;
}

int x652_ov2685_set_shutter(uint16_t shutter)
{
    struct x652_main2_state *state = &x652_ov2685_state;
    unsigned long flags = x652_ov2685_lock_irqsave();
    x652_ov2685_unlock_irqrestore(flags);
    x652_ov2685_lock();
    uint32_t exposure = shutter ? shutter : 1;
    uint32_t frame = state->min_frame_length;
    if (exposure > frame - 4)
        frame = exposure + 4;
    state->frame_length = frame < 0x7fff ? frame : 0x7fff;
    x652_ov2685_unlock();

    exposure = (exposure <= 0x7ffb ? exposure : 0x7ffb) & ~1u;
    state->frame_length &= ~1u;
    uint32_t adjusted_frame = 0;
    if (state->autoflicker) {
        uint32_t clock = (state->timing_04 & 0xff) ? 66000000 : 0;
        uint16_t rate = state->frame_length ?
                        (10 * (clock / 1700)) / state->frame_length : 0;
        if (rate >= 297 && rate <= 305)
            adjusted_frame = clock / 0xc490;
        else if (rate >= 147 && rate <= 150)
            adjusted_frame = clock / 0x60f4;
    }
    if (adjusted_frame) {
        x652_ov2685_lock();
        if (adjusted_frame < state->min_frame_length)
            adjusted_frame = state->min_frame_length;
        state->frame_length = adjusted_frame < 0x7fff ? adjusted_frame : 0x7fff;
        x652_ov2685_unlock();
    }
    ov2685_write(0x380e, state->frame_length >> 8);
    ov2685_write(0x380f, state->frame_length);
    if (adjusted_frame) {
        ov2685_write(0x380c, state->flag_0c ? 0x06 : 0);
        ov2685_write(0x380d, state->flag_0c ? 0xa4 : 0);
    }
    ov2685_write(0x3502, exposure << 4);
    ov2685_write(0x3501, exposure >> 4);
    return ov2685_write(0x3500, exposure >> 12);
}

uint32_t x652_ov2685_set_gain(uint16_t gain)
{
    uint16_t value = gain >> 2;
    unsigned long flags = x652_ov2685_lock_irqsave();
    x652_ov2685_unlock_irqrestore(flags);
    if (value < 16)
        value = 16;
    if (value > 248)
        value = 248;
    ov2685_write(0x350b, value);
    return 0;
}
