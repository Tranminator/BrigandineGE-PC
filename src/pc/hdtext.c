#include <time.h>
/* HD text: glyph cells and font sheets redrawn with a vector font. See hdtext.h. */
#include "hdtext.h"
#include "items.h"
#include "gpu.h"
#include "gl_funcs.h"
#include "state.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>

void rt_log(const char *fmt, ...);
extern u32 g_vblank_count;
void hw_text_flush(void);   /* gpu_hw.c: draw queued text primitives (before atlas places are reused) */
unsigned kanji_sjis_unicode(unsigned sjis);
int kanji_hd_box(unsigned u, float box[4]);
void kanji_hd_vext(float *asc, float *desc, int caps);
int kanji_hd_draw(unsigned u, int K, int W, int H, float cx, float base, float em, float wfac, float max_w, int light, unsigned char *out);
int kanji_hd_draw_max(unsigned u, int K, int W, int H, float cx, float base, float em, float wfac, float max_w, int light, unsigned char *out);
void kanji_hd_set_slant(float slant, float ref);
float kanji_hd_adv(unsigned u);
int kanji_hd_set_family(int f);
float kanji_hd_min_width(void);
static unsigned s_fam_gen;   /* bumped when the Latin family changes */

static int s_on = 1;
static int s_K = 8;                 /* HD pixels per texel = the renderer's scale */
static int s_trace = -1;
#define TRACE (s_trace < 0 ? (s_trace = getenv("BRIG_HD_TRACE") != NULL) : s_trace)
/* debug: BRIG_HD_AUDIT: every label, row of figures and font sheet is redrawn as soon as its picture is
 * known, and each HD character is checked against the game's (audit_ent): ink cut off at its cell's
 * side, an outline kept as a pixel box, a height or width off the game's */
static int s_audit = -1;
#define AUDIT (s_audit < 0 ? (s_audit = getenv("BRIG_HD_AUDIT") != NULL) : s_audit)
static int s_aud_box;   /* label_make: a colour kept as the label's box that rings its letters (0: none) */

/* ------------------------------------------------------------------ hashing */
static u64 fnv_rect(int x, int y, int w, int h) {
    u64 hsh = 14695981039346656037ull;
    for (int j = 0; j < h; j++) {
        const u16 *p = &g_vram[((y + j) & 511) * VRAM_W];
        for (int i = 0; i < w; i++) {
            u16 v = p[(x + i) & 1023];
            hsh = (hsh ^ (v & 0xFF)) * 1099511628211ull;
            hsh = (hsh ^ (v >> 8)) * 1099511628211ull;
        }
    }
    return hsh;
}
static u32 mix64(u64 a) { a ^= a >> 33; a *= 0xff51afd7ed558ccdull; a ^= a >> 33; return (u32)a; }

/* ------------------------------------------------------------------ HD entries */
/* An HD version of an area of an uploaded image (a whole glyph cell, a font sheet, a row of
 * characters inside a picture): one palette index per HD pixel, made at s_K. The source texels and
 * what they are stay with it, so it can be made again at another scale or when its font settles. */
typedef struct GFont GFont;
/* a cell drawn at the HD font's own width: its pen origin and advance (cell pixels), the game's ink columns */
typedef struct LayC { float ox, adv; signed char gl, gr, ok, cls; } LayC;   /* cls: 0 other, 1 digit, 2 punctuation, 3 letter */
typedef struct Ent {
    u64 img;                    /* hash of the uploaded image */
    s16 sx, sy, sw, sh;         /* the area, in texels of the image */
    int kind;                   /* 0 glyph cell, 1 font sheet, 2 font row in a picture */
    int def;                    /* glyph: unicode; sheet / row: table index */
    GFont *f;
    unsigned ver;               /* font version it was made with */
    u8 *src;                    /* the area's texels (palette indices), sw x sh */
    u8 *px; int K;              /* HD pixels (sw*K x sh*K), NULL = to make */
    int ax, ay; unsigned gen;   /* atlas place (gen == s_gen: valid) */
    int fail_K; unsigned fail_ver;   /* nothing could be drawn at this scale / font version */
    struct Ent *next_same;      /* other entries of the same image */
    struct LayC *lc;            /* per cell, laid out in its line (NULL / !ok: drawn where the game's is) */
    u8 *pxl; int axl, ayl; unsigned genl;   /* a plate's label: its letters alone (drawn over an HD picture of the plate) */
} Ent;
static Ent **s_tab; static int s_tab_cap, s_tab_n;    /* by image hash (first entry of a chain) */
static Ent **s_all; static int s_all_n, s_all_cap;

static Ent *ent_first(u64 img) {
    if (!s_tab_cap) return NULL;
    u32 m = (u32)s_tab_cap - 1, i = mix64(img) & m;
    while (s_tab[i]) { if (s_tab[i]->img == img) return s_tab[i]; i = (i + 1) & m; }
    return NULL;
}
static void tab_put(Ent *e) {
    if (s_tab_n * 2 >= s_tab_cap) {
        Ent **old = s_tab; int oc = s_tab_cap;
        s_tab_cap = s_tab_cap ? s_tab_cap * 2 : 1024; s_tab = (Ent **)calloc((size_t)s_tab_cap, sizeof(Ent *)); s_tab_n = 0;
        for (int i = 0; i < oc; i++) if (old[i]) tab_put(old[i]);
        free(old);
    }
    u32 m = (u32)s_tab_cap - 1, i = mix64(e->img) & m;
    while (s_tab[i]) i = (i + 1) & m;
    s_tab[i] = e; s_tab_n++;
}
static Ent *ent_add(u64 img, int sx, int sy, int sw, int sh, int kind, int def) {
    Ent *e = (Ent *)calloc(1, sizeof(Ent));
    e->img = img; e->sx = (s16)sx; e->sy = (s16)sy; e->sw = (s16)sw; e->sh = (s16)sh; e->kind = kind; e->def = def;
    e->src = (u8 *)calloc((size_t)sw * sh, 1);
    Ent *first = ent_first(img);
    if (first) { e->next_same = first->next_same; first->next_same = e; }
    else tab_put(e);
    if (s_all_n == s_all_cap) { s_all_cap = s_all_cap ? s_all_cap * 2 : 512; s_all = (Ent **)realloc(s_all, (size_t)s_all_cap * sizeof(Ent *)); }
    s_all[s_all_n++] = e;
    return e;
}

/* ------------------------------------------------------------------ atlas */
/* one GL_R8 texture, shelves of rows; when full it is emptied and entries come back as drawn */
#define AT 4096
static GLuint s_atlas;
static unsigned s_gen = 1;
static int s_shelf_y[64], s_shelf_h[64], s_shelf_x[64], s_nshelf, s_at_top;
static int s_hits, s_loads;

static void atlas_clear(void) {
    hw_text_flush();
    s_gen++; s_nshelf = 0; s_at_top = 0;
}
static int atlas_alloc(int w, int h, int *ax, int *ay) {
    if (w > AT || h > AT) return 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < s_nshelf; i++)
            if (h <= s_shelf_h[i] && h * 4 >= s_shelf_h[i] * 3 && s_shelf_x[i] + w <= AT) {
                *ax = s_shelf_x[i]; *ay = s_shelf_y[i]; s_shelf_x[i] += w; return 1;
            }
        if (s_nshelf < 64 && s_at_top + h <= AT) {
            int i = s_nshelf++;
            s_shelf_y[i] = s_at_top; s_shelf_h[i] = h; s_shelf_x[i] = w; s_at_top += h;
            *ax = 0; *ay = s_shelf_y[i]; return 1;
        }
        atlas_clear();
    }
    return 0;
}
static int ensure_atlas(void) {
    if (s_atlas) return 1;
    glGenTextures(1, &s_atlas);
    glBindTexture(GL_TEXTURE_2D, s_atlas);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, AT, AT, 0, GL_RED, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    s_gen++; s_nshelf = 0; s_at_top = 0;
    return 1;
}
unsigned ht_atlas(void) { return s_atlas; }
void ht_gl_reset(void) {
    if (s_atlas) { glDeleteTextures(1, &s_atlas); s_atlas = 0; }
    s_gen++; s_nshelf = 0; s_at_top = 0;
}
static void atlas_upload_px(const Ent *e, int ax, int ay, const u8 *px) {
    glBindTexture(GL_TEXTURE_2D, s_atlas);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, ax, ay, e->sw * e->K, e->sh * e->K, GL_RED, GL_UNSIGNED_BYTE, px);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_2D, 0);
}
static void atlas_upload(Ent *e) {
    atlas_upload_px(e, e->ax, e->ay, e->px);
    if (e->pxl && e->genl == s_gen) atlas_upload_px(e, e->axl, e->ayl, e->pxl);
}

/* ------------------------------------------------------------------ glyph identity */
/* the glyph builders (hook_list.txt): a0 = pointer to the character (ASCII, or a Shift-JIS pair),
 * or a glyph index made by 80020A74 from a Shift-JIS code; the next cell-sized upload is that character */
static unsigned s_pending; static u32 s_pending_vb, s_last_sjis;
static RecompFn s_pending_fn;   /* the builder of the pending character (to build the others with: font_seed) */
static int s_pending_code;      /* its input: 1 a glyph index, 2 a pointer to a Shift-JIS pair, 0 to an ASCII byte */
void f_main_8001D004(Ctx *c); void f_main_8001D23C(Ctx *c); void f_main_8001D428(Ctx *c); void f_main_8001D6E8(Ctx *c);
void f_main_8001DAA4(Ctx *c); void f_main_8001DC78(Ctx *c); void f_main_8001DF8C(Ctx *c); void f_main_80020A74(Ctx *c);
static void glyph_from_ptr(Ctx *c) {
    u32 b0 = rd8(c->r[4]);
    s_pending_code = b0 >= 0x80 ? 2 : 0;
    s_pending = b0 >= 0x80 ? kanji_sjis_unicode((b0 << 8) | rd8(c->r[4] + 1)) : b0;
    if (s_pending == '$') s_pending = 0x2026;   /* the English patch's font draws an ellipsis there */
    s_pending_vb = g_vblank_count;
}
static void glyph_from_code(Ctx *c) { (void)c; s_pending = kanji_sjis_unicode(s_last_sjis); s_pending_vb = g_vblank_count; s_pending_code = 1; }
void hook_f_main_80020A74(Ctx *c) { s_last_sjis = c->r[4] & 0xFFFF; }
void hook_f_main_8001D004(Ctx *c) { glyph_from_ptr(c); s_pending_fn = f_main_8001D004; }
void hook_f_main_8001D23C(Ctx *c) { glyph_from_ptr(c); s_pending_fn = f_main_8001D23C; }
void items_talk_char(Ctx *c);   /* items.c: the new items' star in the story font */
void hook_f_main_8001D428(Ctx *c) { items_talk_char(c); glyph_from_ptr(c); s_pending_fn = f_main_8001D428; }
void hook_f_main_8001D6E8(Ctx *c) { glyph_from_ptr(c); s_pending_fn = f_main_8001D6E8; }
void hook_f_main_8001DAA4(Ctx *c) { glyph_from_code(c); s_pending_fn = f_main_8001DAA4; }
void hook_f_main_8001DC78(Ctx *c) { glyph_from_code(c); s_pending_fn = f_main_8001DC78; }
void hook_f_main_8001DF8C(Ctx *c) { glyph_from_code(c); s_pending_fn = f_main_8001DF8C; }
static int is_glyph_cell(int w, int h) { return w >= 2 && w <= 6 && h >= 11 && h <= 16; }


/* ------------------------------------------------------------------ regions */
/* where text images are in VRAM: glyph cells (with their character) and known font images. Small
 * later writes into one (a CLUT row in a page corner) are "damage": primitives sampling them are
 * drawn normally, the rest stays usable. */
typedef struct { s16 x, y, w, h; u64 img; u8 ndmg; s16 dmg[4][4]; u32 u; } Region;
#define MAX_REG 2048
static Region s_reg[MAX_REG];
static int s_nreg;
static unsigned short s_blk[8][16];          /* regions touching each 64x64 VRAM block */
static int s_idx_dirty = 1;
static short s_bstart[129], s_blist[MAX_REG * 8];

static void blk_mark(const Region *r, int d) {
    int bx0 = r->x >> 6, bx1 = (r->x + r->w - 1) >> 6, by0 = r->y >> 6, by1 = (r->y + r->h - 1) >> 6;
    for (int by = by0; by <= by1 && by < 8; by++) for (int bx = bx0; bx <= bx1 && bx < 16; bx++) s_blk[by][bx] += d;
}
static void reg_del(int i) { blk_mark(&s_reg[i], -1); s_reg[i] = s_reg[--s_nreg]; s_idx_dirty = 1; }
static void idx_build(void) {
    s_idx_dirty = 0;
    int cnt[128] = {0}, n = 0;
    for (int i = 0; i < s_nreg; i++) {
        const Region *r = &s_reg[i];
        for (int by = r->y >> 6; by <= (r->y + r->h - 1) >> 6 && by < 8; by++)
            for (int bx = r->x >> 6; bx <= (r->x + r->w - 1) >> 6 && bx < 16; bx++) cnt[by * 16 + bx]++;
    }
    for (int b = 0; b < 128; b++) { s_bstart[b] = (short)n; n += cnt[b]; if (n > MAX_REG * 8) n = MAX_REG * 8; }
    s_bstart[128] = (short)n;
    int fill[128]; for (int b = 0; b < 128; b++) fill[b] = s_bstart[b];
    for (int i = 0; i < s_nreg; i++) {
        const Region *r = &s_reg[i];
        for (int by = r->y >> 6; by <= (r->y + r->h - 1) >> 6 && by < 8; by++)
            for (int bx = r->x >> 6; bx <= (r->x + r->w - 1) >> 6 && bx < 16; bx++) {
                int b = by * 16 + bx;
                if (fill[b] < s_bstart[b + 1]) s_blist[fill[b]++] = (short)i;
            }
    }
}
static int blk_any(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > VRAM_W) w = VRAM_W - x;
    if (y + h > VRAM_H) h = VRAM_H - y;
    if (w <= 0 || h <= 0) return 0;
    for (int by = y >> 6; by <= (y + h - 1) >> 6; by++) for (int bx = x >> 6; bx <= (x + w - 1) >> 6; bx++)
        if (s_blk[by][bx]) return 1;
    return 0;
}
static void reg_drop(int x, int y, int w, int h) {
    if (!s_nreg || !blk_any(x, y, w, h)) return;
    for (int i = s_nreg - 1; i >= 0; i--) {
        Region *r = &s_reg[i];
        if (r->x < x + w && x < r->x + r->w && r->y < y + h && y < r->y + r->h) {
            int ix0 = x > r->x ? x : r->x, iy0 = y > r->y ? y : r->y;
            int ix1 = x + w < r->x + r->w ? x + w : r->x + r->w, iy1 = y + h < r->y + r->h ? y + h : r->y + r->h;
            if ((ix1 - ix0) * (iy1 - iy0) * 8 <= r->w * r->h && r->ndmg < 4) {   /* a small part: damage */
                s16 *d = r->dmg[r->ndmg++];
                d[0] = (s16)ix0; d[1] = (s16)iy0; d[2] = (s16)ix1; d[3] = (s16)iy1;
                continue;
            }
            reg_del(i);
        }
    }
}
static void reg_add(int x, int y, int w, int h, u64 img, u32 u) {
    if (s_nreg == MAX_REG) reg_del(0);
    Region *r = &s_reg[s_nreg++];
    memset(r, 0, sizeof *r);
    r->x = (s16)x; r->y = (s16)y; r->w = (s16)w; r->h = (s16)h; r->img = img; r->u = u;
    s_idx_dirty = 1;
    blk_mark(r, 1);
}

/* The game's fonts, told apart by their glyph cell size. Per font, learnt from its glyphs:
 *  - how each colour of a cell relates to the letter (fill / lit or dark edge / drop shadow / outline);
 *  - one letter size (em, cell pixels) and one baseline (row) per HD font (Latin, Japanese): the
 *    medians over the glyphs seen, so every letter of a line has the same size and sits on the same
 *    line (each glyph fitted into its own ink box made a 'g' big and low, an 'a' as tall as an 'A').
 * Glyphs drawn before these settle are redrawn when they change. */
/* colour rules: 0-7 edge (direction GD[r]), 8-15 drop shadow (GD[r - 8]), 16 outline,
 * 17-20 drop shadow cast both ways into a quadrant (right and below...: QD[r - 17]) */
#define NRULE 21
static const int QD[4][2] = { {1,1},{-1,1},{1,-1},{-1,-1} };
struct GFont {
    int w, h;
    double cnt[16];
    float inter[16][16][NRULE], uni[16][16][NRULE];   /* [fill][colour][rule]: each colour against each possible fill */
    float em_s[2][64], bl_s[2][64]; int em_n[2], bl_n[2], em_tall[2];
    float gbase;   /* the game's own baseline (Latin; base[0] is the HD one, moved for the descenders) */
    float st_s[64]; int st_n;    /* stroke width samples (cell pixels) */
    float br_s[64]; int br_n;    /* bar thickness samples (cell pixels) */
    float dc_s[64]; int dc_n;    /* digits' ink centres (cell pixels) */
    float sl_s[64]; int sl_n;    /* slant samples (columns right per row up) */
    float ds_s[64]; int ds_n;    /* the digits' slant samples (a font's figures may lean where its letters don't) */
    float dw_s[64]; int dw_n;    /* digits' width (cell pixels per em unit of the HD digit) */
    float wf_s[64]; int wf_n;    /* width samples: the game's letter width per em unit of the HD letter */
    float em[2], base[2], stroke, bar, wfac, dig_cx, slant, dig_w, dig_sl;   /* published (0 = none yet); stroke: stems' width, bar: bars' thickness */
    int sig; unsigned ver;
    int nodesc;                  /* its characters have no descenders (a row of digits / capitals) */
};
#define NGF 16   /* glyph cell fonts, sheets, rows */
static GFont s_gf[NGF];
typedef struct Seed { int W, h, n; unsigned u[64]; u8 idx[64][16 * 24]; } Seed;
static Seed *s_seed[NGF];   /* a glyph cell font's every letter, built by the game's own builder (font_seed) */
static int seeded(const GFont *f) { int i = (int)(f - s_gf); return i >= 0 && i < NGF && s_seed[i] && s_seed[i]->n; }
static GFont *gfont(int w, int h) {
    for (int i = 0; i < NGF; i++) if (s_gf[i].w == w && s_gf[i].h == h) return &s_gf[i];
    for (int i = 0; i < NGF; i++) if (!s_gf[i].w) { s_gf[i].w = w; s_gf[i].h = h; return &s_gf[i]; }
    memset(&s_gf[NGF - 1], 0, sizeof s_gf[NGF - 1]); s_gf[NGF - 1].w = w; s_gf[NGF - 1].h = h;
    free(s_seed[NGF - 1]); s_seed[NGF - 1] = NULL;
    return &s_gf[NGF - 1];
}
static float medianf(const float *a, int n) {
    float t[64]; if (n > 64) n = 64;
    memcpy(t, a, (size_t)n * sizeof(float));
    for (int i = 1; i < n; i++) { float v = t[i]; int j = i; while (j > 0 && t[j - 1] > v) { t[j] = t[j - 1]; j--; } t[j] = v; }
    return n & 1 ? t[n / 2] : 0.5f * (t[n / 2 - 1] + t[n / 2]);
}
static void push_sample(float *a, int *n, float v) { a[*n % 64] = v; (*n)++; }

static const int GD[8][2] = { {1,0},{0,1},{1,1},{-1,0},{0,-1},{-1,-1},{1,-1},{-1,1} };
static int s_ixs = 24;   /* row stride of the cell being looked at (24 for glyph cells, the width for labels) */
#define IX(j, i) idx[(j) * s_ixs + (i)]
#define IN(j, i) ((j) >= 0 && (i) >= 0 && (j) < h && (i) < W)

/* colour statistics of one cell into its font, for every possible fill colour F (the letter):
 *   edge     - the letter's pixels (F and this colour) with none at (-dx, -dy) and fill at (dx, dy)
 *              (lit / dark side of strokes)
 *   shadow   - the fill moved by (dx, dy), where the fill is not (drop shadow)
 *   outline  - around the fill on every side
 *   quadrant - the fill moved right, down and both (or into another quadrant) */
static void font_learn_colours(GFont *f, const u8 *idx, int W, int h) {
    int cnt[16] = {0};
    for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) if (IX(j, i)) cnt[IX(j, i)]++;
    for (int c = 1; c < 16; c++) f->cnt[c] += cnt[c];
    #define FL(j, i) (IN(j, i) && IX(j, i) == F)
    for (int F = 1; F < 16; F++) {
        if (!f->cnt[F]) continue;   /* a colour never seen is no fill */
        for (int c = 1; c < 16; c++) {
            if (c == F || !cnt[c]) continue;
            if (!cnt[F]) {   /* no fill in this cell: nothing of c explained */
                for (int r = 0; r < NRULE; r++) f->uni[F][c][r] += cnt[c];
                continue;
            }
            #define LT(j, i) (IN(j, i) && (IX(j, i) == F || IX(j, i) == c))
            for (int d = 0; d < 8; d++) {
                int dx = GD[d][0], dy = GD[d][1], inter[2] = {0, 0}, uni[2] = {0, 0};
                for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) {
                    int isc = IX(j, i) == c;
                    int e = LT(j, i) && !LT(j - dy, i - dx) && FL(j + dy, i + dx);
                    int o = FL(j - dy, i - dx) && !FL(j, i);
                    inter[0] += isc && e; uni[0] += isc || e;
                    inter[1] += isc && o; uni[1] += isc || o;
                }
                f->inter[F][c][d] += inter[0]; f->uni[F][c][d] += uni[0];
                f->inter[F][c][8 + d] += inter[1]; f->uni[F][c][8 + d] += uni[1];
            }
            #undef LT
            int in = 0, un = 0;
            for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) {
                int isc = IX(j, i) == c, near = 0;
                if (!FL(j, i)) for (int d = 0; d < 8 && !near; d++) near = FL(j + GD[d][1], i + GD[d][0]);
                in += isc && near; un += isc || near;
            }
            f->inter[F][c][16] += in; f->uni[F][c][16] += un;
            for (int q = 0; q < 4; q++) {
                int sx = QD[q][0], sy = QD[q][1], qi = 0, qu = 0;
                for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) {
                    int isc = IX(j, i) == c;
                    int o = !FL(j, i) && (FL(j, i - sx) || FL(j - sy, i) || FL(j - sy, i - sx));
                    qi += isc && o; qu += isc || o;
                }
                f->inter[F][c][17 + q] += qi; f->uni[F][c][17 + q] += qu;
            }
        }
    }
    #undef FL
}

/* the font's rules: the fill is the colour that leaves the others best explained (a drop shadow counts
 * a bit more than an edge: a thin white stroke is all "edge", yet it is the letter, its grey copy the
 * shadow); every other colour takes the rule that fits it best. Returns a signature of the rules. */
/* is colour c an outline (around the letters on every side) rather than a drop shadow cast to the
 * right and below (which also touches the letters on two sides: "around" fits it nearly as well)?
 * An outline's copy-of-the-glyph statistics are about even for opposite directions. */
