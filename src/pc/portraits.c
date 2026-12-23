/* HD portraits: see portraits.h.
 *
 * Recognising a portrait in VRAM: every FACE.BIN image is hashed (its 8-bit index data, row by row,
 * as it lies in VRAM: w/2 words x h). An upload of that size whose words hash the same IS that
 * portrait at that place (registered until something else writes over it). After a state load the
 * VRAM is scanned for the portraits instead (a probe of 8 words from each portrait's middle row).
 * Two portraits share their pixels and differ by palette (the CLUT): the drawing's CLUT decides.
 *
 * The HD file (<data folder>/hd/portraits/NNN.png, NNN = the portrait's place in FACE.BIN) is read
 * on a worker thread when the portrait is uploaded, cut to the render scale (area average) and
 * given its transparency: the black around the figure that reaches the image's edge. Until it is
 * ready the game's pixels are drawn. The GL texture is made on the GL thread at the first lookup. */
#include "portraits.h"
#include "gpu.h"
#include "hle.h"
#include "gl_funcs.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO_WRAPPERS
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ASSERT(x) ((void)0)
#include "stb_image.h"

#define NP 256                       /* FACE.BIN holds 212 */
typedef struct {
    int w8, h;                       /* size in texels (8-bit) */
    u64 hash;                        /* index data as words in VRAM */
    u64 probe;                       /* 8 words of the middle row from w8/8 (state-load scan) */
    u16 pal[256];
    int twin;                        /* another portrait with the same pixels (palette decides), -1 none */
} Face;
static Face s_face[NP];
static int s_n;

typedef struct { int x, y, w, h, id; } Reg;   /* VRAM words */
#define NREG 32
static Reg s_reg[NREG];
static int s_nreg;

static int s_on, s_trace, s_scale = 1;
static char s_dir[1100];

/* ---------------------------------------------------------------- textures (cache) */
typedef struct {
    int id, scale;                   /* which portrait, made for which render scale */
    int state;                       /* 0 free, 1 queued, 2 decoded (pixels), 3 GL texture, 4 no file */
    int w, h; u8 *px;                /* RGBA, decoded */
    GLuint tex;
    u32 used;                        /* last lookup (LRU) */
} Tex;
#define NTEX 24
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

const char *pt_dir(void) { return s_dir; }

int pt_count(int *have) {
    if (have) {
        int n = 0; char p[1200];
        for (int i = 0; i < s_n; i++) {
            snprintf(p, sizeof p, "%s%03d.png", s_dir, i);
            FILE *f = fopen(p, "rb"); if (f) { n++; fclose(f); }
        }
        *have = n;
    }
    return s_n;
}

void pt_init(void) {
    s_trace = getenv("BRIG_PT_TRACE") != NULL;
    const char *e = getenv("BRIG_HD_PORTRAITS");
    if (e && *e) snprintf(s_dir, sizeof s_dir, "%s%s", e, e[strlen(e) - 1] == '/' ? "" : "/");
    else {
        char *pref = SDL_GetPrefPath("PortGamePC", "Brigandine");
        snprintf(s_dir, sizeof s_dir, "%shd/portraits/", pref ? pref : "");
        if (pref) SDL_free(pref);
    }
    u32 lba, size;
    if (!disc_find_file("ETC\\FACE.BIN", &lba, &size) || size < 64 || size > (8u << 20)) {
        rt_log("[portraits] ETC/FACE.BIN not found: no HD portraits");
        return;
    }
    u8 *d = (u8 *)malloc(size + 2048);
    if (!d) return;
    for (u32 s = 0; s < (size + 2047) / 2048; s++) disc_read_sector(lba + s, d + s * 2048);
    u32 o = 0;
    while (o + 8 <= size && s_n < NP) {
        u32 m, fl; memcpy(&m, d + o, 4); memcpy(&fl, d + o + 4, 4);
        if (m != 0x10) { o += o % 2048 ? 2048 - o % 2048 : 2048; continue; }
        u32 p = o + 8, L; u16 hdr[4];
        Face *F = &s_face[s_n];
        memset(F, 0, sizeof *F);
        if (fl & 8) {
            memcpy(&L, d + p, 4); memcpy(hdr, d + p + 4, 8);
            memcpy(F->pal, d + p + 12, hdr[2] >= 256 ? 512 : (size_t)hdr[2] * 2);
            p += L;
        }
        if (p + 12 > size) break;
        memcpy(&L, d + p, 4); memcpy(hdr, d + p + 4, 8);
        int ww = hdr[2], hh = hdr[3];                       /* words, rows */
        if ((fl & 3) != 1 || p + 12 + (u32)ww * hh * 2 > size || ww < 8) { o = p + L; continue; }
        const u16 *px = (const u16 *)(d + p + 12);
        F->w8 = ww * 2; F->h = hh;
        F->hash = rect_hash(px, ww, ww, hh);
        F->probe = fnv(0xcbf29ce484222325ULL, px + (size_t)(hh / 2) * ww + ww / 4, 16);
        F->twin = -1;
        s_n++;
        o = p + L;
    }
    free(d);
    for (int i = 0; i < s_n; i++)
        for (int j = 0; j < s_n; j++)
            if (i != j && s_face[i].hash == s_face[j].hash) s_face[i].twin = j;
    int have = 0; pt_count(&have);
    rt_log("[portraits] %d portraits in FACE.BIN, %d HD files in %s", s_n, have, s_dir);
}

