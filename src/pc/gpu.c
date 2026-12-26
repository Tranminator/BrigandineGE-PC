/* Software PS1 GPU: VRAM 1024x512x16bpp, GP0 command processing, rasterizer. */
#include "gpu.h"
#include "state.h"
#include "rt.h"
#include "gpu_hw.h"
#include "pictures.h"
extern u32 g_vblank_count;
#include <stdlib.h>
#include <stdio.h>

u16 g_vram[VRAM_W * VRAM_H];
GpuState g_gpu;
int g_gpu_skip_draw;
int g_gpu_dump;
extern int g_ws_mask_y;
int ws_battle_extra(void);   /* widescreen.c */
void ws_rune_bg(void);   /* widescreen.c */
void ws_bg_screen(void); /* widescreen.c: a full-screen background was drawn */
void ws_other_draw(void);  /* widescreen.c: something else drawn into a display buffer */
int ws_rune_screen(void);  /* widescreen.c: the rune picture is on screen */
/* drawing goes into a display buffer (not a texture made off screen) */
/* BRIG_SPRTRACE: 1 logs sprites and polygons of 1024 px area or more; a number above 1 is that area */
static int spr_trace_area(void) {
    const char *e = getenv("BRIG_SPRTRACE");
    if (!e) return 0;
    int n = atoi(e);
    return n > 1 ? n : 1024;
}
static int ws_buf_area(void) {
    return g_gpu.area_x0 == 0 && g_gpu.area_x1 >= 319 && g_gpu.area_y0 % 240 == 0 && g_gpu.area_y1 < 480;
}
/* cut a line to x 0..x1 (colours follow); 0: nothing left */
static int ws_clip_line_to(HwV *a, HwV *b, int x1) {
    if (a->x > b->x) { HwV t = *a; *a = *b; *b = t; }
    if (b->x < 0 || a->x > x1) return 0;
    int dx = b->x - a->x;
    if (dx == 0) return 1;
    HwV A = *a, B = *b;
    if (A.x < 0) { int t = -A.x; a->x = 0; a->y = A.y + (B.y - A.y) * t / dx;
                   a->r = A.r + (B.r - A.r) * t / dx; a->g = A.g + (B.g - A.g) * t / dx; a->b = A.b + (B.b - A.b) * t / dx; }
    if (B.x > x1) { int t = B.x - x1; b->x = x1; b->y = B.y - (B.y - A.y) * t / dx;
                     b->r = B.r - (B.r - A.r) * t / dx; b->g = B.g - (B.g - A.g) * t / dx; b->b = B.b - (B.b - A.b) * t / dx; }
    return 1;
}
static int ws_clip_line(HwV *a, HwV *b) { return ws_clip_line_to(a, b, 319); }
void ws_terrain_poly(void); /* widescreen.c: a strategy map terrain polygon past the 320 pixels was drawn */
/* the rune stone menu screens: what the game draws left of x 0 is cut there on the wide canvas, as at
 * 4:3. The game parks a box it is done with off screen on the left: changing a class, the old status box
 * slides out to the left and stays at x -311..-9, whose end showed in the wide left side over the new
 * screen. Cut at x 0 (not left out piece by piece: its letters went one by one while its frame still
 * slid on), it leaves the screen at x 0 as at 4:3. Only the left: the menu's tabs (ORDER, CLASS,
 * EQUIP...) and the class change's rune circle slide in from the right through the wide right side.
 * The stone of the sides is not the game's (rune_bg_sides, hw_rect called directly), so it stays.
 * BRIG_WS_CUT_LEFT=0 draws it all into the left side as before */
static int ws_cut_left(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("BRIG_WS_CUT_LEFT"); on = !(e && e[0] == '0'); }
    return on && g_hw_on && g_ws_extra && ws_buf_area() && ws_rune_screen();
}

/* Wide picture, menu screens on the rune stone background: the game draws it as a 320x240 picture
 * from two raw sprites (256 wide at x 0, 64 wide at x 256). Its lit circle fades to black ~10 px
 * before the left edge but is cut at the right edge (still ~15 / 255 bright at x 319), which the wide
 * picture showed as a straight cut. The circle is completed on the right: 20 more columns of the
 * mirrored edge, tinted to the brightness of the circle's mirror image on the left. The rest of the sides is painted black with the picture (it is
 * drawn first each frame), as the picture's surroundings. */
static inline u16 texel(int u, int v, u32 tp, u32 clut);
/* the rune picture's average brightness (r + g + b, 0..93) around texel (u, v): 2 hw + 1 columns x 17
 * rows. The mirrored strip uses 7 columns (rune strokes do not sway it); the left side, the brightness
 * to match, its own column only (a wider window reached the lit part and left specks lit) */
static int s_rune_umax = 255;   /* the last texel column of the sprite being read */
static int rune_lum_w(int u, int v, u32 tp, u32 clut, int hw) {
    int sum = 0, n = 0;
    for (int dv = -8; dv <= 8; dv++) {
        int vv = v + dv;
        if (vv < 0 || vv > 239) continue;
        for (int du = -hw; du <= hw; du++) {
            if (u + du < 0) continue;                /* left of the picture */
            /* right of the sprite: VRAM there is other data, dark on some screens and bright on others
             * (the LOAD screen, Your Path?), which made the strip too dark or lit patches in it */
            if (u + du > s_rune_umax) continue;
            u16 t = texel(u + du, vv, tp, clut);
            sum += (t & 31) + ((t >> 5) & 31) + ((t >> 10) & 31); n++;
        }
    }
    return n ? sum * 16 / n : 0;                  /* x16: keeps precision for the ratios */
}
static int rune_lum(int u, int v, u32 tp, u32 clut) { return rune_lum_w(u, v, tp, clut, 3); }
#define RUNE_FADE_W 20   /* the circle's left side fades out over its first ~20 columns */
#define RUNE_CX2    338  /* twice the circle's centre x (measured: 169) */
static struct { u32 tp, clut; int u0, valid; } s_rune_left;   /* the left sprite (drawn after the right one) */
/* a sprite of an HD picture with sides of its own (pictures.h: a file wider than the picture) spanning
 * the screen's 320 pixels from x 0 (the rune wall, the multiplayer prologue's pictures): the HD image's
 * part past the screen's side is drawn there as the sprite is (its colour, semi-transparency), as far as
 * it reaches, black past that. 1 if drawn */
