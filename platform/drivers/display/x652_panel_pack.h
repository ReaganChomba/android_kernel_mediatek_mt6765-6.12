/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * one command-mode DSI packet for the DSI0 command queue (DSI0 + 0x200), as 4.9
 * DSI_set_cmdq_V2 builds it (cmd-mode branch, ddp_dsi.c:2708-2836):
 *
 *  - word layout (ddp_dsi.h:107-137, ddp_reg_dsi.h:618-619): bits 7:0 CONFG (bits 1:0
 *    type: 0 short, 2 long; bit 2 BTA, bit 3 HS, both 0 in 4.9, so LP and no BTA),
 *    bits 15:8 data ID, bits 31:16 the two short-packet bytes or the long word count;
 *  - cmd < 0xb0 is DCS: 0x05 (no parameter), 0x15 (one), 0x39 (long);
 *    cmd >= 0xb0 is generic: 0x13 (none), 0x23 (one), 0x29 (long) (ddp_dsi.h:42-49);
 *  - more than one parameter: long packet, word count = count + 1 (the command byte
 *    first, then the parameters, from queue word 1 on); CMDQ_SIZE = 2 + count / 4;
 *  - otherwise one short packet word; CMDQ_SIZE = 1.
 *
 * Bytes past the word count in the last word are written as 0 here; 4.9 leaves what
 * was there (byte-masked writes). They are not sent: the word count ends the packet.
 *
 * Returns the number of queue words written to w[] (the CMDQ_SIZE value), or 0 if the
 * packet does not fit X652_CMDQ_WORDS.
 */
#ifndef X652_PANEL_PACK_H
#define X652_PANEL_PACK_H

#define X652_CMDQ_WORDS		128	/* struct DSI_CMDQ_REGS, ddp_reg_dsi.h:628-630 */

static inline unsigned int x652_dsi_pack(u8 cmd, u8 count, const u8 *param, u32 *w)
{
	bool generic = cmd >= 0xb0;
	unsigned int i, words;

	if (count <= 1) {
		u8 id = count ? (generic ? 0x23 : 0x15) : (generic ? 0x13 : 0x05);

		w[0] = 0x00 | (u32)id << 8 | (u32)cmd << 16 | (u32)(count ? param[0] : 0) << 24;
		return 1;
	}
	words = 1 + (count + 1 + 3) / 4;
	if (words > X652_CMDQ_WORDS)
		return 0;
	w[0] = 0x02 | (u32)(generic ? 0x29 : 0x39) << 8 | (u32)(count + 1) << 16;
	for (i = 1; i < words; i++)
		w[i] = 0;
	for (i = 0; i <= count; i++) {
		u8 b = i ? param[i - 1] : cmd;

		w[1 + i / 4] |= (u32)b << (8 * (i % 4));
	}
	return words;
}

#endif