static int is_ring(const GFont *f, int F, int c) {
    static const int OPP[4][2] = { {0, 3}, {1, 4}, {2, 5}, {6, 7} };   /* GD pairs: (1,0)/(-1,0), (0,1)/(0,-1), ... */
    for (int k = 0; k < 2; k++) {
        double a = f->inter[F][c][8 + OPP[k][0]], b = f->inter[F][c][8 + OPP[k][1]];
        double lo = a < b ? a : b, hi = a < b ? b : a;
        if (hi > 0 && lo * 2.5 < hi) return 0;
    }
    return 1;
}
static double rule_iou(const GFont *f, int F, int c, int r) {
    double iou = f->uni[F][c][r] > 0 ? f->inter[F][c][r] / f->uni[F][c][r] : 0;
    return r >= 8 ? iou * (r == 16 ? 1.2 : 1.15) : iou;
}
static int font_rules(const GFont *f, int *interior, int kind[16], int kdx[16], int kdy[16]) {
    /* the fill: the colour that best explains the others (as its edges, shadow, outline), weighted
     * by how many pixels each has (a few odd pixels say little) */
    double bscore = -1; *interior = 0;
    for (int F = 1; F < 16; F++) {
        if (!(f->cnt[F] > 0)) continue;
        double sc = 0, n = 0;
        for (int c = 1; c < 16; c++) {
            if (c == F || !(f->cnt[c] > 0)) continue;
            double bi = 0;
            int ring = is_ring(f, F, c);
            for (int r = 0; r < NRULE; r++) {
                if (r == 16 && !ring) continue;
                double iou = rule_iou(f, F, c, r);
                if (iou > bi) bi = iou;
            }
            sc += bi * f->cnt[c]; n += f->cnt[c];
        }
        sc = n > 0 ? sc / n : 1;
        if (sc > bscore + 1e-9 || (fabs(sc - bscore) <= 1e-9 && f->cnt[F] > f->cnt[*interior])) { bscore = sc; *interior = F; }
    }
    int sig = *interior;
    for (int c = 1; c < 16; c++) {
        kind[c] = 0; kdx[c] = kdy[c] = 0;
        if (!(f->cnt[c] > 0) || c == *interior) continue;
        double best = 0.3; int br = -1;
        int ring = is_ring(f, *interior, c);
        for (int r = 0; r < NRULE; r++) {
            if (r == 16 && !ring) continue;
            double iou = rule_iou(f, *interior, c, r);
            if (iou > best) { best = iou; br = r; }
        }
        if (br == 16) kind[c] = 3;
        else if (br >= 17) { kind[c] = 4; kdx[c] = QD[br - 17][0]; kdy[c] = QD[br - 17][1]; }
        else if (br >= 0) { kind[c] = br < 8 ? 1 : 2; kdx[c] = GD[br & 7][0]; kdy[c] = GD[br & 7][1]; }
        sig = sig * 31 + (br + 2) * 17 + c;
    }
    return sig;
}

/* fonts with an outline often fill their letters with several colours (a gradient row by row): the
 * colours lying wholly inside the outline are all fill, drawn in HD with the colour of the same row
 * of the cell (fill[c] = 1) */
static void cell_fill(const u8 *idx, int W, int h, int *interior, int kind[16], int fill[16]) {
    #define IXc(j, i) ((j) >= 0 && (i) >= 0 && (j) < h && (i) < W ? idx[(j) * s_ixs + (i)] : 0)
    int cnt[16] = {0}, inside[16] = {0}, outline = 0;
    memset(fill, 0, 16 * sizeof(int));
    for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) {
        int c = IXc(j, i);
        if (!c) continue;
        cnt[c]++;
        if (IXc(j - 1, i) && IXc(j + 1, i) && IXc(j, i - 1) && IXc(j, i + 1)) inside[c]++;
    }
    for (int c = 1; c < 16; c++) if (cnt[c] && kind[c] == 3) outline = 1;
    if (*interior) fill[*interior] = 1;
    if (!outline) return;
    for (int c = 1; c < 16; c++)
        if (cnt[c] && kind[c] != 3 && inside[c] * 100 >= cnt[c] * 85) { fill[c] = 1; kind[c] = 0; }
    if (!*interior || !cnt[*interior]) for (int c = 1; c < 16; c++) if (fill[c] && cnt[c]) { *interior = c; break; }
    #undef IXc
}

/* the letter's own ink box: the box of everything, less what an outline or drop shadow adds */
static int ink_box(const u8 *idx, int W, int h, const int kind[16], const int kdx[16], const int kdy[16], int b[4]) {
    int x0 = 99, x1 = -1, y0 = 99, y1 = -1, used[16] = {0};
    for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) if (IX(j, i)) {
        used[IX(j, i)] = 1;
        if (i < x0) x0 = i; if (i > x1) x1 = i; if (j < y0) y0 = j; if (j > y1) y1 = j;
    }
    if (x1 < 0) return 0;
    int l = 0, r = 0, t = 0, bo = 0;
    for (int c = 1; c < 16; c++) {
        if (!used[c]) continue;
        if (kind[c] == 3) l = r = t = bo = 1;
        if (kind[c] == 2 || kind[c] == 4) { if (kdx[c] > 0) r = 1; if (kdx[c] < 0) l = 1; if (kdy[c] > 0) bo = 1; if (kdy[c] < 0) t = 1; }
    }
    if (x1 - x0 >= 2) { x0 += l; x1 -= r; }
    if (y1 - y0 >= 2) { y0 += t; y1 -= bo; }
    b[0] = x0; b[1] = y0; b[2] = x1; b[3] = y1;
    return 1;
}

/* a full-width Latin letter / digit / sign (the game's text is Shift-JIS: its names are mostly these)
 * as the ASCII one it stands for, which the HD font draws */
static unsigned latin(unsigned u) { return u >= 0xFF01 && u <= 0xFF5E ? u - 0xFEE0 : u; }
static int is_cjk(unsigned u) { return (u >= 0x3041 && u <= 0x30FA) || (u >= 0x4E00 && u <= 0x9FFF); }
static int is_tall_latin(unsigned u) { return u < 128 && u && strchr("ABDEFHIKLMNPRTUVWXYZbdfhklt14", (int)u); }
static int on_baseline_latin(unsigned u) { return u < 128 && u && (isalnum((int)u) && !strchr("gjpqyQ", (int)u)); }

/* size and baseline samples of one glyph */
static void font_learn_metrics(GFont *f, const u8 *idx, int W, int h, unsigned u) {
    u = latin(u);
    int interior, kind[16], kdx[16], kdy[16], b[4];
    float box[4];
    int fill[16];
    font_rules(f, &interior, kind, kdx, kdy);
    cell_fill(idx, W, h, &interior, kind, fill);
    if (!ink_box(idx, W, h, kind, kdx, kdy, b)) return;
    if (u < 128 && isdigit((int)u) && u != '1') push_sample(f->dc_s, &f->dc_n, (b[0] + b[2] + 1) * 0.5f);
    {   /* slant: the letter's pixels in its upper half against its lower half (an italic pixel font's
         * lean right going up; upright letters lean either way and even out over the font) */
        double xt = 0, yt = 0, nt = 0, xb = 0, yb = 0, nb = 0;
        float mid = (b[1] + b[3]) * 0.5f;
        for (int j = b[1]; j <= b[3]; j++) for (int i = b[0]; i <= b[2]; i++) {
            if (!IX(j, i) || !(kind[IX(j, i)] <= 1 || fill[IX(j, i)])) continue;
            if (j < mid) { xt += i; yt += j; nt++; } else if (j > mid) { xb += i; yb += j; nb++; }
        }
        if (nt > 0 && nb > 0 && b[3] - b[1] >= 4 && (u >= 128 || !strchr("1/\\7LJjf()<>,.'-", (int)u))) {
            double dy = yb / nb - yt / nt;
            if (dy > 1) {
                float sv = (float)((xt / nt - xb / nb) / dy);
                push_sample(f->sl_s, &f->sl_n, sv);
                if (u < 128 && isdigit((int)u)) push_sample(f->ds_s, &f->ds_n, sv);
            }
        }
    }
    {   /* stroke width: the median horizontal run of the letter's pixels (its stems' width) */
        int hr[64], vr[64], nh = 0, nv = 0;
        #define LET(j, i) ((j) >= 0 && (i) >= 0 && (j) < h && (i) < W && IX(j, i) && (kind[IX(j, i)] <= 1 || fill[IX(j, i)]))
        for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) if (LET(j, i) && !LET(j, i - 1)) { int k = i; while (LET(j, k)) k++; if (nh < 64) hr[nh++] = k - i; }
        for (int i = 0; i < W; i++) for (int j = 0; j < h; j++) if (LET(j, i) && !LET(j - 1, i)) { int k = j; while (LET(k, i)) k++; if (nv < 64) vr[nv++] = k - j; }
        #undef LET
        if (nh >= 2 && nv >= 2) {
            float fh[64], fv[64];
            for (int k = 0; k < nh; k++) fh[k] = (float)hr[k];
            for (int k = 0; k < nv; k++) fv[k] = (float)vr[k];
            float mh = medianf(fh, nh), mv = medianf(fv, nv);
            /* the upright strokes (stems) give a font's weight sideways, as hd_stem measures the HD
             * font's; the bars its weight up and down (a pixel font's bars are often thinner than its
             * stems: 2-pixel stems, 1-pixel bars) */
            push_sample(f->st_s, &f->st_n, mh);
            {   /* bars: the shorter upright runs (the long ones go down a stem) */
                float sv[64]; memcpy(sv, fv, sizeof(float) * (size_t)nv);
                for (int i = 1; i < nv; i++) { float v = sv[i]; int j = i; while (j > 0 && sv[j - 1] > v) { sv[j] = sv[j - 1]; j--; } sv[j] = v; }
                push_sample(f->br_s, &f->br_n, sv[nv / 4]);
            }
            (void)mv;
        }
    }
    int fnt = kanji_hd_box(u, box);
    if (!fnt) return;
    int t = fnt - 1;
    float ink_h = (float)(b[3] - b[1] + 1), gh = box[3] - box[1];
    if (ink_h < 4 || gh <= 0) return;
    int tall = t == 0 ? is_tall_latin(u) : (u >= 0x4E00 && u <= 0x9FFF);
    int any = t == 0 ? on_baseline_latin(u) : is_cjk(u);
    /* size: from letters of full height; until one is seen, capitals and digits (a lowercase letter's
     * height says little: the pixel fonts' x-height differs from the HD font's) */
    int sized = t == 0 ? (u < 128 && (isupper((int)u) || isdigit((int)u))) : any;
    if (tall || (sized && !f->em_tall[t])) {
        if (tall && !f->em_tall[t]) f->em_n[t] = 0;     /* better samples from now on */
        if (tall) f->em_tall[t] = 1;
        push_sample(f->em_s[t], &f->em_n[t], ink_h / gh);
    }
    if (any && f->em_n[t]) {
        float em = medianf(f->em_s[t], f->em_n[t]);
        push_sample(f->bl_s[t], &f->bl_n[t], (float)(b[3] + 1) + box[1] * em);
        /* width: letters of some width only (an 'i' or 'l' says little) */
        float lean = u < 128 && isdigit((int)u) ? f->dig_sl : f->slant;
        float hw = (box[2] - box[0]) * em, iw = (float)(b[2] - b[0] + 1) - lean * (b[3] - b[1]);   /* (an italic letter's lean is not its width) */
        if (t == 0 && u < 128 && isdigit((int)u) && u != '1' && box[2] > box[0]) push_sample(f->dw_s, &f->dw_n, iw / (box[2] - box[0]));
        /* (kept per em unit: the size published may be smaller than the one measured) */
        if (t == 0 && hw >= 3 && iw >= 4 && !strchr("iljIJ1fr", (int)u)) push_sample(f->wf_s, &f->wf_n, iw / (box[2] - box[0]));
    }
}

/* the HD letters' width against the HD font's own: every font within this (one look) */
#define WF_LO kanji_hd_min_width()
#define WF_HI 1.35f
/* publish the font's size / baseline / rules; 1 = they changed enough for the glyphs to be redrawn */
static int font_publish(GFont *f) {
    int interior, kind[16], kdx[16], kdy[16], changed = 0;
    int sig = font_rules(f, &interior, kind, kdx, kdy);
    if (sig != f->sig) { f->sig = sig; changed = 1; }
    /* rows an outline / drop shadow takes above and below the letters */
    int outline = 0, sh_dn = 0, sh_up = 0;
    for (int c = 1; c < 16; c++) {
        if (!(f->cnt[c] > 0) || c == interior) continue;
        outline |= kind[c] == 3;
        sh_dn |= (kind[c] == 2 || kind[c] == 4) && kdy[c] > 0;   /* (4: a right+down shadow) */
        sh_up |= (kind[c] == 2 || kind[c] == 4) && kdy[c] < 0;
    }
    /* an outline, a drop shadow below or a highlight above keeps its row inside the cell: a
     * descender's shadow ('g', 'y') is not cut off */
    int pad_t = outline || sh_up, pad_b = outline || sh_dn;
    float wf_unit = f->wf_n >= 3 ? medianf(f->wf_s, f->wf_n) : 0;   /* the game's width, cell px per em unit */
    for (int t = 0; t < 2; t++) {
        float em = f->em_n[t] ? medianf(f->em_s[t], f->em_n[t]) : 0;
        float bl = f->bl_n[t] ? medianf(f->bl_s[t], f->bl_n[t]) : 0;
        if (t == 0) f->gbase = bl;
        if (t == 0 && em > 0 && f->h > 0) {
            /* The letters
             * - fit their cell, ascenders ('d', 'l') and descenders ('g', 'y') whole (a size measured
             *   from the capitals of a pixel font can be too big for the HD font's long ascenders /
             *   descenders, which the cell then cuts off);
             * - are not squeezed narrower than the HD font's own proportions (WF_LO): a tall narrow
             *   pixel font gets shorter, rounder letters; a wide one keeps the game's width. */
            float asc, desc;
            kanji_hd_vext(&asc, &desc, f->nodesc);
            /* the rows the letters may use: inside the outline / shadow (for capitals / digits only,
             * never less than the game's own take: a pad guessed wrong must not shrink them) */
            float cap, nd;
            kanji_hd_vext(&cap, &nd, 1);
            float top = (float)pad_t, bot = (float)(f->h - pad_b);
            if (f->nodesc && bl > 0 && bl - cap * em < top) top = bl - cap * em;
            if (bl > 0 && bot < bl) bot = bl;
            float room = bot - top;
            if (asc - desc > 0 && room > 0 && em > room / (asc - desc)) em = room / (asc - desc);
            if (!f->nodesc && wf_unit > 0 && wf_unit / em < WF_LO) em = wf_unit / WF_LO;
            if (TRACE) rt_log("[ht] font %dx%d: rows %.1f..%.1f, asc %.2f desc %.2f -> em %.2f", f->w, f->h, top, bot, asc, desc, em);
            if (bl > 0) {   /* the baseline moved as little as needed for both to fit */
                if (bl - asc * em < top) bl = top + asc * em;
                if (bl - desc * em > bot) bl = bot + desc * em;
            }
        }
        if (em > 0 && (f->em[t] <= 0 || fabsf(em - f->em[t]) > 0.02f * f->em[t])) { f->em[t] = em; changed = 1; }
        if (f->bl_n[t] && (f->base[t] == 0 || fabsf(bl - f->base[t]) > 0.2f)) { f->base[t] = bl; changed = 1; }
    }
    if (wf_unit > 0 && f->em[0] > 0) {
        float wf = wf_unit / f->em[0];
        wf = wf < WF_LO ? WF_LO : wf > WF_HI ? WF_HI : wf;
        if (fabsf(wf - f->wfac) > 0.03f) { f->wfac = wf; changed = 1; }
    }
    if (f->st_n) {
        float st = medianf(f->st_s, f->st_n);
        if (fabsf(st - f->stroke) > 0.25f) { f->stroke = st; changed = 1; }
    }
    if (f->sl_n >= 5) {   /* an italic font: lean clearly over a pixel in the letter's height */
        float sl = medianf(f->sl_s, f->sl_n);
        sl = sl > 0.12f ? sl : 0;
        if (fabsf(sl - f->slant) > 0.04f) { f->slant = sl; changed = 1; }
    }
    if (f->ds_n >= 4) {
        float sl = medianf(f->ds_s, f->ds_n);
        sl = sl > 0.12f ? sl : 0;
        if (fabsf(sl - f->dig_sl) > 0.04f) { f->dig_sl = sl; changed = 1; }
    }
    if (f->dw_n >= 3) {
        float dw = medianf(f->dw_s, f->dw_n);
        if (fabsf(dw - f->dig_w) > 0.03f * dw) { f->dig_w = dw; changed = 1; }
    }
    if (f->dc_n >= 3) {
        float dc = medianf(f->dc_s, f->dc_n);
        if (fabsf(dc - f->dig_cx) > 0.2f) { f->dig_cx = dc; changed = 1; }
    }
    if (f->br_n) {
        float br = medianf(f->br_s, f->br_n);
        if (fabsf(br - f->bar) > 0.25f) { f->bar = br; changed = 1; }
    }
    if (changed) f->ver++;
    return changed;
}

/* stem width (cell pixels) of the HD Latin font at em cell pixels per em: its 'l', measured once per
 * family and weight at a large size (its coverage across a row) and scaled (a vector font's stems
 * scale with it). Measured at each size in whole eighths of a pixel, it stepped up and down with the
 * size: of two labels side by side the smaller could come out with the wider stem and be made less
 * bold ("Hex MP" against "ATTACK" on the Status screen, the other way round in another family) */
static float hd_stem(float em, int light) {
    enum { EM = 48, K = 4, W = 16, H = 64 };
    static float per_em[2]; static unsigned gen[2] = { ~0u, ~0u };
    light = light != 0;
    if (gen[light] != s_fam_gen) {
        u8 *c = (u8 *)calloc((size_t)W * K * H * K, 1);
        float w = 0;
        if (kanji_hd_draw('l', K, W, H, W * 0.5f, H * 0.75f, (float)EM, 1.0f, 99.0f, light, c)) {
            int y = (int)(H * 0.75f * K - EM * 0.3f * K), n = 0;
            for (int x = 0; x < W * K; x++) n += c[y * W * K + x];
            w = (float)n / 255.0f / K;
        }
        free(c);
        per_em[light] = w / EM; gen[light] = s_fam_gen;
    }
    return per_em[light] * em;
}
/* the stem the characters' strokes are thickened against (cell_draw: morph adds whole HD pixels to the
 * ink at least half covered): its 'l' drawn at that very size, the pixels at least half covered counted.
 * hd_stem's true width (for labels) is thinner by the antialiased edges: drawn against it the letters
 * came out an HD pixel bolder each way, the shadow under 'g' / 'y' past the cell's last row, and the 'm'
 * (narrowed to its cell, thickened less) thin among them (Noto, Inter: names, classes, dialogue) */
static float hd_stem_px(float em, int light) {
    static struct { float em; int light; unsigned gen; float w; } c8[8]; static int nxt;
    light = light != 0;
    for (int i = 0; i < 8; i++) if (c8[i].em == em && c8[i].light == light && c8[i].gen == s_fam_gen) return c8[i].w;
    enum { K = 8, W = 8, H = 24 };
    u8 *c = (u8 *)calloc((size_t)W * K * H * K, 1);
    float w = 0;
    if (kanji_hd_draw('l', K, W, H, W * 0.5f, H * 0.75f, em, 1.0f, 99.0f, light, c)) {
        int y = (int)(H * 0.75f * K - em * 0.3f * K), n = 0;
        for (int x = 0; x < W * K; x++) n += c[y * W * K + x] >= 128;
        w = (float)n / K;
    }
    free(c);
    int i = nxt++ & 7; c8[i].em = em; c8[i].light = light; c8[i].gen = s_fam_gen; c8[i].w = w;
    return w;
}

/* one glyph cell (W x h palette indices, idx[j * 24 + i]) drawn as an HD cell at K x into out
 * (one palette index per pixel, row stride ostride), with its font's size, baseline and colour rules.
 * 0 = not done (out untouched). */
/* how a cell's colours are drawn around a smooth letter: its font's rules, narrowed to this cell */
#define ROWC 32   /* rows of a cell with their own fill colour (cells are up to 24 high) */
typedef struct { int interior, kind[16], kdx[16], kdy[16], cnt[16], fill[16], rowc[ROWC], nfill, b[4]; } Rules;
static int cell_rules(GFont *f, const u8 *idx, int W, int h, Rules *r) {
    memset(r, 0, sizeof *r);
    for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) if (IX(j, i)) r->cnt[IX(j, i)]++;
    font_rules(f, &r->interior, r->kind, r->kdx, r->kdy);
    if (!r->interior || !r->cnt[r->interior]) {   /* a cell without the font's fill colour: its commonest colour */
        int m = 0;
        for (int c = 1; c < 16; c++) if (r->cnt[c] > r->cnt[m]) m = c;
        if (!m) return 0;
        if (r->interior != m) { r->kind[m] = 0; r->interior = m; }
    }
    /* a colour on one side of this character only (a slash's dark side: the font's outline colour,
     * or one the font's rules don't know, taken for a second fill colour): a shadow to that side
     * here, else the HD character comes out ringed, or striped, in it */
    for (int c = 1; c < 16; c++) {
        if (c == r->interior || !r->cnt[c] || (r->kind[c] != 3 && r->kind[c] != 0)) continue;
        int nring = 0, hit = 0;
        for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) {
            int v = IX(j, i);
            if (v == r->interior) continue;
            int near = 0;
            for (int dy = -1; dy <= 1 && !near; dy++) for (int dx = -1; dx <= 1; dx++) {
                int jj = j + dy, ii = i + dx;
                if (jj >= 0 && ii >= 0 && jj < h && ii < W && IX(jj, ii) == r->interior) { near = 1; break; }
            }
            if (near) { nring++; hit += v == c; }
        }
        if (r->kind[c] == 3 && (!nring || hit * 10 >= nring * 6)) continue;
        int best = -1, bn = 0;
        for (int d = 0; d < 8; d++) {
            int n = 0;
            for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) {
                if (IX(j, i) != c) continue;
                int jj = j - GD[d][1], ii = i - GD[d][0], j2 = j + GD[d][1], i2 = i + GD[d][0];
                int beyond = j2 >= 0 && i2 >= 0 && j2 < h && i2 < W && IX(j2, i2) == r->interior;   /* (a fill row between two of the fill's: no shadow) */
                if (jj >= 0 && ii >= 0 && jj < h && ii < W && IX(jj, ii) == r->interior && !beyond) n++;
            }
            if (n > bn) { bn = n; best = d; }
        }
        /* (a shadow runs along a side: a colour on a few pixels only, the light tips on top of a
         * name font's stems, "r" with two, is not one: drawn as one it put a bar down the stem) */
        if (best >= 0 && bn * 10 >= r->cnt[c] * 8 && r->cnt[c] * 3 >= r->cnt[r->interior]) { r->kind[c] = 2; r->kdx[c] = GD[best][0]; r->kdy[c] = GD[best][1]; }
    }
    /* a lit / dark side runs along a side too: the name font's dark dots on its stems' top left corners
     * ("l" has one, "u" three), taken by the font for a dark left side, drew a dark strip down every stem */
    for (int c = 1; c < 16; c++)
        if (r->kind[c] == 1 && r->cnt[c] && r->cnt[c] * 3 < r->cnt[r->interior]) r->kind[c] = 0;
    cell_fill(idx, W, h, &r->interior, r->kind, r->fill);
    for (int c = 1; c < 16; c++) r->nfill += r->fill[c] && r->cnt[c];
    /* the fill colour of each row: its commonest fill colour, counted on the pixels with fill either side
     * (a stroke's edge pixels are the game's smoothing colours). A row with no such pixel: one colour, it
     * (a font shaded row by row, the ORDER screen's blue figures: thin strokes); mixed colours, the
     * commonest of the cell's own fill colours (the ones inside a stroke somewhere: the damage figures'
     * gradient), none or a tie: the nearest row's. Counted on every pixel, the TURN banner's "2" came out
     * half grey (its diagonal's rows more grey edge than white; and rows past 16 took row 15's), its "7"
     * a grey band where the bar meets the stem, the "5" "6" striped grey where a stroke ends */
    int inner[16] = {0};
    {
        int nin_all = 0, nfill_all = 0;
        for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) {
            int c = IX(j, i);
            if (!c || !r->fill[c]) continue;
            nfill_all++;
            int a = i > 0 ? IX(j, i - 1) : 0, b2 = i < W - 1 ? IX(j, i + 1) : 0;
            if (a && r->fill[a] && b2 && r->fill[b2]) { inner[c] = 1; nin_all++; }
        }
        /* strokes two pixels wide (the damage figures): a pixel inside one here and there says nothing,
         * every fill colour is the cell's */
        if (nin_all * 4 < nfill_all) for (int c = 1; c < 16; c++) inner[c] = r->fill[c] != 0;
    }
    for (int j = 0; j < h && j < ROWC; j++) {
        int rc[16] = {0}, all[16] = {0}, nin = 0, nall = 0, m = 0;
        for (int i = 0; i < W; i++) {
            int c = IX(j, i);
            if (!c || !r->fill[c]) continue;
            all[c]++; nall++;
            int a = i > 0 ? IX(j, i - 1) : 0, b2 = i < W - 1 ? IX(j, i + 1) : 0;
            if (a && r->fill[a] && b2 && r->fill[b2]) { rc[c]++; nin++; }
        }
        if (!nin) {
            int nc = 0;
            for (int c = 1; c < 16; c++) nc += all[c] > 0;
            r->rowc[j] = 0;
            if (nall < 2) continue;
            if (nc == 1) { for (int c = 1; c < 16; c++) if (all[c]) r->rowc[j] = c; continue; }
            int best = 0, tie = 0;
            for (int c = 1; c < 16; c++) {
                if (!inner[c] || !all[c]) continue;
                if (!best || all[c] > all[best]) { best = c; tie = 0; } else if (all[c] == all[best]) tie = 1;
            }
            if (best && !tie) r->rowc[j] = best;
            continue;
        }
        for (int c = 1; c < 16; c++) if (rc[c] > rc[m] || (rc[c] && rc[c] == rc[m] && c == r->interior)) m = c;   /* (a tie: the fill's own) */
        r->rowc[j] = m;
    }
    for (int j = 0; j < h && j < ROWC; j++) if (!r->rowc[j]) {   /* rows without any: the nearest row's */
        for (int d = 1; d < h && !r->rowc[j]; d++) {
            if (j - d >= 0 && r->rowc[j - d]) r->rowc[j] = r->rowc[j - d];
            else if (j + d < h && j + d < ROWC && r->rowc[j + d]) r->rowc[j] = r->rowc[j + d];
        }
        if (!r->rowc[j]) r->rowc[j] = r->interior;
    }
    return ink_box(idx, W, h, r->kind, r->kdx, r->kdy, r->b);
}
/* coverage made bolder by rad HD pixels */
static u8 *embolden(u8 *cov, int PW, int PH, int rad) {
    if (rad < 1) return cov;
    u8 *d = (u8 *)malloc((size_t)PW * PH);
    for (int Y = 0; Y < PH; Y++) for (int X = 0; X < PW; X++) {
        int m = 0;
        for (int dy = -rad; dy <= rad && m < 255; dy++) for (int dx = -rad; dx <= rad; dx++) {
            if (dx * dx + dy * dy > rad * rad) continue;
            int xx = X + dx, yy = Y + dy;
            if (xx >= 0 && yy >= 0 && xx < PW && yy < PH && cov[yy * PW + xx] > m) m = cov[yy * PW + xx];
        }
        d[Y * PW + X] = (u8)m;
    }
    free(cov);
    return d;
}
/* coverage made bolder by rad HD pixels, a fraction too: the two whole radii either side blended (a
 * label's weight in whole HD pixels each side was a quarter of a game pixel off either way: two labels
 * side by side, one rounded up and one down, differed in weight) */
