/* HD castles on the strategy map: see castles.h.
 *
 * The castles are known from the disc: the four atlases of MAP/SR_MAP.BIN (4-bit, 256x256, 16
 * palettes each, at VRAM pages 320..512, 0). Two castles in the first, each a set of atlas cells as
 * the map puts them together (the square one around the joint of four cells, the hexagon one 3x2
 * cells in a row). The castle's own texels are the stone colours (indices 10-14 of palette 0: no
 * ground, road or shadow uses them; 15 is water on some maps). Every cell of any atlas whose stone
 * texels are those of a castle seen through the cell at some texel offset (both ways, a few may
 * differ) shows that part of it: the copies with other roads, a moat, on a river (Lidney), or set
 * a few texels off (Thala) are found that way.
 *
 * Drawing: a quad sampling one such cell (its texels in VRAM equal the cell's, its CLUT's stone
 * colours greys like the castle's: the regions' palettes, the winter map, fades) is drawn from two
 * images of the cell at the render scale: the HD castle (premultiplied RGBA, its transparency) and
 * the ground under it (a palette index per pixel: the cell's texels, under the castle the ground next
 * to them carried in). The shader colours the ground through the quad's own CLUT and lays the castle
 * over it, toned like the CLUT's stone colours. So a castle keeps whatever ground its cell has in
 * whatever season. HD files: <data folder>/hd/castles/square.png and hex.png, the castle alone on a
 * transparent background (any size with the castle's aspect: 32x32 and 48x32 texels; an image
 * without transparency is drawn only on the game's castle texels), read on a worker thread when the
 * option is on. */
#include "castles.h"
#include "gpu.h"
#include "hle.h"
#include "gl_funcs.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STBI_ONLY_PNG
#define STBI_NO_STDIO_WRAPPERS
#include "stb_image.h"           /* (the implementation is in portraits.c) */

typedef struct {
    const char *file;            /* in the HD folder */
    int w, h;                    /* texels */
    int cells[6][2];             /* atlas cells (u, v), row by row, as the map puts them together */
    u8 idx[32][48];              /* the castle's texels (palette indices) */
    float mask[32][48];          /* castle texels (the HD image's weight when it has no transparency) */
} Castle;
static Castle s_castle[2] = {
    { "square.png", 32, 32, { { 152, 88 }, { 216, 24 }, { 152, 120 }, { 168, 88 } } },
    { "hex.png", 48, 32, { { 152, 24 }, { 168, 24 }, { 184, 24 }, { 152, 40 }, { 168, 40 }, { 184, 40 } } },
};

typedef struct {
    int atlas, u, v;             /* atlas (0-3) and cell (texels) */
    int castle, ox, oy;          /* the part of a castle it shows: castle texel = cell texel + (ox, oy) */
    u16 words[16][4];            /* its texels as in VRAM (4 per word) */
    u8 ground[16][16];           /* its texels, the castle's replaced by the ground around them */
    int seen;                    /* drawn once (BRIG_CS_TRACE) */
    int sx, sy;                  /* its place in the cells' textures (pixels), sx -1: not there */
} Cell;
#define NCELL 64
static Cell s_cell[NCELL];
static int s_ncell;
static s8 s_cellmap[4][16][16];  /* atlas, cell (u - 8) / 16, (v - 8) / 16 -> index + 1 */

#define NATLAS 4
static u8 s_atlases[NATLAS][256][256];   /* the atlases, palette indices */
#define s_atlas s_atlases[0]
static u16 s_pal0[16];
static float s_stone[3];         /* palette 0's stone colours 10-14, summed per channel */
static int s_on, s_trace, s_scale = 1, s_known;
static int s_want_scale, s_made_scale;   /* scale asked for / the cells' images are made for */
static int s_have_hd;                     /* images made from at least one HD file */
static u8 *s_apx, *s_gpx;                 /* the cells' textures (castle RGBA, ground R8), until uploaded */
static int s_aw, s_ah, s_ak;              /* their size, pixels per texel */
static int s_tw, s_th, s_tk;              /* the same for the GL textures */
static GLuint s_atex, s_gtex;
static char s_dir[1100];
static SDL_mutex *s_mx;
static SDL_cond *s_cv;
static SDL_Thread *s_worker;

const char *cs_dir(void) { return s_dir; }
unsigned cs_ground_tex(void) { return s_gtex; }

