/*
 * Userspace check of the X652 panel init table and packet builder (gcc, no kernel headers).
 * Build: gcc -Wall -Wextra -Werror -o panel_table_test tools/panel_table_test.c && ./panel_table_test
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;

#include "../platform/drivers/display/x652_panel_init_table.h"
#include "../platform/drivers/display/x652_panel_pack.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
	const u8 *p = x652_init_table, *end = p + sizeof(x652_init_table);
	unsigned int n = 0, bytes = 0, longs = 0, shorts = 0, max_words = 0;
	u32 w[X652_CMDQ_WORDS];
	const u8 *last = NULL;

	while (p < end) {
		u8 cmd = p[0], count = p[1];
		unsigned int words;

		CHECK(p + 2 + count <= end, "entry %u overruns", n);
		words = x652_dsi_pack(cmd, count, p + 2, w);
		/* 4.9 CMDQ_SIZE: 2 + count / 4 for long packets, 1 for short ones */
		CHECK(words == (count > 1 ? 2u + count / 4u : 1u), "entry %u: %u words", n, words);
		if (count > 1) {
			u8 id = cmd >= 0xb0 ? 0x29 : 0x39;

			CHECK(w[0] == (0x02u | (u32)id << 8 | (u32)(count + 1) << 16), "entry %u header %08x", n, w[0]);
			CHECK((w[1] & 0xff) == cmd, "entry %u first byte", n);
			CHECK(((w[1 + count / 4] >> (8 * (count % 4))) & 0xff) == p[1 + count], "entry %u last byte", n);
			longs++;
		} else {
			shorts++;
		}
		if (words > max_words)
			max_words = words;
		bytes += count;
		last = p;
		p += 2 + count;
		n++;
	}
	CHECK(p == end, "trailing bytes");
	CHECK(n == X652_INIT_ENTRIES && n == 113, "%u entries", n);
	CHECK(bytes == X652_INIT_PARAM_BYTES && bytes == 1209, "%u parameter bytes", bytes);
	CHECK(last && last[0] == 0x11 && last[1] == 0, "last entry is not 0x11 without parameters");
	/* spot checks against 4.9 init_setting[] */
	CHECK(x652_init_table[0] == 0x41 && x652_init_table[1] == 1 && x652_init_table[2] == 0x5a, "entry 0");
	x652_dsi_pack(0x41, 1, (const u8[]){ 0x5a }, w);
	CHECK(w[0] == 0x5a411500, "0x41/0x5a short: %08x", w[0]);
	x652_dsi_pack(0x28, 0, NULL, w);
	CHECK(w[0] == 0x00280500, "0x28: %08x", w[0]);
	x652_dsi_pack(0x10, 0, NULL, w);
	CHECK(w[0] == 0x00100500, "0x10: %08x", w[0]);
	x652_dsi_pack(0x11, 0, NULL, w);
	CHECK(w[0] == 0x00110500, "0x11: %08x", w[0]);
	x652_dsi_pack(0xb0, 2, (const u8[]){ 0x01, 0x02 }, w);
	CHECK(w[0] == 0x00032902 && w[1] == 0x000201b0, "generic long: %08x %08x", w[0], w[1]);
	printf("%u entries (%u long, %u short), %u parameter bytes, largest packet %u queue words, %s\n",
	       n, longs, shorts, bytes, max_words, fails ? "FAILED" : "all checks passed");
	return fails != 0;
}
