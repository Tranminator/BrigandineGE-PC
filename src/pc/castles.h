/* HD castles on the strategy map (castles.c).
 *
 * The strategy map's ground is a 3-D mesh textured with 16x16 cells of four 4-bit atlases
 * (MAP/SR_MAP.BIN). The castles are in the first one: the hexagon castle as one block of 3x2 cells,
 * the square castle as four quarter cells around their joint (several sets: the same castle with
 * other roads, a moat, or set a few texels off). A cell is recognised by its texels in VRAM, and
 * drawn by gpu_hw.c from an HD redraw (PNG, user-supplied, outside git): the castle from the redraw,
 * the ground the game's own texels through the CLUT it is drawn with (region palettes, the winter
 * map, fades), so the cell meets its neighbours. */
#pragma once
#include "rt.h"
#ifdef __cplusplus
extern "C" {
#endif

void cs_init(void);                                   /* reads SR_MAP.BIN from the disc (after disc_open) */
void cs_configure(int on);                            /* setting: HD castles on / off */
void cs_set_scale(int scale);                         /* renderer scale: the cells are made for it */
/* a textured primitive sampling (tpage, clut, texel rect): an HD castle cell? out as pt_lookup, with
 * bit 15 of out[2] set: the castle image is premultiplied RGBA over the ground, the ground a palette
 * index per pixel in cs_ground_tex() (same layout), coloured through the primitive's CLUT */
int  cs_lookup(u32 tpage, u32 clut, int umin, int vmin, int umax, int vmax, u32 out[4]);
unsigned cs_ground_tex(void);                         /* GL texture (R8) of the cells' ground indices */
const char *cs_dir(void);                             /* the folder the HD files are read from */
int  cs_count(int *have);                             /* castle images known (2) and how many are there */

#ifdef __cplusplus
}
#endif