int cs_count(int *have) {
    if (have) {
        int n = 0; char p[1200];
        for (int c = 0; c < 2; c++) {
            snprintf(p, sizeof p, "%s%s", s_dir, s_castle[c].file);
            FILE *f = fopen(p, "rb"); if (f) { n++; fclose(f); }
        }
        *have = n;
    }
    return 2;
}

static int castle_texel(int i) { return i >= 10 && i <= 14; }

/* the castle's texel at (x, y), or -1 outside it */
static int ref_at(const Castle *C, int x, int y) { return x < 0 || y < 0 || x >= C->w || y >= C->h ? -1 : C->idx[y][x]; }

void cs_init(void) {
    s_trace = getenv("BRIG_CS_TRACE") != NULL;
    const char *e = getenv("BRIG_HD_CASTLES");
    if (e && *e) snprintf(s_dir, sizeof s_dir, "%s%s", e, e[strlen(e) - 1] == '/' ? "" : "/");
    else {
        char *pref = SDL_GetPrefPath("PortGamePC", "Brigandine");
        snprintf(s_dir, sizeof s_dir, "%shd/castles/", pref ? pref : "");
        if (pref) SDL_free(pref);
    }
    u32 lba, size;
    if (!disc_find_file("MAP\\SR_MAP.BIN", &lba, &size) || size < 0x8100) {
        rt_log("[castles] MAP/SR_MAP.BIN not found: no HD castles");
        return;
    }
    u8 d[0x8220];                                   /* a TIM: CLUT 16x16 + 64 words x 256 */
    for (int t = 0; t < NATLAS; t++) {
        u32 at = (u32)t * sizeof d;                  /* the atlases one after another */
        if (at + sizeof d > size) break;
        for (u32 o = 0; o < sizeof d; ) {
            u8 sec[2048]; u32 so = (at + o) % 2048, n = 2048 - so;
            if (n > sizeof d - o) n = sizeof d - o;
            disc_read_sector(lba + (at + o) / 2048, sec);
            memcpy(d + o, sec + so, n); o += n;
        }
        u32 m, fl, L; u16 hdr[4];
        memcpy(&m, d, 4); memcpy(&fl, d + 4, 4);
        if (m != 0x10 || fl != 8) { rt_log("[castles] SR_MAP.BIN: unexpected TIM %d", t); return; }
        memcpy(&L, d + 8, 4); memcpy(hdr, d + 12, 8);
        if (hdr[2] != 16 || L != 12 + 16u * hdr[3] * 2) return;
        if (t == 0) {
            memcpy(s_pal0, d + 20, 32);
            for (int i = 10; i < 15; i++)
                for (int k = 0; k < 3; k++) s_stone[k] += (float)((s_pal0[i] >> (5 * k)) & 31);
        }
        u32 p = 8 + L;
        memcpy(&L, d + p, 4); memcpy(hdr, d + p + 4, 8);
        if (hdr[2] != 64 || hdr[3] != 256 || p + 12 + 64 * 256 * 2 > sizeof d) return;
        const u8 *ix = d + p + 12;
        for (int y = 0; y < 256; y++)
            for (int x = 0; x < 256; x++) { u8 b = ix[y * 128 + x / 2]; s_atlases[t][y][x] = x & 1 ? b >> 4 : b & 15; }
    }

    /* the castles' texels */
    for (int c = 0; c < 2; c++) {
        Castle *C = &s_castle[c];
        int cols = C->w / 16;
        for (int k = 0; k < cols * (C->h / 16); k++)
            for (int y = 0; y < 16; y++)
                for (int x = 0; x < 16; x++)
                    C->idx[(k / cols) * 16 + y][(k % cols) * 16 + x] = s_atlas[C->cells[k][1] + y][C->cells[k][0] + x];
        for (int y = 0; y < C->h; y++)
            for (int x = 0; x < C->w; x++) C->mask[y][x] = castle_texel(C->idx[y][x]) ? 1.0f : 0.0f;
    }
    /* every atlas cell showing a part of a castle (16x16 cells from 8, 8), at any texel offset: its
     * stone texels are the castle's there, and the castle's are stone in it; sets with a road or a
     * moat along the castle differ in a few */
    memset(s_cellmap, 0, sizeof s_cellmap);
    for (int t = 0; t < NATLAS; t++)
    for (int cv = 8; cv + 16 <= 256; cv += 16)
        for (int cu = 8; cu + 16 <= 256; cu += 16) {
            u8 (*A)[256] = s_atlases[t];
            int stone = 0;
            for (int y = 0; y < 16; y++)
                for (int x = 0; x < 16; x++) stone += castle_texel(A[cv + y][cu + x]);
            if (stone < 12) continue;
            int best = -1, bc = 0, bx = 0, by = 0, bn = 0;
            for (int c = 0; c < 2; c++) {
                const Castle *C = &s_castle[c];
                for (int oy = -15; oy < C->h; oy++)
                    for (int ox = -15; ox < C->w; ox++) {
                        int n = 0, off = 0;
                        for (int y = 0; y < 16 && off <= 4; y++)
                            for (int x = 0; x < 16 && off <= 4; x++) {
                                int a = A[cv + y][cu + x], r = ref_at(C, ox + x, oy + y);
                                if (r >= 0 && castle_texel(r)) { n++; off += a != r; }
                                else off += castle_texel(a);
                            }
                        if (n < 12 || off > 4 || off * 20 > n) continue;
                        /* the least differing; at equal, offsets on the cell grid first (the castle's own cells) */
                        int grid = (ox & 15) == 0 && (oy & 15) == 0;
                        if (best < 0 || off < best || (off == best && grid && ((bx & 15) || (by & 15))))
                            { best = off; bc = c; bx = ox; by = oy; bn = n; }
                    }
            }
            if (best < 0 || s_ncell == NCELL) continue;
            Cell *E = &s_cell[s_ncell];
            memset(E, 0, sizeof *E);
            E->atlas = t; E->u = cu; E->v = cv; E->castle = bc; E->ox = bx; E->oy = by; E->sx = -1;
            for (int y = 0; y < 16; y++)
                for (int w = 0; w < 4; w++) {
                    u16 word = 0;
                    for (int k = 0; k < 4; k++) word |= (u16)(A[cv + y][cu + w * 4 + k] << (4 * k));
                    E->words[y][w] = word;
                }
            /* its ground: the castle's texels take the ground next to them, grown in from the cell's
             * own ground texels (the most common among the 4 neighbours) */
            for (int y = 0; y < 16; y++)
                for (int x = 0; x < 16; x++) E->ground[y][x] = A[cv + y][cu + x];
            for (int pass = 0; pass < 32; pass++) {
                u8 next[16][16]; int left = 0;
                memcpy(next, E->ground, sizeof next);
                for (int y = 0; y < 16; y++)
                    for (int x = 0; x < 16; x++) {
                        if (!castle_texel(E->ground[y][x])) continue;
                        int cnt[16] = { 0 }, g = -1;
                        static const int d4[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
                        for (int k = 0; k < 4; k++) {
                            int xx = x + d4[k][0], yy = y + d4[k][1];
                            if (xx < 0 || yy < 0 || xx > 15 || yy > 15 || castle_texel(E->ground[yy][xx])) continue;
                            int q = E->ground[yy][xx];
                            if (++cnt[q] && (g < 0 || cnt[q] > cnt[g])) g = q;
                        }
                        if (g >= 0) next[y][x] = (u8)g; else left++;
                    }
                memcpy(E->ground, next, sizeof next);
                if (!left) break;
            }
            s_cellmap[t][(cu - 8) / 16][(cv - 8) / 16] = (s8)(++s_ncell);
            if (s_trace) rt_log("[castles] atlas %d cell %d,%d = %s at %d,%d (%d castle texels, %d differ)", t, cu, cv, s_castle[bc].file, bx, by, bn, best);
        }
    s_known = s_ncell > 0;
    int have = 0; cs_count(&have);
    rt_log("[castles] %d castle cells in SR_MAP.BIN, %d of 2 HD files in %s", s_ncell, have, s_dir);
}

/* ---------------------------------------------------------------- making the cells (worker) */
static u8 *read_png(const char *name, int *w, int *h) {
    char path[1200]; snprintf(path, sizeof path, "%s%s", s_dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    u8 *buf = sz > 0 ? (u8 *)malloc((size_t)sz) : NULL, *raw = NULL;
    int c = 0;
    if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz) raw = stbi_load_from_memory(buf, (int)sz, w, h, &c, 4);
    free(buf); fclose(f);
    return raw;
}
/* area-average downscale RGBA (sw x sh -> dw x dh), dw <= sw, dh <= sh; colours weighed by alpha */
static void shrink(const u8 *s, int sw, int sh, u8 *d, int dw, int dh) {
    for (int y = 0; y < dh; y++) {
        float fy0 = (float)y * sh / dh, fy1 = (float)(y + 1) * sh / dh;
        for (int x = 0; x < dw; x++) {
            float fx0 = (float)x * sw / dw, fx1 = (float)(x + 1) * sw / dw, acc[4] = { 0 }, wt = 0;
            for (int yy = (int)fy0; yy < sh && yy < fy1; yy++) {
                float wy = (yy + 1 < fy1 ? yy + 1 : fy1) - (yy > fy0 ? yy : fy0);
                for (int xx = (int)fx0; xx < sw && xx < fx1; xx++) {
                    float wx = (xx + 1 < fx1 ? xx + 1 : fx1) - (xx > fx0 ? xx : fx0), k = wx * wy;
                    const u8 *p = s + ((size_t)yy * sw + xx) * 4;
                    float ka = k * p[3];
                    for (int c = 0; c < 3; c++) acc[c] += p[c] * ka;
                    acc[3] += ka; wt += k;
                }
            }
            u8 *o = d + ((size_t)y * dw + x) * 4;
            for (int c = 0; c < 3; c++) o[c] = acc[3] > 0 ? (u8)(acc[c] / acc[3] + 0.5f) : 0;
            o[3] = wt > 0 ? (u8)(acc[3] / wt + 0.5f) : 0;
        }
    }
}
static float mask_at(const Castle *C, float x, float y) {   /* bilinear, texel centres at .5 */
    x -= 0.5f; y -= 0.5f;
    int x0 = (int)SDL_floorf(x), y0 = (int)SDL_floorf(y);
    float fx = x - x0, fy = y - y0, v = 0;
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            int xx = x0 + i, yy = y0 + j;
            if (xx < 0 || yy < 0 || xx >= C->w || yy >= C->h) continue;
            v += C->mask[yy][xx] * (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
        }
    return v;
}
static int worker(void *arg) {
    (void)arg;
    SDL_LockMutex(s_mx);
    for (;;) {
        if (s_want_scale == s_made_scale || !s_on) { SDL_CondWait(s_cv, s_mx); continue; }
        int k = s_want_scale;
        SDL_UnlockMutex(s_mx);
        u8 *img[2] = { NULL, NULL }; int kk[2] = { 0, 0 }, got = 0, clear[2] = { 0, 0 };
        for (int c = 0; c < 2; c++) {
            const Castle *C = &s_castle[c];
            int w = 0, h = 0;
            u8 *raw = read_png(C->file, &w, &h);
            if (!raw) { if (s_trace) rt_log("[castles] no %s%s", s_dir, C->file); continue; }
            int kc = k;                                       /* pixels per texel: the scale, if the file has them */
            while (kc > 1 && (C->w * kc > w || C->h * kc > h)) kc--;
            for (size_t i = 0; i < (size_t)w * h && !clear[c]; i++) clear[c] = raw[i * 4 + 3] < 250;
            img[c] = (u8 *)malloc((size_t)C->w * kc * C->h * kc * 4);
            if (img[c]) { shrink(raw, w, h, img[c], C->w * kc, C->h * kc); kk[c] = kc; got++; }
            stbi_image_free(raw);
            if (s_trace) rt_log("[castles] %s read (%dx%d -> %dx%d, %s)", C->file, w, h, C->w * kc, C->h * kc,
                                clear[c] ? "transparent background" : "no transparency: castle texels only");
        }
        /* two textures for all the cells (castle polygons in a row share a batch): the castle
         * (premultiplied RGBA) and the ground (palette index). A cell's quad spans u umin..umin+15:
         * the game shows 15 of its 16 texels (the last column and row are never drawn, the pixel art
         * is made for that). The HD castle has all 16 per cell, so a cell's slot holds them over
         * those 15 units (kc pixels each); the ground keeps the texels the game shows. Slots are
         * 17x17 units, the edge repeated around (no bleeding from the next one when filtered). */
        int kc = 0;
        for (int c = 0; c < 2; c++) if (img[c] && (!kc || kk[c] < kc)) kc = kk[c];
        int cols = 1;
        while (cols * cols < s_ncell) cols++;
        int rows = (s_ncell + cols - 1) / cols, P = 17 * (kc ? kc : 1);
        int aw = cols * P, ah = rows * P;
        u8 *apx = kc ? (u8 *)calloc((size_t)aw * ah, 4) : NULL, *gpx = kc ? (u8 *)calloc((size_t)aw * ah, 1) : NULL;
        static int slot[NCELL][2];
        for (int i = 0; i < s_ncell && apx && gpx; i++) {
            const Cell *E = &s_cell[i];
            const Castle *C = &s_castle[E->castle];
            slot[i][0] = -1;
            if (!img[E->castle]) continue;
            int ks = kk[E->castle], cw = C->w * ks, chh = C->h * ks;
            int sx = (i % cols) * P + kc, sy = (i / cols) * P + kc;   /* the cell's top left, texture pixels */
            slot[i][0] = sx; slot[i][1] = sy;
            for (int y = -kc; y < 16 * kc; y++)
                for (int x = -kc; x < 16 * kc; x++) {
                    int cx = x < 0 ? 0 : x >= 15 * kc ? 15 * kc - 1 : x, cy = y < 0 ? 0 : y >= 15 * kc ? 15 * kc - 1 : y;
                    float ux = (cx + 0.5f) / kc, uy = (cy + 0.5f) / kc;          /* units, 0..15 */
                    float tx = E->ox + ux * 16.0f / 15.0f, ty = E->oy + uy * 16.0f / 15.0f;   /* castle texels */
                    float a = 0, rgb[3] = { 0, 0, 0 };
                    if (tx >= 0 && ty >= 0 && tx < C->w && ty < C->h) {
                        int hx = (int)(tx * ks), hy = (int)(ty * ks);
                        if (hx > cw - 1) hx = cw - 1;
                        if (hy > chh - 1) hy = chh - 1;
                        const u8 *hp = img[E->castle] + ((size_t)hy * cw + hx) * 4;
                        a = clear[E->castle] ? hp[3] / 255.0f : mask_at(C, tx, ty);
                        for (int ch = 0; ch < 3; ch++) rgb[ch] = hp[ch];
                    }
                    size_t o = (size_t)(sy + y) * aw + (sx + x);
                    for (int ch = 0; ch < 3; ch++) apx[o * 4 + ch] = (u8)(rgb[ch] * a + 0.5f);
                    apx[o * 4 + 3] = (u8)(a * 255.0f + 0.5f);
                    gpx[o] = E->ground[(int)uy][(int)ux];
                }
        }
        free(img[0]); free(img[1]);
        if (!apx || !gpx) { free(apx); free(gpx); apx = gpx = NULL; }
        SDL_LockMutex(s_mx);
        free(s_apx); free(s_gpx);
        s_apx = apx; s_gpx = gpx; s_aw = aw; s_ah = ah; s_ak = kc;   /* (the GL textures are filled at the next lookup) */
        for (int i = 0; i < s_ncell; i++) { s_cell[i].sx = apx ? slot[i][0] : -1; s_cell[i].sy = apx ? slot[i][1] : 0; }
        s_made_scale = k; s_have_hd = apx != NULL;
        if (s_trace) rt_log("[castles] cells made for %dx (%d HD files)", k, got);
    }
}

static void kick(void) {
    if (!s_known || !s_on || s_scale < 2) return;
    if (!s_mx) {
        s_mx = SDL_CreateMutex(); s_cv = SDL_CreateCond();
        s_worker = SDL_CreateThread(worker, "castles", NULL);
    }
    SDL_LockMutex(s_mx);
    s_want_scale = s_scale;
    s_made_scale = 0;                                  /* made again: files may have been copied in since */
    SDL_CondSignal(s_cv);
    SDL_UnlockMutex(s_mx);
}
void cs_configure(int on) { s_on = on; kick(); }
void cs_set_scale(int scale) {
    scale = scale < 1 ? 1 : scale > 16 ? 16 : scale;
    if (scale == s_scale) return;
    s_scale = scale; kick();
}

/* ---------------------------------------------------------------- lookup (GL thread) */
static void upload(GLuint *tex, GLint ifmt, GLenum fmt, int w, int h, const u8 *px, GLint filter) {
    if (!*tex) glGenTextures(1, tex);
    glBindTexture(GL_TEXTURE_2D, *tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, fmt, GL_UNSIGNED_BYTE, px);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}
int cs_lookup(u32 tpage, u32 clut, int umin, int vmin, int umax, int vmax, u32 out[4]) {
    if (!s_on || !s_have_hd || ((tpage >> 7) & 3) != 0) return 0;
    if (umin < 8 || vmin < 8 || (umin - 8) % 16 || (vmin - 8) % 16 || umax > umin + 15 || vmax > vmin + 15) return 0;
    int t = (int)(tpage & 15) - 5;                     /* the atlases are at pages 320, 384, 448, 512 (y 0) */
    if (t < 0 || t >= NATLAS || ((tpage >> 4) & 1)) return 0;
    int ci = s_cellmap[t][(umin - 8) / 16][(vmin - 8) / 16];
    if (!ci) return 0;
    Cell *E = &s_cell[ci - 1];
    /* its texels in this page */
    int bx = (int)(tpage & 15) * 64 + umin / 4, by = (int)((tpage >> 4) & 1) * 256 + vmin;
    if (bx + 4 > VRAM_W || by + 16 > VRAM_H) return 0;
    for (int y = 0; y < 16; y++)
        if (memcmp(&g_vram[(by + y) * VRAM_W + bx], E->words[y], 8)) return 0;
    /* the CLUT: its stone colours must be greys, darkest to lightest like the castle's (the same
     * texels with another palette are other ground); the castle is toned like them */
    const u16 *c = &g_vram[((clut >> 6) & 0x1FF) * VRAM_W + (clut & 0x3F) * 16];
    float sum[3] = { 0, 0, 0 }, prev = -1;
    for (int i = 10; i < 15; i++) {
        int r = c[i] & 31, g = (c[i] >> 5) & 31, b = (c[i] >> 10) & 31;
        int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
        if (mx > 3 && (mx - mn) * 100 > mx * 45) return 0;            /* coloured: not stone */
        float lum = (float)(r + g + b);
        if (i != 11) { if (lum + 3 < prev) return 0; prev = lum; }
        sum[0] += (float)r; sum[1] += (float)g; sum[2] += (float)b;
    }
    u32 s3[3];
    for (int k = 0; k < 3; k++) {
        float r = s_stone[k] > 0 ? sum[k] / s_stone[k] : 1.0f;
        if (r > 2) r = 2;
        s3[k] = (u32)(r * 256 + 0.5f);
    }
    u32 sc = s3[0] | (s3[1] << 10) | (s3[2] << 20);
    if (s_trace && !E->seen) {
        E->seen = 1;
        rt_log("[castles] drawn: atlas %d cell %d,%d of %s, CLUT %d,%d, tone %u %u %u", E->atlas, E->u, E->v, s_castle[E->castle].file,
               (int)(clut & 0x3F) * 16, (int)((clut >> 6) & 0x1FF), s3[0], s3[1], s3[2]);
    }
    SDL_LockMutex(s_mx);
    if (s_apx && s_gpx) {                              /* made: (re)fill the textures */
        upload(&s_atex, GL_RGBA8, GL_RGBA, s_aw, s_ah, s_apx, GL_LINEAR);
        upload(&s_gtex, GL_R8, GL_RED, s_aw, s_ah, s_gpx, GL_NEAREST);
        free(s_apx); free(s_gpx); s_apx = s_gpx = NULL;
        s_tw = s_aw; s_th = s_ah; s_tk = s_ak;
    }
    int sx = E->sx, sy = E->sy, tk = s_tk, tw = s_tw, th = s_th;
    GLuint tex = s_atex;
    SDL_UnlockMutex(s_mx);
    if (!tex || !s_gtex || sx < 0 || !tk || tw / tk > 0x7FFF) return 0;
    /* the shader maps page texels to the textures as (uv - origin) / size: the cell's slot */
    int ou = umin - sx / tk, ov = vmin - sy / tk;
    out[0] = tex;
    out[1] = ((u32)ou & 0xFFFF) | (((u32)ov & 0xFFFF) << 16);
    out[2] = (u32)(tw / tk) | 0x8000u | ((u32)(th / tk) << 16);   /* bit 15: a castle over its ground */
    out[3] = sc;
    return 1;
}
