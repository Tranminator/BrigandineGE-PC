/* Widescreen: which screens use the wide canvas (gpu_hw.c), and how wide it is.
 *
 * The hardware renderer mirrors the display buffers into a target 2E pixels wider; a screen shows
 * it only where the game really draws the extra columns (otherwise the sides would hold leftovers
 * of other screens). Other screens stay 4:3 in the middle. Software renderer (Native): always 4:3.
 *
 * Screens:
 *   battle map (overlay id 6): its tile map draw ran in the last frames: main func 8002727C (16x16
 *   tiles) or, zoomed in, main func 80027810 (polygons, from the view rectangle below). The tile one
 *   drops the columns outside x 0..319 (0x800A68D4 / 0x800A68D8): widened by E on each side. The
 *   unit / terrain panel below the map is 320 wide: its stone background is drawn on to the sides
 *   (gpu.c, g_ws_mask_y = the panel's top + 2).
 *   strategy map (overlay 1, id 5): its terrain draw (ov1 func 800C3D58) ran in the last frames. Its terrain is drawn by main func 80028B14 through
 *   PsyQ DivideFT4, which drops a polygon whose four corners are all outside the screen width given in
 *   its DIVPOLYGON4 (pih = 320): that width is widened by 2E here, so the sides get their polygons
 *   too (the 4:3 picture is unchanged: the GPU clips the extra ones in VRAM). What is drawn at all comes
 *   from the view rectangle below. */
#include <stdlib.h>
#include "rt.h"
#include "hle.h"
#include "gpu_hw.h"
#include "settings.h"
#include "hdtext.h"
#include "items.h"

#define OVL_ID_ADDR  0x800B6838u
#define WS_SMAP_BOX_PX 129   /* the strategy camera box half width on its nearest row (3.22 columns x ~40 px) */

int g_ws_screen;                   /* this frame's screen draws past its 320 pixels */
int g_ws_clear_sides;
int g_ws_clip_ui;                  /* sprites and lines are cut at the 320 pixels (gpu.c) */              /* ... and never clears its buffer: the sides are cleared (gpu_hw.c) */
static int s_map_wide;             /* ... and it is a map (strategy / battle): view, camera, pointer widened */
/* the rune picture stays on screen with nothing drawn over it: the loading screen before a battle draws
 * it (and the castle's name) a few frames, then only darkens it while the battle loads; shown 4:3 after
 * the first frames, its circle was cut at the right edge and its dark surroundings ended at the 4:3 sides */
static int s_rune_hold;
static int s_other_draws;          /* other things drawn into a display buffer this frame (ws_other_draw) */
static unsigned s_rune_seen = 0x80000000u, s_bg_seen = 0x80000000u, s_terr_poly_seen = 0x80000000u;
static int s_terr_polys;           /* terrain polygons drawn this frame (ws_terrain_poly) */
int g_ws_mask_y;                   /* > 0: the wide battle map; its panel starts 2 lines above (gpu.c) */

static const int k_extra[] = { 0, 53, 32 };   /* off, 16:9 (426x240), 16:10 (384x240) */

/* The map renderers project a screen rectangle (x, y, w, h as s16, centred: -160, -120, 320, 240)
 * onto the map plane to find what to draw (main func 80029918 -> visible rect 0x800A6748). With
 * the wide canvas the rectangle is widened by E on each side, and put back on other screens. */
#define RAM_VIEW_RECT 0x800A6740u
static unsigned s_vb, s_terrain_seen = 0x80000000u;
void hook_f_ov1_800C3D58(Ctx *c) { (void)c; s_terrain_seen = s_vb; }   /* strategy map terrain draw */
static int s_view_wide;            /* E written into the view rectangle (0 = original) */
static unsigned s_tiles_seen = 0x80000000u;
static unsigned s_flat_seen = 0x80000000u;   /* the top-down view (16x16 tiles) */
void hook_f_main_8002727C(Ctx *c) { (void)c; s_tiles_seen = s_flat_seen = s_vb; }   /* battle map tile draw */
int hook_f_main_80027810(Ctx *c);   /* the same, tilted (and the strategy map's tiles: below) */