static u8 *embolden_f(u8 *cov, int PW, int PH, float rad) {
    if (rad <= 0.05f) return cov;
    int r0 = (int)rad; float fr = rad - (float)r0;
    if (fr < 0.05f) return embolden(cov, PW, PH, r0);
    u8 *c1 = (u8 *)malloc((size_t)PW * PH);
    memcpy(c1, cov, (size_t)PW * PH);
    u8 *a = embolden(cov, PW, PH, r0), *b = embolden(c1, PW, PH, r0 + 1);
    for (size_t i = 0; i < (size_t)PW * PH; i++) a[i] = (u8)(a[i] + (b[i] - a[i]) * fr + 0.5f);
    free(b);
    return a;
}
/* coverage made bolder (r > 0) or thinner (r < 0) by |rx| HD pixels on each side, and bolder by ry
 * above and below (a max / min over a row span, then a max over a column span) */
/* strokes thickened (xl / xr: pixels added on the left / right, yt / yb: above / below) or, with xl < 0,
 * thinned by -xl on both sides */
static u8 *morph(u8 *cov, int PW, int PH, int xl, int xr, int yt, int yb) {
    if (!xl && !xr && !yt && !yb) return cov;
    u8 *d = (u8 *)malloc((size_t)PW * PH);
    int thin = xl < 0, d0 = thin ? xl : -xr, d1 = thin ? -xl : xl;   /* a pixel takes the max (min) of X + d0 .. X + d1 */
    for (int Y = 0; Y < PH; Y++) for (int X = 0; X < PW; X++) {
        int m = cov[Y * PW + X];
        for (int dx = d0; dx <= d1; dx++) {
            int xx = X + dx, v = xx >= 0 && xx < PW ? cov[Y * PW + xx] : 0;
            if (!thin ? v > m : v < m) m = v;
        }
        d[Y * PW + X] = (u8)m;
    }
    if (yt > 0 || yb > 0) {
        u8 *e = (u8 *)malloc((size_t)PW * PH);
        for (int Y = 0; Y < PH; Y++) for (int X = 0; X < PW; X++) {
            int m = 0;
            for (int dy = -yb; dy <= yt; dy++) { int yy = Y + dy; if (yy >= 0 && yy < PH && d[yy * PW + X] > m) m = d[yy * PW + X]; }
            e[Y * PW + X] = (u8)m;
        }
        free(d); d = e;
    }
    free(cov);
    return d;
}
/* the cell's colours around the smooth letters in cov (PW x PH, K x the cell): fill (row by row for a
 * gradient), lit / dark edges, drop shadow, outline; 0 elsewhere (or keep = what out had) */
/* the outline ring's test, "a glyph pixel at (X+dx, Y+dy) for dx, dy in -K, -K+2 .. K within K of it",
 * from counts: per row, the glyph pixels at every other column summed (P[x + 2] = P[x] + glyph(x)), so a
 * row's span of every other column is one subtraction (a label redrawn at 8x tested 81 pixels for each
 * pixel round its letters: a frame's time, the phase banner's "Attack" stalled the picture a beat) */
typedef struct { int *P, PW, PH, K, hw[40]; } Ring;
static int ring_init(Ring *g, const u8 *cov, int PW, int PH, int K) {
    if (K > 39) return 0;
    g->P = (int *)malloc(sizeof(int) * (size_t)(PW + 2) * PH);
    if (!g->P) return 0;
    g->PW = PW; g->PH = PH; g->K = K;
    for (int Y = 0; Y < PH; Y++) {
        int *P = g->P + (size_t)Y * (PW + 2);
        P[0] = P[1] = 0;
        for (int x = 0; x < PW; x++) P[x + 2] = P[x] + (cov[(size_t)Y * PW + x] >= 128);
    }
    for (int i = 0; i <= K; i++) {   /* dy = -K + 2i: the widest dx of the same parity as K within the circle */
        int dy = -K + 2 * i, w = -1;
        for (int dx = -K; dx <= K; dx += 2) if (dx * dx + dy * dy <= K * K) { w = dx < 0 ? -dx : dx; break; }
        g->hw[i] = w;
    }
    return 1;
}
static int ring_hit(const Ring *g, int X, int Y) {
    for (int i = 0; i <= g->K; i++) {
        int yy = Y - g->K + 2 * i, w = g->hw[i];
        if (yy < 0 || yy >= g->PH || w < 0) continue;
        int a = X - w, b = X + w;                       /* every other column from a to b */
        if (a < 0) a += (1 - a) / 2 * 2;
        if (b >= g->PW) b -= (b - g->PW + 2) / 2 * 2;
        if (a > b) continue;
        const int *P = g->P + (size_t)yy * (g->PW + 2);
        if (P[b + 2] - P[a] > 0) return 1;
    }
    return 0;
}
static void cell_paint(const Rules *r, const u8 *cov, int PW, int PH, int K, u8 *out, int ostride, int keep) {
    #define G(X, Y) (((X) >= 0 && (Y) >= 0 && (X) < PW && (Y) < PH) && cov[(Y) * PW + (X)] >= 128)
    /* the colours of each kind, in index order (the first that applies wins, as it always has) */
    int kc[5][16], kn[5] = {0};
    for (int c = 1; c < 16; c++) if (r->cnt[c] && r->kind[c] >= 1 && r->kind[c] <= 4) kc[r->kind[c]][kn[r->kind[c]]++] = c;
    Ring ring; int ring_ok = kn[3] ? ring_init(&ring, cov, PW, PH, K) : 0;
    /* the quadrant shadow (kind 4): the fill cast along the diagonal, every move of up to one native pixel
     * each way within QW% of a native pixel of the diagonal. Cast as three copies (right, down and both)
     * a slanted stroke's right copy and down copy fell on its two sides: a '\\' (the leg of a 'k') had
     * two shadows, and the line of background between them read as a gap. Never past one native pixel:
     * the cell keeps room for that much (a longer shadow was cut flat at the cell's side) */
    static int qband = -1, qw = 80;
    if (qband < 0) {   /* debug: BRIG_HD_QSHADOW=0 the three copies; BRIG_HD_QSHADOW_W=<0..100> the band's width */
        const char *e = getenv("BRIG_HD_QSHADOW"); qband = e ? atoi(e) != 0 : 1;
        if ((e = getenv("BRIG_HD_QSHADOW_W"))) { qw = atoi(e); if (qw < 0) qw = 0; if (qw > 100) qw = 100; }
    }
    int Wd = (K * qw + 50) / 100, *sat = NULL;
    if (kn[4] && qband) {   /* (the glyph's summed area: sat[(y) * (PW + 1) + x] = its pixels above and left of x, y) */
        sat = (int *)calloc((size_t)(PW + 1) * (PH + 1), sizeof(int));
        for (int Y = 0; Y < PH; Y++) for (int X = 0, row = 0; X < PW; X++) {
            row += G(X, Y);
            sat[(size_t)(Y + 1) * (PW + 1) + X + 1] = sat[(size_t)Y * (PW + 1) + X + 1] + row;
        }
    }
    #define SA(x, y) sat[(size_t)(y) * (PW + 1) + (x)]
    for (int Y = 0; Y < PH; Y++) for (int X = 0; X < PW; X++) {
        int v = 0;
        if (G(X, Y)) {
            v = r->nfill > 1 ? r->rowc[(Y / K) < ROWC ? Y / K : ROWC - 1] : r->interior;
            /* lit / dark sides: half a native pixel (the smooth strokes are thinner than the cell's 2-pixel ones) */
            for (int i = 0; i < kn[1]; i++) { int c = kc[1][i]; if (!G(X - r->kdx[c] * K / 2, Y - r->kdy[c] * K / 2)) { v = c; break; } }
        } else {
            for (int i = 0; i < kn[2]; i++) { int c = kc[2][i]; if (G(X - r->kdx[c] * K, Y - r->kdy[c] * K)) { v = c; break; } }
            for (int i = 0; i < kn[4] && !v; i++) { int c = kc[4][i], sx = r->kdx[c], sy = r->kdy[c];
                if (!qband) {   /* (BRIG_HD_QSHADOW=0: the fill moved right, down and both by one native pixel) */
                    if (G(X - sx * K, Y) || G(X, Y - sy * K) || G(X - sx * K, Y - sy * K)) { v = c; break; }
                    continue;
                }
                /* any glyph in the native pixel's square behind (summed: most pixels have none) */
                int ax = sx > 0 ? X - K : X, ay = sy > 0 ? Y - K : Y, bx = ax + K + 1, by = ay + K + 1;
                if (ax < 0) ax = 0; if (ay < 0) ay = 0; if (bx > PW) bx = PW; if (by > PH) by = PH;
                if (ax >= bx || ay >= by || !(SA(bx, by) - SA(ax, by) - SA(bx, ay) + SA(ax, ay))) continue;
                int hit = 0;
                for (int dy = 0; dy <= K && !hit; dy++) for (int dx = dy > Wd ? dy - Wd : 0; dx <= K && dx <= dy + Wd && !hit; dx++)
                    if (dx | dy) hit = G(X - sx * dx, Y - sy * dy);
                if (hit) { v = c; break; }
            }
            if (!v && kn[3]) {   /* within one native pixel of the glyph (every ring colour asks the same) */
                int hit = 0;
                if (ring_ok) hit = ring_hit(&ring, X, Y);
                else for (int dy = -K; dy <= K && !hit; dy += 2) for (int dx = -K; dx <= K && !hit; dx += 2)
                    if (dx * dx + dy * dy <= K * K && G(X + dx, Y + dy)) hit = 1;
                if (hit) v = kc[3][0];
            }
        }
        if (v || !keep) out[(size_t)Y * ostride + X] = (u8)v;
    }
    if (ring_ok) free(ring.P);
    free(sat);
    #undef SA
    #undef G
}

/* BRIG_HD_AUDIT: the last character / label drawn, drawn again on a canvas P cells bigger each way:
 * the HD pixels its cell cuts off (s_aud_lost), and those of its own ink inside the room its outline /
 * shadow needs at the cell's sides (s_aud_ring: there the outline is cut off) */
static int s_aud_lost, s_aud_ring, s_aud_dlost, s_aud_dring, s_aud_side;   /* (d: the deepest, HD px; side: 1 L 2 R 4 T 8 B) */
#define AUD_P 3
static void rules_pads(const Rules *R, int K, int pad[4]) {   /* left, right, top, bottom (HD px) */
    pad[0] = pad[1] = pad[2] = pad[3] = 0;
    for (int c = 1; c < 16; c++) {
        if (!R->cnt[c]) continue;
        int dx = 0, dy = 0, all = R->kind[c] == 3;
        if (R->kind[c] == 2 || R->kind[c] == 4) { dx = R->kdx[c]; dy = R->kdy[c]; }
        if ((all || dx < 0) && pad[0] < (all ? 1 : -dx) * K) pad[0] = (all ? 1 : -dx) * K;
        if ((all || dx > 0) && pad[1] < (all ? 1 : dx) * K) pad[1] = (all ? 1 : dx) * K;
        if ((all || dy < 0) && pad[2] < (all ? 1 : -dy) * K) pad[2] = (all ? 1 : -dy) * K;
        if ((all || dy > 0) && pad[3] < (all ? 1 : dy) * K) pad[3] = (all ? 1 : dy) * K;
    }
}
static void audit_loss(const u8 *big, int PW, int PH, int K, const Rules *R) {
    int P = AUD_P * K, BW = PW + 2 * P, BH = PH + 2 * P, pad[4];
    rules_pads(R, K, pad);
    s_aud_lost = s_aud_ring = s_aud_dlost = s_aud_dring = s_aud_side = 0;
    for (int Y = 0; Y < BH; Y++) for (int X = 0; X < BW; X++) {
        if (big[(size_t)Y * BW + X] < 128) continue;
        int x = X - P, y = Y - P;
        if (x < 0 || y < 0 || x >= PW || y >= PH) {
            int d = x < 0 ? -x : x >= PW ? x - PW + 1 : 0, dy = y < 0 ? -y : y >= PH ? y - PH + 1 : 0;
            if (dy > d) d = dy;
            s_aud_lost++; if (d > s_aud_dlost) s_aud_dlost = d;
        } else {
            int d = 0;   /* how far into the room the outline / shadow needs */
            if (x < pad[0] && pad[0] - x > d) d = pad[0] - x;
            if (x >= PW - pad[1] && x - (PW - pad[1]) + 1 > d) d = x - (PW - pad[1]) + 1;
            if (y < pad[2] && pad[2] - y > d) d = pad[2] - y;
            if (y >= PH - pad[3] && y - (PH - pad[3]) + 1 > d) d = y - (PH - pad[3]) + 1;
            if (d * 4 >= K) s_aud_side |= (x < pad[0]) | (x >= PW - pad[1]) << 1 | (y < pad[2]) << 2 | (y >= PH - pad[3]) << 3;
            if (d) { s_aud_ring++; if (d > s_aud_dring) s_aud_dring = d; }
        }
    }
}
/* lay != NULL: the letter at its own width (the font's one ratio, no fit to the game's letter), its
 * pen origin and advance returned there (cell pixels), for laying a line out with the HD font's
 * advances; else the letter fills the game's letter */
typedef struct { float ox, adv; int gl, gr; } Lay;   /* gl, gr: the game's ink columns */
/* a row's characters set as one (fit_row): on = size x sy, width x sx, all moved dy HD px; each draw
 * leaves its ink box and the room its outline / shadow takes (HD px) */
static struct { int on; float sx, sy; int dy, x0, x1, y0, y1, padL, padR, padT, padB; } s_fit;
static int cell_draw(GFont *f, const u8 *idx, int W, int h, unsigned u, int K, u8 *out, int ostride, Lay *lay) {
    u = latin(u);
    Rules R;
    if (!cell_rules(f, idx, W, h, &R)) return 0;
    const int *b = R.b;
    float box[4];
    int fnt = kanji_hd_box(u, box);
    if (!fnt) return 0;
    int t = fnt - 1;
    float ink_h = (float)(b[3] - b[1] + 1), ink_w = (float)(b[2] - b[0] + 1);
    float em = f->em[t] > 0 ? f->em[t] : ink_h / (box[3] - box[1]);       /* nothing learnt yet: this glyph's own */
    float base = f->base[t] != 0 ? f->base[t] : (float)(b[3] + 1) + box[1] * em;
    int PW = W * K, PH = h * K;
    u8 *cov = (u8 *)malloc((size_t)PW * PH);
    /* width: each letter fills the game's letter (the game sets its letters at its own advances: a
     * letter narrower or wider than the game's leaves uneven gaps or runs into the next one), and its
     * strokes are then brought to one weight for the whole font (a letter squeezed to the game's
     * width has thinner stems, one stretched thicker): stems made as thick as the game's (at least
     * the HD font's own), sideways for what the width changed, up and down for the bars */
    float wfac = 1.0f, cx = b[0] + ink_w * 0.5f;
    /* figures are set in columns: every digit on the font's one centre (a pixel 7 drawn a pixel off
     * its cell's middle is not moved over with it: "6 76") */
    if (t == 0 && u < 128 && isdigit((int)u) && f->dig_cx > 0) cx = f->dig_cx;
    int digit = t == 0 && u < 128 && isdigit((int)u);
    float lean = t != 0 ? 0 : digit ? f->dig_sl : f->slant;
    float ink_wu = ink_w - lean * (b[3] - b[1]);   /* upright width of the game's letter */
    if (t == 0 && lay) {
        wfac = f->wfac > 0 ? f->wfac : 1.0f;
        /* figures at the game's own figure width (wider or narrower than its letters: the status
         * screen's 676 spaced out in its slots) */
        if (digit && f->dig_w > 0 && em > 0) wfac = f->dig_w / em;
        float lw = (box[2] - box[0]) * em * wfac, room = W - 1.5f;   /* (a wide 'W' narrowed to fit its cell) */
        if (lw > room && lw > 0) wfac *= room / lw;
        float l = cx - (box[2] - box[0]) * em * wfac * 0.5f, r = cx + (box[2] - box[0]) * em * wfac * 0.5f;
        if (l < 0.5f) cx += 0.5f - l;                                /* inside the cell */
        else if (r > W - 1.5f && l - (r - (W - 1.5f)) >= 0.5f) cx -= r - (W - 1.5f);
        lay->ox = cx - (box[0] + box[2]) * 0.5f * em * wfac;
        lay->adv = kanji_hd_adv(u) * em * wfac;
        lay->gl = b[0]; lay->gr = b[2];
    } else if (t == 0) {
        float hw = (box[2] - box[0]) * em;
        wfac = hw > 0 ? ink_wu / hw : (f->wfac > 0 ? f->wfac : 1.0f);
        if (digit && f->dig_w > 0 && em > 0) wfac = f->dig_w / em;   /* (one width for all the figures) */
        if (wfac < 0.6f) wfac = 0.6f;
        if (wfac > 1.6f) wfac = 1.6f;
        if (u == '/' && box[3] > box[1] && hw > 0) {
            /* a slash takes the game's slash's box, both ways: its slope is the pixel font's (a
             * flat 5-pixel one between figures, where the HD font's stands tall and thin: a dark
             * hairline with gaps either side) */
            em = ink_h / (box[3] - box[1]);
            base = (float)(b[3] + 1) + box[1] * em;
            /* (its middle line across the game's: the HD stroke is thicker than the game's 1 pixel) */
            float sw = hd_stem_px(em, f->stroke > 0 && f->stroke < 1.5f) * 1.3f;
            wfac = (ink_w - 1 + sw) / ((box[2] - box[0]) * em);
            if (wfac > 4) wfac = 4;
        }
    } else if (lay) return 0;
    if (u == 0x2605 && em > 0) {
        /* the star in front of a starred monster's name (stars.c): as tall as the capitals and centred
         * on them, as a mark beside a name sits (the HD font's own star is small and on the baseline) */
        /* (on the Latin font's line, the capitals' it stands by: the star is the fallback font's - the
         * Latin font has none - whose size and baseline, learnt from the game's small star, put the HD
         * star two thirds of the capitals' height, on the baseline) */
        if (f->em[0] > 0 && f->base[0] != 0) { em = f->em[0]; base = f->base[0]; }
        float hb[4], sb[4];
        if (kanji_hd_box('H', hb) && kanji_hd_box(u, sb) && sb[3] > sb[1] && hb[3] > 0) {
            float cap = hb[3] * em, es = cap * 0.95f / (sb[3] - sb[1]);
            base = base - cap * 0.5f + (sb[1] + sb[3]) * 0.5f * es;
            em = es; wfac = 1.0f;
            if (lay) {
                lay->ox = cx - (sb[0] + sb[2]) * 0.5f * em;
                lay->adv = kanji_hd_adv(u) * em;
            }
        }
    }
    int light = t == 0 && f->stroke > 0 && f->stroke < 1.5f;   /* a thin font: the regular weight */
    /* a character drawn in its cell (no line layout) stays whole inside it, its outline / shadow too:
     * the game draws each cell as its own sprite, so ink past the cell's side is cut off (the damage
     * figures' lean took the top left of a 7 past its cell, their round figures' tops and bottoms the
     * outline). A row of figures is fitted as one (fit_row: one size, width and baseline for all) */
    int padL = 0, padR = 0, padT = 0, padB = 0;
    for (int c = 1; c < 16; c++) {
        if (!R.cnt[c]) continue;
        if (R.kind[c] == 3) { if (padL < K) padL = K; if (padR < K) padR = K; if (padT < K) padT = K; if (padB < K) padB = K; }
        if (R.kind[c] == 2 || R.kind[c] == 4) {
            if (R.kdx[c] > 0 && padR < R.kdx[c] * K) padR = R.kdx[c] * K;
            if (R.kdx[c] < 0 && padL < -R.kdx[c] * K) padL = -R.kdx[c] * K;
            if (R.kdy[c] > 0 && padB < R.kdy[c] * K) padB = R.kdy[c] * K;
            if (R.kdy[c] < 0 && padT < -R.kdy[c] * K) padT = -R.kdy[c] * K;
        }
    }
    int fit = s_fit.on && !lay && t == 0;
    if (fit) { em *= s_fit.sy; wfac *= s_fit.sx; }
    int mxl = 0, mxr = 0, myt = 0, myb = 0, ash = 0, adv = 0;   /* (the final draw's thickening on each side and move, for the audit) */
    /* a character drawn in its cell is drawn on a canvas MP cells bigger each way: measured whole (not
     * as its cell cuts it: a row fitted to the cut figures still lost the outline of a 2, 3, 5, 7), then
     * moved in and cut to its cell */
    enum { MP = 3 };
    int incell = !lay && t == 0, CW = incell ? W + 2 * MP : W, CH = incell ? h + 2 * MP : h, CPW = CW * K, CPH = CH * K, M = incell ? MP * K : 0;
    for (int pass = 0; pass < 2; pass++) {
        free(cov); cov = (u8 *)calloc((size_t)CPW * CPH, 1);
        kanji_hd_set_slant(lean, base + (incell ? MP : 0) - 0.36f * em);   /* (about the letters' middle: their centre stays) */
        int drew = kanji_hd_draw(u, K, CW, CH, cx + (incell ? MP : 0), base + (incell ? MP : 0), em, wfac, 1e9f, light, cov);
        kanji_hd_set_slant(0, 0);
        if (!drew) { free(cov); return 0; }
        if (t == 0) {
            float stem = hd_stem_px(em, light), want = f->stroke > stem ? f->stroke : stem;
            if (want > stem + 0.6f) want = stem + 0.6f;   /* (bolder closes the counters of small letters: a 6 like an 8) */
            if (!light && em < 12) want = stem;   /* a heavy font is drawn in the HD bold, already its weight: made bolder
                                        * still, small letters / digits fill in (the game's 2-pixel stems in a 5-pixel digit).
                                        * Big letters take the game's weight (the castle name's 3-pixel stems in a 15-row
                                        * cell came out at the HD bold's 1.9: thin, and narrow once squeezed back) */
            /* up and down to the game's bars (not its stems: 1-pixel bars thickened to 2 close the
             * counters of a 6, 8, 9) */
            float bar = f->bar > 0 ? f->bar : f->stroke, wantb = bar > stem ? bar : stem;
            if (wantb > want) wantb = want;
            float ry = (wantb - stem) * 0.5f, rx = (want - stem * wfac) * 0.5f;
            /* a row narrowed to fit its cells: the figures squeezed whole, their stems narrowed with
             * them (thickened back to the font's weight, the counters of a 0, 4, 6, 8, 9 closed up) */
            if (fit && s_fit.sx < 1) rx = (want - stem * wfac / s_fit.sx) * 0.5f * s_fit.sx;
            /* a wide letter narrowed to fit its cell ('W', 'M', 'm', 'w' in the 8-pixel cells): squeezed
             * whole too. Thickened back to the font's weight, its strokes crowded the narrow cell: a 'W'
             * much bolder than the letters around it */
            if (lay && f->wfac > 0 && wfac < f->wfac * 0.99f) rx = (want - stem * f->wfac) * 0.5f * (wfac / f->wfac);
            /* the pixels added, both sides together, rounded up: a stroke is never thinner than the weight
             * wanted (the game's 1-pixel strokes: rounded to the nearest pixel on each side, a stroke came
             * out up to a pixel short of one native pixel, and the game's shadow, cast one native pixel
             * off, left a line of the background between a stroke and its shadow). The odd pixel goes
             * right / below (the side the shadows fall) */
            int tx = rx > 0 ? (int)ceilf(2 * rx * K - 0.05f) : 0, ty = ry > 0 ? (int)ceilf(2 * ry * K - 0.05f) : 0;
            if (rx < 0) mxl = mxr = -(int)lrintf(-rx * K);   /* (thinned: as before) */
            else { mxl = tx / 2; mxr = tx - mxl; }
            myt = ty / 2; myb = ty - myt;
            cov = morph(cov, CPW, CPH, mxl, rx < 0 ? 0 : mxr, myt, myb);
        }
        if (!incell) break;
        int x0 = 1 << 30, x1 = -(1 << 30), y0 = 1 << 30, y1 = -(1 << 30);   /* (cell pixels: may lie outside it) */
        for (int Y = 0; Y < CPH; Y++) for (int X = 0; X < CPW; X++) if (cov[(size_t)Y * CPW + X] >= 128) {
            int x = X - M, y = Y - M;
            if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
        }
        int sh = 0, dv = 0;
        if (x1 >= x0) {
            if (s_fit.on) {   /* (measured for fit_row) */
                s_fit.x0 = x0; s_fit.x1 = x1; s_fit.y0 = y0; s_fit.y1 = y1;
                s_fit.padL = padL; s_fit.padR = padR; s_fit.padT = padT; s_fit.padB = padB;
            }
            int need = x1 - x0 + 1, room = PW - padL - padR;
            if (!fit && need > room && room > 0 && pass == 0) { wfac *= (float)room / need; continue; }   /* narrowed to fit */
            sh = x0 < padL ? padL - x0 : x1 > PW - 1 - padR ? PW - 1 - padR - x1 : 0;
            dv = fit ? s_fit.dy : 0;   /* (a row: its one baseline, moved as one) */
        }
        ash = sh; adv = dv;
        u8 *m = (u8 *)calloc((size_t)PW * PH, 1);   /* moved in, cut to the cell */
        for (int Y = 0; Y < PH; Y++) for (int X = 0; X < PW; X++) {
            int xs = X - sh + M, ys = Y - dv + M;
            if (xs >= 0 && ys >= 0 && xs < CPW && ys < CPH) m[(size_t)Y * PW + X] = cov[(size_t)ys * CPW + xs];
        }
        free(cov); cov = m;
        break;
    }
    if (AUDIT) {
        int P = AUD_P, BW = (W + 2 * P) * K, BH = (h + 2 * P) * K;
        u8 *big = (u8 *)calloc((size_t)BW * BH, 1);
        kanji_hd_set_slant(lean, base + P - 0.36f * em);
        kanji_hd_draw(u, K, W + 2 * P, h + 2 * P, cx + P, base + P, em, wfac, 1e9f, light, big);
        kanji_hd_set_slant(0, 0);
        if (t == 0) big = morph(big, BW, BH, mxl, mxl < 0 ? 0 : mxr, myt, myb);
        if (ash || adv) {
            u8 *m = (u8 *)calloc((size_t)BW * BH, 1);
            for (int Y = 0; Y < BH; Y++) for (int X = 0; X < BW; X++) {
                int xs = X - ash, ys = Y - adv;
                if (xs >= 0 && ys >= 0 && xs < BW && ys < BH) m[(size_t)Y * BW + X] = big[(size_t)ys * BW + xs];
            }
            free(big); big = m;
        }
        audit_loss(big, PW, PH, K, &R);
        free(big);
    }
    cell_paint(&R, cov, PW, PH, K, out, ostride, 0);
    free(cov);
    return 1;
}

