/* Feature 3103/3104 slices from the two X652 Samsung RAW callbacks. */
#include <linux/types.h>
#include "samsung_timing.h"

extern int iReadRegI2C(uint8_t *, uint16_t, uint8_t *, uint16_t, uint16_t);
extern int iWriteRegI2C(uint8_t *, uint16_t, uint16_t);
extern void __const_udelay(unsigned long);
extern int x652_s5k3p9sx_set_shutter(uint32_t);
extern int x652_s5kgd1_set_shutter(uint32_t);

static uint16_t s5k3p9sx_bus(void)
{
    return x652_s5k3p9sx_address_selector ? 0x20 : 0x5a;
}

static uint16_t s5kgd1_bus(void)
{
    return 0x5a;
}

static uint32_t suspend_stream(uint16_t (*get_bus)(void), const uint16_t *fps)
{
    uint8_t stop[] = {1, 0, 0, 0};
    iWriteRegI2C(stop, sizeof(stop), get_bus());

    /* The original AArch64 UDIV yields zero for a zero denominator. */
    uint16_t rate = *fps;
    unsigned attempts = (rate ? 10000u / rate : 0) + 1;
    __const_udelay(12885000);
    for (unsigned i = 0; i < attempts; ++i) {
        uint8_t counter_command[] = {0, 5};
        uint8_t counter = 0;
        iReadRegI2C(counter_command, sizeof(counter_command), &counter, 1, get_bus());
        if (counter == 0xff)
            break;
        __const_udelay(4295000);
    }
    return 0;
}

uint32_t x652_s5k3p9sx_stream_suspend(void)
{
    return suspend_stream(s5k3p9sx_bus, &x652_s5k3p9sx_timing.fps);
}

uint32_t x652_s5kgd1_stream_suspend(void)
{
    return suspend_stream(s5kgd1_bus, &x652_s5kgd1_timing.fps);
}

uint32_t x652_s5k3p9sx_stream_resume(uint64_t shutter)
{
    uint8_t start[] = {1, 0, 1, 0};
    if (shutter)
        x652_s5k3p9sx_set_shutter((uint32_t)shutter);
    iWriteRegI2C(start, sizeof(start), s5k3p9sx_bus());
    return 0;
}

uint32_t x652_s5kgd1_stream_resume(uint64_t shutter)
{
    uint8_t start[] = {1, 0, 1, 0};
    if (shutter)
        x652_s5kgd1_set_shutter((uint32_t)shutter);
    iWriteRegI2C(start, sizeof(start), s5kgd1_bus());
    return 0;
}