/* battle map: the tile map's column clip (x min / max, s32), widened by E */
#define RAM_TILE_CLIP_X0 0x800A68D4u
#define RAM_TILE_CLIP_X1 0x800A68D8u
#define BATTLE_PANEL_Y   194          /* first line of the unit / terrain panel (below its top rule) */
static int s_clip_wide;
/* k is a width this file writes: 0 (the game's own value) or one of the extras */
static int known_extra(int k) { return k == 0 || k == k_extra[1] || k == k_extra[2]; }
static void set_tile_clip(int e) {
    /* read from RAM every frame, not only when E changes: a loaded state brings its own values (the
     * original 0 / 319 when it was saved before the map went wide, or a width from another setting),
     * and so does the battle start (main func 80026EAC). Trusting the last value written had the map
     * drawn only within 0..319 after a load while the wide sides kept old pictures */
    s32 x0 = (s32)rd32(RAM_TILE_CLIP_X0), x1 = (s32)rd32(RAM_TILE_CLIP_X1);
    if (x0 > 0 || x1 != 319 - x0 || !known_extra(-x0)) { s_clip_wide = 0; return; }   /* not ours: leave them */
    s_clip_wide = -x0;
    if (e == s_clip_wide) return;
    wr32(RAM_TILE_CLIP_X0, (u32)-e);
    wr32(RAM_TILE_CLIP_X1, (u32)(319 + e));
    s_clip_wide = e;
}

static void set_view_rect(int e) {
    /* the battle overlay writes the original rectangle (-160, 320) again (battle start, and again in
     * its loop), and a loaded state brings the one it was saved with: checked against RAM every frame,
     * not only when E changes, or the tilted view's far corners kept the 4:3 tile range and were left
     * black */
    s16 x = (s16)rd16(RAM_VIEW_RECT + 0), w = (s16)rd16(RAM_VIEW_RECT + 4);
    int k = (w - 320) / 2;
    if (w != 320 && (w != 320 + 2 * k || x != -160 - k || !known_extra(k))) { s_view_wide = 0; return; }   /* not ours */
    s_view_wide = k;
    if (e == s_view_wide) return;
    wr16(RAM_VIEW_RECT + 0, (u16)(s16)(-160 - e));
    wr16(RAM_VIEW_RECT + 4, (u16)(320 + 2 * e));
    s_view_wide = e;
}

/* the battle map shown wide: E (the pointer may go that far past each side of the 320 pixels), else 0 */
int ws_battle_extra(void) { return s_map_wide && rd32(OVL_ID_ADDR) == 6 ? s_clip_wide : 0; }

/* the game picture's width for window sizes: 320, or 320 + 2E with widescreen chosen */
int ws_picture_w(void) {
    int mode = g_settings.widescreen;
    return 320 + 2 * (mode >= 1 && mode <= 2 ? k_extra[mode] : 0);
}

