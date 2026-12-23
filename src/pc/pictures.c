/* HD pictures: see pictures.h.
 *
 * Recognising a picture in VRAM, as the portraits do (portraits.c): every 8-bit or 4-bit image of the
 * files below is hashed (its index data, row by row, as it lies in VRAM: w/2 words x h). An upload of that
 * size whose words hash the same IS that picture at that place (registered until something else
 * writes over it). After a state load the VRAM is scanned for them (a probe of 8 words from each
 * image's middle row). The drawing's CLUT must be the image's own palette, or a fade of it.
 *
 * The HD file is read on a worker thread when the picture is uploaded, cut to the render scale (area
 * average). A file wider than the picture keeps its sides (whole picture texels of them): the texture
 * covers them, the lookup maps the picture into its middle. Until it is ready the game's
 * pixels are drawn. The GL texture is made on the GL thread at the first lookup. */
#include "pictures.h"
#include "gpu.h"
#include "hle.h"
#include "gl_funcs.h"
#include "hdtext.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO_WRAPPERS
#include "stb_image.h"   /* (implementation in portraits.c) */

static const char *const SRC[][2] = {     /* disc file, name of its HD files */
    { "ETC\\TITLE.BIN", "TITLE" },   { "ETC\\WALL.TIM", "WALL" },       { "ETC\\RUIN.BIN", "RUIN" },
    { "ETC\\OPEN_BG.BIN", "OPEN_BG" }, { "ETC\\LORDSEL.BIN", "LORDSEL" }, { "ETC\\STAFF_X.BIN", "STAFF_X" },
};
#define NSRC (int)(sizeof SRC / sizeof SRC[0])

#define NP 512                       /* 8-bit and 4-bit images of those files */
typedef struct {
    int src, num;                    /* which file, its place among the file's TIMs */
    int w8, h;                       /* size in texels (named so for the 8-bit ones; a 4-bit one's 4-bit texels) */
    int tpw;                         /* texels a VRAM word holds: 2 (8-bit), 4 (4-bit: the title's sword cursor) */
    u64 hash;                        /* index data as words in VRAM */
    u64 probe;                       /* 8 words of the middle row from w8/8 (state-load scan) */
    u16 pal[256]; int ncol;          /* its palette (CLUT entries in the TIM) */
    int twin;                        /* another picture with the same pixels (palette decides), -1 none */
} Pic;
static Pic s_pic[NP];
static int s_n;

typedef struct { int x, y, w, h, id; } Reg;   /* VRAM words */
#define NREG 32
static Reg s_reg[NREG];
static int s_nreg;

static int s_on, s_trace, s_scale = 1;
static char s_dir[1100];

/* ---------------------------------------------------------------- textures (cache) */
typedef struct {
    int id, scale;                   /* which picture, made for which render scale */
    int state;                       /* 0 free, 1 queued, 2 decoded (pixels), 3 GL texture, 4 no file, 5 being read */
    int w, h; u8 *px;                /* RGBA, decoded */
    int reach;                       /* picture texels past each side (a wider file), 0 none */
    GLuint tex;
    u32 used;                        /* last lookup (LRU) */
} Tex;
#define NTEX 16
static Tex s_tex[NTEX];
static u32 s_clock;
static SDL_mutex *s_mx;
static SDL_cond *s_cv;
static SDL_Thread *s_worker;

static u64 fnv(u64 h, const void *p, size_t n) {
    const u8 *b = (const u8 *)p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ULL; }
    return h;
}
static u64 rect_hash(const u16 *src, int stride, int w, int h) {
    u64 x = 0xcbf29ce484222325ULL;
    for (int r = 0; r < h; r++) x = fnv(x, src + (size_t)r * stride, (size_t)w * 2);
    return x;
}

const char *px_dir(void) { return s_dir; }

/* the HD file of picture id: <dir><NAME>-<NNN>.png, .jpg or .jpeg (NULL: none) */
static FILE *open_hd(int id) {
    static const char *const ext[] = { "png", "jpg", "jpeg" };
    char p[1200];
    for (int e = 0; e < 3; e++) {
        snprintf(p, sizeof p, "%s%s-%03d.%s", s_dir, SRC[s_pic[id].src][1], s_pic[id].num, ext[e]);
        FILE *f = fopen(p, "rb");
        if (f) return f;
    }
    return NULL;
}

