#pragma once
#include "rt.h"
int  items_imm(u32 addr, s32 *value);   /* the item table's address constants: its copy with the new items */
void items_vblank(void);                /* Golden Brigandine kept on Dryst */
int items_star_name(u32 str);           /* 1 when the string is a new item's name drawn with a gold star (stars.c) */
int items_star_glyph(u8 cell[12][8]);   /* the star's 8x12 cell (texel indices) for the font sheet's 0x80 (hdtext.c); 0 = off */
