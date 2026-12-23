/* HD event pictures: see events.h.
 *
 * Recognising a picture: every VISUAL.BIN image (a 16-bit TIM, 320x240) is hashed at start, its
 * pixels as they lie in VRAM. A whole 320x240 upload into a display buffer whose pixels hash the same
 * IS that picture. The game uploads it again every frame while it is shown, so nothing is kept past
 * the upload: the HD picture is drawn there and then (gpu_hw.c), and the buffer remembers which one
 * it holds for the widescreen sides.
 *
 * The HD file (<data folder>/hd/events/NNN.jpg or .png, NNN = the picture's place in VISUAL.BIN) is
 * read on a worker thread when the picture is first uploaded, cut to the render scale (area average,
 * never enlarged: a smaller file is drawn stretched). Until it is ready the game's pixels show. Its
 * height is the picture's 240 rows; its middle 4:3 the picture, what is left and right of it the
 * widescreen sides. The GL texture is made on the GL thread at the first lookup.
 *
 * The title screen's castle (ETC/TITLE.BIN's first TIM, 640x240 16-bit, hi-res mode) comes the same
 * way, every frame into a display buffer; its HD file is TITLE-000.jpg|png among the other pictures
 * (pictures.h) and follows that option. Its file is laid out as the event pictures' (the 640 pixels
 * shown as 320, 4:3 in the middle). */
#include "events.h"
#include "pictures.h"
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
#include "stb_image.h"           /* (the implementation is in portraits.c) */

#define NE 160                   /* VISUAL.BIN holds 124 */
static u64 s_hash[NE];
static int s_n;
static int s_buf[2] = { -1, -1 };   /* the picture last uploaded into each display buffer */
#define TITLE_ID 1000                /* the title's castle (not in VISUAL.BIN) */
static u64 s_title_hash;
static int s_title_on;

static int s_on, s_trace, s_scale = 1;
static char s_dir[1100];

/* ---------------------------------------------------------------- textures (cache) */
typedef struct {
    int id, scale;               /* which picture, made for which render scale */
    int state;                   /* 0 free, 1 queued, 5 being read, 2 decoded (pixels), 3 GL texture, 4 no file */
    int w, h; u8 *px;            /* RGBA, decoded */
    GLuint tex;
    u32 used;                    /* last lookup (LRU) */
} Tex;
#define NTEX 4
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
static u64 pic_hash(const u16 *src, int stride, int w) {
    u64 x = 0xcbf29ce484222325ULL;
    for (int r = 0; r < 240; r++) x = fnv(x, src + (size_t)r * stride, (size_t)w * 2);
    return x;
}

const char *ev_dir(void) { return s_dir; }

static int file_of(int id, char *p, size_t n) {
    static const char *ext[] = { "jpg", "jpeg", "png" };
    for (int k = 0; k < 3; k++) {
        if (id == TITLE_ID) snprintf(p, n, "%sTITLE-000.%s", px_dir(), ext[k]);
        else snprintf(p, n, "%s%03d.%s", s_dir, id, ext[k]);
        FILE *f = fopen(p, "rb");
        if (f) { fclose(f); return 1; }
    }
    return 0;
}

int ev_count(int *have) {
    if (have) {
        int n = 0; char p[1200];
        for (int i = 0; i < s_n; i++) n += file_of(i, p, sizeof p);
        *have = n;
    }
    return s_n;
}