static int pic_hd_sides(int x, int y, int ww, int hh, int u, int v, u32 col, int raw, int semi, u32 clut) {
    if (!g_hw_on || !g_ws_extra || ww <= 0 || hh <= 0 || g_gpu.flip_x || g_gpu.flip_y) return 0;
    u32 hd[4]; int R = 0, w8 = 0;
    if (!px_reach(g_gpu.texpage, clut, u, v, u + ww - 1, v + hh - 1, hd, &R, &w8) || R <= 0 || w8 != 320) return 0;
    int pu = u - ((int)(s16)(hd[1] & 0xFFFF) + R), pv = v - (int)(s16)(hd[1] >> 16);   /* picture texel of the sprite's corner */
    if (x != pu || (pu != 0 && pu + ww != 320)) return 0;   /* placed from x 0, the sprite at one of its edges */
    int E = g_ws_extra, n = E < R ? E : R;
    int r = raw ? 128 : (int)(col & 255), g = raw ? 128 : (int)((col >> 8) & 255), b = raw ? 128 : (int)((col >> 16) & 255);
    if (pu == 0) {
        hw_pic_rect(-n, y, n, hh, r, g, b, raw, semi, hd, R - n, pv);
        if (E > n) hw_rect(-E, y, E - n, hh, 0, 0, 0, 0, 0, semi, 0, 0, 0);
    }
    if (pu + ww == 320) {
        hw_pic_rect(320, y, n, hh, r, g, b, raw, semi, hd, R + 320, pv);
        if (E > n) hw_rect(320 + n, y, E - n, hh, 0, 0, 0, 0, 0, semi, 0, 0, 0);
    }
    return 1;
}
/* (vs, vh): the rows drawn. The list screens (ORDER, ITEM, EQUIP...) redraw only the band behind
 * the list (rows 74..211) each frame; y is the picture's top */
