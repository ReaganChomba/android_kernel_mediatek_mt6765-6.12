/* X652 OV2685 stream callback at 0xffffff80086dfbb8. */
#include <linux/types.h>

extern int iWriteRegI2C(uint8_t *bytes, uint16_t count, uint16_t write_id);
extern void __const_udelay(unsigned long ticks);

/* Observed byte at 0xffffff8009a8c388. Exact original linkage is open. */
#include "main2_lifecycle.h"
#define x652_ov2685_address_selector x652_ov2685_state.address_selector

void x652_ov2685_streaming_control(uint8_t enable)
{
    uint8_t command[] = {0x01, 0x00, enable & 1};

    iWriteRegI2C(command, sizeof(command), x652_ov2685_address_selector ? 0x20 : 0x78);
    for (unsigned int i = 0; i < 20; ++i)
        __const_udelay(4295000);
}
