/* Stream suspend/resume slice of X652 SP250A feature callback, 0xffffff80086dc488. */
#include <linux/types.h>

extern int iWriteRegI2C(uint8_t *data, uint16_t count, uint16_t write_id);
extern void __const_udelay(unsigned long ticks);
#include "main2_lifecycle.h"
#define x652_sp250a_address_selector x652_sp250a_state.address_selector

uint32_t x652_sp250a_streaming_control(uint32_t enable)
{
    uint8_t page[] = {0xfd, 0x01};
    uint8_t stream[] = {0xac, enable != 0};

    iWriteRegI2C(page, sizeof(page), x652_sp250a_address_selector ? 0x7a : 0x78);
    iWriteRegI2C(stream, sizeof(stream), x652_sp250a_address_selector ? 0x7a : 0x78);
    __const_udelay(21475000);
    return 0;
}
