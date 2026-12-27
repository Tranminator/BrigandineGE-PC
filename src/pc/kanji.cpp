// Replacement for the BIOS kanji/full-width font (B0:51 Krom2RawAdd).
//
// The English patch draws some text through the BIOS font: it converts ASCII to
// Shift-JIS full-width codes and asks Krom2RawAdd for the 16x15 1bpp glyph in ROM.
// We have no BIOS (Sony's font is copyrighted), so glyphs are rasterised from a
// Japanese Gothic system font into a fake ROM area and Krom2RawAdd returns
// addresses there. Glyph format (as read by the game at 0x8001D004): 15 rows of
// 2 bytes; byte 0 = pixels 0-7, byte 1 = pixels 8-15, MSB = leftmost pixel.
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "imstb_truetype.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

extern "C" {
#include "rt.h"
#include "state.h"
}

#define ROM_BASE   0xBFC66000u   // where the real BIOS keeps its font
#define MAX_GLYPHS 512
#define GLYPH_SZ   30

static unsigned char s_rom[MAX_GLYPHS * GLYPH_SZ];
static unsigned short s_code[MAX_GLYPHS];
static int s_count;
static stbtt_fontinfo s_font;
static unsigned char *s_ttf;
static int s_font_state;   // 0 untried, 1 loaded, -1 none
static bool s_ascii_only;  // fallback font without full-width forms

// Bundled first: DotGothic16 (SIL OFL, Google Fonts) is a Japanese dot font drawn on a
// 16 px grid, the same style as the PS1 BIOS font. System fonts are fallbacks.
static const char *BUNDLED = "assets/fonts/DotGothic16-Regular.ttf";
static bool s_dot_font;      // bundled pixel font: keep its own pixel grid and spacing

static const char *FONTS[] = {
    "/System/Library/Fonts/ヒラギノ角ゴシック W5.ttc",   // macOS Hiragino Kaku Gothic
    "/System/Library/Fonts/ヒラギノ角ゴシック W4.ttc",
    "C:\\Windows\\Fonts\\msgothic.ttc",                  // Windows MS Gothic
    "C:\\Windows\\Fonts\\YuGothM.ttc",
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",   // Latin-only fallback
    "/System/Library/Fonts/Supplemental/Arial.ttf",
    "C:\\Windows\\Fonts\\arial.ttf",
};