/* ---------------------------------------------------------------- registry */
static void reg_drop(int x, int y, int w, int h) {
    for (int i = 0; i < s_nreg; i++) {
        Reg *r = &s_reg[i];
        if (x < r->x + r->w && r->x < x + w && y < r->y + r->h && r->y < y + h) {
            if (s_trace) rt_log("[portraits] %03d at %d,%d overwritten", r->id, r->x, r->y);
            s_reg[i--] = s_reg[--s_nreg];
        }
    }
}
static void queue_load(int id);
static void reg_add(int x, int y, int w, int h, int id) {
    reg_drop(x, y, w, h);
    if (s_nreg == NREG) s_reg[0] = s_reg[--s_nreg];
    s_reg[s_nreg++] = (Reg){ x, y, w, h, id };
    if (s_trace) rt_log("[portraits] %03d uploaded at %d,%d (%dx%d)", id, x, y, w * 2, h);
    if (s_on) queue_load(id);
}

void pt_on_upload(int x, int y, int w, int h) {
    reg_drop(x, y, w, h);
    if (!s_n || x + w > VRAM_W || y + h > VRAM_H) return;
    u64 hh = 0; int have = 0;
    for (int i = 0; i < s_n; i++) {
        if (s_face[i].w8 != w * 2 || s_face[i].h != h) continue;
        if (!have) { hh = rect_hash(&g_vram[y * VRAM_W + x], VRAM_W, w, h); have = 1; }
        if (hh == s_face[i].hash) { reg_add(x, y, w, h, i); return; }
    }
}
void pt_on_write(int x, int y, int w, int h) { reg_drop(x, y, w, h); }
void pt_on_copy(int sx, int sy, int dx, int dy, int w, int h) {
    (void)sx; (void)sy;
    reg_drop(dx, dy, w, h);
    pt_on_upload(dx, dy, w, h);      /* a portrait copied whole to another place */
}

