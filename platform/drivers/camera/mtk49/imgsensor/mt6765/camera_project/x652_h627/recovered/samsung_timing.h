#ifndef X652_SAMSUNG_TIMING_H
#define X652_SAMSUNG_TIMING_H

#include <linux/stddef.h>
#include <linux/types.h>

/* Aliases represent observed storage. The spaced fields retain their stock offsets. */
struct x652_samsung_timing {
    uint32_t clock;
    uint32_t frame;
    uint32_t line;
    uint32_t min_frame;
    uint16_t fps;
    uint8_t unspecified_12[2];
    uint8_t autoflicker;
};

_Static_assert(offsetof(struct x652_samsung_timing, fps) == 0x10, "fps offset");
_Static_assert(offsetof(struct x652_samsung_timing, autoflicker) == 0x14, "autoflicker offset");

extern struct x652_samsung_timing x652_s5k3p9sx_timing, x652_s5kgd1_timing;
extern uint8_t x652_s5k3p9sx_mode, x652_s5k3p9sx_address_selector;
extern uint32_t x652_s5kgd1_open_word;

#endif
