/* HD portraits (portraits.c).
 *
 * The game's knight and monster portraits are 212 8-bit images in ETC/FACE.BIN (painted art, shrunk
 * to ~80x88). Each is uploaded to VRAM before it is drawn; the upload is recognised by its pixels
 * (the index data of every portrait is hashed at start from the disc), and a primitive sampling it
 * is drawn by gpu_hw.c from an HD redraw (PNG, user-supplied, outside git) with its own shader.
 * Portraits without an HD file, or with the option off, keep the game's pixels. */
#pragma once
#include "rt.h"
#ifdef __cplusplus
extern "C" {
#endif

void pt_init(void);                                   /* reads FACE.BIN from the disc (after disc_open) */
void pt_configure(int on);                            /* setting: HD portraits on / off */
void pt_set_scale(int scale);                         /* renderer scale: HD images are cut to it */
void pt_on_upload(int x, int y, int w, int h);        /* after g_vram was written by a CPU upload */
void pt_on_write(int x, int y, int w, int h);         /* any other VRAM write */
void pt_on_copy(int sx, int sy, int dx, int dy, int w, int h);
void pt_on_reset(void);                               /* VRAM replaced wholesale (state load) */
/* a textured primitive sampling (tpage, clut, texel rect): an HD portrait? out: GL texture, the
 * portrait's texel origin in the page (u | v << 16, signed 16-bit each), its size in texels
 * (w | h << 16), colour scale (CLUT fade, 8.8 fixed per channel packed r | g << 10 | b << 20) */
int  pt_lookup(u32 tpage, u32 clut, int umin, int vmin, int umax, int vmax, u32 out[4]);
void pt_gl_reset(void);                               /* GL objects are being destroyed */
const char *pt_dir(void);                             /* the folder the HD files are read from */
int  pt_count(int *have);                             /* portraits known (212) and how many have an HD file */

#ifdef __cplusplus
}
#endif