static int probe_cmp(const void *a, const void *b) {
    u64 x = ((const u64 *)a)[0], y = ((const u64 *)b)[0];
    return x < y ? -1 : x > y;
}
void pt_on_reset(void) {
    s_nreg = 0;
    if (!s_n) return;
    /* each portrait's probe: 8 words at (w/4, h/2) of its rect; VRAM scanned for them */
    static u64 key[NP][2];
    for (int i = 0; i < s_n; i++) { key[i][0] = s_face[i].probe; key[i][1] = (u64)i; }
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
                        const Face *F = &s_face[key[m][1]];
                        int ww = F->w8 / 2, x0 = x - ww / 4, y0 = y - F->h / 2;
                        if (x0 < 0 || y0 < 0 || x0 + ww > VRAM_W || y0 + F->h > VRAM_H) continue;
                        if (rect_hash(&g_vram[y0 * VRAM_W + x0], VRAM_W, ww, F->h) == F->hash) {
                            int dup = 0;
                            for (int r = 0; r < s_nreg; r++) dup |= s_reg[r].x == x0 && s_reg[r].y == y0;
                            if (!dup) reg_add(x0, y0, ww, F->h, (int)key[m][1]);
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
static void tex_free(Tex *t) {
    if (t->tex) { glDeleteTextures(1, &t->tex); t->tex = 0; }
    free(t->px); t->px = NULL;
    t->state = 0;
}
/* (with s_mx held) a slot for portrait id: a free one, else the least recently used not being read */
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

/* area-average downscale RGBA (sw x sh -> dw x dh) */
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
                    float a = p[3] / 255.0f;              /* colour weighted by alpha: no dark fringe */
                    acc[0] += p[0] * k * a; acc[1] += p[1] * k * a; acc[2] += p[2] * k * a; acc[3] += p[3] * k; wt += k * a;
                }
            }
            u8 *o = d + ((size_t)y * dw + x) * 4;
            float A = acc[3] / ((fx1 - fx0) * (fy1 - fy0));
            o[3] = (u8)(A + 0.5f);
            for (int c = 0; c < 3; c++) o[c] = wt > 0 ? (u8)(acc[c] / wt + 0.5f) : 0;
        }
    }
}

/* transparency: near-black pixels connected to the image's edge (the background), softened one pixel */
static void cut_background(u8 *px, int w, int h) {
    u8 *bg = (u8 *)calloc((size_t)w * h, 1);
    int *st = (int *)malloc(sizeof(int) * (size_t)w * h);
    if (!bg || !st) { free(bg); free(st); return; }
    int n = 0;
#define DARK(i) (px[(i) * 4] < 14 && px[(i) * 4 + 1] < 14 && px[(i) * 4 + 2] < 14)
#define PUSH(i) do { if (!bg[i] && DARK(i)) { bg[i] = 1; st[n++] = (i); } } while (0)
    for (int x = 0; x < w; x++) { PUSH(x); PUSH((h - 1) * w + x); }
    for (int y = 0; y < h; y++) { PUSH(y * w); PUSH(y * w + w - 1); }
    while (n) {
        int i = st[--n], x = i % w, y = i / w;
        if (x > 0) PUSH(i - 1);
        if (x < w - 1) PUSH(i + 1);
        if (y > 0) PUSH(i - w);
        if (y < h - 1) PUSH(i + w);
    }
#undef PUSH
#undef DARK
    for (int i = 0; i < w * h; i++) {
        if (px[i * 4 + 3] < 255) continue;                 /* the file's own alpha wins */
        px[i * 4 + 3] = bg[i] ? 0 : 255;
    }
    free(bg); free(st);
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
        char path[1200]; snprintf(path, sizeof path, "%s%03d.png", s_dir, id);
        int w = 0, h = 0, c = 0;
        u8 *raw = NULL;
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
            u8 *buf = sz > 0 ? (u8 *)malloc((size_t)sz) : NULL;
            if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz) raw = stbi_load_from_memory(buf, (int)sz, &w, &h, &c, 4);
            free(buf); fclose(f);
        }
        u8 *out = NULL; int dw = 0, dh = 0;
        if (raw) {
            const Face *F = &s_face[id];
            cut_background(raw, w, h);
            dw = F->w8 * scale; dh = F->h * scale;               /* one HD pixel per screen pixel */
            if (dw > w || dh > h) { dw = w; dh = h; }
            out = (u8 *)malloc((size_t)dw * dh * 4);
            if (out) shrink(raw, w, h, out, dw, dh);
            stbi_image_free(raw);
        }
        SDL_LockMutex(s_mx);
        if (job->state == 5 && job->id == id) {
            job->px = out; job->w = dw; job->h = dh; job->state = out ? 2 : 4;
            if (s_trace) rt_log("[portraits] %03d %s (%dx%d -> %dx%d)", id, out ? "read" : "has no HD file", w, h, dw, dh);
        } else free(out);
    }
}

void pt_configure(int on) {
    s_on = on;
    if (on && !s_mx && s_n) {
        s_mx = SDL_CreateMutex(); s_cv = SDL_CreateCond();
        s_worker = SDL_CreateThread(worker, "portraits", NULL);
    }
    if (!on || !s_mx) return;
    SDL_LockMutex(s_mx);                 /* files found missing are looked for again (copied in since) */
    for (int i = 0; i < NTEX; i++) if (s_tex[i].state == 4) s_tex[i].state = 0;
    SDL_UnlockMutex(s_mx);
    for (int i = 0; i < s_nreg; i++) queue_load(s_reg[i].id);
}

