// SPDX-License-Identifier: GPL-2.0
/* Native reader binding for X652 sensorotp_read_region, EA 0x86ecb18.
 * GC5035's parser publishes the two halfwords. Other module-ID ownership
 * remains unknown; no EEPROM transaction or module identity is invented.
 */
#include <linux/kernel.h>
#include <linux/string.h>
#include "cam_cal_list.h"
extern u16 x652_otp_word_at_1851, x652_otp_word_at_1853;

unsigned int x652_sensorotp_read_region(struct i2c_client *client,
	unsigned int offset, unsigned char *out, unsigned int count)
{
	u16 value;

	if (!count)
		return 0;
	memset(out, 0, count);
	switch (offset) {
	case 1842:
		out[0] = 2;
		break;
	case 1851:
	case 1853:
		if (count < 2)
			return 0;
		value = offset == 1851 ? READ_ONCE(x652_otp_word_at_1851) :
			READ_ONCE(x652_otp_word_at_1853);
		out[0] = value;
		out[1] = value >> 8;
		break;
	}
	/* Offset 1 retains the observed zero initial value; its producer is open. */
	return count;
}