static bool try_font(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    s_ttf = (unsigned char *)malloc((size_t)n);
    if (fread(s_ttf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(s_ttf); s_ttf = nullptr; return false; }
    fclose(f);
    if (!stbtt_InitFont(&s_font, s_ttf, stbtt_GetFontOffsetForIndex(s_ttf, 0))) { free(s_ttf); s_ttf = nullptr; return false; }
    s_font_state = 1;
    s_ascii_only = stbtt_FindGlyphIndex(&s_font, 0xFF21) == 0;   // no full-width 'Ａ'
    rt_log("[kanji] BIOS font replacement: %s%s", path, s_ascii_only ? " (Latin only)" : "");
    return true;
}

extern "C" const char *SDL_GetBasePath(void);
extern "C" void SDL_free(void *);

static void load_font(void) {
    s_font_state = -1;
    char path[1024];
    const char *force = getenv("BRIG_KANJI_FONT");     // debug: use this font file instead
    if (force && try_font(force)) { s_dot_font = strstr(force, "DotGothic") != nullptr; return; }
    const char *base = SDL_GetBasePath();             // folder of the executable
    if (base) {
        snprintf(path, sizeof path, "%s%s", base, BUNDLED);
        SDL_free((void *)base);
        if (try_font(path)) { s_dot_font = true; return; }
    }
    if (try_font(BUNDLED)) { s_dot_font = true; return; }   // run from the project folder
    for (const char *path : FONTS) {
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        s_ttf = (unsigned char *)malloc((size_t)n);
        if (fread(s_ttf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(s_ttf); s_ttf = nullptr; continue; }
        fclose(f);
        if (stbtt_InitFont(&s_font, s_ttf, stbtt_GetFontOffsetForIndex(s_ttf, 0))) {
            s_font_state = 1;
            s_ascii_only = stbtt_FindGlyphIndex(&s_font, 0xFF21) == 0;   // no full-width 'Ａ'
            rt_log("[kanji] BIOS font replacement: %s%s", path, s_ascii_only ? " (Latin only)" : "");
            return;
        }
        free(s_ttf); s_ttf = nullptr;
    }
    rt_log("[kanji] no usable system font: BIOS-font text will be blank");
}

// Shift-JIS (the codes the patch produces + common punctuation) -> Unicode. 0 = unsupported.
static unsigned sjis_to_unicode(unsigned c) {
    if (c == 0x8140) return 0x3000;                                   // ideographic space
    if (c >= 0x824F && c <= 0x8258) return 0xFF10 + (c - 0x824F);     // ０-９
    if (c >= 0x8260 && c <= 0x8279) return 0xFF21 + (c - 0x8260);     // Ａ-Ｚ
    if (c >= 0x8281 && c <= 0x829A) return 0xFF41 + (c - 0x8281);     // ａ-ｚ
    // The patch maps ASCII 0x21-0x2F to 0x8240-0x824E, which is unassigned in Shift-JIS:
    // draw the ASCII punctuation it stands for.
    if (c >= 0x8240 && c <= 0x824E) return 0xFF01 + (c - 0x8240);     // ！..／ (full-width forms)
    static const struct { unsigned short s, u; } P[] = {
        {0x8141,0x3001},{0x8142,0x3002},{0x8143,0xFF0C},{0x8144,0xFF0E},{0x8146,0xFF1A},{0x8147,0xFF1B},
        {0x8148,0xFF1F},{0x8149,0xFF01},{0x815B,0x30FC},{0x815E,0xFF0F},{0x8160,0xFF5E},{0x8165,0x2018},
        {0x8166,0x2019},{0x8167,0x201C},{0x8168,0x201D},{0x8169,0xFF08},{0x816A,0xFF09},{0x8175,0x300C},
        {0x8176,0x300D},{0x817B,0xFF0B},{0x817C,0xFF0D},{0x8181,0xFF1D},{0x8183,0xFF1C},{0x8184,0xFF1E},
        {0x8190,0xFF04},{0x8193,0xFF05},{0x8195,0xFF06},{0x8196,0xFF0A},{0x8197,0xFF20},
        {0x819A,0x2605},   // ★ (the game font's glyph 0x5E: a starred monster's name, stars.c)
    };
    for (auto &p : P) if (p.s == c) return p.u;
    return 0;
}

static void render(unsigned unicode, unsigned char *out) {
    memset(out, 0, GLYPH_SZ);
    if (s_font_state != 1 || unicode == 0x3000) return;
    unsigned cp = unicode;
    if (s_ascii_only && cp >= 0xFF01 && cp <= 0xFF5E) cp -= 0xFEE0;    // full-width -> ASCII
    int gi = stbtt_FindGlyphIndex(&s_font, (int)cp);
    if (!gi) return;
    // dot font: em box = 16 px so every font dot lands on one pixel; others: fit 16 px tall
    float sc = s_dot_font ? stbtt_ScaleForMappingEmToPixels(&s_font, 16.0f) : stbtt_ScaleForPixelHeight(&s_font, 16.0f);
    int ascent, descent, gap;
    stbtt_GetFontVMetrics(&s_font, &ascent, &descent, &gap);
    int x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBox(&s_font, gi, sc, sc, &x0, &y0, &x1, &y1);
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0) return;
    unsigned char bmp[32 * 32] = {0};
    if (w > 32) w = 32;
    if (h > 32) h = 32;
    stbtt_MakeGlyphBitmap(&s_font, bmp, w, h, 32, sc, sc, gi);
    // baseline chosen once per font so that capitals ('Ａ' top) and descenders ('ｇ' bottom)
    // both fit inside the 15 rows of the cell
    static int s_baseline = -1000;
    if (s_baseline == -1000) {
        int ax0, ay0, ax1, ay1, gx0, gy0, gx1, gy1;
        int ga = stbtt_FindGlyphIndex(&s_font, s_ascii_only ? 'A' : 0xFF21);
        int gg = stbtt_FindGlyphIndex(&s_font, s_ascii_only ? 'g' : 0xFF47);
        stbtt_GetGlyphBitmapBox(&s_font, ga, sc, sc, &ax0, &ay0, &ax1, &ay1);
        stbtt_GetGlyphBitmapBox(&s_font, gg, sc, sc, &gx0, &gy0, &gx1, &gy1);
        s_baseline = (14 - gy1 - ay0) / 2;
        if (s_baseline + ay0 < 0) s_baseline = -ay0;
        (void)ascent; (void)descent; (void)gap;
    }
    int baseline = s_baseline;
    int ox = s_dot_font ? x0 : (16 - w) / 2;               // dot font: designed position in its 16 px advance
    for (int y = 0; y < h; y++) {
        int ry = baseline + y0 + y;
        if (ry < 0 || ry >= 15) continue;
        for (int x = 0; x < w; x++) {
            int rx = ox + x;
            if (rx < 0 || rx >= 16 || bmp[y * 32 + x] < (s_dot_font ? 128 : 110)) continue;
            out[ry * 2 + (rx >> 3)] |= (unsigned char)(0x80 >> (rx & 7));
        }
    }
}

// B0:51 Krom2RawAdd(sjis): address of the glyph, or -1 if the code has no glyph.
extern "C" u32 kanji_krom2rawadd(u32 sjis) {
    sjis &= 0xFFFF;
    unsigned u = sjis_to_unicode(sjis);
    if (!u) return 0xFFFFFFFFu;
    for (int i = 0; i < s_count; i++) if (s_code[i] == sjis) return ROM_BASE + (u32)i * GLYPH_SZ;
    if (s_count >= MAX_GLYPHS) return 0xFFFFFFFFu;
    if (!s_font_state) load_font();
    render(u, s_rom + s_count * GLYPH_SZ);
    s_code[s_count] = (unsigned short)sjis;
    return ROM_BASE + (u32)(s_count++) * GLYPH_SZ;
}

// Reads from the fake font ROM (physical address). Returns 1 if handled.
extern "C" int kanji_rom_read(u32 phys, int size, u32 *out) {
    u32 base = ROM_BASE & 0x1FFFFFFFu;
    if (phys < base || phys + size > base + sizeof s_rom) return 0;
    u32 v = 0;
    memcpy(&v, s_rom + (phys - base), (size_t)size);
    *out = v;
    return 1;
}

// debug: BRIG_KANJI_PREVIEW=<file.pgm> writes a sample line rendered with the glyphs
static void preview(const char *path) {
    const char *text = "Calmary Castle  Attack! 1234";
    int n = (int)strlen(text), W = n * 16, H = 15;
    unsigned char *img = (unsigned char *)calloc((size_t)W * H, 1);
    for (int i = 0; i < n; i++) {
        unsigned ch = (unsigned char)text[i];
        unsigned sj = ch < 0x21 ? ch + 0x8120 : ch < 0x5B ? ch + 0x821F : ch + 0x8220;   // the patch's mapping
        u32 a = kanji_krom2rawadd(sj);
        if (a == 0xFFFFFFFFu) continue;
        for (int y = 0; y < 15; y++) for (int x = 0; x < 16; x++) {
            u32 v; kanji_rom_read((a & 0x1FFFFFFFu) + y * 2 + (x >> 3), 1, &v);
            if (v & (0x80 >> (x & 7))) img[y * W + i * 16 + x] = 255;
        }
    }
    FILE *f = fopen(path, "wb");
    if (f) { fprintf(f, "P5 %d %d 255\n", W, H); fwrite(img, 1, (size_t)W * H, f); fclose(f); }
    free(img);
}

// debug: BRIG_KANJI_TEST=1 prints a few glyphs as ASCII art and exits
extern "C" void kanji_selftest(void) {
    if (getenv("BRIG_KANJI_PREVIEW")) { preview(getenv("BRIG_KANJI_PREVIEW")); return; }
    const unsigned codes[] = { 0x8260, 0x8287, 0x8250, 0x8243 };
    for (unsigned c : codes) {
        u32 a = kanji_krom2rawadd(c);
        printf("sjis %04X -> %08X\n", c, a);
        for (int y = 0; y < 15; y++) {
            for (int x = 0; x < 16; x++) {
                u32 v; kanji_rom_read((a & 0x1FFFFFFFu) + y * 2 + (x >> 3), 1, &v);
                putchar((v & (0x80 >> (x & 7))) ? '#' : '.');
            }
            putchar('\n');
        }
    }
}

// ------------------------------------------------------------------ HD text
// A smooth font for the HD renderer (hdtext.c), which redraws the game's glyph cells and font sheets
// with it at the internal resolution. Bundled (SIL OFL): a Latin family in two weights (bold for the
// game's bold fonts, regular for its thin ones), chosen in the settings, and M PLUS 1p for the rest.
static const struct { const char *name, *bold, *regular; float min_width; } HD_FAMILIES[] = {
    // min_width: how far the family may be narrowed to fit the game's letters (a narrow family not at all)
    { "PT Sans Narrow", "assets/fonts/PT_Sans-Narrow-Web-Bold.ttf", "assets/fonts/PT_Sans-Narrow-Web-Regular.ttf", 0.97f },
    { "Noto Sans",      "assets/fonts/NotoSans-Bold.ttf",           "assets/fonts/NotoSans-Regular.ttf",           0.80f },
    { "Inter",          "assets/fonts/Inter-Bold.ttf",              "assets/fonts/Inter-Regular.ttf",              0.80f },
    // made for this port from drawn specimen sheets (tools/make_bgfantasy_font.py)
    { "BG Fantasy",     "assets/fonts/BGFantasy-Bold.ttf",          "assets/fonts/BGFantasy-Regular.ttf",          0.80f },
};
#define HD_NFAM ((int)(sizeof HD_FAMILIES / sizeof HD_FAMILIES[0]))
static struct { int state; stbtt_fontinfo bold, regular; int has_regular; } s_fam[HD_NFAM];   // state: 0 untried, 1 ok, -1 none
static stbtt_fontinfo s_hd_font, s_hd_font2, s_hd_font3;   // the family's bold, the fallback, the family's regular
static int s_hd_has3, s_hd_family;
static int s_hd_state, s_hd_has2;   // 0 untried, 1 ok, -1 none
static bool hd_open(const char *rel, stbtt_fontinfo *out) {
    char path[1024];
    const char *base = SDL_GetBasePath();
    const char *tries[2] = { NULL, rel };
    if (base && rel[0] != '/' && rel[1] != ':') { snprintf(path, sizeof path, "%s%s", base, rel); tries[0] = path; }
    bool ok = false;
    for (const char *p : tries) {
        if (!p || ok) continue;
        FILE *f = fopen(p, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        unsigned char *b = (unsigned char *)malloc((size_t)n);
        bool rd = fread(b, 1, (size_t)n, f) == (size_t)n;
        fclose(f);
        if (rd && stbtt_InitFont(out, b, stbtt_GetFontOffsetForIndex(b, 0))) { ok = true; rt_log("[kanji] HD text font: %s", p); }
        else free(b);   // (fonts that load stay loaded: switching families keeps them)
    }
    if (base) SDL_free((void *)base);
    return ok;
}
static void hd_load(void) {
    s_hd_state = -1;
    if (!s_hd_has2) s_hd_has2 = hd_open("assets/fonts/MPLUS1p-Medium.ttf", &s_hd_font2) ? 1 : -1;
    int f = s_hd_family;
    if (!s_fam[f].state) {
        const char *force = f == 0 ? getenv("BRIG_HD_FONT") : NULL;
        s_fam[f].state = (force && hd_open(force, &s_fam[f].bold)) || hd_open(HD_FAMILIES[f].bold, &s_fam[f].bold) ? 1 : -1;
        if (s_fam[f].state == 1) s_fam[f].has_regular = hd_open(HD_FAMILIES[f].regular, &s_fam[f].regular);
    }
    if (s_fam[f].state == 1) {
        s_hd_font = s_fam[f].bold; s_hd_font3 = s_fam[f].regular; s_hd_has3 = s_fam[f].has_regular; s_hd_state = 1;
    } else if (s_hd_has2 == 1) {   // no Latin family: the fallback for everything
        s_hd_font = s_hd_font2; s_hd_has3 = 0; s_hd_state = 1;
    }
}
// the Latin family (settings): 1 = changed (what was drawn with the old one must be made again)
extern "C" int kanji_hd_set_family(int f) {
    if (f < 0 || f >= HD_NFAM) f = 0;
    if (f == s_hd_family) return 0;
    s_hd_family = f; s_hd_state = 0;
    return 1;
}
extern "C" const char *kanji_hd_family_name(int f) { return f >= 0 && f < HD_NFAM ? HD_FAMILIES[f].name : NULL; }
extern "C" float kanji_hd_min_width(void) { return HD_FAMILIES[s_hd_family].min_width; }

extern "C" unsigned kanji_sjis_unicode(unsigned sjis) { return sjis_to_unicode(sjis & 0xFFFF); }

// HD text: the font a character is drawn with, and its box in em units (y up, from the baseline).
// 0 = no glyph. font: 1 = the main (Latin) font, 2 = the fallback (Japanese).
static stbtt_fontinfo *hd_pick(unsigned *u, int *gi, int *font, int light = 0) {
    if (!s_hd_state) hd_load();
    if (s_hd_state != 1 || !*u) return NULL;
    if (*u >= 0xFF01 && *u <= 0xFF5E) *u -= 0xFEE0;          // full-width ASCII: the font's own Latin
    if (*u == 0x3000) *u = ' ';
    stbtt_fontinfo *fi = &s_hd_font; *font = 1;
    *gi = stbtt_FindGlyphIndex(fi, (int)*u);
    if (!*gi && s_hd_has2 == 1) { fi = &s_hd_font2; *font = 2; *gi = stbtt_FindGlyphIndex(fi, (int)*u); }
    if (*gi && *font == 1 && light && s_hd_has3) {
        int g3 = stbtt_FindGlyphIndex(&s_hd_font3, (int)*u);
        if (g3) { fi = &s_hd_font3; *gi = g3; }
    }
    return *gi ? fi : NULL;
}
extern "C" int kanji_hd_box(unsigned u, float box[4]) {
    int gi, font, x0, y0, x1, y1;
    stbtt_fontinfo *fi = hd_pick(&u, &gi, &font);
    if (!fi || !stbtt_GetGlyphBox(fi, gi, &x0, &y0, &x1, &y1) || x1 <= x0 || y1 <= y0) return 0;
    float em = stbtt_ScaleForMappingEmToPixels(fi, 1.0f);
    box[0] = x0 * em; box[1] = y0 * em; box[2] = x1 * em; box[3] = y1 * em;
    return font;
}

// the Latin font's vertical extent in em units (y up, from the baseline): the top of its ascenders
// ('d', 'l'...) and the bottom of its descenders ('g', 'y'...), what a line of its letters needs;
// caps: a font of capitals / digits only (its own height, no descenders)
extern "C" void kanji_hd_vext(float *asc, float *desc, int caps) {
    float a = 0, d = 0, b[4];
    for (const char *p = caps ? "ABDEFHIKLMNPRT0123456789" : "bdfhklABDEFHIKLMNPRT0123456789"; *p; p++) if (kanji_hd_box((unsigned char)*p, b) == 1 && b[3] > a) a = b[3];
    for (const char *p = caps ? "" : "gjpqy"; *p; p++) if (kanji_hd_box((unsigned char)*p, b) == 1 && b[1] < d) d = b[1];
    *asc = a; *desc = d;
}

// advance width of `u` in em units (0 = no glyph; a space has an advance and no box)
extern "C" float kanji_hd_adv(unsigned u) {
    int gi, font, adv, lsb;
    stbtt_fontinfo *fi = hd_pick(&u, &gi, &font);
    if (!fi) return 0;
    stbtt_GetGlyphHMetrics(fi, gi, &adv, &lsb);
    return adv * stbtt_ScaleForMappingEmToPixels(fi, 1.0f);
}

// a slant for the HD letters drawn next (an italic pixel font): columns moved right per row up, about
// row `ref` (cell pixels from the top); 0 = upright
static float s_slant, s_slant_ref;
extern "C" void kanji_hd_set_slant(float slant, float ref) { s_slant = slant; s_slant_ref = ref; }

// Smooth glyph for HD text, typeset: unicode `u` drawn into a (W*K) x (H*K) coverage image
// (0..255) at `em` cell pixels per em, its baseline on row `base` and its ink centred on column
// `cx` (cell pixels), widened by wfac (the game's letters are wider than the HD font's). Wider than `max_w`: narrowed (down to 80 %), never made smaller, so all the
// letters of a font keep one size. 1 = drawn.
static int hd_draw(unsigned u, int K, int W, int H, float cx, float base, float em, float wfac, float max_w,
                   int light, unsigned char *out, bool keep) {
    if (!keep) memset(out, 0, (size_t)W * K * H * K);
    int gi, font, bx0, by0, bx1, by1;
    stbtt_fontinfo *fi = hd_pick(&u, &gi, &font, light);
    if (!fi || !stbtt_GetGlyphBox(fi, gi, &bx0, &by0, &bx1, &by1) || bx1 <= bx0 || by1 <= by0) return 0;
    float sy = em * stbtt_ScaleForMappingEmToPixels(fi, 1.0f), sx = sy * (wfac > 0 ? wfac : 1.0f);
    float bw = (float)(bx1 - bx0);
    if (bw * sx > max_w) { sx = max_w / bw; if (sx < 0.8f * sy) sx = 0.8f * sy; }
    float SX = sx * K, SY = sy * K;
    int x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBox(fi, gi, SX, SY, &x0, &y0, &x1, &y1);   // y0 / y1: from the baseline, y down
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0) return 0;
    unsigned char *bmp = (unsigned char *)calloc((size_t)w * h, 1);
    stbtt_MakeGlyphBitmap(fi, bmp, w, h, w, SX, SY, gi);
    int ox = (int)floorf(cx * K - w * 0.5f + 0.5f), oy = (int)floorf(base * K + 0.5f) + y0;
    for (int y = 0; y < h; y++) {
        int ry = oy + y;
        if (ry < 0 || ry >= H * K) continue;
        if (s_slant != 0) {   // sheared: each row moved right by its height over the reference row
            float d = s_slant * (s_slant_ref * K - (ry + 0.5f));
            int di = (int)floorf(d); float fr = d - di;
            for (int x = -1; x <= w; x++) {
                int a = x >= 0 && x < w ? bmp[y * w + x] : 0, b = x - 1 >= 0 && x - 1 < w ? bmp[y * w + x - 1] : 0;
                int v = (int)lrintf(a * (1 - fr) + b * fr);   // (sample at x - fr)
                int rx = ox + x + di;
                if (v && rx >= 0 && rx < W * K && v > out[ry * W * K + rx]) out[ry * W * K + rx] = (unsigned char)v;
            }
            continue;
        }
        for (int x = 0; x < w; x++) {
            int rx = ox + x;
            if (rx < 0 || rx >= W * K) continue;
            if (!keep || bmp[y * w + x] > out[ry * W * K + rx]) out[ry * W * K + rx] = bmp[y * w + x];
        }
    }
    free(bmp);
    return 1;
}
// out cleared first, the letter drawn in it
extern "C" int kanji_hd_draw(unsigned u, int K, int W, int H, float cx, float base, float em, float wfac, float max_w,
                             int light, unsigned char *out) {
    return hd_draw(u, K, W, H, cx, base, em, wfac, max_w, light, out, false);
}
// the letter added to what out holds (the higher coverage kept): a word drawn letter by letter without
// clearing and merging a whole canvas per letter
extern "C" int kanji_hd_draw_max(unsigned u, int K, int W, int H, float cx, float base, float em, float wfac, float max_w,
                                 int light, unsigned char *out) {
    return hd_draw(u, K, W, H, cx, base, em, wfac, max_w, light, out, true);
}

// One line of text in Inter Regular (the intro's copyright line, hdtext.c): coverage 0..1 added (the higher
// kept) into a W x H image (pixels of the game's texture times K). Its capitals cap_px tall, its ink from
// x0 to x0 + ink_w (stretched to it: the game's line keeps its width and place), its baseline on row base.
// 1 = drawn.
static stbtt_fontinfo s_line_font; static int s_line_state;   // 0 untried, 1 ok, -1 none
static int line_utf8(const char **s) {
    const unsigned char *p = (const unsigned char *)*s; int c = *p++;
    if (c >= 0xE0 && p[0] && p[1]) { c = (c & 15) << 12 | (p[0] & 63) << 6 | (p[1] & 63); p += 2; }
    else if (c >= 0xC0 && p[0]) { c = (c & 31) << 6 | (p[0] & 63); p += 1; }
    *s = (const char *)p; return c;
}
// how far the line's ink reaches below its baseline, in capital heights (0: nothing below)
extern "C" float kanji_line_desc(const char *text) {
    if (!s_line_state) s_line_state = hd_open("assets/fonts/Inter-Regular.ttf", &s_line_font) ? 1 : -1;
    int hx0, hy0, hx1, hy1;
    if (s_line_state != 1 || !stbtt_GetCodepointBox(&s_line_font, 'H', &hx0, &hy0, &hx1, &hy1) || hy1 <= 0) return 0;
    int lo = 0;
    for (const char *s = text; *s;) {
        int c = line_utf8(&s), bx0, by0, bx1, by1;
        if (stbtt_GetCodepointBox(&s_line_font, c, &bx0, &by0, &bx1, &by1) && by0 < lo) lo = by0;
    }
    return (float)-lo / hy1;
}
extern "C" int kanji_line_draw(const char *text, float cap_px, float ink_w, int W, int H, float x0, float base, float *cov) {
    if (!s_line_state) s_line_state = hd_open("assets/fonts/Inter-Regular.ttf", &s_line_font) ? 1 : -1;
    if (s_line_state != 1 || cap_px <= 0 || ink_w <= 0) return 0;
    stbtt_fontinfo *fi = &s_line_font;
    int hx0, hy0, hx1, hy1;
    if (!stbtt_GetCodepointBox(fi, 'H', &hx0, &hy0, &hx1, &hy1) || hy1 <= 0) return 0;
    float sc = cap_px / (float)hy1;
    // the line's ink at that size, then the width it is stretched by
    float pen = 0, l = 1e9f, r = -1e9f; int prev = 0;
    for (const char *s = text; *s;) {
        int c = line_utf8(&s), adv, lsb, bx0, by0, bx1, by1;
        stbtt_GetCodepointHMetrics(fi, c, &adv, &lsb);
        if (prev) pen += stbtt_GetCodepointKernAdvance(fi, prev, c) * sc;
        if (stbtt_GetCodepointBox(fi, c, &bx0, &by0, &bx1, &by1)) { l = fminf(l, pen + bx0 * sc); r = fmaxf(r, pen + bx1 * sc); }
        pen += adv * sc; prev = c;
    }
    if (r <= l) return 0;
    float sx = ink_w / (r - l);
    pen = 0; prev = 0;
    for (const char *s = text; *s;) {
        int c = line_utf8(&s), adv, lsb;
        stbtt_GetCodepointHMetrics(fi, c, &adv, &lsb);
        if (prev) pen += stbtt_GetCodepointKernAdvance(fi, prev, c) * sc;
        float px = x0 + (pen - l) * sx;
        int ipx = (int)floorf(px), gx0, gy0, gx1, gy1;
        stbtt_GetCodepointBitmapBoxSubpixel(fi, c, sc * sx, sc, px - ipx, 0, &gx0, &gy0, &gx1, &gy1);
        int gw = gx1 - gx0, gh = gy1 - gy0;
        if (gw > 0 && gh > 0) {
            unsigned char *g = (unsigned char *)calloc((size_t)gw * gh, 1);
            stbtt_MakeCodepointBitmapSubpixel(fi, g, gw, gh, gw, sc * sx, sc, px - ipx, 0, c);
            int oy = (int)floorf(base + 0.5f) + gy0;
            for (int j = 0; j < gh; j++) for (int i = 0; i < gw; i++) {
                int X = ipx + gx0 + i, Y = oy + j;
                if (X < 0 || X >= W || Y < 0 || Y >= H) continue;
                float v = g[j * gw + i] / 255.0f;
                if (v > cov[Y * W + X]) cov[Y * W + X] = v;
            }
            free(g);
        }
        pen += adv * sc; prev = c;
    }
    return 1;
}

// save state: the code->slot table (addresses handed to the game must stay valid)
extern "C" void kanji_state(StateIO *s) {
    ST(s, s_count);
    st_io(s, s_code, sizeof s_code);
    if (s->load) {
        if (!s_font_state) load_font();
        for (int i = 0; i < s_count; i++) render(sjis_to_unicode(s_code[i]), s_rom + i * GLYPH_SZ);
    }
}
