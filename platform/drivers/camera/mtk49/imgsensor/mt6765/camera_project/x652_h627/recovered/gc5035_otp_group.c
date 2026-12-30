/* Physical sensor OTP group reader from X652 at 0xffffff80086e6cb8. */
#include <linux/types.h>

extern int iReadRegI2C(uint8_t *, uint16_t, uint8_t *, uint16_t, uint16_t);
extern int iWriteRegI2C(uint8_t *, uint16_t, uint16_t);
extern uint8_t x652_gc5035_address_selector;
extern uint16_t x652_otp_word_at_1851, x652_otp_word_at_1853;

static uint16_t gc5035_bus(void)
{
    return x652_gc5035_address_selector ? 0x7e : 0x6e;
}

static int gc5035_write(uint8_t reg, uint8_t value)
{
    uint8_t payload[] = {reg, value};
    return iWriteRegI2C(payload, sizeof(payload), gc5035_bus());
}

/* Callers manage the OTP session. The stock out-of-range path leaves w0 intact. */
int x652_gc5035_otp_read_group(uint32_t bit_address, uint8_t *out, uint16_t count)
{
    if (((bit_address >> 3) & 0x3ff) + count > 0x400)
        return (int)bit_address;

    gc5035_write(0xfe, 2);
    gc5035_write(0x69, (bit_address >> 8) & 0x1f);
    gc5035_write(0x6a, bit_address & 0xff);
    gc5035_write(0xf3, 0x20);
    gc5035_write(0xf3, 0x12);
    for (uint16_t i = 0; i < count; ++i) {
        uint8_t command = 0x6c;
        uint16_t value = 0;
        iReadRegI2C(&command, 1, (uint8_t *)&value, 1, gc5035_bus());
        out[i] = (uint8_t)value;
    }
    return gc5035_write(0xf3, 0);
}

/* CAM_CAL publication slice of gc5035_otp_read_sensor_info. The caller
 * has already enabled the physical OTP session.
 */
void x652_gc5035_publish_calibration_words(void)
{
    uint8_t command = 0x6c;
    uint8_t flag = 0;
    gc5035_write(0xfe, 2);
    gc5035_write(0x69, 0x0a);
    gc5035_write(0x6a, 0);
    gc5035_write(0xf3, 0x20);
    iReadRegI2C(&command, 1, &flag, 1, gc5035_bus());

    unsigned sum = 0;
    uint8_t record[7] = {0};
    for (unsigned group = 0; group < 2; ++group) {
        if (((flag >> (group == 0 ? 2 : 0)) & 3) != 1)
            continue;
        x652_gc5035_otp_read_group(group == 0 ? 0x0a08 : 0x0a40, record, 7);
        for (unsigned i = 0; i < 6; ++i)
            sum += record[i];
        if (sum % 255 + 1 == record[6]) {
            x652_otp_word_at_1851 = (uint16_t)record[0] << 8 | record[1];
            x652_otp_word_at_1853 = (uint16_t)record[4] << 8 | record[5];
        }
    }
}
