/* Original sensor callbacks return 0. Power-off lives in the framework. */
#include <linux/types.h>

uint32_t x652_s5k3p9sx_close(void) { return 0; }
uint32_t x652_s5kgd1_close(void) { return 0; }
uint32_t x652_sp250a_close(void) { return 0; }
uint32_t x652_ov2685_close(void) { return 0; }
uint32_t x652_gc5035_close(void) { return 0; }
