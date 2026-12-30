// SPDX-License-Identifier: GPL-2.0
/* Missing X652 OTP bodies recovered from Image-elf:
 * gc5035_otp_read_sensor_info 0xffffff80086e6e54;
 * calibration application in open 0xffffff80086e2314..0xffffff80086e2b70.
 * The Blackview pinned GC5035 reference corroborates the algorithm; target
 * storage, addresses, checksums, gains and bus operations govern this code.
 */
#include <linux/bug.h>
#include <linux/kernel.h>
#include <linux/types.h>
#include <linux/delay.h>
#include <linux/unaligned.h> /* X652 6.12: asm/unaligned.h moved */
#include "gc5035_state.h"

extern u8 x652_gc5035_otp_state[58];
extern int iReadRegI2C(u8 *, u16, u8 *, u16, u16);
extern int iWriteRegI2C(u8 *, u16, u16);
extern int x652_gc5035_otp_read_group(u32, u8 *, u16);
extern void x652_gc5035_publish_calibration_words(void);

static void otp_write(u8 reg, u8 value)
{
	u8 command[] = {reg, value};

	iWriteRegI2C(command, 2, x652_gc5035_address_selector ? 0x7e : 0x6e);
}

static u8 otp_reg(u8 reg)
{
	u8 value = 0;

	iReadRegI2C(&reg, 1, &value, 1,
		    x652_gc5035_address_selector ? 0x7e : 0x6e);
	return value;
}

static u8 otp_byte(u16 address)
{
	otp_write(0xfe, 2);
	otp_write(0x69, (address >> 8) & 0x1f);
	otp_write(0x6a, address);
	otp_write(0xf3, 0x20);
	return otp_reg(0x6c);
}

void x652_gc5035_parse_otp(void)
{
	u8 *state = x652_gc5035_otp_state;
	u8 flag, registers[25] = {0}, module[6] = {0};
	u8 wb[4] = {0}, golden[4] = {0};
	u16 checksums[2] = {0, 0};
	unsigned int i, j, group, kind;

	flag = otp_byte(0x68) & 3;
	state[10] = flag == 1 ? 1 : flag ? 2 : 0;
	if (flag == 1) {
		u16 count = otp_byte(0x70);

		count += otp_byte(0x78);
		put_unaligned_le16(count, state + 12);
	}
	state[14] = otp_byte(0x880);
	if (state[14] == 1) {
		x652_gc5035_otp_read_group(0x888, registers, sizeof(registers));
		for (i = 0; i < 5; i++)
			for (j = 0; j < 2; j++)
				if (registers[5 * i] & (8 << (4 * j))) {
					u8 *entry = state + 16 + 3 * state[15]++;

					entry[0] = (registers[5 * i] >> (4 * j)) & 7;
					entry[1] = registers[5 * i + 2 * j + 1];
					entry[2] = registers[5 * i + 2 * j + 2];
				}
	}
	/* The target reads module records but does not publish these six bytes. */
	flag = otp_byte(0x1f10);
	if ((flag & 0x0c) == 4)
		x652_gc5035_otp_read_group(0x1f18, module, sizeof(module));
	if ((flag & 3) == 1)
		x652_gc5035_otp_read_group(0x1f48, module, sizeof(module));
	x652_gc5035_publish_calibration_words();
	flag = otp_byte(0x1f78);
	for (group = 0; group < 2; group++) {
		for (kind = 0; kind < 2; kind++) {
			u8 selected = (flag >> ((kind ? 6 : 2) - 2 * group)) & 3;
			u8 *data = kind ? golden : wb;
			u8 *record = state + (kind ? 52 : 46);
			u16 address = (kind ? 0x1fc0 : 0x1f80) | (32 * group);
			u16 rg, bg;

			if (!selected)
				continue;
			if (selected != 1) {
				record[0] |= 2;
				continue;
			}
			x652_gc5035_otp_read_group(address, data, 4);
			checksums[kind] += data[0] + data[1] + data[2];
			if (checksums[kind] % 255 + 1 != data[3]) {
				record[0] |= 2;
				continue;
			}
			rg = data[0] | ((data[1] & 0xf0) << 4);
			bg = data[2] | ((data[1] & 0x0f) << 8);
			put_unaligned_le16(rg ? rg : 1024, record + 2);
			put_unaligned_le16(bg ? bg : 1024, record + 4);
			record[0] |= 1;
		}
	}
}

static u32 otp_div(u32 value, u32 divisor)
{
	/* Match AArch64 UDIV, including its zero-denominator result. */
	return divisor ? value / divisor : 0;
}

void x652_gc5035_apply_otp(void)
{
	u8 *state = x652_gc5035_otp_state;
	unsigned int i;

	if (state[10] == 1) {
		static const u8 setup[][2] = {
			{0xfe, 2}, {0xbe, 0}, {0xa9, 1}, {0x09, 0x33},
		};
		static const u8 load[][2] = {
			{0x03, 0}, {0x04, 0x80}, {0x95, 0x0a}, {0x96, 0x30},
			{0x97, 0x0a}, {0x98, 0x32}, {0x99, 7}, {0x9a, 0xa9},
			{0xf3, 0x80},
		};

		for (i = 0; i < ARRAY_SIZE(setup); i++)
			otp_write(setup[i][0], setup[i][1]);
		otp_write(1, state[13] & 7);
		otp_write(2, state[12]);
		for (i = 0; i < ARRAY_SIZE(load); i++)
			otp_write(load[i][0], load[i][1]);
		for (i = 0; i < 3; i++) {
			if (!(otp_reg(6) & 1))
				break;
			mdelay(10);
		}
		otp_write(0xbe, 1);
		otp_write(9, 0);
		otp_write(0xfe, 1);
		otp_write(0x80, 2);
		otp_write(0xfe, 0);
	}
	if (state[46] & 1) {
		u32 rg = state[52] & 1 ? get_unaligned_le16(state + 54) : 1024;
		u32 bg = state[52] & 1 ? get_unaligned_le16(state + 56) : 1024;
		u16 r = otp_div(rg << 11, get_unaligned_le16(state + 48));
		u16 b = otp_div(bg << 11, get_unaligned_le16(state + 50));
		u16 base = min(r, b);
		u32 gains[4];

		base = base & 0xf800 ? 2048 : base;
		gains[0] = otp_div(0x200000, base);
		gains[1] = otp_div((u32)r << 10, base);
		gains[2] = otp_div((u32)b << 10, base);
		gains[3] = gains[0];
		otp_write(0xfe, 4);
		for (i = 0; i < 8; i++)
			otp_write(0x40 + i, gains[i & 3]);
		for (i = 0; i < 8; i++)
			otp_write(0x48 + i, (gains[i & 3] >> 8) & 7);
		otp_write(0xfe, 0);
	}
	if (state[14] & 1)
		for (i = 0; i < state[15]; i++) {
			const u8 *entry = state + 16 + 3 * i;

			otp_write(0xfe, entry[0]);
			otp_write(entry[1], entry[2]);
		}
}