/* a label drawn in a picture (a word or two in a small font, maybe on a box): the text laid out as a
 * whole across the original text's ink box (same height and width), coloured by the rules learnt
 * from the label itself. idx: W x h, stride W, background colours already 0. */
/* text in em units: pen positions and boxes of its characters, its ink extent; 0 = no ink */
typedef struct { int n, has[64]; float px[64], bx[64][4], x0, x1, y0, y1; } Run;
static int run_measure(const char *text, int len, Run *r) {
    float pen = 0;
    r->n = len > 64 ? 64 : len; r->x0 = r->y0 = 1e9f; r->x1 = r->y1 = -1e9f;
    for (int k = 0; k < r->n; k++) {
        unsigned u = (unsigned char)text[k];
        r->px[k] = pen; r->has[k] = u > ' ' && kanji_hd_box(u, r->bx[k]);
        if (r->has[k]) {
            if (pen + r->bx[k][0] < r->x0) r->x0 = pen + r->bx[k][0];
            if (pen + r->bx[k][2] > r->x1) r->x1 = pen + r->bx[k][2];
            if (r->bx[k][1] < r->y0) r->y0 = r->bx[k][1];
            if (r->bx[k][3] > r->y1) r->y1 = r->bx[k][3];
        }
        pen += kanji_hd_adv(u);
    }
    return r->x1 > r->x0 && r->y1 > r->y0;
}
/* a label's text: '|' splits it into parts the game may draw as separate sprites ("Hex|MP"); each
 * part is laid out over its own ink in the picture (the gaps between the original's ink columns), so
 * no letter spills into the neighbouring sprite */
/* a row of labels in one picture is set in one font: its size, baseline, width and weight (gsy 0: none) */
typedef struct { float sy, base, w, stroke, slant, dx, red; } LGroup;   /* dx: the text moved right (cell px); red: how far a label may be spaced out to the game's width (its share of it; 0: not) */
/* a label's own letters: their size and baseline (the HD letters as tall as the game's ink), weight and
 * slant, and their width against their height (wr, may be NULL). 0 = nothing to measure */
static int label_size(const GFont *f, const Rules *R, const char *text, int plain, float *sy_, float *base_, float *stroke_, float *slant_, float *wr) {
    char one[64]; int n = 0;
    for (const char *c = text; *c && n < 63; c++) if (*c != '|') one[n++] = *c;
    one[n] = 0;
    Run r;
    if (!run_measure(one, n, &r) || r.y1 <= r.y0) return 0;
    const int *b = R->b;
    float ink_h = (float)(b[3] - b[1] + 1), sy = ink_h / (r.y1 - r.y0);
    float base = (float)(b[3] + 1) + r.y0 * sy;
    float stroke = f->stroke, slant = f->slant;
    if (stroke > 0 && !plain) {   /* the weight added below, inside the game's ink height too (it grew into the outline rows) */
        /* (as much as label_draw adds: from the letters' width, sx. Reserved from their height, more
         * than was added: "ATTACK" in BG Fantasy stood 16 px for the game's 18) */
        float iw = (float)(b[2] - b[0] + 1) - slant * ink_h, sx = r.x1 > r.x0 ? iw / (r.x1 - r.x0) : sy;
        if (sx < sy * 0.6f) sx = sy * 0.6f;
        if (sx > sy * 1.6f) sx = sy * 1.6f;
        float rr = (stroke - hd_stem(sx, stroke < 1.5f)) * 0.5f;
        if (rr > 0.5f) rr = 0.5f;
        if (rr > 0 && ink_h > 4 * rr) { sy = (ink_h - 2 * rr) / (r.y1 - r.y0); base = (float)(b[3] + 1) - rr + r.y0 * sy; }
    }
    *sy_ = sy; *base_ = base; *stroke_ = stroke; *slant_ = slant;
    if (wr) {
        float ink_w = (float)(b[2] - b[0] + 1) - slant * ink_h;
        *wr = r.x1 > r.x0 ? ink_w / (r.x1 - r.x0) / sy : 1.0f;
        if (*wr < 0.6f) *wr = 0.6f;
        if (*wr > 1.6f) *wr = 1.6f;
    }
    return 1;
}
static int label_draw(GFont *f, const u8 *idx, int W, int h, const char *text, int K, u8 *out, int ostride, int plain, const LGroup *G) {
    int save = s_ixs; s_ixs = W;
    Rules R;
    int ok = cell_rules(f, idx, W, h, &R);
    s_ixs = save;
    if (!ok) return 0;
    const int *b = R.b;
    const char *part[8]; int plen[8], np = 0;
    for (const char *p = text; np < 8;) {
        const char *q = strchr(p, '|');
        part[np] = p; plen[np] = q ? (int)(q - p) : (int)strlen(p); np++;
        if (!q) break;
        p = q + 1;
    }
    /* the parts' ink columns: the np - 1 widest gaps of empty columns inside the ink box */
    /* (a column per texel of the label: 64 were too few, "LEADER|STOCK|PARTY" is 91 wide; the gaps
     * past 64 were read beyond the array, and "PARTY" stood where the stack's leftovers put it) */
    int col[256] = {0}, px0[8], px1[8];
    if (W > 256) return 0;
    for (int i = b[0]; i <= b[2]; i++) for (int j = 0; j < h; j++) if (idx[j * W + i] && R.kind[idx[j * W + i]] <= 1) col[i] = 1;
    /* where each split should fall: the parts' share of the whole text's advance */
    float adv_all = 0, adv_to[8];
    for (int k = 0; k < np; k++) {
        for (int c = 0; c < plen[k]; c++) adv_all += kanji_hd_adv((unsigned char)part[k][c]);
        adv_to[k] = adv_all;
    }
    int cut[8], nc = 0;
    for (int k = 0; k < np - 1; k++) {
        int best = -1; float bd = 1e9f;
        float want = b[0] + (adv_all > 0 ? adv_to[k] / adv_all : 0.5f) * (b[2] - b[0] + 1);
        for (int i = b[0] + 1; i < b[2]; i++) if (!col[i] && col[i - 1]) {
            int e = i; while (e < b[2] && !col[e]) e++;
            int used = 0; for (int c = 0; c < nc; c++) used |= cut[c] == i;
            float d = fabsf((i + e) * 0.5f - want) - (e - i);   /* near where it should be; wider gaps first */
            if (!used && d < bd) { bd = d; best = i; }
        }
        if (best < 0) {   /* no such gap: one part, the text without its '|' */
            static char one[64]; int n = 0;
            for (const char *c = text; *c && n < 63; c++) if (*c != '|') one[n++] = *c;
            one[n] = 0; part[0] = one; plen[0] = n; np = 1; nc = 0; break;
        }
        cut[nc++] = best;
    }
    for (int i = 1; i < nc; i++) { int v = cut[i], j = i; while (j > 0 && cut[j - 1] > v) { cut[j] = cut[j - 1]; j--; } cut[j] = v; }
    px0[0] = b[0];
    for (int k = 0; k < nc; k++) {
        int e = cut[k]; px1[k] = e - 1; while (e <= b[2] && !col[e]) e++; px0[k + 1] = e;
    }
    px1[np - 1] = b[2];
    /* one letter height for all parts (the ink box's), each part across its own width */
    float ink_h = (float)(b[3] - b[1] + 1), sy, base, stroke, slant;
    if (!label_size(f, &R, text, plain, &sy, &base, &stroke, &slant, NULL)) return 0;
    if (G && G->sy > 0) { sy = G->sy; base = G->base; stroke = G->stroke; slant = G->slant; }
    int PW = W * K, PH = h * K, light = !plain && stroke > 0 && stroke < 1.5f, drawn = 0;
    /* drawn on a canvas AP cells bigger each way, measured whole after its weight, then cut to the
     * picture: the label's first and last letters stay inside its outline / shadow (laid over the
     * game's ink columns and made bolder, the round sides of "Decide", "OK", "Mp." went into it) */
    int AP = AUD_P, ABW = (W + 2 * AP) * K, ABH = (h + 2 * AP) * K, M = AP * K, pad[4];
    rules_pads(&R, K, pad);
    /* the weight added: up to the game's stroke from the HD stems' width as drawn, which goes with the
     * letters' width (sx), not their height (a narrow family stretched to the game's width came out
     * bolder than the game, a wide one squeezed lighter) */
    float rad = 0;
    u8 *big = (u8 *)calloc((size_t)ABW * ABH, 1);
    for (int p = 0; p < np; p++) {
        Run r;
        if (!run_measure(part[p], plen[p], &r)) continue;
        float ink_w = (float)(px1[p] - px0[p] + 1) - slant * ink_h, sx = ink_w / (r.x1 - r.x0);
        if (G && G->sy > 0) {   /* the row's width, narrowed only where the label's room is shorter */
            float gx = sy * G->w;
            sx = gx < (ink_w + 1.0f) / (r.x1 - r.x0) ? gx : (ink_w + 1.0f) / (r.x1 - r.x0);
        }
        if (sx < sy * 0.6f) sx = sy * 0.6f;
        if (sx > sy * 1.6f) sx = sy * 1.6f;
        /* a label narrower than the game's at the row's width (its letters narrower in the HD font than
         * the row's others: "Status" 28.4 px for the game's 30) keeps the row's letters and is spaced out
         * to the game's width, as wide as its height allows (a row set lower than the game's, Str. Int.
         * Cost., keeps its proportions: not spread) */
        float trk = 0;
        if (G && G->sy > 0 && G->red > 0 && r.n > 1) {   /* (not a label set in another font: red 0) */
            float hr = G->red < 1 ? G->red : 1, have = (r.x1 - r.x0) * sx;
            float want = ink_w * hr;
            if (want - have > 0.5f) trk = (want - have) / (float)(r.n - 1);
            if (trk > 0.6f) trk = 0.6f;
        }
        /* the room: the outline's inner edge on the label's outer sides (between parts, their gap) */
        int lo = p == 0 ? pad[0] : -M, hi = p == np - 1 ? PW - 1 - pad[1] : PW - 1 + M;
        u8 *pc = NULL; int sh = 0;
        for (int it = 0; it < 6; it++) {
            float x0 = px0[p] + (ink_w - (r.x1 - r.x0) * sx - trk * (float)(r.n - 1)) * 0.5f + (G ? G->dx : 0);   /* centred if the width was clamped */
            rad = stroke > 0 && !plain ? (stroke - hd_stem(sx, light)) * 0.5f * K : 0;
            if (rad > K / 2) rad = K / 2;
            free(pc); pc = (u8 *)calloc((size_t)ABW * ABH, 1);
            int dr = 0;
            for (int k = 0; k < r.n; k++) {
                if (!r.has[k]) continue;
                float cx = x0 + (r.px[k] + (r.bx[k][0] + r.bx[k][2]) * 0.5f - r.x0) * sx + trk * (float)k;
                kanji_hd_set_slant(slant, base + AP - 0.36f * sy);
                dr |= kanji_hd_draw_max((unsigned char)part[p][k], K, W + 2 * AP, h + 2 * AP, cx + AP, base + AP, sy, sx / sy, 1e9f, light, pc);
                kanji_hd_set_slant(0, 0);
            }
            if (!dr) break;
            drawn = 1;
            pc = embolden_f(pc, ABW, ABH, rad);
            int x0p = 1 << 30, x1p = -(1 << 30);
            for (int Y = 0; Y < ABH; Y++) for (int X = 0; X < ABW; X++) if (pc[(size_t)Y * ABW + X] >= 128) {
                if (X - M < x0p) x0p = X - M;
                if (X - M > x1p) x1p = X - M;
            }
            if (x1p < x0p) break;
            int need = x1p - x0p + 1, room = hi - lo + 1;
            /* narrowed till it fits (the weight added does not narrow with it) */
            if (need > room && room > 2 * rad && it < 5) { float q = (room - 2 * rad) / (need - 2 * rad) * 0.995f; sx *= q; trk *= q; continue; }
            sh = x0p < lo ? lo - x0p : x1p > hi ? hi - x1p : 0;
            break;
        }
        if (pc) for (int Y = 0; Y < ABH; Y++) for (int X = 0; X < ABW; X++) {   /* moved in, laid on the others */
            int xs = X - sh;
            if (xs < 0 || xs >= ABW) continue;
            u8 v = pc[(size_t)Y * ABW + xs];
            if (v > big[(size_t)Y * ABW + X]) big[(size_t)Y * ABW + X] = v;
        }
        free(pc);
    }
    if (!drawn) { free(big); return 0; }
    if (AUDIT) audit_loss(big, PW, PH, K, &R);
    u8 *cov = (u8 *)malloc((size_t)PW * PH);
    for (int Y = 0; Y < PH; Y++) memcpy(cov + (size_t)Y * PW, big + (size_t)(Y + M) * ABW + M, (size_t)PW);
    free(big);
    cell_paint(&R, cov, PW, PH, K, out, ostride, 1);
    free(cov);
    return 1;
}
#undef IX
#undef IN

/* ------------------------------------------------------------------ font images */
/* font sheets the game draws text from directly (a grid of characters in ASCII order) */
/* (vx, vy: where the game puts it in VRAM, to find it again in a state saved by an older build) */
static const struct { u64 img; int w, h, cw, ch, cols, rows, first, vx, vy; } FONT_SHEETS[] = {
    { 0xef5fa44ec097145aull, 64, 88, 8, 12, 32, 3, 0x21, 960, 256 },   /* STAY.BIN: names, numbers, menu text (8x12 cells) */
};
/* rows of characters inside a picture sheet (UI art with a small font in a corner): each character
 * is drawn as its own sprite, so a sprite inside the row is drawn from the row redrawn */
static const struct { u64 img; int w, h, x, y, cw, ch; const char *chars; int vx, vy; } FONT_ROWS[] = {
    { 0xfea4ed34494f51c2ull, 128, 256, 256, 144, 8, 8, "0123456789ABCDEF/          ?", 896, 0 },   /* STAY.BIN UI: battle panel numbers,
                                                     * and the "?" of "???" (HP / MP over 999); the cells between are symbols (blank: kept) */
    { 0xfea4ed34494f51c2ull, 128, 256, 256, 177, 8, 6, "0123456789", 896, 0 },          /* STAY.BIN UI: the level's small figures (5x6) */
    { 0xfea4ed34494f51c2ull, 128, 256, 256, 186, 8, 13, "0123456789", 896, 0 },         /* STAY.BIN UI: the battle's damage / healing figures
                                                                                         * (italic, shaded; drawn in a red or other palette) */
};
/* labels drawn in the STAY.BIN UI sheet: the rect (texels of the sheet) and what it says. The game draws
 * a label, or part of one, as a sprite; a sprite inside a rect is drawn from the label redrawn. */
#define UI_IMG 0xfea4ed34494f51c2ull
/* plaque: on a patterned plate (no one border colour): every colour common on its border is background.
 * row, rowy: the label goes with figures from FONT_ROWS[row - 1] the game draws beside it, their cell's
 * top at rowy in the label: set in their font, one line ("LV." and the level, not two sizes and weights);
 * row < 0: the figures are from FONT_SHEETS[-row - 1] */
/* the pictures labels are drawn in: a whole upload (the STAY.BIN UI sheet), or a part of a bigger one
 * at its place in VRAM (part: the strategy map's texture page carries the phase banners' words below
 * map tiles that change with the map, so only the words' rows are hashed) */
static const struct { u64 img; int vx, vy, w, h, part, d8; } LIMGS[] = {
    { UI_IMG, 896, 0, 128, 256, 0 },
    { 0x2eccb9ce4a32648bull, 512, 217, 64, 19, 1 },   /* "ORGANIZE PHASE" "ATTACK PHASE": italic, 19 px, right+down shadow */
    { 0x2b5dd4059a8ed9cfull, 896, 256, 61, 56, 0 },   /* the intro's "E3 STAFF" screen: its words (VECS) */
    { 0x9a3882c4fcb3c4d6ull, 768, 0, 112, 88, 0, 1 },   /* the title's 8-bit pieces: "(c)E3 Staff" on its strip of sky (VECS) */
};
#define NLIMG ((int)(sizeof LIMGS / sizeof LIMGS[0]))
/* size_of: the label set at another's size and weight, on its baseline (the turn banner's figures: at the
 * size of "TURN", one line; each fitted to its own ink, the game's tall old-style 6 and 8 came out taller
 * and narrower than the word) */