void ws_frame(void) {
    int mode = g_settings.widescreen;
    g_ws_extra = g_hw_on && mode >= 1 && mode <= 2 ? k_extra[mode] : 0;
    s_map_wide = 0;
    s_vb++;
    /* the strategy map is on screen when the game drew its terrain just now (from the first frame
     * after a load or a menu; UI flag bit 3 only comes once the quill takes input) */
    u32 ovl = rd32(OVL_ID_ADDR);
    if (g_ws_extra && ovl == 5 && s_vb - s_terrain_seen <= 2) s_map_wide = 1;
    /* the battle map likewise: its tile map was drawn just now (zoomed in, every other frame: one
     * slow frame more is allowed) */
    int battle = g_ws_extra && ovl == 6 && s_vb - s_tiles_seen <= 3;
    if (battle) s_map_wide = 1;
    g_ws_mask_y = battle ? BATTLE_PANEL_Y : 0;
    set_view_rect(s_map_wide ? g_ws_extra : 0);
    set_tile_clip(battle ? g_ws_extra : 0);
    /* menu screens on the rune stone background: shown wide, the stone drawn on to the sides (gpu.c);
     * the maps' view rectangle, camera and pointer stay as they are */
    if (s_vb - s_rune_seen <= 1) s_rune_hold = 1;          /* drawn the last frame */
    else if (s_other_draws || !g_ws_extra) s_rune_hold = 0; /* something else drawn: another screen */
    s_other_draws = 0;
    g_ws_screen = s_map_wide || (g_ws_extra && (s_vb - s_rune_seen <= 2 || s_rune_hold || s_vb - s_bg_seen <= 2));
    /* a screen whose background covers the wide sides by itself (SELECT RULER, DOMAIN): what else it
     * draws past the 320 pixels is UI parked off screen (the previous ruler's text box): cut at 320 */
    g_ws_clip_ui = g_ws_extra && !s_map_wide && s_vb - s_bg_seen <= 2 && s_vb - s_rune_seen > 2 && !s_rune_hold;
    /* the world map flown over before a new game ("Forsena, a land of powerful runes..."): overlay 5
     * draws the strategy map's terrain itself (not through 800C3D58 / DivideFT4), the whole mesh,
     * far past the 320 pixels: shown wide as it is */
    g_ws_clear_sides = g_ws_extra && !s_map_wide && ovl == 5 && s_vb - s_terr_poly_seen <= 2;
    if (g_ws_clear_sides) g_ws_screen = 1;
    s_terr_polys = 0;
}

/* state.c: a state was just loaded, and the game resumes right after the VSync call it was saved
 * at, building its next frame before ws_frame runs again. The state's RAM holds the column clip and
 * view rectangle it was saved with (the original ones when saved before the map went wide, or in 4:3):
 * when the same map is on screen, the wide values go in now, or the first frame after the load was
 * drawn 4:3 and the wide sides lagged behind the middle */
void ws_state_loaded(unsigned ovl_before) {
    u32 ovl = rd32(OVL_ID_ADDR);
    if (!s_map_wide || ovl != ovl_before) return;
    set_view_rect(g_ws_extra);
    if (ovl == 6) set_tile_clip(g_ws_extra);
}

/* gpu.c: the rune stone menu background (two raw sprites, 256x240 at x 0 and 64x240 at x 256) was drawn */
void ws_rune_bg(void) { s_rune_seen = s_vb; }
/* gpu.c / gpu_hw.c: something other than the rune picture (or a fade over the whole picture) was drawn
 * into a display buffer this frame */
void ws_other_draw(void) { s_other_draws++; }
/* the rune picture is on screen: drawn just now, or drawn before and nothing else drawn since */
int ws_rune_screen(void) { return g_ws_extra && (s_vb - s_rune_seen <= 2 || s_rune_hold); }

/* gpu.c: a textured quad with a strategy map terrain CLUT (VRAM rows 144..159) that reaches past
 * the 320 pixels was drawn; enough of them in a frame: the terrain mesh is on screen */
void ws_terrain_poly(void) { if (++s_terr_polys == 32) s_terr_poly_seen = s_vb; }

/* gpu.c: a background over the whole screen that reaches the wide sides by itself was drawn: an opaque
 * full-screen gradient (DOMAIN) or a coloured fill of the whole buffer (SELECT RULER) */
void ws_bg_screen(void) { s_bg_seen = s_vb; }

/* DivideFT4(v0..v3, uv0..uv3, rgbc, prim, ot, DIVPOLYGON4 *div): on entry the 12th argument (the
 * DIVPOLYGON4) is at sp + 44; its pih (screen width used for clipping) is at +4 */
void hook_f_main_800566BC(Ctx *c) {
    if (!s_map_wide || !g_ws_extra) return;
    u32 div = rd32(c->r[29] + 44);
    if ((div & 0xFF000000u) != 0x80000000u) return;
    u32 pih = rd32(div + 4);
    if (pih == 320) wr32(div + 4, 320 + 2 * (u32)g_ws_extra);
}

/* Battle camera follow (overlay func 800B95D0, replaced while the battle map is wide): the camera
 * moves once the cursor leaves a box around it. Its x bounds are -0x88000 and 0x47000 over the zoom
 * (0x800A67C8), i.e. screen x 54..266 at zoom 4096 (~1.024 px per unit): with the wide picture they are
 * widened by E pixels each side, so the cursor can reach the sides before the camera follows. The z
 * part is the original (its bounds come from the projection, main func 80029918). */
