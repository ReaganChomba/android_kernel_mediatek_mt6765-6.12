#ifndef X652_GC5035_STATE_H
#define X652_GC5035_STATE_H

#include <linux/stddef.h>
#include <linux/types.h>

struct x652_gc5035_timing {
    uint32_t clock;
    uint32_t frame;
    uint32_t line;
    uint32_t min_frame;
    uint8_t flag_10;
};

_Static_assert(offsetof(struct x652_gc5035_timing, flag_10) == 0x10,
               "GC5035 state flag offset");

/* Aliases for 0xffffff8009a8c3cc, 0xffffff80097ca1e4 and
 * 0xffffff8009a8c3e0 respectively.
 */
extern struct x652_gc5035_timing x652_gc5035_timing;
extern uint16_t x652_gc5035_current_fps;
extern uint8_t x652_gc5035_address_selector;
extern void x652_gc5035_lock(void);
extern void x652_gc5035_unlock(void);

#endif