static const struct { const char *text; int x, y, w, h, plaque, row, rowy, dx, im; const char *size_of; } LABELS[] = {
    { "LEADER|STOCK|PARTY", 344, 40, 91, 8 }, { "Ranking", 336, 64, 33, 8 }, { "ATTACK", 296, 72, 32, 8 },
    { "END|ACT", 256, 80, 34, 8 }, { "MAGIC", 296, 80, 28, 8 },
    /* (not the strategy map flag's "Attack" (424,88) and "Organize" (424,104), 46x12: carved into their
     * shaded plate, letters and plate one picture - redrawn, each its own size, on a plain plate, the
     * words written over it; the user: the game's pixels as they are) */
    { "OK", 440, 120, 13, 8 }, { "Cancel", 456, 120, 29, 8 }, { "End", 488, 120, 16, 8 }, { "ZOMBIE!", 416, 136, 35, 8 },
    { "Mana", 256, 152, 23, 10 }, { "Hp.", 288, 152, 14, 10 }, { "Mp.", 304, 152, 14, 10 }, { "Str.", 320, 152, 16, 10 },
    { "Int.", 336, 152, 16, 10 }, { "Agi.", 352, 152, 16, 10 }, { "Mov.", 368, 152, 19, 10 }, { "Cost.", 392, 152, 22, 10 },
    { "Exp.", 414, 152, 18, 10 }, { "Rune.", 448, 152, 21, 10 }, { "Item", 256, 168, 20, 8 }, { "Action", 280, 168, 28, 8 },
    { "Profile", 312, 168, 28, 8 }, { "Hex|MP", 344, 168, 32, 8 }, { "MISS!", 376, 168, 25, 8 }, { "Status", 450, 168, 28, 8 },
    { "Select", 480, 168, 28, 8 }, { "Action|List", 416, 200, 43, 8 }, { "Back", 464, 200, 21, 8 }, { "Next", 488, 200, 21, 8 },
    { "EXPERT!", 416, 208, 35, 8 }, { "SKILL", 454, 208, 26, 8 }, { "Decide", 480, 208, 28, 8 },
    /* ("Status": the game draws it from 450; the two columns before are the triangle button's edge and a
     * blank, taken in, the HD word was spread over them and the button's edge cleared) */
    { "LV.", 304, 40, 32, 8, 1, 2, 1, 2 },   /* the level plate: its figures (5x6) are drawn 1 row below its top; the HD
                                              * "LV." 2 px right, nearer its figures (the user's eye: it looked off to the left) */
    { "ORGANIZE PHASE", 0, 0, 127, 19, 0, 0, 0, 0, 1 }, { "ATTACK PHASE", 127, 0, 126, 19, 0, 0, 0, 0, 1 },   /* the phase banners */
    { "TURN", 416, 48, 88, 24 },   /* the battle's "TURN n" banner: the word, and its figures (16x24 cells, one per digit) */
#define TURN_FIG(c, x) { c, x, 120, 16, 24, 0, 0, 0, 0, 0, "TURN" }
    TURN_FIG("0", 256), TURN_FIG("1", 272), TURN_FIG("2", 288), TURN_FIG("3", 304), TURN_FIG("4", 320),
    TURN_FIG("5", 336), TURN_FIG("6", 352), TURN_FIG("7", 368), TURN_FIG("8", 384), TURN_FIG("9", 400),
#undef TURN_FIG
    { "CRITICAL!", 182, 32, 41, 8 },   /* over the unit hit by a critical blow (a blank column either side: its outline
                                        * runs along the picture's four sides, taken for a box it would stay as it is) */
    { "+", 424, 144, 7, 7, 0, -1, -3 },   /* the level-up stat gains' sign: drawn before figures from the font sheet,
                                           * 3 rows below their cell's top ("STR +1") */
};
#define NLABEL ((int)(sizeof LABELS / sizeof LABELS[0]))
/* Pictures of words that are no font: the intro's "E3 STAFF" screen (hi-res, 640 wide: a texel is half a
 * pixel wide), white with grey edges on black, palette clut (a grey ramp, 1 the brightest, 15 black).
 * Redrawn whole (entry kind 4): "E3 STAFF" from straight outlines measured on the game's letters
 * (E3_RINGS), the copyright line in Inter (kanji_line_draw), each at the game's ink width and place. */
/* An 8-bit picture (d8, LIMGS): the words drawn in it with the sky behind them, light grey with a shadow
 * one texel right and one row down; box: where the words are. Redrawn there in Inter over the picture's
 * own texels, the sky where the old letters were filled from around them, in the nearest palette colours. */
static const struct { int im, x, y, w, h; u32 clut; const char *text; int bx, by, bw, bh; } VECS[] = {
    { 2, 0, 0, 244, 16, 0x7FF8, NULL },
    { 2, 0, 16, 156, 10, 0x7FF8, "Character design" },
    { 2, 0, 32, 164, 9, 0x7FF8, "\xC2\xA9Yukitoshi Hotani" },
    { 2, 0, 48, 208, 8, 0x7FF8, "\xC2\xA9YOUZI KURATI 2000" },
    { 3, 0, 72, 224, 16, 0x7D28, "\xC2\xA9" "E3 Staff", 70, 3, 80, 10 },   /* the title's, below the castle */
};
#define NVEC ((int)(sizeof VECS / sizeof VECS[0]))
/* "E3 STAFF": each letter's outline (x: texels, y: rows of the picture), holes as rings of the same
 * letter (even-odd); straight sides and the letters' cut corners as the game's, every corner then
 * rounded by one pixel (the user's choice: sharp corners looked cut, more looked soft) */
static const struct { int g, n; float p[18][2]; } E3_RINGS[] = {
    { 0, 16, { {28, 2}, {39, 2}, {39, 4.2f}, {29.3f, 4.2f}, {19.8f, 6.6f}, {19.8f, 7.45f}, {38.7f, 7.45f}, {38.7f, 9.55f}, {19.8f, 9.55f}, {19.8f, 10.4f}, {29.3f, 12.75f}, {39, 12.75f}, {39, 15}, {28, 15}, {11, 10.8f}, {11, 6.2f} } },   /* E */
    { 1, 18, { {44, 2}, {69.8f, 2}, {69.8f, 5.4f}, {63.3f, 7.45f}, {71, 7.45f}, {74.9f, 9.8f}, {74.9f, 11.4f}, {66.5f, 15}, {44, 15}, {44, 12.75f}, {64.5f, 12.75f}, {67.3f, 11.5f}, {67.3f, 10.3f}, {64.5f, 9.55f}, {49.2f, 9.55f}, {49.2f, 7.45f}, {60.3f, 4.2f}, {44, 4.2f} } },   /* 3 */
    { 2, 14, { {101.5f, 2}, {123.4f, 2}, {123.4f, 4.2f}, {103.3f, 4.2f}, {103.3f, 6}, {123.4f, 9.55f}, {123.4f, 12.6f}, {117, 15}, {95.2f, 15}, {95.2f, 12.75f}, {115.5f, 12.75f}, {115.5f, 10.6f}, {95.2f, 6.75f}, {95.2f, 4.3f} } },   /* S */
    { 3, 8, { {126, 2}, {154.7f, 2}, {154.7f, 4.2f}, {144.4f, 4.2f}, {144.4f, 15}, {135.9f, 15}, {135.9f, 4.2f}, {126, 4.2f} } },   /* T */
    { 4, 10, { {163.5f, 2}, {176.5f, 2}, {185.7f, 5.5f}, {185.7f, 15}, {178, 15}, {178, 9.55f}, {162.4f, 9.55f}, {162.4f, 15}, {154.6f, 15}, {154.6f, 5} } },   /* A */
    { 4, 6, { {165.6f, 4.2f}, {174.4f, 4.2f}, {178, 5.6f}, {178, 7.45f}, {162.4f, 7.45f}, {162.4f, 5.3f} } },   /* A's hole */
    { 5, 12, { {197.3f, 2}, {212, 2}, {212, 4.2f}, {199.5f, 4.2f}, {195.9f, 5.2f}, {195.9f, 7.45f}, {212, 7.45f}, {212, 9.55f}, {195.9f, 9.55f}, {195.9f, 15}, {188.3f, 15}, {188.3f, 4.9f} } },   /* F */
    { 6, 12, { {220.5f, 2}, {234, 2}, {234, 4.2f}, {222.6f, 4.2f}, {219.2f, 5.2f}, {219.2f, 7.45f}, {233.7f, 7.45f}, {233.7f, 9.55f}, {219.2f, 9.55f}, {219.2f, 15}, {211.6f, 15}, {211.6f, 4.9f} } },   /* F */
};
#define NE3 ((int)(sizeof E3_RINGS / sizeof E3_RINGS[0]))
#define E3_CORNER 1.0f   /* corner radius, in pixels (rows) */
#define E3_ARC 8         /* steps per corner */
static float (*s_e3)[2]; static int s_e3_n[NE3], s_e3_at[NE3];   /* the rounded outlines */
static void e3_round(void) {
    if (s_e3) return;
    int tot = 0;
    for (int r = 0; r < NE3; r++) tot += E3_RINGS[r].n * (E3_ARC + 1);
    s_e3 = (float (*)[2])malloc((size_t)tot * sizeof *s_e3);
    int o = 0;
    for (int r = 0; r < NE3; r++) {
        int n = E3_RINGS[r].n;
        s_e3_at[r] = o;
        for (int i = 0; i < n; i++) {   /* in the screen's proportions: a texel is half a row wide */
            const float *p0 = E3_RINGS[r].p[(i + n - 1) % n], *p1 = E3_RINGS[r].p[i], *p2 = E3_RINGS[r].p[(i + 1) % n];
            float ax = (p0[0] - p1[0]) * 0.5f, ay = p0[1] - p1[1], bx = (p2[0] - p1[0]) * 0.5f, by = p2[1] - p1[1];
            float la = sqrtf(ax * ax + ay * ay), lb = sqrtf(bx * bx + by * by);
            float t = fminf(E3_CORNER, fminf(la, lb) * 0.45f);
            float sx = ax / la * t, sy = ay / la * t, ex = bx / lb * t, ey = by / lb * t;   /* from the corner */
            for (int k = 0; k <= E3_ARC; k++) {   /* a quadratic curve, the corner its control point */
                float u = (float)k / E3_ARC, w0 = (1 - u) * (1 - u), w2 = u * u;
                s_e3[o][0] = p1[0] + (w0 * sx + w2 * ex) * 2.0f;
                s_e3[o][1] = p1[1] + w0 * sy + w2 * ey;
                o++;
            }
        }
        s_e3_n[r] = o - s_e3_at[r];
    }
}
static int cmpf(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }
/* coverage (0..1) of the outlines, W x H at K pixels per texel: 4 lines per pixel, each line's spans exact */
static void e3_cover(int K, int W, int H, float *cov) {
    e3_round();
    float xs[256], sp[512][2];
    for (int Y = 0; Y < H; Y++)
        for (int s = 0; s < 4; s++) {
            float y = (Y + (s + 0.5f) / 4) / K;
            int nsp = 0;
            for (int g = 0, r = 0; r < NE3; g++) {   /* a letter: its rings' crossings, inside between pairs */
                int n = 0;
                for (; r < NE3 && E3_RINGS[r].g == g; r++) {
                    const float (*q)[2] = s_e3 + s_e3_at[r];
                    for (int i = 0, m = s_e3_n[r]; i < m; i++) {
                        const float *a = q[i], *b = q[(i + 1) % m];
                        if ((a[1] > y) != (b[1] > y) && n < 256) xs[n++] = a[0] + (y - a[1]) * (b[0] - a[0]) / (b[1] - a[1]);
                    }
                }
                qsort(xs, (size_t)n, sizeof xs[0], cmpf);
                for (int i = 0; i + 1 < n && nsp < 512; i += 2) { sp[nsp][0] = xs[i] * K; sp[nsp][1] = xs[i + 1] * K; nsp++; }
            }
            qsort(sp, (size_t)nsp, sizeof sp[0], cmpf);   /* (by start) merged: letters that touch */
            float *row = cov + (size_t)Y * W;
            for (int i = 0; i < nsp;) {
                float a = sp[i][0], b = sp[i][1];
                for (i++; i < nsp && sp[i][0] <= b; i++) if (sp[i][1] > b) b = sp[i][1];
                if (a < 0) a = 0;
                if (b > W) b = (float)W;
                for (int X = (int)floorf(a); X < W && X < b; X++) {
                    float l = fmaxf(a, (float)X), rr = fminf(b, (float)X + 1);
                    if (rr > l) row[X] += (rr - l) * 0.25f;
                }
            }
        }
}
int kanji_line_draw(const char *text, float cap_px, float ink_w, int W, int H, float x0, float base, float *cov);
float kanji_line_desc(const char *text);
/* a line of words in the game's picture (an entry's texels, coverage from the palette's luminance): its
 * ink's left and right, its capitals' top and height (the first letter, or the one after the copyright
 * sign; rows weighted by coverage) */
typedef struct { int l, r; float top, cap; } LineM;
static int line_measure_cov(const float *c, int w, int h, const char *text, LineM *m) {   /* c: w x h, 0..1 */
    int l = w, r = -1;
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++)
        if (c[j * w + i] > 0.35f) { if (i < l) l = i; if (i + 1 > r) r = i + 1; }
    if (r <= l) return 0;
    int a = l, b = l, skip = (unsigned char)text[0] == 0xC2;
    for (int pass = 0; pass <= skip; pass++) {
        if (pass) { a = b + 1; while (a < r) { int ink = 0; for (int j = 0; j < h; j++) ink |= c[j * w + a] > 0.35f; if (ink) break; a++; } }
        b = a;
        while (b + 1 < r) { int ink = 0; for (int j = 0; j < h; j++) ink |= c[j * w + b + 1] > 0.35f; if (!ink) break; b++; }
    }
    float cap = 0; int bot = -1;
    for (int j = 0; j < h; j++) {
        float mx = 0;
        for (int i = a; i <= b; i++) mx = fmaxf(mx, c[j * w + i]);
        if (mx > 0.35f) bot = j;
        cap += mx > 0.05f ? mx : 0;
    }
    if (bot < 0) return 0;
    float mb = 0;
    for (int i = a; i <= b; i++) mb = fmaxf(mb, c[bot * w + i]);
    m->l = l; m->r = r; m->cap = cap; m->top = bot + 1 - (1 - mb) - cap;
    return 1;
}
static int line_measure(const Ent *e, const float lum[16], LineM *m) {
    int w = e->sw, h = e->sh;
    static float c[64 * 256];
    if (w > 256 || h > 64) return 0;
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) c[j * w + i] = fminf(1.0f, lum[e->src[j * w + i]] / lum[1]);
    return line_measure_cov(c, w, h, VECS[e->def].text, m);
}
/* the words of an 8-bit picture (VECS with a box): light letters (luminance over 50 of 93) with a black
 * shadow (under 10) on dark sky; drawn again in Inter at the game's capitals and ink width, the shadow
 * as the game's, each HD pixel the nearest colour of the palette (0 is transparent to the HD text, its
 * colour is taken from the nearest other). All else is transparent: the sky in the picture is a copy of
 * the title's castle under it (drawn so, the castle shows: the HD one too, HD other pictures) */
static int vec_make8(Ent *e, u8 *px, int K) {
    const int d = e->def, w = e->sw, h = e->sh, W = w * K, H = h * K;
    const int x0 = VECS[d].bx, y0 = VECS[d].by, bw = VECS[d].bw, bh = VECS[d].bh;
    if (x0 < 0 || y0 < 0 || bw <= 0 || bh <= 0 || x0 + bw > w || y0 + bh > h || bw > 256 || bh > 64) return 0;
    const u32 cl = VECS[d].clut;
    float pal[256][3];
    for (int i = 0; i < 256; i++) {
        u16 c = g_vram[((cl >> 6) & 511) * VRAM_W + (((cl & 63) * 16 + i) & 1023)];
        pal[i][0] = (float)(c & 31); pal[i][1] = (float)((c >> 5) & 31); pal[i][2] = (float)((c >> 10) & 31);
    }
    #define LUM8(i) (pal[i][0] + pal[i][1] + pal[i][2])
    static float cin[64 * 256]; static u8 kind[64 * 256];   /* the box: letters' coverage; 1 letter, 2 shadow */
    float ink[3] = { 0 }, shd[3] = { 0 }; int ni = 0, ns = 0;
    for (int j = 0; j < bh; j++) for (int i = 0; i < bw; i++) {
        int t = e->src[(y0 + j) * w + x0 + i], k = LUM8(t) > 50 ? 1 : LUM8(t) < 10 ? 2 : 0;
        kind[j * bw + i] = (u8)k; cin[j * bw + i] = k == 1;
        for (int c = 0; c < 3; c++) { if (k == 1) ink[c] += pal[t][c]; if (k == 2) shd[c] += pal[t][c]; }
        ni += k == 1; ns += k == 2;
    }
    LineM m;
    if (!ni || !ns || !line_measure_cov(cin, bw, bh, VECS[d].text, &m)) return 0;
    for (int c = 0; c < 3; c++) { ink[c] /= (float)ni; shd[c] /= (float)ns; }
    float cap = fminf(m.cap, (bh - 1.1f - m.top) / (1.0f + kanji_line_desc(VECS[d].text)));   /* (a row for the shadow) */
    float *cov = (float *)calloc((size_t)W * H, sizeof(float));
    if (!kanji_line_draw(VECS[d].text, cap * K, (float)(m.r - m.l) * K, W, H, (float)(x0 + m.l) * K, (y0 + m.top + cap) * K, cov)) {
        free(cov); return 0;
    }
    int sub0 = 1;   /* palette 0's colour from the others */
    float best = 1e9f;
    for (int i = 1; i < 256; i++) {
        float dd = 0; for (int c = 0; c < 3; c++) dd += (pal[i][c] - pal[0][c]) * (pal[i][c] - pal[0][c]);
        if (dd < best) { best = dd; sub0 = i; }
    }
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        int i = x / K - x0, j = y / K - y0;
        if (i < 0 || j < 0 || i >= bw || j >= bh) { px[y * W + x] = 0; continue; }
        float a = fminf(1.0f, cov[y * W + x]), s = x >= K && y >= K ? fminf(1.0f, cov[(y - K) * W + x - K]) : 0, col[3];
        if (a < 0.5f && s < 0.5f) { px[y * W + x] = 0; continue; }   /* (sky: transparent, the castle under it shows) */
        for (int c = 0; c < 3; c++) col[c] = a >= 0.5f ? ink[c] : shd[c];
        int bi = sub0; float bd = 1e9f;
        for (int k = 1; k < 256; k++) {
            float dd = 0; for (int c = 0; c < 3; c++) dd += (pal[k][c] - col[c]) * (pal[k][c] - col[c]);
            if (dd < bd) { bd = dd; bi = k; }
        }
        px[y * W + x] = (u8)bi;
    }
    #undef LUM8
    free(cov);
    return 1;
}
static int vec_make(Ent *e, u8 *px, int K) {
    int d = e->def, W = e->sw * K, H = e->sh * K;
    if (LIMGS[VECS[d].im].d8) return vec_make8(e, px, K);
    float lum[16];   /* the palette: a grey ramp, or not redrawn */
    for (int i = 0; i < 16; i++) {
        u16 c = g_vram[((VECS[d].clut >> 6) & 511) * VRAM_W + (VECS[d].clut & 63) * 16 + i];
        lum[i] = (float)((c & 31) + ((c >> 5) & 31) + ((c >> 10) & 31)) / 3.0f;
    }
    for (int i = 2; i < 16; i++) if (lum[i] > lum[i - 1] + 0.5f) return 0;
    if (lum[1] < 16 || lum[15] > 2) return 0;
    float *cov = (float *)calloc((size_t)W * H, sizeof(float));
    int ok = 1;
    if (!VECS[d].text) e3_cover(K, W, H, cov);
    else {
        /* one size for the picture's lines (the copyright line is three pictures): the game's capitals,
         * made smaller where a line's tails ("g") would not fit in its picture below them; each line's
         * capitals keep their top, its ink its width and place */
        LineM m;
        float cap = 1e9f;
        for (const Ent *q = ent_first(e->img); q; q = q->next_same) {
            LineM mq;
            if (q->kind != 4 || !VECS[q->def].text || LIMGS[VECS[q->def].im].d8 || !line_measure(q, lum, &mq)) continue;
            float fit = (q->sh - 0.1f - mq.top) / (1.0f + kanji_line_desc(VECS[q->def].text));
            cap = fminf(cap, fminf(mq.cap, fit));
        }
        ok = line_measure(e, lum, &m) && cap < 1e9f &&
             kanji_line_draw(VECS[d].text, cap * K, (float)(m.r - m.l) * K, W, H, (float)m.l * K, (m.top + cap) * K, cov);
    }
    if (ok)
        for (int i = 0; i < W * H; i++) {   /* the nearest grey of the palette (1..15: 0 is transparent here) */
            float t = fminf(1.0f, cov[i]) * lum[1];
            int best = 15;
            for (int k = 1; k < 16; k++) if (fabsf(lum[k] - t) < fabsf(lum[best] - t)) best = k;
            px[i] = (u8)best;
        }
    free(cov);
    return ok;
}
#define NSHEET ((int)(sizeof FONT_SHEETS / sizeof FONT_SHEETS[0]))
#define NROW ((int)(sizeof FONT_ROWS / sizeof FONT_ROWS[0]))

static void read_texels(int x, int y, int tx, int ty, int tw, int th, u8 *out) {   /* 4-bit image at x,y (words) */
    for (int j = 0; j < th; j++) for (int i = 0; i < tw; i++) {
        int u = tx + i;
        out[j * tw + i] = (u8)((g_vram[((y + ty + j) & 511) * VRAM_W + ((x + u / 4) & 1023)] >> ((u & 3) * 4)) & 15);
    }
}
static void read_texels8(int x, int y, int tx, int ty, int tw, int th, u8 *out) {   /* 8-bit image at x,y (words) */
    for (int j = 0; j < th; j++) for (int i = 0; i < tw; i++) {
        int u = tx + i;
        out[j * tw + i] = (u8)((g_vram[((y + ty + j) & 511) * VRAM_W + ((x + u / 2) & 1023)] >> ((u & 1) * 8)) & 255);
    }
}
static void cell_of(const Ent *e, int cx, int cy, int cw, int ch, u8 idx[16 * 24]) {   /* a cell of the area, stride 24 */
    for (int j = 0; j < ch; j++) for (int i = 0; i < cw; i++) idx[j * 24 + i] = e->src[(cy + j) * e->sw + cx + i];
}
/* the cells of an entry: glyph = itself; sheet = its grid; row = its characters */
static int ent_cells(const Ent *e, int *cw, int *ch) {
    if (e->kind == 0) { *cw = e->sw; *ch = e->sh; return 1; }
    if (e->kind == 1) { *cw = FONT_SHEETS[e->def].cw; *ch = FONT_SHEETS[e->def].ch; return FONT_SHEETS[e->def].cols * FONT_SHEETS[e->def].rows; }
    *cw = FONT_ROWS[e->def].cw; *ch = FONT_ROWS[e->def].ch; return (int)strlen(FONT_ROWS[e->def].chars);
}
static void cell_pos(const Ent *e, int n, int *cx, int *cy, unsigned *u) {
    if (e->kind == 0) { *cx = *cy = 0; *u = (unsigned)e->def; return; }
    if (e->kind == 1) {
        int cols = FONT_SHEETS[e->def].cols;
        *cx = (n % cols) * FONT_SHEETS[e->def].cw; *cy = (n / cols) * FONT_SHEETS[e->def].ch; *u = (unsigned)(FONT_SHEETS[e->def].first + n);
        if (*u == 0x80) *u = 0x2605;   /* the star items.c draws into the sheet's last, empty cell */
        return;
    }
    *cx = n * FONT_ROWS[e->def].cw; *cy = 0; *u = (unsigned char)FONT_ROWS[e->def].chars[n];
}
/* learn an entry's cells into its font (colours first: the size rules need them) */
static void ent_learn(Ent *e) {
    if (e->kind >= 3) return;   /* labels learn in label_make; pictures of words learn nothing */
    if (e->kind == 0 && seeded(e->f)) return;   /* it learnt from its whole alphabet (font_seed) */
    int cw, ch, n = ent_cells(e, &cw, &ch);
    static u8 idx[16 * 24];
    for (int pass = 0; pass < 2; pass++)
        for (int k = 0; k < n; k++) {
            int cx, cy; unsigned u;
            cell_pos(e, k, &cx, &cy, &u);
            if (cx + cw > e->sw || cy + ch > e->sh || u == ' ' || u == '?') continue;   /* (a row's blank: a symbol not of its font) */
            cell_of(e, cx, cy, cw, ch, idx);
            if (pass == 0) font_learn_colours(e->f, idx, cw, ch);
            else font_learn_metrics(e->f, idx, cw, ch, u);
        }
}
/* a label's colours: one running round most of its border is its background (a box behind the text),
 * the rest is text. txt = the text alone (background 0), base = the label with the text painted over
 * in the nearest background colour (what the redrawn text goes on) */