int px_count(int *have) {
    if (have) {
        int n = 0;
        for (int i = 0; i < s_n; i++) { FILE *f = open_hd(i); if (f) { n++; fclose(f); } }
        *have = n;
    }
    return s_n;
}

/* the TIMs of one file, counted as tools/ and the HD file names count them: a TIM header at any
 * 4-byte step; the 8-bit and 4-bit ones (with a CLUT) are kept */
static void read_file(int src) {
    u32 lba, size;
    if (!disc_find_file(SRC[src][0], &lba, &size) || size < 64 || size > (16u << 20)) {
        rt_log("[pictures] %s not found", SRC[src][0]);
        return;
    }
    u8 *d = (u8 *)malloc(size + 2048);
    if (!d) return;
    for (u32 s = 0; s < (size + 2047) / 2048; s++) disc_read_sector(lba + s, d + s * 2048);
    u32 o = 0; int num = 0;
    while (o + 20 <= size && s_n < NP) {
        u32 m, fl; memcpy(&m, d + o, 4); memcpy(&fl, d + o + 4, 4);
        if (m != 0x10 || (fl & ~0xFu) || (fl & 7) > 3) { o += 4; continue; }
        u32 p = o + 8, L; u16 hdr[4];
        const u8 *clut = NULL; int cn = 0;
        if (fl & 8) {
            memcpy(&L, d + p, 4); memcpy(hdr, d + p + 4, 8);
            if (L < 12 || L > 70000 || !hdr[2] || !hdr[3] || hdr[2] > 1024 || p + L > size) { o += 4; continue; }
            clut = d + p + 12; cn = hdr[2];
            p += L;
        }
        if (p + 12 > size) { o += 4; continue; }
        memcpy(&L, d + p, 4); memcpy(hdr, d + p + 4, 8);
        int ww = hdr[2], hh = hdr[3];                       /* words, rows */
        if (!ww || !hh || hh > 512 || ww > 1024 || L != 12u + (u32)ww * hh * 2 || p + L > size) { o += 4; continue; }
        if ((fl & 3) <= 1 && clut && ww >= 8) {
            Pic *P = &s_pic[s_n];
            memset(P, 0, sizeof *P);
            const u16 *px = (const u16 *)(d + p + 12);
            P->src = src; P->num = num;
            P->tpw = (fl & 3) == 1 ? 2 : 4;
            P->w8 = ww * P->tpw; P->h = hh;
            P->ncol = cn < 256 ? cn : 256;
            memcpy(P->pal, clut, (size_t)P->ncol * 2);
            P->hash = rect_hash(px, ww, ww, hh);
            P->probe = fnv(0xcbf29ce484222325ULL, px + (size_t)(hh / 2) * ww + ww / 4, 16);
            P->twin = -1;
            s_n++;
        }
        num++;
        o = p + L;
    }
    free(d);
}

void px_init(void) {
    s_trace = getenv("BRIG_PX_TRACE") != NULL;
    const char *e = getenv("BRIG_HD_PICTURES");
    if (e && *e) snprintf(s_dir, sizeof s_dir, "%s%s", e, e[strlen(e) - 1] == '/' ? "" : "/");
    else {
        char *pref = SDL_GetPrefPath("PortGamePC", "Brigandine");
        snprintf(s_dir, sizeof s_dir, "%shd/pictures/", pref ? pref : "");
        if (pref) SDL_free(pref);
    }
    for (int s = 0; s < NSRC; s++) read_file(s);
    for (int i = 0; i < s_n; i++)
        for (int j = 0; j < s_n; j++)
            if (i != j && s_pic[i].hash == s_pic[j].hash && s_pic[i].tpw == s_pic[j].tpw) s_pic[i].twin = j;
    int have = 0; px_count(&have);
    rt_log("[pictures] %d pictures, %d HD files in %s", s_n, have, s_dir);
}

