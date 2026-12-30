/* The callbacks store consecutive pairs of 16-bit words at the given address. */
#include <linux/string.h>
#include <linux/types.h>

uint32_t x652_ov2685_get_resolution(void *out)
{
    static const uint16_t pairs[][2] = {
        {1600, 1200}, {1600, 1200}, {1600, 1200}, {1600, 1200},
        {1600, 1200}, {1600, 1200}, {1600, 1200},
    };
    memcpy(out, pairs, sizeof(pairs));
    return 0;
}

uint32_t x652_s5k3p9sx_get_resolution(void *out)
{
    static const uint16_t pairs[][2] = {
        {2320, 1744}, {4640, 3488}, {2320, 1744}, {1280, 720}, {1920, 1080},
        {3136, 2352}, {2328, 1752}, {2328, 1752}, {2328, 1752}, {2328, 1752},
    };
    memcpy(out, pairs, sizeof(pairs));
    return 0;
}

uint32_t x652_s5kgd1_get_resolution(void *out)
{
    static const uint16_t pairs[][2] = {
        {3280, 2464}, {6560, 4928}, {3280, 2464}, {3280, 2464},
        {3280, 2464}, {6560, 4928},
    };
    memcpy(out, pairs, sizeof(pairs));
    return 0;
}

uint32_t x652_gc5035_get_resolution(void *out)
{
    static const uint16_t pairs[][2] = {
        {1296, 972}, {2592, 1944}, {1296, 972}, {1280, 720}, {1280, 720},
    };
    memcpy(out, pairs, sizeof(pairs));
    return 0;
}

uint32_t x652_gc6153_get_resolution(void *out)
{
    (void)out;
    return 0;
}

uint32_t x652_sp250a_get_resolution(void *out)
{
    static const uint16_t pairs[][2] = {
        {1600, 1200}, {1600, 1200}, {1600, 1200}, {1600, 1200},
        {1600, 1200}, {1600, 1200}, {1600, 1200},
    };
    memcpy(out, pairs, sizeof(pairs));
    return 0;
}