void ev_init(void) {
    s_trace = getenv("BRIG_EV_TRACE") != NULL;
    const char *e = getenv("BRIG_HD_EVENTS");
    if (e && *e) snprintf(s_dir, sizeof s_dir, "%s%s", e, e[strlen(e) - 1] == '/' ? "" : "/");
    else {
        char *pref = SDL_GetPrefPath("PortGamePC", "Brigandine");
        snprintf(s_dir, sizeof s_dir, "%shd/events/", pref ? pref : "");
        if (pref) SDL_free(pref);
    }
    u32 lba, size;
    if (!disc_find_file("ETC\\VISUAL.BIN", &lba, &size) || size < 2048 || size > (64u << 20)) {
        rt_log("[events] ETC/VISUAL.BIN not found: no HD event pictures");
        return;
    }
    /* one picture at a time: a TIM starts on a sector (magic 0x10, 16-bit, no CLUT) */
    const u32 tim = 20 + 320 * 240 * 2, ns = (tim + 2047) / 2048;
    u8 *d = (u8 *)malloc((size_t)ns * 2048);
    if (!d) return;
    u32 nsec = (size + 2047) / 2048;
    for (u32 s = 0; s < nsec && s_n < NE;) {
        disc_read_sector(lba + s, d);
        u32 m, fl, L; u16 hdr[4];
        memcpy(&m, d, 4); memcpy(&fl, d + 4, 4); memcpy(&L, d + 8, 4); memcpy(hdr, d + 12, 8);
        if (m != 0x10 || (fl & 0xF) != 2 || hdr[2] != 320 || hdr[3] != 240 || s + ns > nsec) { s++; continue; }
        for (u32 k = 1; k < ns; k++) disc_read_sector(lba + s + k, d + k * 2048);
        s_hash[s_n++] = pic_hash((const u16 *)(d + 20), 320, 320);
        s += ns;
    }
    free(d);
    /* the title's castle: TITLE.BIN starts with it (16-bit, no CLUT, 640x240) */
    if (disc_find_file("ETC\\TITLE.BIN", &lba, &size) && size >= 20 + 640 * 240 * 2) {
        u32 nt = (20 + 640 * 240 * 2 + 2047) / 2048;
        u8 *t = (u8 *)malloc((size_t)nt * 2048);
        if (t) {
            for (u32 k = 0; k < nt; k++) disc_read_sector(lba + k, t + k * 2048);
            u32 m, fl; u16 hdr[4];
            memcpy(&m, t, 4); memcpy(&fl, t + 4, 4); memcpy(hdr, t + 12, 8);
            if (m == 0x10 && (fl & 0xF) == 2 && hdr[2] == 640 && hdr[3] == 240) s_title_hash = pic_hash((const u16 *)(t + 20), 640, 640);
            free(t);
        }
    }
    int have = 0; ev_count(&have);
    rt_log("[events] %d pictures in VISUAL.BIN, %d HD files in %s%s", s_n, have, s_dir, s_title_hash ? "; the title's castle known" : "");
}

/* ---------------------------------------------------------------- loading (worker) */
static Tex *tex_find(int id) {
    for (int i = 0; i < NTEX; i++) if (s_tex[i].state && s_tex[i].id == id && s_tex[i].scale == s_scale) return &s_tex[i];
    return NULL;
}
static void queue_load(int id) {
    if (!s_mx) return;
    SDL_LockMutex(s_mx);
    if (!tex_find(id)) {
        Tex *best = NULL;
        for (int i = 0; i < NTEX; i++) {
            Tex *t = &s_tex[i];
            if (!t->state) { best = t; break; }
            /* (never the pictures in the display buffers: the one shown and the one coming) */
            if (t->state != 1 && t->state != 5 && t->id != s_buf[0] && t->id != s_buf[1] && (!best || t->used < best->used)) best = t;
        }
        if (best) {
            free(best->px);
            GLuint old = best->tex;           /* (kept, refilled: GL calls only on the GL thread) */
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
            float fx0 = (float)x * sw / dw, fx1 = (float)(x + 1) * sw / dw, acc[3] = { 0 }, wt = 0;
            for (int yy = (int)fy0; yy < sh && yy < fy1; yy++) {
                float wy = (yy + 1 < fy1 ? yy + 1 : fy1) - (yy > fy0 ? yy : fy0);
                for (int xx = (int)fx0; xx < sw && xx < fx1; xx++) {
                    float k = ((xx + 1 < fx1 ? xx + 1 : fx1) - (xx > fx0 ? xx : fx0)) * wy;
                    const u8 *p = s + ((size_t)yy * sw + xx) * 4;
                    acc[0] += p[0] * k; acc[1] += p[1] * k; acc[2] += p[2] * k; wt += k;
                }
            }
            u8 *o = d + ((size_t)y * dw + x) * 4;
            for (int c = 0; c < 3; c++) o[c] = wt > 0 ? (u8)(acc[c] / wt + 0.5f) : 0;
            o[3] = 255;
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
        job->state = 5;
        SDL_UnlockMutex(s_mx);
        u32 t0 = SDL_GetTicks();
        char path[1200];
        int w = 0, h = 0, c = 0;
        u8 *raw = NULL;
        if (file_of(id, path, sizeof path)) {
            FILE *f = fopen(path, "rb");
            if (f) {
                fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
                u8 *buf = sz > 0 ? (u8 *)malloc((size_t)sz) : NULL;
                if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz) raw = stbi_load_from_memory(buf, (int)sz, &w, &h, &c, 4);
                free(buf); fclose(f);
            }
        }
        u8 *out = NULL; int dw = 0, dh = 0;
        if (raw && w * 3 >= h * 4 - 4) {                   /* at least 4:3 */
            dh = 240 * scale;                              /* one HD pixel per scaled-VRAM pixel */
            if (dh >= h) { dh = h; dw = w; out = raw; raw = NULL; }
            else {
                dw = (int)((double)w * dh / h + 0.5);
                out = (u8 *)malloc((size_t)dw * dh * 4);
                if (out) shrink(raw, w, h, out, dw, dh);
            }
        } else if (raw) rt_log("[events] %s: %dx%d is narrower than 4:3, not used", path, w, h);
        if (raw) stbi_image_free(raw);
        SDL_LockMutex(s_mx);
        if (job->state == 5 && job->id == id) {
            job->px = out; job->w = dw; job->h = dh; job->state = out ? 2 : 4;
            if (s_trace) rt_log("[events] %03d %s (%dx%d -> %dx%d, %u ms)", id, out ? "read" : "has no HD file", w, h, dw, dh, SDL_GetTicks() - t0);
        } else free(out);   /* (stb_image allocates with malloc as built here: its pixels kept as read are freed so too) */
    }
}