/* ---------------------------------------------------------------- registry */
static void reg_drop(int x, int y, int w, int h) {
    for (int i = 0; i < s_nreg; i++) {
        Reg *r = &s_reg[i];
        if (x < r->x + r->w && r->x < x + w && y < r->y + r->h && r->y < y + h) {
            if (s_trace) rt_log("[pictures] %s-%03d at %d,%d overwritten", SRC[s_pic[r->id].src][1], s_pic[r->id].num, r->x, r->y);
            s_reg[i--] = s_reg[--s_nreg];
        }
    }
}
static void queue_load(int id);
static void reg_add(int x, int y, int w, int h, int id) {
    reg_drop(x, y, w, h);
    if (s_nreg == NREG) s_reg[0] = s_reg[--s_nreg];
    s_reg[s_nreg++] = (Reg){ x, y, w, h, id };
    if (s_trace) rt_log("[pictures] %s-%03d uploaded at %d,%d (%dx%d)", SRC[s_pic[id].src][1], s_pic[id].num, x, y, w * s_pic[id].tpw, h);
    if (s_on) queue_load(id);
}

void px_on_upload(int x, int y, int w, int h) {
    reg_drop(x, y, w, h);
    if (!s_n || x + w > VRAM_W || y + h > VRAM_H) return;
    u64 hh = 0; int have = 0;
    for (int i = 0; i < s_n; i++) {
        if (s_pic[i].w8 != w * s_pic[i].tpw || s_pic[i].h != h) continue;
        if (!have) { hh = rect_hash(&g_vram[y * VRAM_W + x], VRAM_W, w, h); have = 1; }
        if (hh == s_pic[i].hash) { reg_add(x, y, w, h, i); return; }
    }
}
void px_on_write(int x, int y, int w, int h) { reg_drop(x, y, w, h); }
void px_on_copy(int sx, int sy, int dx, int dy, int w, int h) {
    (void)sx; (void)sy;
    reg_drop(dx, dy, w, h);
    px_on_upload(dx, dy, w, h);      /* a picture copied whole to another place */
}

static int probe_cmp(const void *a, const void *b) {
    u64 x = ((const u64 *)a)[0], y = ((const u64 *)b)[0];
    return x < y ? -1 : x > y;
}
void px_on_reset(void) {
    s_nreg = 0;
    if (!s_n) return;
    /* each picture's probe: 8 words at (w/4, h/2) of its rect; VRAM scanned for them */
    static u64 key[NP][2];
    for (int i = 0; i < s_n; i++) { key[i][0] = s_pic[i].probe; key[i][1] = (u64)i; }
    qsort(key, (size_t)s_n, sizeof key[0], probe_cmp);
    for (int y = 0; y < VRAM_H; y++)
        for (int x = 0; x + 8 <= VRAM_W; x++) {
            const u16 *p = &g_vram[y * VRAM_W + x];
            if (!(p[0] | p[1] | p[2] | p[3] | p[4] | p[5] | p[6] | p[7])) continue;
            u64 k = fnv(0xcbf29ce484222325ULL, p, 16);
            int lo = 0, hi = s_n - 1;
            while (lo <= hi) {
                int m = (lo + hi) / 2;
                if (key[m][0] < k) lo = m + 1; else if (key[m][0] > k) hi = m - 1;
                else {
                    while (m > 0 && key[m - 1][0] == k) m--;
                    for (; m < s_n && key[m][0] == k; m++) {
                        const Pic *P = &s_pic[key[m][1]];
                        int ww = P->w8 / P->tpw, x0 = x - ww / 4, y0 = y - P->h / 2;
                        if (x0 < 0 || y0 < 0 || x0 + ww > VRAM_W || y0 + P->h > VRAM_H) continue;
                        if (rect_hash(&g_vram[y0 * VRAM_W + x0], VRAM_W, ww, P->h) == P->hash) {
                            int dup = 0;
                            for (int r = 0; r < s_nreg; r++) dup |= s_reg[r].x == x0 && s_reg[r].y == y0;
                            if (!dup) reg_add(x0, y0, ww, P->h, (int)key[m][1]);
                        }
                    }
                    break;
                }
            }
        }
}

/* ---------------------------------------------------------------- loading (worker) */
static Tex *tex_find(int id) {
    for (int i = 0; i < NTEX; i++) if (s_tex[i].state && s_tex[i].id == id && s_tex[i].scale == s_scale) return &s_tex[i];
    return NULL;
}
/* a slot for picture id: a free one, else the least recently used not being read */
static void queue_load(int id) {
    if (!s_mx) return;
    SDL_LockMutex(s_mx);
    if (!tex_find(id)) {
        Tex *best = NULL;
        for (int i = 0; i < NTEX; i++) {
            Tex *t = &s_tex[i];
            if (!t->state) { best = t; break; }
            if (t->state != 1 && t->state != 5 && (!best || t->used < best->used)) best = t;
        }
        if (best) {
            /* (its GL texture name is kept and refilled by the new image: GL calls only on the GL thread) */
            free(best->px);
            GLuint old = best->tex;
            memset(best, 0, sizeof *best);
            best->tex = old;
            best->id = id; best->scale = s_scale; best->state = 1; best->used = s_clock;
            SDL_CondSignal(s_cv);
        }
    }
    SDL_UnlockMutex(s_mx);
}

