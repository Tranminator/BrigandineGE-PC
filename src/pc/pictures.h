/* HD pictures (pictures.c): the game's other painted pictures, drawn from VRAM as 8-bit (and 4-bit) textures.
 *
 * The title logos, banner, lettering and sword cursor (ETC/TITLE.BIN), the rune wall of NEW GAME (WALL.TIM), the burning castle of the
 * prologue (RUIN.BIN), the prologue's sepia pictures (OPEN_BG.BIN), SELECT RULER's map and rulers
 * (LORDSEL.BIN), the ending credits' sepia pictures (STAFF_X.BIN) and, of the UI sheet STAY.BIN, the
 * strategy map's flag and its Attack / Organize plates, the command menus' plates and icons and the pad
 * buttons (parts: <FILE>-<NNN>-<name>). Like the portraits
 * (portraits.h): every 8-bit or 4-bit image of those files is hashed at start, an upload with the same
 * pixels is that image, and a primitive sampling it is drawn from an HD image (user-supplied,
 * outside git): <data folder>/hd/pictures/<FILE>-<NNN>.png|.jpg (FILE without extension, NNN the
 * image's place among the file's TIMs, e.g. LORDSEL-005.png). The file's alpha is used as is. A file
 * wider than the picture (16:9 for a 4:3 picture) has the picture in its middle, the rest is what lies
 * past its sides: drawn there with widescreen on (px_reach). */
#pragma once
#include "rt.h"
#ifdef __cplusplus
extern "C" {
#endif

void px_init(void);                                   /* reads the files from the disc (after disc_open) */
void px_configure(int on);                            /* setting: HD pictures on / off */
void px_set_scale(int scale);                         /* renderer scale: HD images are cut to it */
void px_on_upload(int x, int y, int w, int h);        /* after g_vram was written by a CPU upload */
void px_on_write(int x, int y, int w, int h);         /* any other VRAM write */
void px_on_copy(int sx, int sy, int dx, int dy, int w, int h);
void px_on_reset(void);                               /* VRAM replaced wholesale (state load) */
/* as pt_lookup (portraits.h): a textured primitive sampling an uploaded picture -> its HD texture */
int  px_lookup(u32 tpage, u32 clut, int umin, int vmin, int umax, int vmax, u32 out[4]);
/* the same, and *reach: picture texels the HD image has past each side (0: none). out[1] / out[2] then
 * cover them too (origin reach left of the picture's, width 2 reach more), *w8 the picture's width */
int  px_reach(u32 tpage, u32 clut, int umin, int vmin, int umax, int vmax, u32 out[4], int *reach, int *w8);
void px_gl_reset(void);                               /* GL objects are being destroyed */
const char *px_dir(void);                             /* the folder the HD files are read from */
int  px_count(int *have);                             /* pictures known and how many have an HD file */

#ifdef __cplusplus
}
#endif
