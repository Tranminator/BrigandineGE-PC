#pragma once
#include "rt.h"
int  items_imm(u32 addr, s32 *value);   /* the item table's address constants: its copy with the new items */
void items_vblank(void);                /* Brigandine first on Dryst; the rulers' gear masks */
u32  items_card_room(void);             /* bytes at a card save file's end for the stock of the new items (stars.c) */
void items_card_block(u8 *blk, u8 save_xor, u8 save_size);        /* that block, to write */
void items_card_read(const u8 *blk, u8 save_xor, u8 save_size);   /* a block read (NULL: none) */
void items_desc(Ctx *c);                /* the new items' own effect texts in EQUIP / ITEM (stars.c, string draw) */
int items_star_name(u32 str);           /* 1 when the string is a new item's name drawn with a gold star (stars.c) */
int items_star_in_vram(int *x, int *y);  /* the star is in the font sheet's cell 0x80 now (and where: 2 x 12 halfwords) */
int items_star_glyph(u8 cell[12][8]);   /* the star's 8x12 cell (texel indices) for the font sheet's 0x80 (hdtext.c); 0 = off */