void pt_set_scale(int scale) { s_scale = scale < 1 ? 1 : scale; }

void pt_gl_reset(void) {
    if (!s_mx) return;
    SDL_LockMutex(s_mx);
    for (int i = 0; i < NTEX; i++) {
        Tex *t = &s_tex[i];
        t->tex = 0;                                         /* (the context is gone with them) */
        if (t->state == 3) { t->state = 0; }
    }
    SDL_UnlockMutex(s_mx);
}

/* ---------------------------------------------------------------- lookup (GL thread) */
/* the palette the drawing uses against the portrait's own: 0 = not this portrait, else 1 and the
 * colour scale (a CLUT faded by the game) in *scale (r | g << 10 | b << 20, 256 = 1.0) */
static int pal_match(const Face *F, u32 clut, u32 *scale) {
    const u16 *c = &g_vram[((clut >> 6) & 0x1FF) * VRAM_W + (clut & 0x3F) * 16];
    if ((clut & 0x3F) * 16 + 256 > VRAM_W) return 0;
    int same = 1;
    for (int i = 0; i < 256 && same; i++) same = (c[i] & 0x7FFF) == (F->pal[i] & 0x7FFF);
    if (same) { *scale = 256u | (256u << 10) | (256u << 20); return 1; }
    /* faded: each channel a common ratio of the portrait's (checked on the brighter entries) */
    double num[3] = { 0 }, den[3] = { 0 };
    for (int i = 1; i < 256; i++) {
        for (int k = 0; k < 3; k++) { num[k] += (c[i] >> (5 * k)) & 31; den[k] += (F->pal[i] >> (5 * k)) & 31; }
    }
    u32 s3[3];
    for (int k = 0; k < 3; k++) { double r = den[k] > 0 ? num[k] / den[k] : 1.0; if (r > 2) r = 2; s3[k] = (u32)(r * 256 + 0.5); }
    int bad = 0;
    for (int i = 1; i < 256 && bad < 8; i++)
        for (int k = 0; k < 3; k++) {
            int want = (int)(((F->pal[i] >> (5 * k)) & 31) * s3[k] / 256.0 + 0.5), got = (c[i] >> (5 * k)) & 31;
            if (abs(want - got) > 2) bad++;
        }
    if (bad >= 8) return 0;
    *scale = s3[0] | (s3[1] << 10) | (s3[2] << 20);
    return 1;
}

int pt_lookup(u32 tpage, u32 clut, int umin, int vmin, int umax, int vmax, u32 out[4]) {
    if (!s_on || !s_nreg || ((tpage >> 7) & 3) != 1) return 0;
    int bx = (int)(tpage & 15) * 64, by = (int)((tpage >> 4) & 1) * 256;
    int X0 = bx * 2 + umin, X1 = bx * 2 + umax, Y0 = by + vmin, Y1 = by + vmax;   /* 8-bit texels, absolute */
    for (int i = 0; i < s_nreg; i++) {
        const Reg *r = &s_reg[i];
        if (X0 < r->x * 2 || X1 >= (r->x + r->w) * 2 || Y0 < r->y || Y1 >= r->y + r->h) continue;
        int id = r->id; u32 sc = 0;
        if (!pal_match(&s_face[id], clut, &sc)) {
            int tw = s_face[id].twin;
            if (tw < 0 || !pal_match(&s_face[tw], clut, &sc)) return 0;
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
        int ok = t->state == 3;
        GLuint tex = t->tex;
        SDL_UnlockMutex(s_mx);
        if (!ok) return 0;
        int ou = r->x * 2 - bx * 2, ov = r->y - by;                 /* portrait origin, page texels */
        out[0] = tex;
        out[1] = ((u32)(ou & 0xFFFF)) | ((u32)(ov & 0xFFFF) << 16);
        out[2] = (u32)s_face[id].w8 | ((u32)s_face[id].h << 16);
        out[3] = sc;
        return 1;
    }
    return 0;
}