static void label_split(const Ent *e, u8 *txt, u8 *base) {
    int W = e->sw, h = e->sh, ring[16] = {0}, nring = 0, bg[16] = {0};
    for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) if (j == 0 || i == 0 || j == h - 1 || i == W - 1) {
        nring++; int c = e->src[j * W + i]; if (c) ring[c]++;
    }
    /* a box: a colour along most of each of the four sides (rounded corners left out); text that
     * touches the border does not run along all four */
    for (int c = 1; c < 16; c++) {
        if (LABELS[e->def].plaque) { bg[c] = ring[c] * 100 >= nring * 15; continue; }
        int ok = ring[c] > 0;
        for (int side = 0; side < 4 && ok; side++) {
            int n = 0, hit = 0, len = side < 2 ? W : h;
            for (int k = 2; k < len - 2; k++) {
                int x = side < 2 ? k : (side == 2 ? 0 : W - 1), y = side < 2 ? (side == 0 ? 0 : h - 1) : k;
                n++; hit += e->src[y * W + x] == c;
            }
            ok = n > 0 && hit * 100 >= n * 60;
        }
        bg[c] = ok;
    }
    /* ... and not an outline: a box has room of its own away from the letters, an outline every pixel
     * by a letter (in a label whose letters fill its height, the outline runs along all four sides:
     * "EXPERT!", "ATTACK", "MAGIC" kept their outline as a block behind the redrawn letters; of their
     * outline 0-2 pixels stand off a letter, the corners, of the level plate's box 157 of 214) */
    if (!LABELS[e->def].plaque) for (int c = 1; c < 16; c++) {
        if (!bg[c]) continue;
        int n = 0, off = 0;
        for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) {
            if (e->src[j * W + i] != c) continue;
            int near = 0;
            for (int dy = -1; dy <= 1 && !near; dy++) for (int dx = -1; dx <= 1; dx++) {
                int jj = j + dy, ii = i + dx;
                if (jj < 0 || ii < 0 || jj >= h || ii >= W) continue;
                int d = e->src[jj * W + ii];
                if (d && d != c && !bg[d]) { near = 1; break; }
            }
            n++; off += !near;
        }
        if (off * 10 < n) bg[c] = 0;
    }
    if (LABELS[e->def].plaque) {
        /* the plate: its frame (the edges of its opaque box) as it is, inside it one plain colour (its
         * commonest), the text redrawn on that (its pattern cannot be told from the letters); colours
         * common on the frame are not text */
        int x0 = W, y0 = h, x1 = -1, y1 = -1;
        for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) if (e->src[j * W + i]) {
            if (i < x0) x0 = i; if (i > x1) x1 = i; if (j < y0) y0 = j; if (j > y1) y1 = j;
        }
        if (x1 - x0 < 2 || y1 - y0 < 2) return;
        int cnt[16] = {0}, fr[16] = {0}, nfr = 0, dom = 0;
        for (int j = y0; j <= y1; j++) for (int i = x0; i <= x1; i++) {
            int c = e->src[j * W + i];
            if (j == y0 || i == x0 || j == y1 || i == x1) { nfr++; fr[c]++; } else cnt[c]++;
        }
        cnt[0] = 0;
        for (int c = 1; c < 16; c++) if (cnt[c] > cnt[dom]) dom = c;
        for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) {
            int k = j * W + i, c = e->src[k];
            int frame = j == y0 || i == x0 || j == y1 || i == x1, inside = j > y0 && j < y1 && i > x0 && i < x1;
            txt[k] = inside && c && c != dom && fr[c] * 100 < nfr * 15 ? (u8)c : 0;
            base[k] = !c ? 0 : frame ? (u8)c : (u8)dom;
        }
        return;
    }
    int known = 0;
    for (int k = 0; k < W * h; k++) {
        int c = e->src[k];
        txt[k] = bg[c] ? 0 : (u8)c;
        base[k] = bg[c] ? (u8)c : 0;
        known += bg[c] != 0;
    }
    if (!known) return;
    /* text pixels: the background colour around them */
    u8 *done = (u8 *)malloc((size_t)W * h);
    for (int k = 0; k < W * h; k++) done[k] = base[k] != 0 || e->src[k] == 0;
    for (int it = 0; it < W + h; it++) {
        int any = 0;
        for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) {
            if (done[j * W + i]) continue;
            static const int D4[4][2] = { {1,0},{-1,0},{0,1},{0,-1} };
            for (int d = 0; d < 4; d++) {
                int jj = j + D4[d][1], ii = i + D4[d][0];
                if (jj >= 0 && ii >= 0 && jj < h && ii < W && done[jj * W + ii] && base[jj * W + ii]) { base[j * W + i] = base[jj * W + ii]; any = 1; break; }
            }
        }
        for (int k = 0; k < W * h; k++) if (base[k]) done[k] = 1;
        if (!any) break;
    }
    free(done);
}
/* the lean of a mask's ink: the shear that makes its strokes most upright (the columns' ink counts,
 * in quarter pixels, sharpest after shearing the rows back by it), from -0.2 to 0.8 columns per row */
static float ink_lean(const u8 *m, int W, int h, int x0, int y0, int x1, int y1) {
    float yc = (y0 + y1) * 0.5f, best = 0; double top = -1;
    int nb = (x1 - x0 + 3) * 4 + (int)((y1 - y0 + 1) * 4 * 1.0f) + 16;
    double *col = (double *)malloc(sizeof(double) * (size_t)nb);
    for (int t = -20; t <= 80; t++) {
        float sh = t * 0.01f;
        memset(col, 0, sizeof(double) * (size_t)nb);
        for (int j = y0; j <= y1; j++) for (int i = x0; i <= x1; i++) if (m[j * W + i]) {
            float x = (i - x0) - sh * (yc - j) + (y1 - y0 + 1) * 0.5f + 2;
            int c = (int)floorf(x * 4);
            for (int q = 0; q < 4; q++) if (c + q >= 0 && c + q < nb) col[c + q] += 1;
        }
        double sc = 0;
        for (int c = 0; c < nb; c++) sc += col[c] * col[c];
        if (sc > top + 1e-9) { top = sc; best = sh; }
    }
    free(col);
    return best;
}
/* a label's slant: its letters' lean less the same words' lean in the upright HD font (a word leans
 * by its letters' shapes too: 'A' 'P' 'S'...). The phase banners' words are italic. */
static float label_slant(const Ent *e, const u8 *txt) {
    int W = e->sw, h = e->sh;
    Rules R;
    int save = s_ixs; s_ixs = W;
    int ok = cell_rules(e->f, txt, W, h, &R);
    s_ixs = save;
    if (!ok || R.b[3] - R.b[1] < 8) return 0;   /* (too short to tell) */
    u8 *m = (u8 *)calloc((size_t)W * h, 1);
    for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) m[j * W + i] = txt[j * W + i] && R.kind[txt[j * W + i]] <= 1;
    float game = ink_lean(m, W, h, R.b[0], R.b[1], R.b[2], R.b[3]);
    free(m);
    char one[64]; int n = 0;
    for (const char *c = LABELS[e->def].text; *c && n < 63; c++) if (*c != '|') one[n++] = *c;
    one[n] = 0;
    enum { EM = 48, HH = 96 };
    float adv = 0;
    for (int k = 0; k < n; k++) adv += kanji_hd_adv((unsigned char)one[k]) * EM;
    int HW = (int)adv + EM * 2;
    u8 *cov = (u8 *)calloc((size_t)HW * HH, 1), *g = (u8 *)malloc((size_t)HW * HH);
    float pen = EM * 0.5f;
    for (int k = 0; k < n; k++) {
        unsigned u = (unsigned char)one[k]; float box[4];
        if (u > ' ' && kanji_hd_box(u, box) && kanji_hd_draw(u, 1, HW, HH, pen + (box[0] + box[2]) * 0.5f * EM, HH * 0.7f, EM, 1.0f, 1e9f, 1, g))
            for (int i = 0; i < HW * HH; i++) if (g[i] >= 128) cov[i] = 1;
        pen += kanji_hd_adv(u) * EM;
    }
    free(g);
    int x0 = HW, y0 = HH, x1 = -1, y1 = -1;
    for (int j = 0; j < HH; j++) for (int i = 0; i < HW; i++) if (cov[j * HW + i]) {
        if (i < x0) x0 = i; if (i > x1) x1 = i; if (j < y0) y0 = j; if (j > y1) y1 = j;
    }
    float hd = x1 > x0 ? ink_lean(cov, HW, HH, x0, y0, x1, y1) : 0;
    free(cov);
    float sl = game - hd;
    if (TRACE) rt_log("[ht] label \"%s\": lean %.2f, upright HD %.2f", LABELS[e->def].text, game, hd);
    return sl > 0.12f ? sl : 0;   /* (as a font's: clearly over a pixel in the letters' height) */
}
static void label_learn(Ent *e) {
    int W = e->sw, h = e->sh;
    u8 *txt = (u8 *)malloc((size_t)W * h), *base = (u8 *)malloc((size_t)W * h);
    label_split(e, txt, base);
    int save = s_ixs; s_ixs = W;
    font_learn_colours(e->f, txt, W, h);
    font_learn_metrics(e->f, txt, W, h, 'H');   /* (for the stroke width) */
    s_ixs = save;
    e->f->slant = label_slant(e, txt);
    font_publish(e->f);
    free(txt); free(base);
}
static void label_debug(const Ent *e, const u8 *px, int K) {   /* BRIG_HD_LABELDIR: the label and its HD version (PGM) */
    const char *dir = getenv("BRIG_HD_LABELDIR");
    if (!dir) return;
    int W = e->sw, h = e->sh, PW = W * K, PH = h * K;
    char p[1100]; snprintf(p, sizeof p, "%s/label_%02d.pgm", dir, e->def);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "P5\n%d %d\n255\n", PW * 2, PH);
    for (int Y = 0; Y < PH; Y++) {
        for (int X = 0; X < PW; X++) fputc(e->src[(Y / K) * W + X / K] * 16, f);
        for (int X = 0; X < PW; X++) fputc(px[(size_t)Y * PW + X] * 16, f);
    }
    fclose(f);
}
/* the labels in e's row of the picture (same top and height, same kind): one font for all, as the
 * game's pixel labels are (each fitted to its own ink, "Agl." with its descender came out smaller than
 * "Str.", a label with a heavier pixel or two bolder) */
static void label_group(const Ent *e, LGroup *G) {
    float bs[64], tp[64], iw[64], rw[64], ws[64], st[64], sl[64], ytop = 0, ybot = 0; int nb = 0, nt = 0, nw = 0, ns = 0, nsl = 0, desc_any = 0, lower = 0;
    memset(G, 0, sizeof *G);
    for (const Ent *q = ent_first(e->img); q; q = q->next_same) {
        if (q->kind != 3 || LABELS[q->def].y != LABELS[e->def].y || LABELS[q->def].h != LABELS[e->def].h ||
            LABELS[q->def].plaque != LABELS[e->def].plaque || nt >= 64) continue;
        int W = q->sw, h = q->sh;
        u8 *txt = (u8 *)malloc((size_t)W * h), *bg = (u8 *)malloc((size_t)W * h);
        label_split(q, txt, bg);
        int save = s_ixs; s_ixs = W;
        Rules R;
        int ok = cell_rules(q->f, txt, W, h, &R);
        s_ixs = save;
        free(txt); free(bg);
        if (!ok) continue;
        char one[64]; int n = 0;
        for (const char *c = LABELS[q->def].text; *c && n < 63; c++) if (*c != '|') one[n++] = *c;
        one[n] = 0;
        Run r;
        if (!run_measure(one, n, &r)) continue;
        tp[nt++] = (float)R.b[1];
        if (r.y1 > ytop) ytop = r.y1;   /* (the row's tallest letter, em units above the baseline) */
        for (const char *c = one; *c; c++) if (*c >= 'a' && *c <= 'z') lower = 1;
        if (!strpbrk(one, "gjpqy")) { bs[nb++] = (float)(R.b[3] + 1); if (r.y0 < ybot) ybot = r.y0; }   /* (round letters dip below it) */
        else desc_any = 1;
        if (!strchr(LABELS[q->def].text, '|')) { iw[nw] = (float)(R.b[2] - R.b[0] + 1); rw[nw++] = r.x1 - r.x0; }
        if (q->f->stroke > 0) st[ns++] = q->f->stroke;
        sl[nsl++] = q->f->slant;
    }
    if (nt < 3 || !nb || !nw) return;
    {   /* the font's tallest letters and its round letters' dip, whether the row has them or not: the
         * game's pixel font is one size in every row (sized by the letters a row happened to have,
         * "OK Cancel End", without a 'd' or 'f', came out bigger than "Decide" and "Status"). Rows in
         * lower case: capitals and figures alone (the "TURN" banner's) are no such font */
        Run fr;
        if (lower && run_measure("bdfhklOo", 8, &fr)) { if (fr.y1 > ytop) ytop = fr.y1; if (fr.y0 < ybot) ybot = fr.y0; }
    }
    float cap, nd;
    kanji_hd_vext(&cap, &nd, 1);
    G->base = medianf(bs, nb);
    float top = medianf(tp, nt);
    G->sy = (G->base - top) / cap;
    if (G->sy <= 0) { G->sy = 0; return; }
    float sy_cap = G->sy;   /* (the game's capitals' height: what the row gives up below is G->red) */
    /* the tallest letters no higher than the game's: its ascenders and round letters stand as tall as
     * its capitals, the HD font's 'd', 'f', 'l' and 'O' rise above them (sized by the capitals alone,
     * they ran into the outline row: "Decide", "Profile", "Back" lost their outline on top) */
    if (ytop - ybot > 0 && G->sy > (G->base - top) / (ytop - ybot)) G->sy = (G->base - top) / (ytop - ybot);
    G->base += ybot * G->sy;   /* (and the round letters' dip below the baseline above the game's last row) */
    if (desc_any) {   /* the HD descenders ('g' of "Agl.") whole above the cell's last row (its outline) */
        float asc, desc;
        kanji_hd_vext(&asc, &desc, 0);
        float bot = (float)(e->sh - 1), mx = (bot - top) / (cap - desc);
        if (G->sy > mx) { G->sy = mx; G->base = top + cap * mx; }
    }
    G->stroke = ns ? medianf(st, ns) : 0;
    G->slant = nsl ? medianf(sl, nsl) : 0;   /* (label_slant: the UI sheet's labels stand upright) */
    {   /* the weight label_draw adds, inside that height too (the letters made bolder grew into the
         * outline rows: "Str.", "Ranking" on top, "Hp.", "Exp." below) */
        /* (as much as label_draw adds: from the row's letter width, sy * G->w, the labels' median below) */
        int light = !LABELS[e->def].plaque && G->stroke > 0 && G->stroke < 1.5f;
        for (int k = 0; k < nw; k++) ws[k] = (iw[k] - G->slant * (G->base - top)) / rw[k];
        float sx = medianf(ws, nw);
        if (sx < G->sy * 0.6f) sx = G->sy * 0.6f;
        if (sx > G->sy * 1.6f) sx = G->sy * 1.6f;
        float r = G->stroke > 0 && !LABELS[e->def].plaque ? (G->stroke - hd_stem(sx, light)) * 0.5f : 0;
        if (r > 0.5f) r = 0.5f;
        float hi = ytop > cap ? ytop : cap, lo = ybot;
        if (desc_any) { float asc, desc; kanji_hd_vext(&asc, &desc, 0); if (desc < lo) lo = desc; }
        float t0 = G->base - hi * G->sy, span = (hi - lo) * G->sy;
        if (r > 0 && span > 4 * r) { G->sy *= (span - 2 * r) / span; G->base = t0 + r + hi * G->sy; }
    }
    G->red = desc_any ? G->sy / sy_cap : 1;   /* (a row shrunk for its descenders keeps its proportions) */
    for (int k = 0; k < nw; k++) ws[k] = (iw[k] - G->slant * (G->base - top)) / rw[k];   /* (upright width: less the lean over the letters' height) */
    G->w = medianf(ws, nw) / G->sy;
}
static double now_ms(void) { return (double)SDL_GetPerformanceCounter() * 1e3 / (double)SDL_GetPerformanceFrequency(); }   /* (clock_gettime is not on Windows) */
static int label_make(Ent *e, u8 *px, int K) {
    double t0 = TRACE ? now_ms() : 0;
    int W = e->sw, h = e->sh, PW = W * K;
    u8 *txt = (u8 *)malloc((size_t)W * h), *base = (u8 *)malloc((size_t)W * h);
    label_split(e, txt, base);
    for (int Y = 0; Y < h * K; Y++) for (int X = 0; X < PW; X++) px[(size_t)Y * PW + X] = base[(Y / K) * W + X / K];
    s_aud_box = 0;
    if (AUDIT && !LABELS[e->def].plaque) {   /* a box colour lying along the letters: their outline, kept as pixels */
        int cnt[16] = {0}, adj[16] = {0};
        for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) {
            int c = base[j * W + i];
            if (!c || txt[j * W + i]) continue;
            cnt[c]++;
            int near = 0;
            for (int dy = -1; dy <= 1 && !near; dy++) for (int dx = -1; dx <= 1; dx++) {
                int jj = j + dy, ii = i + dx;
                if (jj >= 0 && ii >= 0 && jj < h && ii < W && txt[jj * W + ii]) { near = 1; break; }
            }
            adj[c] += near;
        }
        for (int c = 1; c < 16; c++) if (cnt[c] >= 8 && adj[c] * 100 >= cnt[c] * 60) s_aud_box = c;
    }
    LGroup G;
    label_group(e, &G);
    G.dx = (float)LABELS[e->def].dx;
    if (LABELS[e->def].row < 0)   /* beside figures from FONT_SHEETS[-row - 1]: in the sheet's font, on its line */
        for (const Ent *q = ent_first(FONT_SHEETS[-LABELS[e->def].row - 1].img); q; q = q->next_same) {
            const GFont *sf = q->f;
            if (q->kind != 1 || !sf || sf->em[0] <= 0 || sf->base[0] == 0) continue;
            G.sy = sf->em[0]; G.base = LABELS[e->def].rowy + sf->base[0]; G.stroke = sf->stroke; G.slant = 0; G.red = 0;
            G.w = sf->wfac > 0 ? sf->wfac : 1.0f;
            /* the sign whole inside its picture (the game's sits lower in the line than the HD
             * font's: the picture starts below the HD sign's top), moved as little as needed */
            float bx[4];
            if (kanji_hd_box((unsigned char)LABELS[e->def].text[0], bx) == 1) {
                if (G.base - bx[3] * G.sy < 0) G.base = bx[3] * G.sy;
                if (G.base - bx[1] * G.sy > h) G.base = h + bx[1] * G.sy;
                /* as near its figures as the game's (the HD sign is smaller: centred, it stood off) */
                float hw = (bx[2] - bx[0]) * G.sy * G.w;
                if (hw < W) G.dx += (W - hw) * 0.5f;
            }
            break;
        }
    else if (LABELS[e->def].row)   /* in the font of the figures beside it */
        for (const Ent *q = ent_first(e->img); q; q = q->next_same) {
            const GFont *rf = q->f;
            if (q->kind != 2 || q->def != LABELS[e->def].row - 1 || !rf || rf->em[0] <= 0) continue;
            G.sy = rf->em[0]; G.base = LABELS[e->def].rowy + rf->base[0]; G.stroke = rf->stroke; G.slant = 0; G.red = 0;
            G.w = rf->wfac > 0 ? rf->wfac : rf->dig_w > 0 ? rf->dig_w / rf->em[0] : 1.0f;
            break;
        }
    if (LABELS[e->def].size_of)   /* at another label's size, weight and width, on its baseline */
        for (const Ent *q = ent_first(e->img); q; q = q->next_same) {
            if (q->kind != 3 || strcmp(LABELS[q->def].text, LABELS[e->def].size_of) || !q->f || q->sh != h) continue;
            u8 *qt = (u8 *)malloc((size_t)q->sw * q->sh), *qb = (u8 *)malloc((size_t)q->sw * q->sh);
            label_split(q, qt, qb);
            int save = s_ixs; s_ixs = q->sw;
            Rules QR; int qok = cell_rules(q->f, qt, q->sw, q->sh, &QR);
            s_ixs = save;
            float wr;
            if (qok && label_size(q->f, &QR, LABELS[q->def].text, LABELS[q->def].plaque, &G.sy, &G.base, &G.stroke, &G.slant, &wr)) { G.w = wr; G.red = 0; }
            free(qt); free(qb);
            break;
        }
    int ok = label_draw(e->f, txt, W, h, LABELS[e->def].text, K, px, PW, LABELS[e->def].plaque, &G);
    if (TRACE) rt_log("[ht] label \"%s\" %s (%.1f ms, vblank %u; size %.2f, stroke %.2f)", LABELS[e->def].text, ok ? "redrawn" : "kept", now_ms() - t0, g_vblank_count, G.sy, G.sy > 0 ? G.stroke : e->f->stroke);
    free(txt); free(base);
    if (ok) label_debug(e, px, K);
    return ok;
}

/* does the redrawn character look like the game's? (overlap of the two ink masks at 1x). Characters
 * a translation patch draws in place of others, or symbols the font lacks, fail and keep the game's
 * pixels. hd: cw*K x ch*K, stride hs. */
static int glyph_matches(const u8 *idx, int cw, int ch, const u8 *hd, int hs, int K) {
    u8 a[16][24], b[16][24];
    int na = 0, nb = 0;
    for (int j = 0; j < ch; j++) for (int i = 0; i < cw; i++) {
        int n = 0;
        for (int y = 0; y < K; y++) for (int x = 0; x < K; x++) n += hd[(size_t)(j * K + y) * hs + i * K + x] != 0;
        a[j][i] = idx[j * 24 + i] != 0; b[j][i] = n * 3 >= K * K;
        na += a[j][i]; nb += b[j][i];
    }
    if (!na || !nb) return na == nb;
    /* each mask's pixels that have the other's within one texel (a one-pixel shift is no mismatch), the
     * HD glyph moved sideways to where it fits best: the shape is what must match, the place is the
     * layout's (a font's figures share one width, its '1' drawn in the middle of it; the game's narrow
     * '1' sits at the cell's left: Noto Sans' '1' stood two texels off and was kept as the game's, at the
     * game's place, over the HD figures laid beside it: "2|15") */
    int best = 0;
    for (int s = -3; s <= 3; s++) {
        int ha = 0, hb = 0;
        for (int j = 0; j < ch; j++) for (int i = 0; i < cw; i++) {
            int nearb = 0, neara = 0;
            for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
                int jj = j + dy, ii = i + dx;
                if (jj < 0 || jj >= ch) continue;
                if (ii - s >= 0 && ii - s < cw) nearb |= b[jj][ii - s];
                if (ii + s >= 0 && ii + s < cw) neara |= a[jj][ii + s];
            }
            ha += a[j][i] && nearb; hb += b[j][i] && neara;
        }
        if (ha + hb > best) best = ha + hb;
    }
    return best * 100 >= (na + nb) * 70;
}

/* BRIG_HD_AUDIT: one cell (or a label) of a made entry against the game's: its ink box (every colour)
 * in the game's texels and in the HD pixels. Logged when the HD ink reaches a side of the cell the
 * game's leaves clear (cut off), or its height / width is a pixel or more off the game's */
static int s_aud_n, s_aud_bad;
/* the counters of a mask (ink = 1): its holes, the parts of the rest no side touches, of minarea or
 * more; their area added up in *area */
static int mask_holes(const u8 *ink, int W, int H, int minarea, int *area) {
    u8 *seen = (u8 *)calloc((size_t)W * H, 1);
    int *q = (int *)malloc(sizeof(int) * (size_t)W * H), n = 0;
    *area = 0;
    for (int s = 0; s < W * H; s++) {
        if (ink[s] || seen[s]) continue;
        int qh = 0, qt = 0, edge = 0;
        q[qt++] = s; seen[s] = 1;
        while (qh < qt) {
            int v = q[qh++], x = v % W, y = v / W;
            if (x == 0 || y == 0 || x == W - 1 || y == H - 1) edge = 1;
            const int nb[4] = { x > 0 ? v - 1 : -1, x < W - 1 ? v + 1 : -1, y > 0 ? v - W : -1, y < H - 1 ? v + W : -1 };
            for (int d = 0; d < 4; d++) if (nb[d] >= 0 && !ink[nb[d]] && !seen[nb[d]]) { seen[nb[d]] = 1; q[qt++] = nb[d]; }
        }
        if (!edge && qt >= minarea) { n++; *area += qt; }
    }
    free(seen); free(q);
    return n;
}
/* the game's character and the HD one: their counters (the holes of their letters' strokes, the
 * outline / shadow not counted). A counter the HD letter closes, or makes much smaller, is lost
 * (the damage figures narrowed to fit closed the 0, 4, 6, 8, 9: the cut check passed them) */