int hook_f_ov2_800B95D0(Ctx *c) {
    if (!s_map_wide || rd32(OVL_ID_ADDR) != 6 || !s_clip_wide) return 0;
    u32 sp0 = c->r[29], sp = sp0 - 0x28, ra = c->r[31];
    wr16(sp + 0x10, (u16)(s16)-0x68); wr16(sp + 0x12, (u16)(s16)-0x40);
    wr16(sp + 0x14, 0xCF); wr16(sp + 0x16, (u16)(rd16(0x800E7A24) - 0x68));
    c->r[29] = sp; c->r[4] = sp + 0x10; c->r[5] = sp + 0x18; c->r[6] = 0x480;
    f_main_80029918(c);
    c->r[29] = sp0; c->r[31] = ra;
    /* z (screen up / down): as the game */
    s32 cz = (s32)rd32(0x800A6AB8), b0 = (s32)rd32(0x800A67B0);
    s32 v1 = (((s32)(s16)rd16(sp + 0x1A) - 0x20) << 8) + b0;
    if (cz < v1) wr32(0x800A67B0, (u32)(b0 + (cz - v1)));
    v1 += (s32)(s16)rd16(sp + 0x1E) << 8;
    if (v1 < cz) wr32(0x800A67B0, (u32)((s32)rd32(0x800A67B0) + (cz - v1)));
    /* x: the box widened by E pixels each side */
    s32 zoom = (s32)rd32(0x800A67C8);
    if (zoom == 0) return 1;
    s32 extra = s_clip_wide * 4000;                   /* E pixels in the bounds' units (x zoom 4096) */
    s32 lo = (-0x88000 - extra) / zoom, hi = (0x47000 + extra) / zoom;
    s32 cx = (s32)rd32(0x800A6AB4), ac = (s32)rd32(0x800A67AC);
    v1 = (lo << 8) + ac;
    if (cx < v1) wr32(0x800A67AC, (u32)(ac + (cx - v1)));
    ac = (s32)rd32(0x800A67AC);
    v1 = (hi << 8) + ac;
    if (v1 < cx) wr32(0x800A67AC, (u32)(ac + (cx - v1)));
    return 1;
}

/* the left of a screen rectangle (half width hw, rows y..y+h from the centre) projected on the battle
 * map by main func 80029918, as the game does for its view rectangle (0x800A6740 -> 0x800A6748) */
static s32 proj_left(Ctx *c, s32 hw, s32 y, s32 h) {
    u32 sp0 = c->r[29], sp = sp0 - 0x28, ra = c->r[31];
    wr16(sp + 0x10, (u16)(s16)-hw); wr16(sp + 0x12, (u16)(s16)y);
    wr16(sp + 0x14, (u16)(2 * hw)); wr16(sp + 0x16, (u16)(s16)h);
    c->r[29] = sp; c->r[4] = sp + 0x10; c->r[5] = sp + 0x18; c->r[6] = 0x480;
    f_main_80029918(c);
    c->r[29] = sp0; c->r[31] = ra;
    return (s16)rd16(sp + 0x18);
}

/* Battle camera clamp (overlay func 800B96F4, replaced on the wide battle map): the camera stays
 * inside the map. Its x limit is (view x + 160) / 3 + 160, view x being the left of the screen
 * projected on the map (0x800A6748, from the view rectangle by main func 80029918).
 * Tilted view: beyond the map edge it shows the sky and the map's side. With the wide view rectangle
 * that projection reaches further out (-323 for -243), so the camera went ~27 units closer to the
 * edge, and the wide side added E pixels of sky on top: the map edge stood far in, with a wide sky
 * wedge, until the cursor moved the camera back. The limit is taken from the 4:3 rectangle, moved in
 * by E pixels measured on the map at the picture's middle rows: beyond the edge the wide picture
 * shows as much sky as the 4:3 one did.
 * Top-down: nothing is drawn beyond the map, so the wide picture would show leftovers: the limit
 * becomes 160 + E, the wide picture's half width. The z part is the original in both. */