/* area-average downscale RGBA of the sw x sh part at (sx, sy) of an image rs pixels wide -> dw x dh */
static void shrink(const u8 *s, int rs, int sx, int sy, int sw, int sh, u8 *d, int dw, int dh) {
    for (int y = 0; y < dh; y++) {
        float fy0 = (float)y * sh / dh, fy1 = (float)(y + 1) * sh / dh;
        for (int x = 0; x < dw; x++) {
            float fx0 = (float)x * sw / dw, fx1 = (float)(x + 1) * sw / dw, acc[4] = { 0 };
            for (int yy = (int)fy0; yy < sh && yy < fy1; yy++) {
                float wy = (yy + 1 < fy1 ? yy + 1 : fy1) - (yy > fy0 ? yy : fy0);
                for (int xx = (int)fx0; xx < sw && xx < fx1; xx++) {
                    float wx = (xx + 1 < fx1 ? xx + 1 : fx1) - (xx > fx0 ? xx : fx0), k = wx * wy;
                    const u8 *p = s + ((size_t)(sy + yy) * rs + sx + xx) * 4;
                    float a = p[3] / 255.0f;              /* colour weighted by alpha: no dark fringe */
                    acc[0] += p[0] * k * a; acc[1] += p[1] * k * a; acc[2] += p[2] * k * a; acc[3] += p[3] * k;
                }
            }
            u8 *o = d + ((size_t)y * dw + x) * 4;
            float ar = (fx1 - fx0) * (fy1 - fy0), A = acc[3] / ar;
            o[3] = (u8)(A + 0.5f);
            for (int c = 0; c < 3; c++) o[c] = (u8)(acc[c] / ar + 0.5f);   /* premultiplied (drawn so: FS_PIC) */
        }
    }
}

static int worker(void *arg) {
    (void)arg;
    SDL_LockMutex(s_mx);
    for (;;) {
        Tex *job = NULL;
        for (int i = 0; i < NTEX && !job; i++) if (s_tex[i].state == 1) job = &s_tex[i];
        if (!job) { SDL_CondWait(s_cv, s_mx); continue; }
        int id = job->id, scale = job->scale;
        job->state = 5;                                    /* being read */
        SDL_UnlockMutex(s_mx);
        Uint32 t0 = SDL_GetTicks();
        int w = 0, h = 0, c = 0;
        u8 *raw = NULL;
        FILE *f = open_hd(id);
        if (f) {
            fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
            u8 *buf = sz > 0 ? (u8 *)malloc((size_t)sz) : NULL;
            if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz) raw = stbi_load_from_memory(buf, (int)sz, &w, &h, &c, 4);
            free(buf); fclose(f);
        }
        u8 *out = NULL; int dw = 0, dh = 0, reach = 0;
        if (raw) {
            const Pic *P = &s_pic[id];
            /* wider than the picture (sides drawn for widescreen): whole picture texels of the sides
             * kept, the picture exactly in the middle */
            int cw = w, cx = 0, R = 0;
            if ((long)w * P->h > (long)h * P->w8 + h) {
                R = (int)(((double)w * P->h / h - P->w8) / 2);
                cw = (int)((double)h * (P->w8 + 2 * R) / P->h + 0.5); if (cw > w) cw = w;
                cx = (w - cw) / 2;
            }
            reach = R;
            dw = (P->w8 + 2 * R) * scale; dh = P->h * scale;      /* one HD pixel per screen pixel */
            if (dw > cw || dh > h) { dw = cw; dh = h; }
            out = (u8 *)malloc((size_t)dw * dh * 4);
            if (out) shrink(raw, w, cx, 0, cw, h, out, dw, dh);
            stbi_image_free(raw);
        }
        SDL_LockMutex(s_mx);
        if (job->state == 5 && job->id == id) {
            job->px = out; job->w = dw; job->h = dh; job->reach = reach; job->state = out ? 2 : 4;
            if (s_trace) rt_log("[pictures] %s-%03d %s (%dx%d -> %dx%d, %u ms)", SRC[s_pic[id].src][1], s_pic[id].num,
                                out ? "read" : "has no HD file", w, h, dw, dh, SDL_GetTicks() - t0);
        } else free(out);
    }
    return 0;
}