static void rune_bg_sides(int x, int y, int ww, u32 col, int raw, int semi, int u0, u32 clut, int vs, int vh) {
    ws_rune_bg();
    int E = g_ws_extra, ve = vs + vh;
    if (pic_hd_sides(x, y + vs, ww, vh, u0, vs, col, raw, semi, clut)) return;   /* (an HD picture: its own) */
    if (x == 0) {                                 /* left side: dark; keep where its texture is */
        hw_rect(-E, y + vs, E, vh, 0, 0, 0, 0, 0, 0, 0, 0, 0);
        s_rune_left.tp = g_gpu.texpage & 0x1FF; s_rune_left.clut = clut; s_rune_left.u0 = u0; s_rune_left.valid = 1;
        return;
    }
    if (E > RUNE_FADE_W) hw_rect(320 + RUNE_FADE_W, y + vs, E - RUNE_FADE_W, vh, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    int c = raw ? 128 : (int)(col & 255);         /* raw = unmodulated (128 = 1.0); else the fade colour */
    u32 tp = g_gpu.texpage & 0x1FF;
    /* mirrored about the last column's centre: that column (x 319, a few odd bluish texels) is not
     * repeated next to itself */
    int ue = u0 + ww - 2;
    s_rune_umax = u0 + ww - 1;
    /* The edge columns mirrored keep the stone's grain; each cell of the strip is tinted so that its
     * brightness follows the circle instead of the mirrored picture: the row's edge brightness at the
     * seam, fading to black outwards (the mirrored columns alone are brighter near the top and bottom,
     * where the circle bends, and made bumps). Brightness is the local average read from VRAM. */
    enum { NX = 5, NY = 48 };
    int col_[NX + 1][NY + 1];
    for (int j = 0; j <= NY; j++) {
        int v = j * 240 / NY;
        if ((j + 1) * 240 / NY < vs || (j - 1) * 240 / NY >= ve) continue;   /* rows not drawn */
        int le = rune_lum(ue, v, tp, clut);
        /* the circle is symmetric about x 169: x 320 + k is as bright as x 18 - k on the left (scaled so
         * the seam matches this row's edge) */
        int lx = RUNE_CX2 - 320, l0 = s_rune_left.valid ? rune_lum_w(s_rune_left.u0 + lx, v, s_rune_left.tp, s_rune_left.clut, 0) : 0;
        for (int i = 0; i <= NX; i++) {
            int k = i * RUNE_FADE_W / NX, want;
            if (s_rune_left.valid) {                 /* (also where the left is dark: l0 = 0) */
                int lk = lx - k;
                int lv = lk < -2 ? 0 : rune_lum_w(s_rune_left.u0 + lk, v, s_rune_left.tp, s_rune_left.clut, 0);
                /* scaled so the seam meets this row's edge, but only a little: where the left edge is
                 * almost dark the ratio blew up faint specks into patches */
                int num = le, den = l0;
                if (den < 16 * 8) num = den = 1;          /* left edge nearly dark: as the left side */
                else if (num * 2 > den * 3) num = den * 3 / 2;
                else if (num * 3 < den * 2) num = den * 2 / 3;
                want = (int)((s64)lv * num / den);
                if (want > le) want = le;
            } else want = le * (NX - i) / NX;         /* no left side seen yet: a plain fade */
            if (i == NX) want = 0;
            int have = rune_lum(ue - k, v, tp, clut);
            int m = have > 0 ? c * want / have : 0;
            col_[i][j] = m > c ? c : m;           /* never brighter than the picture: a dark spot (a rune
                                                     * stroke) in the mirrored columns lit up as a patch */
        }
    }
    for (int j = 0; j < NY; j++)
        for (int i = 0; i < NX; i++) {
            int x0 = 320 + i * RUNE_FADE_W / NX, x1 = 320 + (i + 1) * RUNE_FADE_W / NX;
            int ua = ue - i * RUNE_FADE_W / NX, ub = ue - (i + 1) * RUNE_FADE_W / NX;
            int v0 = j * 240 / NY, v1 = (j + 1) * 240 / NY;
            if (v1 <= vs || v0 >= ve) continue;
            int a0 = col_[i][j], b0 = col_[i + 1][j], a1 = col_[i][j + 1], b1 = col_[i + 1][j + 1];
            if (v0 < vs || v1 > ve) {                 /* cell cut by the band: colours interpolated */
                int c0 = v0 < vs ? vs : v0, c1 = v1 > ve ? ve : v1, d = v1 - v0;
                int na0 = a0 + (a1 - a0) * (c0 - v0) / d, nb0 = b0 + (b1 - b0) * (c0 - v0) / d;
                int na1 = a0 + (a1 - a0) * (c1 - v0) / d, nb1 = b0 + (b1 - b0) * (c1 - v0) / d;
                a0 = na0; b0 = nb0; a1 = na1; b1 = nb1; v0 = c0; v1 = c1;
            }
            HwV q[4] = { { x0, y + v0, a0, a0, a0, ua, v0 }, { x1, y + v0, b0, b0, b0, ub, v0 },
                         { x0, y + v1, a1, a1, a1, ua, v1 }, { x1, y + v1, b1, b1, b1, ub, v1 } };
            hw_poly(q, 4, 1, 1, 0, semi, tp, clut, 0);
        }
    s_rune_umax = 255;
}   /* widescreen.c: the wide battle map (its panel top + 2), else 0 */   /* debug: log every GP0 packet while set (BRIG_GPUDUMP=<vblank>) */

static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void gpu_reset(void) {
    memset(g_vram, 0, sizeof g_vram);
    memset(&g_gpu, 0, sizeof g_gpu);
    hw_invalidate();
    g_gpu.area_x1 = VRAM_W - 1;
    g_gpu.area_y1 = VRAM_H - 1;
    g_gpu.disp_w = 320; g_gpu.disp_h = 240;
}

/* ------------------------------------------------------------------ pixel ops */
static inline u16 blend(u16 bg, u16 fg, int mode) {
    int br = bg & 31, bgc = (bg >> 5) & 31, bb = (bg >> 10) & 31;
    int fr = fg & 31, fgc = (fg >> 5) & 31, fb = (fg >> 10) & 31;
    int r, g, b;
    switch (mode) {
    case 0: r = (br + fr) >> 1; g = (bgc + fgc) >> 1; b = (bb + fb) >> 1; break;
    case 1: r = br + fr; g = bgc + fgc; b = bb + fb; break;
    case 2: r = br - fr; g = bgc - fgc; b = bb - fb; break;
    default: r = br + (fr >> 2); g = bgc + (fgc >> 2); b = bb + (fb >> 2); break;
    }
    r = clampi(r, 0, 31); g = clampi(g, 0, 31); b = clampi(b, 0, 31);
    return (u16)(r | (g << 5) | (b << 10) | (fg & 0x8000));
}

static inline void plot(int x, int y, u16 c, int semi, int check_bit15) {
    if (x < g_gpu.area_x0 || x > g_gpu.area_x1 || y < g_gpu.area_y0 || y > g_gpu.area_y1) return;
    u16 *p = &g_vram[(y & 511) * VRAM_W + (x & 1023)];
    if (g_gpu.mask_check && (*p & 0x8000)) return;
    if (semi && (!check_bit15 || (c & 0x8000))) c = blend(*p, c, g_gpu.semi_mode);
    if (g_gpu.mask_set) c |= 0x8000;
    *p = c;
}

/* Texture fetch. tp = texpage bits (x base, y base, depth), clut = packed clut field. */
static inline u16 texel(int u, int v, u32 tp, u32 clut) {
    u &= 0xFF; v &= 0xFF;
    u = (u & ~(g_gpu.tw_mw * 8)) | ((g_gpu.tw_ox & g_gpu.tw_mw) * 8);
    v = (v & ~(g_gpu.tw_mh * 8)) | ((g_gpu.tw_oy & g_gpu.tw_mh) * 8);
    int bx = (tp & 15) * 64, by = ((tp >> 4) & 1) * 256, depth = (tp >> 7) & 3;
    int cx = (clut & 63) * 16, cy = (clut >> 6) & 511;
    if (depth == 0) {
        u16 w = g_vram[((by + v) & 511) * VRAM_W + ((bx + u / 4) & 1023)];
        int idx = (w >> ((u & 3) * 4)) & 15;
        return g_vram[cy * VRAM_W + ((cx + idx) & 1023)];
    } else if (depth == 1) {
        u16 w = g_vram[((by + v) & 511) * VRAM_W + ((bx + u / 2) & 1023)];
        int idx = (w >> ((u & 1) * 8)) & 255;
        return g_vram[cy * VRAM_W + ((cx + idx) & 1023)];
    }
    return g_vram[((by + v) & 511) * VRAM_W + ((bx + u) & 1023)];
}

static inline u16 modulate(u16 t, int r, int g, int b) {
    int tr = ((t & 31) * r) >> 7, tg = (((t >> 5) & 31) * g) >> 7, tb = (((t >> 10) & 31) * b) >> 7;
    return (u16)(clampi(tr, 0, 31) | (clampi(tg, 0, 31) << 5) | (clampi(tb, 0, 31) << 10) | (t & 0x8000));
}

/* PS1 dither matrix, added to 8-bit components before truncation to 5 bits */
static const s8 DITHER[4][4] = { { -4, 0, -3, 1 }, { 2, -2, 3, -1 }, { -3, 1, -4, 0 }, { 3, -1, 2, -2 } };

static inline u16 rgb24to15_dither(int r, int g, int b, int x, int y) {
    int d = DITHER[y & 3][x & 3];
    r += d; g += d; b += d;
    return (u16)((clampi(r, 0, 255) >> 3) | ((clampi(g, 0, 255) >> 3) << 5) | ((clampi(b, 0, 255) >> 3) << 10));
}

/* texture * colour in 8-bit precision with dithering (texture-blended polygons) */
static inline u16 modulate_dither(u16 t, int r, int g, int b, int x, int y) {
    int d = DITHER[y & 3][x & 3];
    int tr = ((t & 31) << 3) * r / 128 + d, tg = (((t >> 5) & 31) << 3) * g / 128 + d, tb = (((t >> 10) & 31) << 3) * b / 128 + d;
    return (u16)((clampi(tr, 0, 255) >> 3) | ((clampi(tg, 0, 255) >> 3) << 5) | ((clampi(tb, 0, 255) >> 3) << 10) | (t & 0x8000));
}

static inline u16 rgb24to15(int r, int g, int b) {
    return (u16)((clampi(r, 0, 255) >> 3) | ((clampi(g, 0, 255) >> 3) << 5) | ((clampi(b, 0, 255) >> 3) << 10));
}

/* ------------------------------------------------------------------ triangles */
typedef struct { int x, y, r, g, b, u, v; } Vtx;

static void draw_tri(Vtx a, Vtx b, Vtx c, int gouraud, int textured, int raw, int semi, u32 tp, u32 clut) {
    int area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (area == 0) return;
    if (area < 0) { Vtx t = b; b = c; c = t; area = -area; }
    int minx = clampi(a.x < b.x ? (a.x < c.x ? a.x : c.x) : (b.x < c.x ? b.x : c.x), g_gpu.area_x0, g_gpu.area_x1);
    int maxx = clampi(a.x > b.x ? (a.x > c.x ? a.x : c.x) : (b.x > c.x ? b.x : c.x), g_gpu.area_x0, g_gpu.area_x1);
    int miny = clampi(a.y < b.y ? (a.y < c.y ? a.y : c.y) : (b.y < c.y ? b.y : c.y), g_gpu.area_y0, g_gpu.area_y1);
    int maxy = clampi(a.y > b.y ? (a.y > c.y ? a.y : c.y) : (b.y > c.y ? b.y : c.y), g_gpu.area_y0, g_gpu.area_y1);
    if (maxx - minx > 1023 || maxy - miny > 511) return; /* hardware rejects huge polys */
    /* UV change along x and y (times area): which way each texture coordinate runs */
    int dux = -(a.u * (c.y - b.y) + b.u * (a.y - c.y) + c.u * (b.y - a.y));
    int duy = a.u * (c.x - b.x) + b.u * (a.x - c.x) + c.u * (b.x - a.x);
    int dvx = -(a.v * (c.y - b.y) + b.v * (a.y - c.y) + c.v * (b.y - a.y));
    int dvy = a.v * (c.x - b.x) + b.v * (a.x - c.x) + c.v * (b.x - a.x);
    int su = abs(dux) >= abs(duy) ? dux : duy, sv = abs(dvy) >= abs(dvx) ? dvy : dvx;
    int bu = su < 0 ? area : 0, bv = sv < 0 ? area : 0;
    for (int y = miny; y <= maxy; y++) {
        for (int x = minx; x <= maxx; x++) {
            /* edge functions with top-left rule approximated by half-open test */
            int w0 = (c.x - b.x) * (y - b.y) - (c.y - b.y) * (x - b.x);
            int w1 = (a.x - c.x) * (y - c.y) - (a.y - c.y) * (x - c.x);
            int w2 = (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            /* PS1 fill rule: pixels exactly on an edge are drawn only for top and left edges
             * (bottom/right edges excluded). With this winding an edge p->q is top-left when
             * dy < 0, or dy == 0 with dx > 0. */
#define TOPLEFT(p, q) (((q).y - (p).y) < 0 || (((q).y - (p).y) == 0 && ((q).x - (p).x) > 0))
            if ((w0 == 0 && !TOPLEFT(b, c)) || (w1 == 0 && !TOPLEFT(c, a)) || (w2 == 0 && !TOPLEFT(a, b))) continue;
#undef TOPLEFT
            int r = a.r, g = a.g, bl = a.b;
            if (gouraud) {
                r = (a.r * w0 + b.r * w1 + c.r * w2) / area;
                g = (a.g * w0 + b.g * w1 + c.g * w2) / area;
                bl = (a.b * w0 + b.b * w1 + c.b * w2) / area;
            }
            u16 px;
            if (textured) {
                /* floor, but rounded along a coordinate that runs backwards over the screen (a
                 * mirrored sprite): a mirrored 41-px quad over 40 texels (a Roc's wing frame) must
                 * not reach the neighbouring frame's outline column at its last pixel; rounded
                 * everywhere, the map's scaled flags showed their frame's next column / row */
                int u = (2 * (a.u * w0 + b.u * w1 + c.u * w2) + bu) / (2 * area);
                int v = (2 * (a.v * w0 + b.v * w1 + c.v * w2) + bv) / (2 * area);
                px = texel(u, v, tp, clut);
                if (px == 0) continue;
                if (!raw) px = g_gpu.dither ? modulate_dither(px, r, g, bl, x, y) : modulate(px, r, g, bl);
                plot(x, y, px, semi, 1);
            } else {
                plot(x, y, (gouraud && g_gpu.dither) ? rgb24to15_dither(r, g, bl, x, y) : rgb24to15(r, g, bl), semi, 0);
            }
        }
    }
}

/* ------------------------------------------------------------------ lines / rects */
static void draw_line(Vtx a, Vtx b, int gouraud, int semi) {
    int dx = abs(b.x - a.x), dy = abs(b.y - a.y);
    int n = dx > dy ? dx : dy;
    if (n > 1023) return;
    for (int i = 0; i <= n; i++) {
        int x = n ? a.x + (b.x - a.x) * i / n : a.x;
        int y = n ? a.y + (b.y - a.y) * i / n : a.y;
        int r = a.r, g = a.g, bl = a.b;
        if (gouraud && n) { r += (b.r - a.r) * i / n; g += (b.g - a.g) * i / n; bl += (b.b - a.b) * i / n; }
        plot(x, y, (gouraud && g_gpu.dither) ? rgb24to15_dither(r, g, bl, x, y) : rgb24to15(r, g, bl), semi, 0);
    }
}

static void draw_rect(int x, int y, int w, int h, int r, int g, int b, int textured, int raw, int semi,
                      int u0, int v0, u32 clut) {
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            if (textured) {
                int u = g_gpu.flip_x ? u0 - i : u0 + i;
                int v = g_gpu.flip_y ? v0 - j : v0 + j;
                u16 px = texel(u, v, g_gpu.texpage, clut);
                if (px == 0) continue;
                if (!raw) px = modulate(px, r, g, b);
                plot(x + i, y + j, px, semi, 1);
            } else {
                plot(x + i, y + j, rgb24to15(r, g, b), semi, 0);
            }
        }
    }
}