int hook_f_ov2_800B96F4(Ctx *c) {
    if (!s_map_wide || rd32(OVL_ID_ADDR) != 6 || !s_clip_wide) return 0;
    s32 vy = (s16)rd16(RAM_VIEW_RECT + 8 + 2), vh = (s16)rd16(RAM_VIEW_RECT + 8 + 6);   /* 0x800A6748 */
    s32 b0 = (s32)rd32(0x800A67B0);
    s32 zmin = (0x78 - (vy + 0x78) / 2) << 8;
    if (b0 < zmin) { b0 = zmin; wr32(0x800A67B0, (u32)b0); }
    s32 zmax = (0x42F - (vy + vh)) << 8;
    if (zmax < b0) wr32(0x800A67B0, (u32)zmax);
    s32 xmin;
    if (s_vb - s_flat_seen <= 3) xmin = (160 + s_clip_wide) << 8;
    else {
        s32 ry = (s16)rd16(RAM_VIEW_RECT + 2), rh = (s16)rd16(RAM_VIEW_RECT + 6);
        s32 x43 = proj_left(c, 160, ry, rh);
        s32 in = proj_left(c, 160, -8, 16) - proj_left(c, 160 + s_clip_wide, -8, 16);
        xmin = ((x43 + 0xA0) / 3 + 0xA0 + in) << 8;
    }
    s32 xmax = 0x41F00 - xmin;
    s32 ac = (s32)rd32(0x800A67AC);
    if (ac < xmin) { ac = xmin; wr32(0x800A67AC, (u32)ac); }
    if (xmax < ac) wr32(0x800A67AC, (u32)xmax);
    return 1;
}

/* Map tile draw (main func 80027810, polygon mode; a1 = the map: +0 origin, +4 tile defs, +8 cells
 * (u16, from +8, row by row), +0xC / +0xE tile width / height, +0x10 / +0x12 columns / rows; a2 = the x
 * offset). The strategy map is 128 x 128 tiles of open sea at its sides; the game draws the columns the
 * view rectangle covers, cut at the map's first and last column. At 4:3 the camera never shows past
 * them. The wide picture does at the far rows (its extra pixels cover more of the map there than on
 * the near row the camera follow is widened for): at the west side its top left corner showed nothing
 * but the cloud layer, a light triangle. On the wide strategy map the sea goes on past the sides: after
 * the game's draw, the same function draws a strip of WS_SEA_COLS columns each side from a map whose
 * every row repeats that row's edge tile, moved out by its width (so its projection, cut and depth are
 * the game's own). The strip's map lives in the low RAM the BIOS would use (the BIOS is emulated).
 * BRIG_WS_SEA=0: as the game */
#define WS_SEA_COLS 8
#define WS_SEA_RAM  0x80008000u       /* the strip's map (0x14 bytes) and cells (8 + rows x WS_SEA_COLS x 2) */
int hook_f_main_80027810(Ctx *c) {
    u32 ovl = rd32(OVL_ID_ADDR);
    if (ovl == 6) s_tiles_seen = s_vb;
    static int inside, on = -1;
    if (on < 0) { const char *e = getenv("BRIG_WS_SEA"); on = e ? atoi(e) != 0 : 1; }
    if (inside || !on || ovl != 5 || !s_map_wide || !g_ws_extra) return 0;
    u32 map = c->r[5];
    s32 tw = (s16)rd16(map + 0xC), cols = (s16)rd16(map + 0x10), rows = (s16)rd16(map + 0x12);
    u32 cells = rd32(map + 8) + 8;
    if (tw <= 0 || cols <= WS_SEA_COLS || rows <= 0 || rows > 256 || (cells >> 24) != 0x80) return 0;
    u32 r4 = c->r[4], r5 = c->r[5], r6 = c->r[6], r7 = c->r[7], sp = c->r[29], ra = c->r[31];
    inside = 1;
    f_main_80027810(c);                                /* the game's draw */
    u32 v0 = c->r[2];
    u32 m = WS_SEA_RAM, cs = WS_SEA_RAM + 0x20;        /* the strip's map, its cells from cs + 8 */
    for (int w = 0; w < 0x14; w += 2) wr16(m + w, rd16(map + w));
    wr32(m + 8, cs); wr16(m + 0x10, WS_SEA_COLS);
    for (int side = 0; side < 2; side++) {             /* west, then east */
        s32 edge = side ? cols - 1 : 0;
        for (s32 y = 0; y < rows; y++) {
            u16 t = rd16(cells + (u32)(y * cols + edge) * 2);
            for (int k = 0; k < WS_SEA_COLS; k++) wr16(cs + 8 + (u32)(y * WS_SEA_COLS + k) * 2, t);
        }
        c->r[4] = r4; c->r[5] = m; c->r[7] = r7; c->r[29] = sp; c->r[31] = ra;
        c->r[6] = (u32)((s32)r6 + (side ? -cols * tw : WS_SEA_COLS * tw));   /* strip column k at map column k - N, or cols + k */
        f_main_80027810(c);
    }
    c->r[4] = r4; c->r[5] = r5; c->r[6] = r6; c->r[7] = r7; c->r[29] = sp; c->r[31] = ra; c->r[2] = v0;
    inside = 0;
    return 1;
}