static void audit_counters(const Ent *e, int cx, int cy, int cw, int ch, int K, int *gn, int *hn, float *ga, float *ha) {
    int W = cw, h = ch, PW = cw * K, PH = ch * K, EW = e->sw * K;
    u8 *idx = (u8 *)calloc((size_t)W * h, 1), *bg = (u8 *)calloc((size_t)W * h, 1);
    Rules R; int ok;
    if (e->kind == 3) {
        label_split(e, idx, bg);
        int save = s_ixs; s_ixs = W; ok = cell_rules(e->f, idx, W, h, &R); s_ixs = save;
    } else {
        static u8 c24[16 * 24];
        cell_of(e, cx, cy, cw, ch, c24);
        for (int j = 0; j < h; j++) for (int i = 0; i < W; i++) idx[j * W + i] = c24[j * 24 + i];
        ok = cell_rules(e->f, c24, W, h, &R);
    }
    *gn = *hn = 0; *ga = *ha = 0;
    if (ok && !(e->kind == 3 && LABELS[e->def].plaque)) {   /* (on a patterned plate the letters cannot be told from it) */
        int inkc[16];
        for (int c = 0; c < 16; c++) inkc[c] = c && R.cnt[c] && R.kind[c] <= 1;
        u8 *gm = (u8 *)malloc((size_t)W * h), *hm = (u8 *)malloc((size_t)PW * PH);
        for (int k = 0; k < W * h; k++) gm[k] = (u8)inkc[idx[k]];
        for (int Y = 0; Y < PH; Y++) for (int X = 0; X < PW; X++) hm[(size_t)Y * PW + X] = (u8)inkc[e->px[(size_t)(cy * K + Y) * EW + cx * K + X] & 15];
        int a1, a2;
        *gn = mask_holes(gm, W, h, 2, &a1);   /* (a 1-pixel gap in a pixel letter is no counter the HD font has to keep) */
        *hn = mask_holes(hm, PW, PH, K * K / 4, &a2);
        *ga = (float)a1; *ha = (float)a2 / (K * K);
        free(gm); free(hm);
    }
    free(idx); free(bg);
}
static void audit_cell(const Ent *e, int cx, int cy, int cw, int ch, const char *what, int K, int lost, int ring) {
    int PW = e->sw * K;
    int gy0 = 99, gy1 = -1, gx0 = 99, gx1 = -1, hy0 = 1 << 30, hy1 = -1, hx0 = 1 << 30, hx1 = -1;
    for (int j = 0; j < ch; j++) for (int i = 0; i < cw; i++) if (e->src[(cy + j) * e->sw + cx + i]) {
        if (i < gx0) gx0 = i; if (i > gx1) gx1 = i; if (j < gy0) gy0 = j; if (j > gy1) gy1 = j;
    }
    for (int Y = 0; Y < ch * K; Y++) for (int X = 0; X < cw * K; X++) if (e->px[(size_t)(cy * K + Y) * PW + cx * K + X]) {
        if (X < hx0) hx0 = X; if (X > hx1) hx1 = X; if (Y < hy0) hy0 = Y; if (Y > hy1) hy1 = Y;
    }
    if (gy1 < 0 || hy1 < 0) return;
    s_aud_n++;
    float gh = (float)(gy1 - gy0 + 1), hh = (float)(hy1 - hy0 + 1) / K, gw = (float)(gx1 - gx0 + 1), hw = (float)(hx1 - hx0 + 1) / K;
    /* cut: a quarter pixel deep or more (less is the edge of a round letter's antialiasing) */
    int dl = lost >> 16, dr = (ring >> 16) & 0xFF, side = ring >> 24; lost &= 0xFFFF; ring &= 0xFFFF;
    int cut = dl * 4 >= K && lost >= K, rcut = dr * 4 >= K && ring >= K, box = e->kind == 3 ? s_aud_box : 0;
    /* (sizes: labels and rows of figures only; the fonts' letters are set at the HD font's own size) */
    int tall = (e->kind >= 2) && fabsf(hh - gh) >= 1.0f, wide = e->kind == 3 && fabsf(hw - gw) >= 1.5f;
    int gn, hn; float ga, ha;
    audit_counters(e, cx, cy, cw, ch, K, &gn, &hn, &ga, &ha);
    int closed = hn < gn, small = !closed && gn && ga >= 3 && ha < ga * 0.35f;
    if (!cut && !rcut && !box && !tall && !wide && !closed && !small) return;
    s_aud_bad++;
    char t[256]; int n = 0;
    if (cut) n += snprintf(t + n, sizeof t - n, " | INK CUT OFF up to %.2f px deep (%.1f px in all)", (float)dl / K, (float)lost / (K * K));
    if (rcut) n += snprintf(t + n, sizeof t - n, " | OUTLINE/SHADOW CUT up to %.2f px deep (%.1f px in all) at %s%s%s%s", (float)dr / K, (float)ring / (K * K),
                            side & 1 ? "L" : "", side & 2 ? "R" : "", side & 4 ? "T" : "", side & 8 ? "B" : "");
    if (box) n += snprintf(t + n, sizeof t - n, " | OUTLINE KEPT AS A BOX (colour %d)", box);
    if (tall) n += snprintf(t + n, sizeof t - n, " | HEIGHT %.1f -> %.1f", gh, hh);
    if (wide) n += snprintf(t + n, sizeof t - n, " | WIDTH %.1f -> %.1f", gw, hw);
    if (closed) n += snprintf(t + n, sizeof t - n, " | COUNTER CLOSED (%d in the game's, %d in the HD)", gn, hn);
    if (small) n += snprintf(t + n, sizeof t - n, " | COUNTERS SMALLER (%.1f px in the game's, %.1f in the HD)", ga, ha);
    rt_log("[audit] %s%s", what, t);
}
static void audit_ent(const Ent *e, const int *lost, const int *ring) {
    char what[96];
    int K = e->K;
    if (!e->px) return;
    if (e->kind == 3) {
        snprintf(what, sizeof what, "label \"%s\" %d,%d %dx%d", LABELS[e->def].text, LABELS[e->def].x, LABELS[e->def].y, e->sw, e->sh);
        audit_cell(e, 0, 0, e->sw, e->sh, what, K, lost[0], ring[0]);
        return;
    }
    int cw, ch, n = ent_cells(e, &cw, &ch);
    for (int k = 0; k < n && k < 128; k++) {
        int cx, cy; unsigned u;
        cell_pos(e, k, &cx, &cy, &u);
        if (cx + cw > e->sw || cy + ch > e->sh || u <= ' ' || lost[k] < 0) continue;
        if (e->kind == 0) snprintf(what, sizeof what, "glyph %dx%d U+%04X '%c'", cw, ch, u, latin(u) < 128 ? (char)latin(u) : '?');
        else if (e->kind == 1) snprintf(what, sizeof what, "font sheet %d '%c'", e->def, u < 128 ? (char)u : '?');
        else snprintf(what, sizeof what, "font row %d,%d '%c'", FONT_ROWS[e->def].x, FONT_ROWS[e->def].y, u < 128 ? (char)u : '?');
        audit_cell(e, cx, cy, cw, ch, what, K, lost[k], ring[k]);
    }
}

/* the HD pixels of an entry at the current scale; 0 = nothing drawn (the game's pixels are used) */
/* the version an entry is made against: its font's, and for a label set in the font of figures
 * beside it (LABELS row), that font's too. A label made before those figures' font was learnt (labels
 * are pre-made when their picture loads, at boot for the UI sheet) is drawn again once it is: the
 * level-up gains' '+' was made at boot on its own and never set on its figures' line */
static unsigned ent_ver(const Ent *e) {
    unsigned v = e->f->ver;
    if (e->kind != 3 || !LABELS[e->def].row) return v;
    int sheet = LABELS[e->def].row < 0;
    for (const Ent *q = ent_first(sheet ? FONT_SHEETS[-LABELS[e->def].row - 1].img : e->img); q; q = q->next_same)
        if (q->f && (sheet ? q->kind == 1 : q->kind == 2 && q->def == LABELS[e->def].row - 1))
            return v + (q->f->ver + 1) * 0x10000u;
    return v;
}
static int ent_make(Ent *e) {
    int K = s_K, PW = e->sw * K, PH = e->sh * K, cw = 0, ch = 0, n = e->kind >= 3 ? 0 : ent_cells(e, &cw, &ch), done = 0;
    double t0 = TRACE && e->kind != 3 ? now_ms() : 0;
    if (e->kind == 4) {   /* a picture of words redrawn whole (VECS) */
        u8 *vp = (u8 *)calloc((size_t)PW * PH, 1);
        if (!vec_make(e, vp, K)) { free(vp); return 0; }
        int same4 = e->px && e->K == K;
        free(e->px); e->px = vp; e->K = K; e->ver = ent_ver(e);
        if (TRACE) rt_log("[ht] words %d,%d %dx%d redrawn (%.1f ms)", e->sx, e->sy, e->sw, e->sh, now_ms() - t0);
        if (same4 && e->gen == s_gen && s_atlas) { hw_text_flush(); atlas_upload(e); }
        else e->gen = 0;
        return 1;
    }
    int alost[128], aring[128];   /* (BRIG_HD_AUDIT: per cell, the deepest cut (HD px) << 16 | its area; -1 = not redrawn) */
    for (int k = 0; k < 128; k++) alost[k] = aring[k] = -1;
    u8 *px = (u8 *)calloc((size_t)PW * PH, 1);
    if (e->kind == 3) { done = label_make(e, px, K); alost[0] = s_aud_dlost << 16 | s_aud_lost; aring[0] = s_aud_side << 24 | s_aud_dring << 16 | s_aud_ring; }
    if (e->kind == 1 || e->kind == 2)   /* sheets and rows: the game's pixels enlarged under the redrawn characters */
        for (int Y = 0; Y < PH; Y++) for (int X = 0; X < PW; X++) px[(size_t)Y * PW + X] = e->src[(Y / K) * e->sw + X / K];
    static u8 idx[16 * 24];
    u8 *tmp = (u8 *)malloc((size_t)(cw ? cw : 1) * K * (ch ? ch : 1) * K);
    if (e->kind == 2) {
        /* a row of figures set as one: every figure at one size and width, on one baseline, the
         * biggest whole in its cell with its outline (each fitted to its cell alone, the wide ones
         * came out narrower than the rest). Measured at the font's size: the size from the row's
         * height; measured again: the width from its widest figure, the baseline moved in as one */
        memset(&s_fit, 0, sizeof s_fit);
        s_fit.on = 1; s_fit.sx = s_fit.sy = 1;
        /* measured on the row's own figures only: symbols set after a blank (the "?" of "???") are
         * drawn at the figures' size (the HD "?", wider, made every figure of the row smaller) */
        int nfit = n;
        { const char *sp = e->kind == 2 ? strchr(FONT_ROWS[e->def].chars, ' ') : NULL; if (sp) nfit = (int)(sp - FONT_ROWS[e->def].chars); }
        for (int step = 0; step < 12; step++) {
            int Y0 = 1 << 30, Y1 = -1, pT = 0, pB = 0; float sx = 1;
            for (int k = 0; k < nfit; k++) {
                int cx, cy; unsigned u;
                cell_pos(e, k, &cx, &cy, &u);
                if (cx + cw > e->sw || cy + ch > e->sh || u <= ' ') continue;
                cell_of(e, cx, cy, cw, ch, idx);
                memset(tmp, 0, (size_t)cw * K * ch * K);
                s_fit.x1 = -1;
                if (!cell_draw(e->f, idx, cw, ch, u, K, tmp, cw * K, NULL) || s_fit.x1 < 0 || !glyph_matches(idx, cw, ch, tmp, cw * K, K)) continue;
                if (s_fit.y0 < Y0) Y0 = s_fit.y0;
                if (s_fit.y1 > Y1) Y1 = s_fit.y1;
                pT = s_fit.padT; pB = s_fit.padB;
                int need = s_fit.x1 - s_fit.x0 + 1, room = cw * K - s_fit.padL - s_fit.padR;
                if (need > room && room > 0 && (float)room / need < sx) sx = (float)room / need;
            }
            if (Y1 < 0) break;
            int roomy = ch * K - pT - pB, needy = Y1 - Y0 + 1;
            if (step < 2) {   /* (twice: the strokes' weight does not scale with the size) */
                if (needy > roomy && roomy > 0) s_fit.sy *= (float)roomy / needy;
                continue;
            }
            /* the width till every figure fits: a figure narrowed has its stems thickened back to the
             * font's weight, so it comes out a little wider than asked (the big damage figures took 4 goes) */
            if (sx < 1 && step < 11) { s_fit.sx *= sx * 0.995f; continue; }
            s_fit.dy = Y0 < pT ? pT - Y0 : Y1 > ch * K - 1 - pB ? ch * K - 1 - pB - Y1 : 0;
            break;
        }
    }
    for (int k = 0; k < n; k++) {
        int cx, cy; unsigned u;
        cell_pos(e, k, &cx, &cy, &u);
        if (cx + cw > e->sw || cy + ch > e->sh || u <= ' ') continue;
        cell_of(e, cx, cy, cw, ch, idx);
        memset(tmp, 0, (size_t)cw * K * ch * K);
        if (!cell_draw(e->f, idx, cw, ch, u, K, tmp, cw * K, NULL)) continue;
        if (!glyph_matches(idx, cw, ch, tmp, cw * K, K)) {
            if (TRACE) rt_log("[ht] U+%04X does not look like the game's glyph: kept", u);
            continue;
        }
        if (e->kind == 0 || e->kind == 1) {   /* glyph cells, font sheets: at the HD font's own width, laid out in their lines */
            Lay L;
            memset(tmp, 0, (size_t)cw * K * ch * K);
            if (!e->lc) e->lc = (LayC *)calloc((size_t)n, sizeof(LayC));
            LayC *c = &e->lc[k];
            c->ok = (signed char)cell_draw(e->f, idx, cw, ch, u, K, tmp, cw * K, &L);
            if (c->ok) { c->ox = L.ox; c->adv = L.adv; c->gl = (signed char)L.gl; c->gr = (signed char)L.gr;
                         unsigned a = latin(u); c->cls = (signed char)(a < 128 && isdigit((int)a) ? 1 : a < 128 && a && strchr(",.!?;:", (int)a) ? 2 : a < 128 && isalpha((int)a) ? 3 : 0); }
            else cell_draw(e->f, idx, cw, ch, u, K, tmp, cw * K, NULL);
        }
        for (int j = 0; j < ch * K; j++) memcpy(px + (size_t)(cy * K + j) * PW + (size_t)cx * K, tmp + (size_t)j * cw * K, (size_t)cw * K);
        if (k < 128) { alost[k] = s_aud_dlost << 16 | s_aud_lost; aring[k] = s_aud_side << 24 | s_aud_dring << 16 | s_aud_ring; }
        done++;
    }
    s_fit.on = 0;
    free(tmp);
    if (TRACE && e->kind != 3) rt_log("[ht] %s %d,%d %dx%d: %d characters redrawn (%.1f ms, vblank %u)", e->kind == 0 ? "glyph" : e->kind == 1 ? "font sheet" : "font row",
                                      e->sx, e->sy, e->sw, e->sh, done, now_ms() - t0, g_vblank_count);
    if (!done) {
        if (AUDIT && e->kind == 3) { s_aud_n++; s_aud_bad++; rt_log("[audit] label \"%s\" %d,%d %dx%d: NOT REDRAWN (the game's pixels kept)", LABELS[e->def].text, LABELS[e->def].x, LABELS[e->def].y, e->sw, e->sh); }
        free(px); return 0;
    }
    int same = e->px && e->K == K;
    free(e->px); e->px = px; e->K = K; e->ver = ent_ver(e);
    free(e->pxl); e->pxl = NULL;
    if (e->kind == 3 && LABELS[e->def].plaque) {   /* the letters alone: what differs from the plate under them */
        u8 *txt = (u8 *)malloc((size_t)e->sw * e->sh), *base = (u8 *)malloc((size_t)e->sw * e->sh);
        label_split(e, txt, base);
        e->pxl = (u8 *)malloc((size_t)PW * PH);
        for (int Y = 0; Y < PH; Y++) for (int X = 0; X < PW; X++) {
            size_t k = (size_t)Y * PW + X; u8 b = base[(Y / K) * e->sw + X / K];
            e->pxl[k] = px[k] != b ? px[k] : 0;
        }
        free(txt); free(base);
    }
    {   /* debug: BRIG_HD_GLYPHDIR: each glyph cell and its HD version (PGM) */
        const char *dir = getenv("BRIG_HD_GLYPHDIR");
        if (dir && e->kind != 3) {   /* (sheets and rows too; labels: BRIG_HD_LABELDIR) */
            char p[1100];
            if (e->kind == 0) snprintf(p, sizeof p, "%s/glyph_%04X_%dx%d.pgm", dir, (unsigned)e->def, e->sw, e->sh);
            else snprintf(p, sizeof p, "%s/%s_%d_%dx%d.pgm", dir, e->kind == 1 ? "sheet" : "row", e->def, e->sw, e->sh);
            FILE *f = fopen(p, "wb");
            if (f) {
                fprintf(f, "P5\n%d %d\n255\n", PW * 2, PH);
                for (int Y = 0; Y < PH; Y++) {
                    for (int X = 0; X < PW; X++) fputc(e->src[(Y / K) * e->sw + X / K] * 16, f);
                    for (int X = 0; X < PW; X++) fputc(px[(size_t)Y * PW + X] * 16, f);
                }
                fclose(f);
            }
        }
    }
    if (AUDIT) audit_ent(e, alost, aring);
    if (same && e->gen == s_gen && s_atlas) { hw_text_flush(); atlas_upload(e); }   /* redrawn in place */
    else e->gen = 0;
    return 1;
}

/* A glyph cell font learns from its whole alphabet the first time one of its cells is seen, not from
 * the few letters on screen: the game builds a cell from its font in RAM (or the BIOS font) by a fixed
 * routine, so the same routine run for every letter gives exactly the cells the game would make. A
 * font learnt from four letters ("Nettle" right after a state load) had a wrong width / stroke and
 * drew the name with strokes running into each other until more text was seen. */
