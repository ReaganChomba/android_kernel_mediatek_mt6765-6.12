#ifndef X652_MAIN2_LIFECYCLE_H
#define X652_MAIN2_LIFECYCLE_H

#include <linux/stddef.h>
#include <linux/types.h>

/* Observed storage prefix after each driver's lock word. */
struct x652_main2_state {
    uint8_t mode;
    uint8_t unspecified_01[3];
    uint32_t timing_04;
    uint32_t frame_length;
    uint8_t flag_0c;
    uint8_t unspecified_0d[3];
    uint32_t min_frame_length;
    uint8_t autoflicker;
    uint8_t unspecified_15[3];
    uint8_t address_selector;
};

_Static_assert(offsetof(struct x652_main2_state, frame_length) == 8, "frame offset");
_Static_assert(offsetof(struct x652_main2_state, min_frame_length) == 16, "minimum frame offset");
_Static_assert(offsetof(struct x652_main2_state, address_selector) == 24, "bus selector offset");

/* Bindings to stock storage and spinlocks remain an integration task. */
extern struct x652_main2_state x652_sp250a_state;
extern struct x652_main2_state x652_ov2685_state;
extern uint16_t x652_sp250a_current_fps;
extern uint16_t x652_ov2685_current_fps;
extern void x652_sp250a_lock(void);
extern void x652_sp250a_unlock(void);
extern void x652_ov2685_lock(void);
extern void x652_ov2685_unlock(void);

#endif