/* hook_list "imm:" instructions: the battle map's sky / map side fills in the tilted view (main func
 * around 80027EC8) are cut and tested at the 4:3 screen edges, x -1 / 0 on the left and 319 / 320 on
 * the right, so with the map edge between 320 and 320 + E nothing filled the wide side. On the wide
 * battle map those constants move out by E. */
s32 ws_imm(u32 addr, s32 value) {
    if (items_imm(addr, &value)) return value;     /* the item table, moved (items.c) */
    if (ht_imm(addr, &value)) return value;          /* the HD UI moves some of the layout itself */
    if (!s_map_wide) return value;
    u32 ovl = rd32(OVL_ID_ADDR);
    /* strategy map phase banner ("ATTACK PHASE"...; ov1 800C48D0 / 800C48E0): x = t*t/3 + 98 (and + 146),
     * t (0x800A69AC) from 26 down to 0. The game holds it at t 26 (x 323: just past the 4:3 screen) while
     * the phase starts; on the wide map that is on screen, so the text peeked in, stopped, then slid.
     * The slide is stretched by the extra width: it starts just past the wide screen and ends where it did */
    if (addr == 0x800C48D0u || addr == 0x800C48E0u) {
        if (ovl != 5 || !g_ws_extra) return value;
        s32 t = (s32)rd32(0x800A69ACu);
        return value + t * t / 3 * g_ws_extra / (320 - 98);
    }
    /* battle "TURN n" banner (ov2 800BF84C / 800BF850): the same slide on the same t, x = t*t/3 + 96 or
     * 104 (the number 96 px on): held at t 26 (x 321 / 329) it peeked in on the wide map likewise */
    if (addr == 0x800BF84Cu || addr == 0x800BF850u) {
        if (ovl != 6 || !g_ws_extra) return value;
        s32 t = (s32)rd32(0x800A69ACu);
        return value + t * t / 3 * g_ws_extra / (320 - value);
    }
    if (addr >= 0x800B0000u) {                        /* strategy map camera follow box (ov1) */
        if (ovl != 5 || !g_ws_extra) return value;
        /* the box is +-3.22 columns: ~129 px on its nearest (most magnified, ~40 px a column) row, where
         * the quill drawn right of its tip needs the room it has at 4:3: E px more there, less above */
        return (s32)((s64)value * (WS_SMAP_BOX_PX + g_ws_extra) / WS_SMAP_BOX_PX);
    }
    if (!s_clip_wide || ovl != 6) return value;
    return addr < 0x80028040u ? value - s_clip_wide : value + s_clip_wide;   /* left part, then right */
}

/* the screen shown wide where the pointer goes past the 320 pixels: E pixels each side, else 0 */
int ws_pointer_extra(void) {
    if (!s_map_wide) return 0;
    u32 ovl = rd32(OVL_ID_ADDR);
    return ovl == 6 ? s_clip_wide : ovl == 5 ? g_ws_extra : 0;
}