static void seed_learn(GFont *f) {
    Seed *sd = s_seed[f - s_gf];
    int w = f->w, h = f->h, nd = f->nodesc; unsigned ver = f->ver;
    memset(f, 0, sizeof *f);
    f->w = w; f->h = h; f->nodesc = nd; f->ver = ver;
    for (int pass = 0; pass < 2; pass++)
        for (int k = 0; k < sd->n; k++) {
            if (pass == 0) font_learn_colours(f, sd->idx[k], sd->W, sd->h);
            else font_learn_metrics(f, sd->idx[k], sd->W, sd->h, sd->u[k]);
        }
}
/* the builder run for character ch (ASCII), in a corner of RAM put back as it was; the cell's texels */
static void seed_build(RecompFn fn, int code, unsigned ch, int w, int h, u8 *idx) {
    enum { SCR = 0x801F0000u, SZ = 0x2000 };   /* cell at SCR, the text at +0x800, the stack below the end */
    static u8 keep[SZ];
    unsigned sp = s_pending, sc = s_pending_code; u32 svb = s_pending_vb, ssj = s_last_sjis; RecompFn sf = s_pending_fn;
    memcpy(keep, g_ram + (SCR & (RAM_SIZE - 1)), SZ);
    u32 sj = ch <= '9' ? 0x824Fu + (ch - '0') : ch <= 'Z' ? 0x8260u + (ch - 'A') : 0x8281u + (ch - 'a');
    Ctx t; memset(&t, 0, sizeof t);
    if (code == 1) { t.r[4] = sj; f_main_80020A74(&t); t.r[4] = t.r[2]; }
    else {
        if (code == 2) { wr8(SCR + 0x800, (u8)(sj >> 8)); wr8(SCR + 0x801, (u8)sj); wr8(SCR + 0x802, 0); }
        else { wr8(SCR + 0x800, (u8)ch); wr8(SCR + 0x801, 0); }
        t.r[4] = SCR + 0x800;
    }
    t.r[5] = SCR; t.r[29] = SCR + SZ - 64;
    fn(&t);
    for (int j = 0; j < h; j++) for (int i = 0; i < w * 4; i++) {
        u8 b = rd8(SCR + (u32)(j * w * 2 + i / 2));
        idx[j * 24 + i] = (u8)(i & 1 ? b >> 4 : b & 15);
    }
    memcpy(g_ram + (SCR & (RAM_SIZE - 1)), keep, SZ);
    s_pending = sp; s_pending_code = (int)sc; s_pending_vb = svb; s_last_sjis = ssj; s_pending_fn = sf;
}
static void font_seed(GFont *f, unsigned u, int x, int y, int w, int h) {
    int slot = (int)(f - s_gf);
    if (slot < 0 || slot >= NGF || s_seed[slot] || !s_pending_fn) return;
    Seed *sd = (Seed *)calloc(1, sizeof *sd);
    if (!sd) return;
    s_seed[slot] = sd;   /* tried once (n stays 0 if the check below fails: the font learns as it goes) */
    sd->W = w * 4; sd->h = h;
    /* the check: the builder run here makes the very cell the game just uploaded */
    unsigned a = latin(u);
    if (a >= 128 || !isalnum((int)a)) return;
    static u8 got[16 * 24], vr[16 * 24];
    seed_build(s_pending_fn, s_pending_code, a, w, h, got);
    read_texels(x, y, 0, 0, w * 4, h, vr);
    for (int j = 0; j < h; j++) for (int i = 0; i < w * 4; i++) if (got[j * 24 + i] != vr[j * w * 4 + i]) {
        if (TRACE) rt_log("[ht] cell %dx%d: the builder does not remake U+%04X, its font learns as it goes", w * 4, h, u);
        return;
    }
    static const char AL[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    for (int k = 0; AL[k]; k++) { seed_build(s_pending_fn, s_pending_code, (unsigned char)AL[k], w, h, sd->idx[k]); sd->u[k] = (unsigned char)AL[k]; }
    sd->n = (int)strlen(AL);
    seed_learn(f);
    /* a new version: the cells already made (a state's, learnt from its few letters) are redrawn by
     * the whole alphabet's rules, not left beside new ones drawn by them */
    font_publish(f); f->ver++;
    if (TRACE) rt_log("[ht] cell %dx%d: learnt from its %d letters", w * 4, h, sd->n);
}
/* a glyph cell upload: its entry (made the first time this cell content is seen) */
static void glyph_add(u64 img, unsigned u, int x, int y, int w, int h) {
    int W = w * 4;
    if (W > 24 || h > 16 || u <= ' ') return;
    for (Ent *e = ent_first(img); e; e = e->next_same) if (e->kind == 0) return;
    Ent *e = ent_add(img, 0, 0, W, h, 0, (int)u);
    read_texels(x, y, 0, 0, W, h, e->src);
    e->f = gfont(W, h);
    ent_learn(e);
    font_publish(e->f);
    if (TRACE) rt_log("[ht] glyph U+%04X cell %dx%d em %.2f base %.2f width %.2f stroke %.2f bar %.2f slant %.2f", u, W, h, e->f->em[0], e->f->base[0], e->f->wfac, e->f->stroke, e->f->bar, e->f->slant);
}
/* the labels of picture m (LIMGS) at x,y in VRAM: their entries, made once */
static void labels_add(int m, int x, int y) {
    u64 img = LIMGS[m].img;
    for (Ent *e = ent_first(img); e; e = e->next_same) if (e->kind == 3 || e->kind == 4) return;
    int n = 0;
    for (int k = 0; k < NVEC; k++) {
        if (VECS[k].im != m) continue;
        Ent *e = ent_add(img, VECS[k].x, VECS[k].y, VECS[k].w, VECS[k].h, 4, k);
        (LIMGS[m].d8 ? read_texels8 : read_texels)(x, y, VECS[k].x, VECS[k].y, VECS[k].w, VECS[k].h, e->src);
        e->f = (GFont *)calloc(1, sizeof(GFont));
        n++;
    }
    for (int k = 0; k < NLABEL; k++) {
        if (LABELS[k].im != m) continue;
        Ent *e = ent_add(img, LABELS[k].x, LABELS[k].y, LABELS[k].w, LABELS[k].h, 3, k);
        read_texels(x, y, LABELS[k].x, LABELS[k].y, LABELS[k].w, LABELS[k].h, e->src);
        e->f = (GFont *)calloc(1, sizeof(GFont));
        label_learn(e);
        n++;
    }
    rt_log("[ht] %d labels in %016llx", n, (unsigned long long)img);
    /* the picture's words and rows of figures redrawn now (a map, a battle or a state loading), not in
     * the frame each first shows: a word at 8x takes up to a few ms, and the phase change, the turn
     * banner, the first blow's damage figures (3.7 ms), the battle panel's first show ("Mp." "Hp."
     * "LV.": 2.2 ms with the unit's name) each stalled a beat */
    for (Ent *e = ent_first(img); e; e = e->next_same)
        if ((e->kind == 2 || e->kind == 3) &&   /* (pictures of words: when first drawn, their palette loaded by then) */
            (!e->px || e->K != s_K || e->ver != ent_ver(e)) &&
            !(e->fail_K == s_K && e->fail_ver == ent_ver(e)) && !ent_make(e)) {
            e->fail_K = s_K; e->fail_ver = ent_ver(e);
        }
    if (AUDIT) rt_log("[audit] so far: %d characters / labels checked, %d flagged", s_aud_n, s_aud_bad);
}
/* a known font image: its entries */
static int fontimg_add(u64 img, int x, int y, int w, int h) {
    int found = 0;
    for (int f = 0; f < NSHEET; f++) if (FONT_SHEETS[f].img == img && FONT_SHEETS[f].w == w && FONT_SHEETS[f].h == h) {
        found = 1;
        if (ent_first(img)) continue;
        Ent *e = ent_add(img, 0, 0, w * 4, h, 1, f);
        read_texels(x, y, 0, 0, w * 4, h, e->src);
        if (f == 0) {   /* the star items.c draws into the sheet's empty last cell (0x80: v 24, u 248) */
            u8 g[12][8];
            int empty = 1;
            for (int r = 0; r < 12; r++) for (int i = 0; i < 8; i++) empty &= e->src[(24 + r) * (w * 4) + 248 + i] == 0;
            if (empty && items_star_glyph(g))
                for (int r = 0; r < 12; r++) for (int i = 0; i < 8; i++) e->src[(24 + r) * (w * 4) + 248 + i] = g[r][i];
        }
        e->f = gfont(1000 + f, FONT_SHEETS[f].ch);
        ent_learn(e); font_publish(e->f);
        rt_log("[ht] font sheet %016llx: em %.2f, baseline %.2f, width %.2f, stroke %.2f, bar %.2f, slant %.2f, digits %.2f", (unsigned long long)img, e->f->em[0], e->f->base[0], e->f->wfac, e->f->stroke, e->f->bar, e->f->slant, e->f->dig_w);
    }
    for (int f = 0; f < NROW; f++) if (FONT_ROWS[f].img == img && FONT_ROWS[f].w == w && FONT_ROWS[f].h == h) {
        found = 1;
        int have = 0;
        for (Ent *e = ent_first(img); e; e = e->next_same) if (e->kind == 2 && e->def == f) have = 1;
        if (have) continue;
        int n = (int)strlen(FONT_ROWS[f].chars);
        Ent *e = ent_add(img, FONT_ROWS[f].x, FONT_ROWS[f].y, n * FONT_ROWS[f].cw, FONT_ROWS[f].ch, 2, f);
        read_texels(x, y, FONT_ROWS[f].x, FONT_ROWS[f].y, e->sw, e->sh, e->src);
        e->f = gfont(2000 + f, FONT_ROWS[f].ch);
        e->f->nodesc = !strpbrk(FONT_ROWS[f].chars, "gjpqy");
        ent_learn(e); font_publish(e->f);
        rt_log("[ht] font row in %016llx at %d,%d: em %.2f, baseline %.2f, stroke %.2f, bar %.2f, slant %.2f / %.2f, digits %.2f", (unsigned long long)img, FONT_ROWS[f].x, FONT_ROWS[f].y, e->f->em[0], e->f->base[0], e->f->stroke, e->f->bar, e->f->slant, e->f->dig_sl, e->f->dig_w);
    }
    for (int m = 0; m < NLIMG; m++)
        if (!LIMGS[m].part && img == LIMGS[m].img && w == LIMGS[m].w && h == LIMGS[m].h) { labels_add(m, x, y); found = 1; }
    return found;
}
/* a picture part (LIMGS part) found in VRAM: its labels, and a region for it */
static int part_add(int m) {
    int x = LIMGS[m].vx, y = LIMGS[m].vy, w = LIMGS[m].w, h = LIMGS[m].h;
    u64 img = fnv_rect(x, y, w, h);
    if (img != LIMGS[m].img) return 0;
    labels_add(m, x, y);
    reg_add(x, y, w, h, img, 0);
    return 1;
}
static int fontimg_dims(int w, int h) {
    for (int f = 0; f < NSHEET; f++) if (FONT_SHEETS[f].w == w && FONT_SHEETS[f].h == h) return 1;
    for (int f = 0; f < NROW; f++) if (FONT_ROWS[f].w == w && FONT_ROWS[f].h == h) return 1;
    for (int m = 0; m < NLIMG; m++) if (!LIMGS[m].part && LIMGS[m].w == w && LIMGS[m].h == h) return 1;
    return 0;
}

/* ------------------------------------------------------------------ VRAM events */
void ht_on_upload(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0 || x + w > VRAM_W || y + h > VRAM_H) { reg_drop(x, y, w, h); return; }
    reg_drop(x, y, w, h);
    if (!s_on) return;
    { static int up = -1; if (up < 0) up = getenv("BRIG_UPTRACE") != NULL;   /* debug: every upload, its place, size, hash */
      if (up) rt_log("[up] vb=%u %d,%d %dx%d %016llx", g_vblank_count, x, y, w, h, (unsigned long long)fnv_rect(x, y, w, h)); }
    if (is_glyph_cell(w, h) && s_pending && g_vblank_count - s_pending_vb < 2) {
        u64 img = fnv_rect(x, y, w, h);
        if (w * 4 <= 24 && h <= 16) font_seed(gfont(w * 4, h), s_pending, x, y, w, h);
        glyph_add(img, s_pending, x, y, w, h);
        reg_add(x, y, w, h, img, s_pending);
        s_pending = 0;
        return;
    }
    if (fontimg_dims(w, h)) {   /* only images of a known font image's size are hashed */
        u64 img = fnv_rect(x, y, w, h);
        if (fontimg_add(img, x, y, w, h)) reg_add(x, y, w, h, img, 0);
    }
    for (int m = 0; m < NLIMG; m++)   /* an upload holding a picture part (only its rows are hashed) */
        if (LIMGS[m].part && x <= LIMGS[m].vx && y <= LIMGS[m].vy && x + w >= LIMGS[m].vx + LIMGS[m].w && y + h >= LIMGS[m].vy + LIMGS[m].h)
            part_add(m);
}
void ht_on_write(int x, int y, int w, int h) { reg_drop(x, y, w, h); }
void ht_on_copy(int sx, int sy, int dx, int dy, int w, int h) {
    /* regions wholly inside the source move along */
    Region mv[32]; int n = 0;
    if (s_nreg && blk_any(sx, sy, w, h))
        for (int i = 0; i < s_nreg && n < 32; i++) {
            Region *r = &s_reg[i];
            if (r->x >= sx && r->y >= sy && r->x + r->w <= sx + w && r->y + r->h <= sy + h) mv[n++] = *r;
        }
    reg_drop(dx, dy, w, h);
    for (int i = 0; i < n; i++) reg_add(mv[i].x - sx + dx, mv[i].y - sy + dy, mv[i].w, mv[i].h, mv[i].img, mv[i].u);
}
/* VRAM replaced (state load, resync): regions whose texels are still there are kept, and their
 * entries made if this session has not seen them (a state saved with text on screen) */
/* the hash of a VRAM rect as it was uploaded: the ★ the port draws into the font sheet's empty cell
 * 0x80 each frame (items.c) is not the game's and is left out (the upload had that cell empty), or a
 * state saved with it in VRAM would not know the sheet: every word of the 8x12 font drawn as pixels */
static u64 fnv_uploaded(int x, int y, int w, int h) {
    int sx, sy;
    if (!items_star_in_vram(&sx, &sy) || sx < x || sy < y || sx + 2 > x + w || sy + 12 > y + h) return fnv_rect(x, y, w, h);
    u16 keep[12][2];
    for (int r = 0; r < 12; r++) for (int i = 0; i < 2; i++) { u16 *p = &g_vram[(sy + r) * VRAM_W + sx + i]; keep[r][i] = *p; *p = 0; }
    u64 hsh = fnv_rect(x, y, w, h);
    for (int r = 0; r < 12; r++) for (int i = 0; i < 2; i++) g_vram[(sy + r) * VRAM_W + sx + i] = keep[r][i];
    return hsh;
}
void ht_on_reset(void) {
    s_idx_dirty = 1;
    for (int i = s_nreg - 1; i >= 0; i--) {
        Region *r = &s_reg[i];
        if (!r->ndmg && fnv_uploaded(r->x, r->y, r->w, r->h) != r->img) { reg_del(i); continue; }
        if (!s_on || r->ndmg) continue;
        if (r->u) glyph_add(r->img, r->u, r->x, r->y, r->w, r->h);
        else if (!fontimg_add(r->img, r->x, r->y, r->w, r->h))
            for (int m = 0; m < NLIMG; m++) if (LIMGS[m].part && r->img == LIMGS[m].img) labels_add(m, r->x, r->y);
    }
    if (!s_on) return;
    for (int m = 0; m < NLIMG; m++) {   /* picture parts at their place that no region knows */
        int known = 0;
        for (int i = 0; i < s_nreg && !known; i++) known = s_reg[i].img == LIMGS[m].img;
        if (LIMGS[m].part && !known) part_add(m);
    }
    /* font images at their usual place that no region knows (a state from an older build) */
    for (int k = 0; k < NSHEET + NROW; k++) {
        int x = k < NSHEET ? FONT_SHEETS[k].vx : FONT_ROWS[k - NSHEET].vx, y = k < NSHEET ? FONT_SHEETS[k].vy : FONT_ROWS[k - NSHEET].vy;
        int w = k < NSHEET ? FONT_SHEETS[k].w : FONT_ROWS[k - NSHEET].w, h = k < NSHEET ? FONT_SHEETS[k].h : FONT_ROWS[k - NSHEET].h;
        int known = 0;
        for (int i = 0; i < s_nreg && !known; i++) known = s_reg[i].x == x && s_reg[i].y == y && s_reg[i].w == w && s_reg[i].h == h;
        if (known) continue;
        u64 img = fnv_uploaded(x, y, w, h);
        if (fontimg_add(img, x, y, w, h)) reg_add(x, y, w, h, img, 0);
    }
}

/* ------------------------------------------------------------------ drawing */
/* a small 4-bit sprite whose texels are all 0 (transparent: draws nothing, such as a space) */
int ht_blank(u32 tp, int umin, int vmin, int umax, int vmax) {
    if (((tp >> 7) & 3) != 0 || umax - umin > 31 || vmax - vmin > 31 || umax < umin || vmax < vmin) return 0;
    int bx = (tp & 15) * 64, by = ((tp >> 4) & 1) * 256;
    for (int v = vmin; v <= vmax; v++) for (int u = umin; u <= umax; u++)
        if ((g_vram[((by + v) & 511) * VRAM_W + ((bx + u / 4) & 1023)] >> ((u & 3) * 4)) & 15) return 0;
    return 1;
}
static Ent *s_lk; static int s_lk_u, s_lk_k, s_lk_cw;   /* what ht_lookup last found (for ht_lay): entry, cell */
int ht_lay(float *ox, float *adv, int *cw, int *cu, int *gl, int *gr, int *cls) {
    Ent *e = s_lk;
    if (!e || s_lk_k < 0 || !e->lc || !e->lc[s_lk_k].ok) return 0;
    const LayC *c = &e->lc[s_lk_k];
    *ox = c->ox; *adv = c->adv; *cw = s_lk_cw; *cu = s_lk_u; *gl = c->gl; *gr = c->gr; *cls = c->cls;
    return 1;
}
/* how far above the game's baseline the HD letters of what ht_lookup last found sit (cell px): a mark
 * set beside them moves up as much */
float ht_lay_rise(void) {
    const Ent *e = s_lk;
    if (!e || e->kind >= 3 || !e->f || e->f->gbase <= 0 || e->f->base[0] <= 0) return 0;
    return e->f->gbase - e->f->base[0];
}
/* ht_letters(1): ht_lookup gives a plate label's letters alone ("LV." without its plate: drawn over the
 * plate's HD picture), and nothing for anything else */
static int s_letters;
void ht_letters(int on) { s_letters = on; }
int ht_lookup(u32 tp, u32 clut, int umin, int vmin, int umax, int vmax, u32 out[4]) {
    (void)clut;
    s_lk = NULL;
    const int d8 = (tp >> 7) & 3, tpw = d8 ? 2 : 4;   /* text is 4-bit, or words in an 8-bit picture (VECS) */
    if (!s_on || !s_nreg || d8 > 1) return 0;
    int bx = (tp & 15) * 64, by = ((tp >> 4) & 1) * 256;
    int x0 = bx + umin / tpw, x1 = bx + umax / tpw, y0 = by + vmin, y1 = by + vmax;
    if (x0 < 0 || y0 < 0 || x0 >= VRAM_W || y0 >= VRAM_H || !s_blk[y0 >> 6][x0 >> 6]) return 0;
    if (s_idx_dirty) idx_build();
    const Region *r = NULL;
    int b = (y0 >> 6) * 16 + (x0 >> 6);
    for (int j = s_bstart[b]; j < s_bstart[b + 1]; j++) {
        const Region *q = &s_reg[s_blist[j]];
        if (x0 >= q->x && x1 < q->x + q->w && y0 >= q->y && y1 < q->y + q->h) {
            for (int d = 0; d < q->ndmg; d++)
                if (x0 < q->dmg[d][2] && q->dmg[d][0] <= x1 && y0 < q->dmg[d][3] && q->dmg[d][1] <= y1) return 0;
            r = q;
            break;
        }
    }
    if (!r) return 0;
    int ou = (r->x - bx) * tpw, ov = r->y - by;         /* the image's origin in the page, in texels */
    int u0 = umin - ou, v0 = vmin - ov, u1 = umax - ou, v1 = vmax - ov;
    Ent *e = ent_first(r->img);
    for (; e; e = e->next_same) {
        if (!(u0 >= e->sx && u1 < e->sx + e->sw && v0 >= e->sy && v1 < e->sy + e->sh)) continue;
        if (d8 != (e->kind == 4 && LIMGS[VECS[e->def].im].d8)) continue;
        if (e->kind == 2) {   /* a row's blank cells are not its own (the level-up "+" sits in one: its label) */
            const char *cs = FONT_ROWS[e->def].chars; int cw = FONT_ROWS[e->def].cw, own = 1;
            for (int c = (u0 - e->sx) / cw; c <= (u1 - e->sx) / cw && own; c++) if (cs[c] == ' ') own = 0;
            if (!own) continue;
        }
        break;
    }
    if (!e && !d8)   /* a label, or a part of one, the game draws with a blank column or row more than its ink ("Mov.",
               * "Decide"; "PARTY" of "LEADER|STOCK|PARTY", the ORDER screen's stock view: a column past it) */
        for (e = ent_first(r->img); e; e = e->next_same) {
            if (e->kind != 3 || u1 < e->sx || v1 < e->sy || u0 > e->sx + e->sw - 1 || v0 > e->sy + e->sh - 1) continue;
            if (u0 < e->sx - 4 || v0 < e->sy - 4 || u1 > e->sx + e->sw - 1 + 4 || v1 > e->sy + e->sh - 1 + 4) continue;
            int blank = 1;
            for (int v = vmin; v <= vmax && blank; v++) for (int u = umin; u <= umax; u++) {
                int lu = u - ou, lv = v - ov;
                if (lu >= e->sx && lu < e->sx + e->sw && lv >= e->sy && lv < e->sy + e->sh) continue;
                if ((g_vram[((by + v) & 511) * VRAM_W + ((bx + u / 4) & 1023)] >> ((u & 3) * 4)) & 15) { blank = 0; break; }
            }
            if (blank) break;
        }
    if (!e) return 0;
    if (!e->px || e->K != s_K || e->ver != ent_ver(e)) {   /* first use, other scale, or its font settled more */
        if (e->fail_K == s_K && e->fail_ver == ent_ver(e)) return 0;
        if (e->px && e->ver != ent_ver(e) && TRACE) rt_log("[ht] redraw %016llx (font settled)", (unsigned long long)e->img);
        if (!ent_make(e)) {
            e->fail_K = s_K; e->fail_ver = ent_ver(e);
            free(e->px); e->px = NULL; free(e->pxl); e->pxl = NULL;   /* (an older version would not match its font any more) */
            return 0;
        }
    }
    if (!e->px) return 0;
    if (!ensure_atlas()) return 0;
    if (e->gen != s_gen) {
        if (!atlas_alloc(e->sw * e->K, e->sh * e->K, &e->ax, &e->ay)) return 0;
        e->gen = s_gen; atlas_upload_px(e, e->ax, e->ay, e->px); s_loads++;
    }
    if (s_letters) {   /* ht_letters: a plate's letters alone */
        if (e->kind != 3 || !e->pxl) return 0;
        if (e->genl != s_gen) {
            if (!atlas_alloc(e->sw * e->K, e->sh * e->K, &e->axl, &e->ayl)) return 0;
            if (e->gen != s_gen) return 0;   /* (the atlas was emptied for it: the plate's place went too) */
            e->genl = s_gen; atlas_upload_px(e, e->axl, e->ayl, e->pxl);
        }
        out[0] = (u32)e->axl | ((u32)e->ayl << 16);
        out[1] = (u32)e->K;
        out[2] = ((u32)(ou + e->sx) & 0xFFFF) | ((u32)(ov + e->sy) << 16);
        out[3] = (u32)e->sw | ((u32)e->sh << 16);
        s_lk = NULL;
        return 1;
    }
    out[0] = (u32)e->ax | ((u32)e->ay << 16);
    out[1] = (u32)e->K;
    out[2] = ((u32)(ou + e->sx) & 0xFFFF) | ((u32)(ov + e->sy) << 16);
    out[3] = (u32)e->sw | ((u32)e->sh << 16);
    s_lk = e; s_lk_k = -1;
    if (e->kind == 0) { s_lk_k = 0; s_lk_u = ou + e->sx; s_lk_cw = e->sw; }
    else if (e->kind == 1) {   /* a sheet: the sprite must be one cell, from its left column */
        const int cw = FONT_SHEETS[e->def].cw, ch = FONT_SHEETS[e->def].ch, cols = FONT_SHEETS[e->def].cols;
        int ru = u0 - e->sx, rv = v0 - e->sy;
        if (ru >= 0 && rv >= 0 && ru % cw == 0 && (u1 - e->sx) / cw == ru / cw && (v1 - e->sy) / ch == rv / ch) {
            int k = (rv / ch) * cols + ru / cw;
            if (k < cols * FONT_SHEETS[e->def].rows) { s_lk_k = k; s_lk_u = ou + e->sx + ru; s_lk_cw = cw; }
        }
    }
    s_hits++;
    return 1;
}

/* ------------------------------------------------------------------ settings, state, stats */
/* the game's own layout, tidied where the HD text shows it up (hook_list "imm:" entries) */
int ht_imm(u32 addr, s32 *value) {
    if (!s_on) return 0;
    /* battle panel: the 3 dots under the level plate start at x 110, left of the plate (ink 113..143):
     * 4 px right (the user's choice: 5 centres them exactly, 3 was too little). ORDER's (1 px off) stay */
    u32 ovl = rd32(0x800B6838u);
    if (addr == 0x800BA3FCu && ovl == 6) { *value += 4; return 1; }
    /* battle lists of a name and a figure (magic...): the first row at the window's top + 9; 1 px lower
     * (the user's eye: the HD line sat high in its bar) */
    if (ovl == 6 && (addr == 0x800C6340u || addr == 0x800C7A98u)) { *value += 1; return 1; }
    /* lists of a name and a figure (magic and its MP cost...): the name (font sheet, 8x12) at y, the figure
     * (8x8 row) at y + 4, the two baselines 1 px apart in the game. The HD name sits higher in its cell
     * (room for its descenders): the figure goes where its baseline meets the name's */
    if ((ovl == 6 && (addr == 0x800C63E8u || addr == 0x800C7B2Cu)) || (ovl == 5 && addr == 0x800CA5B8u)) {
        const GFont *nm = NULL, *fg = NULL;
        for (int i = 0; i < NGF; i++) {
            if (s_gf[i].w == 1000 && s_gf[i].h == FONT_SHEETS[0].ch) nm = &s_gf[i];
            if (s_gf[i].w == 2000 && s_gf[i].h == FONT_ROWS[0].ch) fg = &s_gf[i];
        }
        if (!nm || !fg || nm->base[0] <= 0 || fg->base[0] <= 0) return 0;
        *value = (s32)lroundf(nm->base[0] - fg->base[0]);
        return 1;
    }
    return 0;
}
void ht_configure(int on) {
    if (on != s_on) hw_text_flush();
    s_on = on;
}
/* the HD font family (settings): the fonts' sizes are learnt again with it and everything redrawn */
void ht_set_font(int family) {
    if (!kanji_hd_set_family(family)) return;
    s_fam_gen++;
    for (int i = 0; i < NGF; i++) if (s_gf[i].w) {
        int w = s_gf[i].w, h = s_gf[i].h, nd = s_gf[i].nodesc; unsigned ver = s_gf[i].ver;
        memset(&s_gf[i], 0, sizeof s_gf[i]);
        s_gf[i].w = w; s_gf[i].h = h; s_gf[i].nodesc = nd; s_gf[i].ver = ver + 1;
    }
    for (int i = 0; i < s_all_n; i++) {
        Ent *e = s_all[i];
        if (e->kind == 3) { unsigned ver = e->f->ver; memset(e->f, 0, sizeof *e->f); e->f->ver = ver + 1; label_learn(e); }
        else ent_learn(e);
    }
    for (int i = 0; i < NGF; i++) if (s_gf[i].w && seeded(&s_gf[i])) seed_learn(&s_gf[i]);
    for (int i = 0; i < NGF; i++) if (s_gf[i].w) font_publish(&s_gf[i]);
    for (int i = 0; i < s_all_n; i++) { Ent *e = s_all[i]; free(e->px); e->px = NULL; free(e->pxl); e->pxl = NULL; e->fail_K = 0; e->fail_ver = 0; }
    atlas_clear();
}
void ht_set_scale(int scale) {
    if (scale < 2) scale = 2;
    if (scale > 16) scale = 16;
    if (scale == s_K) return;
    s_K = scale;
    atlas_clear();   /* entries are made again at the new size when drawn */
}
void ht_stats(char *buf, int n) {
    snprintf(buf, (size_t)n, "%d text images, %d drawn, %d loaded", s_all_n, s_hits, s_loads);
}
/* save states: where the text images are (and which character each glyph cell is), so a state
 * loaded with text on screen shows it in HD. Optional trailing section "HTX1"; other sections
 * (older builds) are ignored. */
void hd_state(StateIO *s) {
    if (s->err) return;
    if (!s->load) {
        u32 magic = 0x31585448u, n = (u32)s_nreg;
        ST(s, magic); ST(s, n);
        for (int i = 0; i < s_nreg; i++) ST(s, s_reg[i]);
        return;
    }
    u32 magic = 0, n = 0;
    s_nreg = 0; memset(s_blk, 0, sizeof s_blk); s_idx_dirty = 1;
    if (fread(&magic, 4, 1, s->f) != 1 || magic != 0x31585448u || fread(&n, 4, 1, s->f) != 1) return;
    for (u32 i = 0; i < n; i++) {
        Region r;
        if (fread(&r, sizeof r, 1, s->f) != 1) break;
        if (s_nreg < MAX_REG) { s_reg[s_nreg++] = r; blk_mark(&r, 1); }
    }
}