static void configure(void) {
    int on = s_on || s_title_on;
    if (on && !s_mx && s_n) {
        s_mx = SDL_CreateMutex(); s_cv = SDL_CreateCond();
        s_worker = SDL_CreateThread(worker, "events", NULL);
    }
    if (!on || !s_mx) return;
    SDL_LockMutex(s_mx);                 /* files found missing are looked for again (copied in since) */
    for (int i = 0; i < NTEX; i++) if (s_tex[i].state == 4) s_tex[i].state = 0;
    SDL_UnlockMutex(s_mx);
    for (int b = 0; b < 2; b++) if (s_buf[b] >= 0) queue_load(s_buf[b]);
}
void ev_configure(int on) { s_on = on; configure(); }
void ev_configure_title(int on) { s_title_on = on; configure(); }

void ev_set_scale(int scale) { s_scale = scale < 1 ? 1 : scale; }

void ev_gl_reset(void) {
    if (!s_mx) return;
    SDL_LockMutex(s_mx);
    for (int i = 0; i < NTEX; i++) {
        s_tex[i].tex = 0;                                   /* (the context is gone with them) */
        if (s_tex[i].state == 3) s_tex[i].state = 0;
    }
    SDL_UnlockMutex(s_mx);
}

/* ---------------------------------------------------------------- uploads */
int ev_on_upload(int x, int y, int w, int h) {
    if (x != 0 || (w != 320 && w != 640) || h != 240 || (y != 0 && y != 240) || !s_n) return -1;
    int b = y / 240, id = -1;
    u64 hh = pic_hash(&g_vram[y * VRAM_W], VRAM_W, w);
    if (w == 640) id = hh == s_title_hash && s_title_hash ? TITLE_ID : -1;
    else for (int i = 0; i < s_n; i++) if (s_hash[i] == hh) { id = i; break; }
    if (w == 640 && id < 0) { s_buf[b] = -1; return -1; }
    if (s_trace && id != s_buf[b]) {
        if (id >= 0) rt_log("[events] buffer %d: picture %03d", b, id);
        else {   /* not a picture as on the disc: how it compares with the last one (a fade in its pixels?) */
            long sum = 0;
            for (int r = 0; r < 240; r += 8) for (int c = 0; c < 320; c += 8) {
                u16 p = g_vram[(y + r) * VRAM_W + c]; sum += (p & 31) + ((p >> 5) & 31) + ((p >> 10) & 31);
            }
            rt_log("[events] buffer %d: a 320x240 upload that is no picture (mean %ld)", b, sum / (30 * 40));
        }
    }
    s_buf[b] = id;
    int on = id == TITLE_ID ? s_title_on : s_on;
    if (id >= 0 && on) queue_load(id);
    return id >= 0 && on ? b : -1;
}

int ev_hires(int b) { return b >= 0 && b <= 1 && s_buf[b] == TITLE_ID; }

void ev_on_reset(void) { s_buf[0] = s_buf[1] = -1; }

/* ---------------------------------------------------------------- lookup (GL thread) */
int ev_lookup(int b, unsigned *tex, float *side) {
    if (b < 0 || b > 1 || s_buf[b] < 0 || !s_mx) return 0;
    int id = s_buf[b];
    if (!(id == TITLE_ID ? s_title_on : s_on)) return 0;
    SDL_LockMutex(s_mx);
    Tex *t = tex_find(id);
    if (!t) { SDL_UnlockMutex(s_mx); queue_load(id); return 0; }
    t->used = ++s_clock;
    if (t->state == 2) {                                     /* decoded: make its texture */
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
    *tex = t->tex;
    *side = ok ? ((float)t->w * 240.0f / t->h - 320.0f) / 2.0f : 0.0f;
    SDL_UnlockMutex(s_mx);
    if (*side < 0.5f) *side = 0.0f;
    return ok;
}