/* ------------------------------------------------------------------ GP0 */
static inline int sx11(u32 v) { return ((s32)(v << 21)) >> 21; }

static void set_texpage(u32 v) {
    g_gpu.texpage = v & 0x1FF;
    g_gpu.dither = (v >> 9) & 1;
    g_gpu.semi_mode = (v >> 5) & 3;
    g_gpu.flip_x = (v >> 12) & 1;
    g_gpu.flip_y = (v >> 13) & 1;
}

/* Number of words for a GP0 command (including the command word). 0 = variable/unknown. */
int gp0_len(u32 cmd) {
    u32 op = cmd >> 24;
    if (op >= 0x20 && op < 0x40) {
        int verts = (op & 8) ? 4 : 3, gour = (op >> 4) & 1, tex = (op >> 2) & 1;
        return 1 + verts * (1 + tex) + (gour ? verts - 1 : 0);
    }
    if (op >= 0x40 && op < 0x60) return (op & 8) ? 0 : ((op & 0x10) ? 4 : 3);
    if (op >= 0x60 && op < 0x80) {
        int n = 2 + ((op >> 2) & 1);
        if (((op >> 3) & 3) == 0) n++;
        return n;
    }
    if (op == 0x02) return 3;
    if (op == 0x80) return 4;
    if (op == 0xA0 || op == 0xC0) return 3;
    return 1;
}