void px_configure(int on) {
    s_on = on;
    if (on && !s_mx && s_n) {
        s_mx = SDL_CreateMutex(); s_cv = SDL_CreateCond();
        s_worker = SDL_CreateThread(worker, "pictures", NULL);
    }
    if (!on || !s_mx) return;
    SDL_LockMutex(s_mx);                 /* files found missing are looked for again (copied in since) */
    for (int i = 0; i < NTEX; i++) if (s_tex[i].state == 4) s_tex[i].state = 0;
    SDL_UnlockMutex(s_mx);
    for (int i = 0; i < s_nreg; i++) queue_load(s_reg[i].id);
}

void px_set_scale(int scale) { s_scale = scale < 1 ? 1 : scale; }

void px_gl_reset(void) {
    if (!s_mx) return;
    SDL_LockMutex(s_mx);
    for (int i = 0; i < NTEX; i++) {
        Tex *t = &s_tex[i];
        t->tex = 0;                                         /* (the context is gone with them) */
        if (t->state == 3) t->state = 0;
    }
    SDL_UnlockMutex(s_mx);
}

/* ---------------------------------------------------------------- lookup (GL thread) */
/* the palette the drawing uses against the picture's own: 0 = not this picture, else 1 and the
 * colour scale (a CLUT faded by the game) in *scale (r | g << 10 | b << 20, 256 = 1.0), or with
 * bit 30 set the levels subtracted (r | g << 10 | b << 20, 5-bit levels) */
static int pal_match(const Pic *P, u32 clut, u32 *scale) {
    int n = P->ncol;
    if ((clut & 0x3F) * 16 + n > VRAM_W) return 0;
    const u16 *c = &g_vram[((clut >> 6) & 0x1FF) * VRAM_W + (clut & 0x3F) * 16];
    int same = 1;
    for (int i = 0; i < n && same; i++) same = (c[i] & 0x7FFF) == (P->pal[i] & 0x7FFF);
    if (same) { *scale = 256u | (256u << 10) | (256u << 20); return 1; }
    /* faded: each channel a common ratio of the picture's (checked on the brighter entries) */
    double num[3] = { 0 }, den[3] = { 0 };
    for (int i = 1; i < n; i++)
        for (int k = 0; k < 3; k++) { num[k] += (c[i] >> (5 * k)) & 31; den[k] += (P->pal[i] >> (5 * k)) & 31; }
    u32 s3[3];
    for (int k = 0; k < 3; k++) { double r = den[k] > 0 ? num[k] / den[k] : 1.0; if (r > 2) r = 2; s3[k] = (u32)(r * 256 + 0.5); }
    int bad = 0;
    for (int i = 1; i < n && bad < 8; i++)
        for (int k = 0; k < 3; k++) {
            int want = (int)(((P->pal[i] >> (5 * k)) & 31) * s3[k] / 256.0 + 0.5), got = (c[i] >> (5 * k)) & 31;
            if (abs(want - got) > 2) bad++;
        }
    if (bad < 8) { *scale = s3[0] | (s3[1] << 10) | (s3[2] << 20); return 1; }
    /* darkened by subtraction (the rune wall: each entry k levels down, 0 at the bottom): per channel
     * the k most entries agree on; scale's bit 30 set, k in place of the ratio */
    u32 k3[3];
    for (int k = 0; k < 3; k++) {
        int votes[32] = { 0 };
        for (int i = 1; i < n; i++) {
            int a = (P->pal[i] >> (5 * k)) & 31, b = (c[i] >> (5 * k)) & 31;
            if (b > 0 && a >= b) votes[a - b]++;
        }
        int best = 0;
        for (int d = 1; d < 32; d++) if (votes[d] > votes[best]) best = d;
        k3[k] = (u32)best;
    }
    bad = 0;
    for (int i = 1; i < n && bad < 8; i++)
        for (int k = 0; k < 3; k++) {
            int want = (int)((P->pal[i] >> (5 * k)) & 31) - (int)k3[k], got = (c[i] >> (5 * k)) & 31;
            if (want < 0) want = 0;
            if (abs(want - got) > 1) bad++;
        }
    if (bad >= 8) return 0;
    *scale = k3[0] | (k3[1] << 10) | (k3[2] << 20) | (1u << 30);
    return 1;
}

