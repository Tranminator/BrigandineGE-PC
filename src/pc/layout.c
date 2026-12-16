/* Text the game set where it was not meant to be.
 *
 * Battle deploy list (ov2 800BEC9C, the knights to deploy): two lines over it, drawn by the string
 * draw main 80020754 (a0 text, a1 x). "<Ruler> Deploys!" at x = (0x130 - w) / 2, w from the game's
 * measure main 800206FC: 6 px a character, 3 for 'i' 'l' 'M' (the Japanese release's estimate; the
 * English patch's letters advance by its own table, 0x8006F7E8 + the character, 3 to 10 px), so the
 * line stood off centre; "(Up To N Units)" at x 116 fixed (ov2 800BF390: addiu a1, zero, 0x74), its
 * centre 4 px right of the line above. Both are set by the game's rule with the letters' own
 * advances: centred on x 152, one under the other (and the HD text, laid from the game's lines,
 * centred with them: gpu_hw.c lay_emit, lines that share a centre). */
#include "layout.h"

#define OVL_ID_ADDR 0x800B6838u   /* overlay id: 6 = battle (OVER2) */
#define ADV_TABLE   0x8006F7E8u   /* the English patch's advance per character (the string draw's) */

static s32 text_width(u32 s) {
    s32 w = 0;
    for (int n = 0; n < 256; n++, s++) { u8 ch = rd8(s); if (!ch) break; w += rd8(ADV_TABLE + ch); }
    return w;
}

void layout_string_draw(Ctx *c) {
    u32 ra = c->r[31], a0 = c->r[4];
    if (!((ra == 0x800BF388u && a0 == 0x800A7938u) || (ra == 0x800BF3A4u && a0 == 0x800B6A9Cu))) return;
    if (rd32(OVL_ID_ADDR) != 6) return;
    s32 a1 = 0x130 - text_width(a0);
    c->r[5] = (u32)(s32)(s16)(a1 / 2);   /* (the game's: (0x130 - w) / 2, rounded toward 0) */
}