/* the title menu's words: where they were drawn, and when (the sword cursor lines up with them) */
static int s_title_menu_y = -1000;
static unsigned s_title_menu_vb = 0x80000000u;
void gpu_gp0_packet(const u32 *w, int n) {
    u32 op = w[0] >> 24;
    if (g_gpu_dump) {
        char line[256]; int k = snprintf(line, sizeof line, "[gp0] %02X tp=%03X semi=%d dith=%d |", op, g_gpu.texpage,
                                         g_gpu.semi_mode, g_gpu.dither);
        for (int i = 0; i < n && i < 12 && k < 240; i++) k += snprintf(line + k, sizeof line - k, " %08X", w[i]);
        rt_log("%s", line);
    }
    if (op == 0x00 || op == 0x01) return;
    if (g_gpu_skip_draw && (op == 0x02 || (op >= 0x20 && op < 0x80))) return;   /* frame skip */
    if (op == 0x02) {
        int x = (w[1] & 0x3F0), y = (w[1] >> 16) & 0x1FF;
        int ww = ((w[2] & 0x3FF) + 15) & ~15, hh = (w[2] >> 16) & 0x1FF;
        u16 c = rgb24to15(w[0] & 255, (w[0] >> 8) & 255, (w[0] >> 16) & 255);
        hw_pre_write(x, y, ww, hh);
        for (int j = 0; j < hh; j++)
            for (int i = 0; i < ww; i++) g_vram[((y + j) & 511) * VRAM_W + ((x + i) & 1023)] = c;
        hw_fill(x, y, ww, hh, c);
        /* a whole display buffer filled with a colour (SELECT RULER): its background, drawn to the wide sides */
        if (g_hw_on && g_ws_extra && x == 0 && ww >= 320 && hh >= 240 && y % 240 == 0 && (c & 0x7FFF)) ws_bg_screen();
        return;
    }
    if (op >= 0x20 && op < 0x60 && g_hw_on && g_ws_extra && ws_buf_area()) ws_other_draw();
    if (op >= 0x20 && op < 0x40) {
        int quad = (op >> 3) & 1, gour = (op >> 4) & 1, tex = (op >> 2) & 1, semi = (op >> 1) & 1, raw = op & 1;
        int nv = quad ? 4 : 3;
        Vtx v[4];
        u32 clut = 0, tp = g_gpu.texpage;
        int k = 0;
        u32 col = w[k++];
        for (int i = 0; i < nv; i++) {
            if (i > 0 && gour) col = w[k++];
            u32 xy = w[k++];
            v[i].r = col & 255; v[i].g = (col >> 8) & 255; v[i].b = (col >> 16) & 255;
            v[i].x = sx11(xy) + g_gpu.ofs_x; v[i].y = sx11(xy >> 16) + g_gpu.ofs_y;
            v[i].u = v[i].v = 0;
            if (tex) {
                u32 uv = w[k++];
                v[i].u = uv & 255; v[i].v = (uv >> 8) & 255;
                if (i == 0) clut = uv >> 16;
                if (i == 1) { tp = (uv >> 16) & 0x1FF; g_gpu.semi_mode = (uv >> 21) & 3; g_gpu.texpage = tp; }
            }
        }
        /* the title menu's sword cursor (TITLE.BIN, a 64x16 quad) steps 18 rows a line, but the menu's
         * four lines are not evenly spaced in the game's own picture of them (measured in VRAM: the
         * blade 1.5, 0.5, 0, 0 rows above the middle of NEW GAME, CONTINUE, TUTORIAL, RECOLLECTION's
         * letters), so the sword rode high on the first lines. Each line's own move, in half rows: the
         * whole rows here, the half through the renderer (hw_poly's dy) */
        float poly_dy = 0;
        if (tex && quad && clut == 0x7D68 && tp == 0x00C && v[0].v == 0x68 && g_vblank_count - s_title_menu_vb <= 1) {
            int mny = v[0].y, mxy = v[0].y;
            for (int i = 1; i < 4; i++) { if (v[i].y < mny) mny = v[i].y; if (v[i].y > mxy) mxy = v[i].y; }
            int rel = mny - s_title_menu_y - 2;
            static const int k_dy2[4] = { 3, 1, 0, 0 };
            if (mxy - mny == 16 && rel >= 0 && rel % 18 == 0 && rel / 18 < 4) {
                int d2 = k_dy2[rel / 18];
                for (int i = 0; i < 4; i++) v[i].y += d2 / 2;
                poly_dy = (d2 & 1) * 0.5f;
            }
        }
        {   /* BRIG_SPRTRACE: big textured polygons too (box, uv box, CLUT, texture page) */
            static int st = -1; if (st < 0) st = spr_trace_area();
            if (st && tex) {
                int x0 = v[0].x, x1 = v[0].x, y0 = v[0].y, y1 = v[0].y, u0 = v[0].u, u1 = v[0].u, w0 = v[0].v, w1 = v[0].v;
                for (int i = 1; i < nv; i++) {
                    if (v[i].x < x0) x0 = v[i].x; if (v[i].x > x1) x1 = v[i].x; if (v[i].y < y0) y0 = v[i].y; if (v[i].y > y1) y1 = v[i].y;
                    if (v[i].u < u0) u0 = v[i].u; if (v[i].u > u1) u1 = v[i].u; if (v[i].v < w0) w0 = v[i].v; if (v[i].v > w1) w1 = v[i].v;
                }
                if ((x1 - x0) * (y1 - y0) >= st)
                    rt_log("[poly] vb=%u %d-gon %d,%d..%d,%d uv %d,%d..%d,%d clut %04X tpage %03X%s", g_vblank_count, nv, x0, y0, x1, y1,
                           u0, w0, u1, w1, (unsigned)clut, (unsigned)tp, semi ? " semi" : "");
            }
        }
        if (g_hw_on) {
            HwV hv[4];
            for (int i = 0; i < nv; i++) { hv[i].x = v[i].x; hv[i].y = v[i].y; hv[i].r = v[i].r; hv[i].g = v[i].g;
                                           hv[i].b = v[i].b; hv[i].u = v[i].u; hv[i].v = v[i].v; }
            /* the tilted battle map's sky fill right of the map edge (main func ~80028074): the game orders
             * its gouraud quad top-left, top-right, bottom-right, bottom-left, so its two triangles leave a
             * wedge between the map edge and the diagonal undrawn (a few pixels at 4:3). With its right
             * side moved out to 320 + E on the wide map the wedge grows wide and shows old pictures (black
             * under the deploy panel): there the bottom corners are taken in the order the triangles need */
            int we = quad && gour && !tex ? ws_battle_extra() : 0;
            if (we > 0 && hv[1].x - g_gpu.ofs_x == 320 + we && hv[2].x == hv[1].x && hv[0].y == hv[1].y &&
                hv[2].y == hv[3].y && hv[2].y > hv[0].y && hv[3].x < hv[2].x && hv[0].x < hv[1].x) {
                HwV t = hv[2]; hv[2] = hv[3]; hv[3] = t;
            }
            int pmn = hv[0].x, pmx = hv[0].x;
            for (int i = 1; i < nv; i++) { if (hv[i].x < pmn) pmn = hv[i].x; if (hv[i].x > pmx) pmx = hv[i].x; }
            int drop = 0;
            if (pmn < 0 && ws_cut_left()) {
                if (pmx <= 0) drop = 1;                     /* (its right edge is not drawn) */
                else if (nv == 4 && hv[0].y == hv[1].y && hv[2].y == hv[3].y && hv[0].x == hv[2].x && hv[1].x == hv[3].x &&
                         hv[0].u == hv[2].u && hv[1].u == hv[3].u && hv[0].x < hv[1].x) {
                    /* an upright quad (a portrait): cut like a sprite, the texture following */
                    int t = -hv[0].x, dx = hv[1].x - hv[0].x;
                    hv[0].u = hv[2].u = hv[0].u + (hv[1].u - hv[0].u) * t / dx;
                    hv[0].x = hv[2].x = 0;
                }   /* (any other polygon reaching into the 320 pixels is drawn whole) */
            }
            if (!drop) hw_poly(hv, nv, gour, tex, raw, semi, tp, clut, poly_dy);
            /* an opaque, untextured quad over the whole screen (DOMAIN's gradient): the screen's background;
             * the renderer stretches it to the wide sides (semi-transparent ones are fades, left alone) */
            if (g_ws_extra && quad && !tex && !semi) {
                int mnx = v[0].x, mxx = v[0].x, mny = v[0].y, mxy = v[0].y;
                for (int i = 1; i < 4; i++) {
                    if (v[i].x < mnx) mnx = v[i].x;
                    if (v[i].x > mxx) mxx = v[i].x;
                    if (v[i].y < mny) mny = v[i].y;
                    if (v[i].y > mxy) mxy = v[i].y;
                }
                if (mnx <= 0 && mxx >= 320 && mny % 240 == 0 && mxy - mny >= 240) ws_bg_screen();
            }
            if (g_ws_extra && quad && tex && (clut >> 6) >= 144 && (clut >> 6) < 160) {
                int out = 0;
                for (int i = 0; i < 4; i++) if (v[i].x < 0 || v[i].x > 320) out = 1;
                if (out) ws_terrain_poly();
            }
            /* ... and on to the right after its last piece (x 256..320, u 0..64): u 64..128 from x 320 (also sliding) */
            if (g_ws_mask_y && quad && tex && v[0].x == 256 && v[0].y % 240 >= g_ws_mask_y - 2 && v[3].x == 320 &&
                v[3].y == v[0].y + 48 && v[0].u == 0 && v[1].u == 64)
                hw_rect(320, v[0].y, 64, 48, v[0].r, v[0].g, v[0].b, tex, raw, semi, 64, v[0].v, clut);
        }
        draw_tri(v[0], v[1], v[2], gour, tex, raw, semi, tp, clut);
        if (quad) draw_tri(v[1], v[2], v[3], gour, tex, raw, semi, tp, clut);
        return;
    }
    if (op >= 0x40 && op < 0x60) {
        int gour = (op >> 4) & 1, semi = (op >> 1) & 1;
        Vtx prev = {0};
        int k = 0, first = 1;
        u32 col = w[k++];
        while (k < n) {
            if (!first && gour) {
                if ((w[k] & 0xF000F000u) == 0x50005000u) break;
                col = w[k++];
            }
            if (k >= n) break;
            if (!first && (w[k] & 0xF000F000u) == 0x50005000u) break;
            Vtx cur = { sx11(w[k]) + g_gpu.ofs_x, sx11(w[k] >> 16) + g_gpu.ofs_y,
                        (int)(col & 255), (int)((col >> 8) & 255), (int)((col >> 16) & 255), 0, 0 };
            k++;
            if (!first) {
                if (g_hw_on) {
                    HwV ha = { prev.x, prev.y, prev.r, prev.g, prev.b, 0, 0 }, hb = { cur.x, cur.y, cur.r, cur.g, cur.b, 0, 0 };
                    extern int g_ws_clip_ui;
                    if ((!g_ws_clip_ui || ws_clip_line(&ha, &hb)) && (!ws_cut_left() || ws_clip_line_to(&ha, &hb, 1 << 20)))
                        hw_line(ha, hb, gour, semi);
                }
                draw_line(prev, cur, gour, semi);
            }
            prev = cur; first = 0;
            if (!(op & 8) && k >= (gour ? 4 : 3)) break;
        }
        return;
    }
    if (op >= 0x60 && op < 0x80) {
        int tex = (op >> 2) & 1, semi = (op >> 1) & 1, raw = op & 1, sz = (op >> 3) & 3;
        int k = 1;
        int x = sx11(w[k]) + g_gpu.ofs_x, y = sx11(w[k] >> 16) + g_gpu.ofs_y; k++;
        int u = 0, v = 0; u32 clut = 0;
        if (tex) { u = w[k] & 255; v = (w[k] >> 8) & 255; clut = w[k] >> 16; k++; }
        int ww, hh;
        if (sz == 0) { ww = w[k] & 0x3FF; hh = (w[k] >> 16) & 0x1FF; }
        else if (sz == 1) ww = hh = 1;
        else if (sz == 2) ww = hh = 8;
        else ww = hh = 16;
        if (tex && clut == 0x7D28 && (g_gpu.texpage & 0x1FF) == 0x08C && u == 0 && v == 0 && ww == 224 && hh == 72) {
            s_title_menu_y = y; s_title_menu_vb = g_vblank_count;   /* the title menu's words (see the sword) */
        }
        {   /* BRIG_SPRTRACE: big sprites (pictures drawn from VRAM): where, from which texture page / CLUT */
            static int st = -1; if (st < 0) st = spr_trace_area();
            if (st && tex && ww * hh >= st)
                rt_log("[spr] vb=%u at %d,%d %dx%d uv %d,%d clut %04X tpage %03X%s", g_vblank_count, x, y, ww, hh, u, v,
                       (unsigned)clut, (unsigned)(g_gpu.texpage & 0x1FF), semi ? " semi" : "");
        }
        {   /* screens with UI parked past the 320 pixels: cut there, as at 4:3 (rune screens: on the left) */
            extern int g_ws_clip_ui;
            int hx = x, hw = ww, hu = u;
            int cut_r = g_hw_on && g_ws_clip_ui;
            if ((cut_r || ws_cut_left()) && hx < 0) { hu = g_gpu.flip_x ? hu + hx : hu - hx; hw += hx; hx = 0; }
            if (cut_r && hx + hw > 320) hw = 320 - hx;
            /* a row of the prologue's burning castle (a 320x240 picture drawn as thin rows, each moved a
             * few pixels: a heat shimmer): how far it is moved */
            if (tex && clut == 0x3FD4 && hh <= 16 && u == 0 && y % 240 == v &&
                ((ww == 256 && x >= -8 && x <= 8) || (ww >= 64 && ww <= 80 && x >= 240 && x <= 264)))
                g_hw_wave_off = ww == 256 ? x : x - 256;
            if (hw > 0) hw_rect(hx, y, hw, hh, w[0] & 255, (w[0] >> 8) & 255, (w[0] >> 16) & 255, tex, raw, semi, hu, v, clut);
            g_hw_wave_off = HW_NO_WAVE;
        }
        /* wide battle map: the panel's stone background (128x48 tiles from x 0, in either display buffer)
         * goes on to the left; also while the panel slides up from the bottom (its top rule, a screen-wide
         * line, is widened: without its stone the sides kept that line from each frame over the map) */
        if (g_hw_on && g_ws_mask_y && tex && x == 0 && y % 240 >= g_ws_mask_y - 2 && ww == 128 && hh == 48 && u == 0) {
            hw_rect(-128, y, 128, hh, w[0] & 255, (w[0] >> 8) & 255, (w[0] >> 16) & 255, tex, raw, semi, u, v, clut);
        }
        /* the rune picture, whole (240 rows from v 0) or a band of it at its own rows */
        int rune = g_hw_on && g_ws_extra && tex && clut == 0x3FD4 && v + hh <= 240 && y % 240 == v &&
                   ((x == 0 && ww == 256 && u == 0) || (x == 256 && ww == 64 && u == 0));
        if (rune) rune_bg_sides(x, y - v, ww, w[0], raw, semi, u, clut, v, hh);
        else if (tex && y % 240 == v && pic_hd_sides(x, y, ww, hh, u, v, w[0], raw, semi, clut)) ws_rune_bg();   /* (a wide screen: its sides kept) */
        /* a plain rectangle over a whole display buffer: a fade over the picture (the loading screen before
         * a battle darkens its rune picture so, frame by frame). It covers the sides by itself: hw_rect
         * widens a screen-wide plain rectangle on the wide canvas (a second one on each side darkened
         * them twice: the multiplayer prologue's sepia picture faded in late at the sides) */
        int fade = !tex && x == 0 && y % 240 == 0 && ww >= 320 && hh >= 240;
        if (g_hw_on && g_ws_extra && !rune && !fade && ws_buf_area()) ws_other_draw();
        /* a 320x240 picture in that same VRAM slot drawn as thin rows, each moved a few pixels (the
         * prologue's burning castle, a heat shimmer): its sides are made from the picture (gpu_hw.c) */
        if (g_hw_on && g_ws_extra && tex && clut == 0x3FD4 && hh <= 16 && u == 0 && y % 240 == v &&
            ((ww == 256 && x >= -8 && x <= 8) || (ww >= 64 && ww <= 80 && x >= 240 && x <= 264)))
            hw_pic_strip(x, ww, g_gpu.texpage, clut);
        draw_rect(x, y, ww, hh, w[0] & 255, (w[0] >> 8) & 255, (w[0] >> 16) & 255, tex, raw, semi, u, v, clut);
        return;
    }
    if (op == 0x80) {
        int sx = w[1] & 1023, sy = (w[1] >> 16) & 511, dx = w[2] & 1023, dy = (w[2] >> 16) & 511;
        int ww = w[3] & 0xFFFF, hh = w[3] >> 16;
        ww = ww ? ww : 1024; hh = hh ? hh : 512;
        hw_pre_write(dx, dy, ww, hh);
        u16 *tmp = malloc((size_t)ww * hh * 2);
        for (int j = 0; j < hh; j++) for (int i = 0; i < ww; i++)
            tmp[j * ww + i] = g_vram[((sy + j) & 511) * VRAM_W + ((sx + i) & 1023)];
        for (int j = 0; j < hh; j++) for (int i = 0; i < ww; i++)
            g_vram[((dy + j) & 511) * VRAM_W + ((dx + i) & 1023)] = tmp[j * ww + i];
        free(tmp);
        hw_copy(sx, sy, dx, dy, ww, hh);
        return;
    }
    switch (op) {
    case 0xE1: set_texpage(w[0]); return;
    case 0xE2:
        g_gpu.tw_mw = w[0] & 31; g_gpu.tw_mh = (w[0] >> 5) & 31;
        g_gpu.tw_ox = (w[0] >> 10) & 31; g_gpu.tw_oy = (w[0] >> 15) & 31; return;
    case 0xE3: g_gpu.area_x0 = w[0] & 1023; g_gpu.area_y0 = (w[0] >> 10) & 511; return;
    case 0xE4: g_gpu.area_x1 = w[0] & 1023; g_gpu.area_y1 = (w[0] >> 10) & 511; return;
    case 0xE5: g_gpu.ofs_x = sx11(w[0]); g_gpu.ofs_y = sx11(w[0] >> 11); return;
    case 0xE6: g_gpu.mask_set = w[0] & 1; g_gpu.mask_check = (w[0] >> 1) & 1;
        if ((w[0] & 3) && getenv("BRIG_MASKTRACE")) rt_log("[gpu] E6 mask %u", w[0] & 3);
        return;
    }
}

