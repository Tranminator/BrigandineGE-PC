/* HD text for the hardware renderer (hdtext.c).
 *
 * The game draws its text from small 4-bit glyph cells it builds and uploads to VRAM (one per
 * character), and from a few font sheets (a grid of characters in an image). Hooks on the glyph
 * builders say which character each uploaded cell is; the cell is then redrawn with a vector font
 * (kanji.cpp) at the renderer's scale, keeping the game's layout, colours, outline and shadow
 * (the HD cell holds palette indices, so fades and colour changes still come from the game's CLUT).
 *
 * A textured primitive sampling inside such a cell / sheet area is drawn by gpu_hw.c from the HD
 * cell with its own small shader; everything else keeps the normal shader untouched. */
#pragma once
#include "rt.h"
#ifdef __cplusplus
extern "C" {
#endif

void ht_configure(int on);                           /* setting: HD text on / off */
void ht_set_font(int family);                        /* HD font family: 0 PT Sans Narrow, 1 Noto Sans, 2 Inter */
void ht_set_scale(int scale);                        /* renderer scale: HD cells are made at this size */
void ht_on_upload(int x, int y, int w, int h);       /* after g_vram was written by a CPU upload */
void ht_on_write(int x, int y, int w, int h);        /* any other VRAM write (draw, fill, copy dest) */
void ht_on_copy(int sx, int sy, int dx, int dy, int w, int h);
void ht_on_reset(void);                              /* VRAM replaced wholesale (state load, resync) */
/* HD cell for a textured primitive: 1 and the 4 vertex words for the text shader when there is one */
int  ht_lookup(u32 tpage, u32 clut, int umin, int vmin, int umax, int vmax, u32 out[4]);
void ht_letters(int on);                      /* ht_lookup then gives a plate label's letters alone (over its HD picture) */
/* after a hit: the glyph is laid out in its line (its pen origin and advance in cell pixels, the cell's
 * width and its first texel column in the page); 0 = drawn where the game draws it */
int  ht_lay(float *ox, float *adv, int *cw, int *cu, int *gl, int *gr, int *cls);   /* gl, gr: the game's ink columns; cls: 0 other, 1 digit, 2 punctuation, 3 letter */
float ht_lay_rise(void);   /* the HD letters' baseline above the game's, cell px (what ht_lookup last found) */
int  ht_blank(u32 tp, int umin, int vmin, int umax, int vmax);   /* a 4-bit sprite drawing nothing */
unsigned ht_atlas(void);                             /* GL_R8 texture of HD cells (palette indices) */
void ht_gl_reset(void);                              /* GL objects are being destroyed */
void ht_stats(char *buf, int n);
int  ht_imm(u32 addr, s32 *value);                   /* a game layout constant the HD UI moves (hook_list "imm:"; ws_imm asks first) */
const char *kanji_hd_family_name(int f);             /* kanji.cpp: font family names, NULL past the last */

#ifdef __cplusplus
}
#endif
