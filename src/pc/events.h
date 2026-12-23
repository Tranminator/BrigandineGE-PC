/* HD event pictures (events.c).
 *
 * The story's event pictures are 124 16-bit 320x240 images in ETC/VISUAL.BIN. The game uploads the
 * one shown whole into the display buffer (every frame), then draws the text box, portraits and fades
 * over it. The upload is recognised by its pixels (each picture is hashed from the disc), and
 * gpu_hw.c draws the HD redraw (JPEG / PNG, user-supplied, outside git) over the game's pixels in the
 * scaled VRAM right away, so all the game draws next lands on the HD picture. An HD image wider than
 * 4:3 (16:9: 2560x1440, its middle 1920x1440 the 320x240 picture) also gives the widescreen sides.
 * Pictures without an HD file, or with the option off, keep the game's pixels. */
#pragma once
#include "rt.h"
#ifdef __cplusplus
extern "C" {
#endif

void ev_init(void);                                   /* reads VISUAL.BIN's pictures from the disc */
void ev_configure(int on);                            /* setting: HD event pictures on / off */
void ev_configure_title(int on);                      /* setting: the title's castle (HD other pictures) */
void ev_set_scale(int scale);                         /* renderer scale: HD images are cut to it */
/* after g_vram was written by a CPU upload: an event picture into a display buffer? (0 / 1: which
 * buffer, else -1) */
int  ev_on_upload(int x, int y, int w, int h);
int  ev_hires(int b);                                 /* buffer b holds the title's castle (640 pixels wide) */
void ev_on_reset(void);                               /* VRAM replaced wholesale (state load) */
/* the HD picture of display buffer b (GL thread): its texture and how far it reaches past each side
 * of the 320 pixels, in native pixels (0: a 4:3 image). 0 when none (yet) */
int  ev_lookup(int b, unsigned *tex, float *side);
void ev_gl_reset(void);                               /* GL objects are being destroyed */
const char *ev_dir(void);                             /* the folder the HD files are read from */
int  ev_count(int *have);                             /* pictures known (124) and how many have an HD file */

#ifdef __cplusplus
}
#endif
