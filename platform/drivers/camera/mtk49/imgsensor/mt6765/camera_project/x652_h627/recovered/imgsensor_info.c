/* X652 get_info callbacks. Preserve untouched output bytes and argument x2.
 * Offsets refer to the shipped little-endian ABI. The complete vendor type
 * and field names are unavailable. The GC6153 debug print is omitted.
 */
#include <linux/types.h>
#include <linux/string.h>

static void set_common_info(uint8_t *out)
{
    static const uint8_t fields_0d[] = {1, 1, 0, 2, 3, 3, 2};

    out[0x08] = 24;
    memcpy(out + 0x0d, fields_0d, sizeof(fields_0d));
}

static void set_raw_info(uint8_t *out, const uint32_t words[10],
                         uint8_t value_88, uint8_t value_a1,
                         uint8_t value_90, uint8_t value_a8)
{
    static const uint8_t raw_flags[] = {1, 1, 4};
    static const uint8_t flag_150[] = {0, 0, 0, 1};

    set_common_info(out);
    memcpy(out + 0x14, raw_flags, sizeof(raw_flags));
    memcpy(out + 0x18, words, 10 * sizeof(*words));
    memset(out + 0x5c, 0, 4);
    out[0x88] = value_88;
    out[0x89] = 0;
    out[0x8c] = 0;
    out[0x8d] = 2;
    out[0x8f] = 0;
    out[0x90] = value_90;
    memcpy(out + 0x96, flag_150, sizeof(flag_150));
    memset(out + 0x9c, 0, 4);
    out[0xa1] = value_a1;
    out[0xa2] = 0;
    memset(out + 0xa4, 0, 2);
    out[0xa8] = value_a8;
    memset(out + 0xa9, 0, 3);
}

/* All tested scenarios use the same writes. Configuration is passed by
 * the caller, but no instruction in these callbacks accesses it.
 */
uint32_t x652_s5k3p9sx_get_info(uint32_t scenario, void *info, void *config)
{
    static const uint32_t words[] = {0, 5, 1, 2, 3, 2, 1, 2, 3, 3};
    static const uint32_t flags[] = {1, 1, 1, 1, 1};
    uint8_t *out = info;
    (void)scenario;
    (void)config;

    set_raw_info(out, words, 2, 6, 0x55, 1);
    memcpy(out + 0x48, flags, sizeof(flags));
    out[0x8a] = out[0x8b] = 0;
    out[0xac] = 1;
    return 0;
}

uint32_t x652_s5kgd1_get_info(uint32_t scenario, void *info, void *config)
{
    static const uint32_t words[] = {0, 5, 1, 2, 3, 2, 1, 2, 3, 3};
    uint8_t *out = info;
    (void)scenario;
    (void)config;

    set_raw_info(out, words, 3, 6, 0x55, 0);
    memset(out + 0x48, 0, 4);
    out[0x48] = 1;
    out[0x8a] = out[0x8b] = 0;
    out[0x8e] = 1;
    return 0;
}

static uint32_t main2_get_info(void *info, uint8_t value_88, uint8_t value_90,
                              uint8_t value_8e, uint8_t value_a8)
{
    static const uint32_t words[] = {0, 5, 1, 0, 0, 2, 2, 2, 2, 2};
    uint8_t *out = info;

    set_raw_info(out, words, value_88, 7, value_90, value_a8);
    memset(out + 0x48, 0, 4);
    out[0x48] = 2;
    out[0x8a] = out[0x8b] = 0;
    out[0x8e] = value_8e;
    return 0;
}

uint32_t x652_sp250a_get_info(uint32_t scenario, void *info, void *config)
{
    (void)scenario;
    (void)config;
    return main2_get_info(info, 1, 0x55, 1, 0);
}

uint32_t x652_ov2685_get_info(uint32_t scenario, void *info, void *config)
{
    (void)scenario;
    (void)config;
    return main2_get_info(info, 3, 0x17, 0, 1);
}

uint32_t x652_gc5035_get_info(uint32_t scenario, void *info, void *config)
{
    static const uint32_t words[] = {0, 5, 1, 3, 1, 2, 2, 2, 2, 2};
    uint8_t *out = info;
    (void)scenario;
    (void)config;

    set_raw_info(out, words, 2, 5, 0x55, 0);
    out[0x8a] = out[0x8b] = 0;
    return 0;
}

uint32_t x652_gc6153_get_info(uint32_t scenario, void *info, void *config)
{
    uint8_t *out = info;
    (void)scenario;
    (void)config;

    set_common_info(out);
    out[0x88] = 1;
    out[0x89] = 0;
    out[0x8a] = 0;
    return 0;
}