/* Feed a raw word stream (e.g. an OT node body). */
void gpu_gp0_stream(const u32 *w, int n) {
    int i = 0;
    while (i < n) {
        u32 op = w[i] >> 24;
        int len = gp0_len(w[i]);
        if (op >= 0x40 && op < 0x60 && (op & 8)) {  /* polyline: until terminator */
            int j = i + 1;
            while (j < n && (w[j] & 0xF000F000u) != 0x50005000u) j++;
            len = j - i + (j < n ? 1 : 0);
        }
        if (op == 0xA0) { /* CPU->VRAM inline image */
            if (i + 3 > n) return;
            int x = w[i + 1] & 1023, y = (w[i + 1] >> 16) & 511, ww = w[i + 2] & 0xFFFF, hh = w[i + 2] >> 16;
            int words = (ww * hh + 1) / 2;
            const u16 *src = (const u16 *)&w[i + 3];
            hw_pre_write(x, y, ww, hh);
            for (int j = 0; j < hh; j++) for (int k = 0; k < ww; k++)
                g_vram[((y + j) & 511) * VRAM_W + ((x + k) & 1023)] = src[j * ww + k];
            hw_upload(x, y, ww, hh);
            i += 3 + words;
            continue;
        }
        if (i + len > n) len = n - i;
        gpu_gp0_packet(&w[i], len);
        i += len;
    }
}

/* save state */
void gpu_state(StateIO *s) {
    st_io(s, g_vram, sizeof g_vram);
    ST(s, g_gpu);
    if (s->load) { g_gpu_skip_draw = 0; hw_invalidate(); }
}