int px_lookup(u32 tpage, u32 clut, int umin, int vmin, int umax, int vmax, u32 out[4]) {
    int r, w;
    return px_reach(tpage, clut, umin, vmin, umax, vmax, out, &r, &w);
}
int px_reach(u32 tpage, u32 clut, int umin, int vmin, int umax, int vmax, u32 out[4], int *reach, int *w8) {
    int depth = (int)((tpage >> 7) & 3);
    if (!s_on || !s_nreg || depth > 1) return 0;
    int tpw = depth ? 2 : 4;                             /* texels per VRAM word on this page */
    /* words the HD text redraws in a picture (the title's "(c)E3 Staff"): theirs */
    { u32 tmp[4]; if (ht_lookup(tpage, clut, umin, vmin, umax, vmax, tmp)) return 0; }
    int bx = (int)(tpage & 15) * 64, by = (int)((tpage >> 4) & 1) * 256;
    int X0 = bx * tpw + umin, X1 = bx * tpw + umax, Y0 = by + vmin, Y1 = by + vmax;   /* page-depth texels, absolute */
    for (int i = 0; i < s_nreg; i++) {
        const Reg *r = &s_reg[i];
        if (s_pic[r->id].tpw != tpw || X0 < r->x * tpw || X1 >= (r->x + r->w) * tpw || Y0 < r->y || Y1 >= r->y + r->h) continue;
        int id = r->id; u32 sc = 0;
        if (!pal_match(&s_pic[id], clut, &sc)) {
            int tw = s_pic[id].twin;
            if (tw < 0 || !pal_match(&s_pic[tw], clut, &sc)) {
                if (s_trace) {   /* (once per CLUT) */
                    static u32 said[16]; static int ns; int k = 0;
                    while (k < ns && said[k] != (clut | (u32)id << 16)) k++;
                    if (k == ns && ns < 16) {
                        said[ns++] = clut | (u32)id << 16;
                        const u16 *c = &g_vram[((clut >> 6) & 0x1FF) * VRAM_W + (clut & 0x3F) * 16];
                        rt_log("[pictures] %s-%03d drawn with CLUT %04X, not its palette: %04X %04X %04X %04X vs %04X %04X %04X %04X",
                               SRC[s_pic[id].src][1], s_pic[id].num, (unsigned)clut, c[1], c[2], c[3], c[4],
                               s_pic[id].pal[1], s_pic[id].pal[2], s_pic[id].pal[3], s_pic[id].pal[4]);
                    }
                }
                return 0;
            }
            id = tw;
        }
        if (!s_mx) return 0;
        SDL_LockMutex(s_mx);
        Tex *t = tex_find(id);
        if (!t) { SDL_UnlockMutex(s_mx); queue_load(id); return 0; }
        t->used = ++s_clock;
        if (t->state == 2) {                                 /* decoded: make its texture */
            if (!t->tex) glGenTextures(1, &t->tex);
            glBindTexture(GL_TEXTURE_2D, t->tex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t->w, t->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, t->px);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindTexture(GL_TEXTURE_2D, 0);
            free(t->px); t->px = NULL;
            t->state = 3;
        }
        int ok = t->state == 3, R = t->reach;
        GLuint tex = t->tex;
        SDL_UnlockMutex(s_mx);
        if (!ok) return 0;
        int ou = (r->x - bx) * tpw, ov = r->y - by;                 /* picture origin, page texels */
        out[0] = tex;
        out[1] = ((u32)((ou - R) & 0xFFFF)) | ((u32)(ov & 0xFFFF) << 16);   /* (the sides: in the texture) */
        out[2] = (u32)(s_pic[id].w8 + 2 * R) | ((u32)s_pic[id].h << 16);
        out[3] = sc | (1u << 31);                                    /* premultiplied: soft edges */
        *reach = R; *w8 = s_pic[id].w8;
        return 1;
    }
    return 0;
}
