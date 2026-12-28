/* Hardware (OpenGL) PS1 renderer with internal upscaling. See gpu_hw.h.
 *
 * GPU-side resources:
 *   native  - R16UI 1024x512 mirror of g_vram (texture pages and CLUTs are read from it,
 *             so 4/8-bit palettised textures decode exactly like on the PS1)
 *   scaled  - RGBA8 (1024*N)x(512*N) render target; RGB = colour, A = mask bit (bit 15)
 *   display - the display area cut out of `scaled`, handed to the presentation shader
 *
 * Primitives are batched. Ordering against the software VRAM is kept with two rect lists:
 *   dirty - areas of g_vram changed since the native texture was last updated
 *   reads - texture/CLUT areas the queued primitives sample
 * Any VRAM write that overlaps `reads` flushes the batch first, so queued primitives always
 * see VRAM as it was when they were submitted (this keeps render-to-texture effects right).
 *
 * Semi-transparency: modes 0 (B/2+F/2), 1 (B+F) and 3 (B+F/4) use dual-source blending,
 * so opaque and semi-transparent texels mix in one draw; mode 2 (B-F) draws its opaque
 * texels first, then subtracts the semi-transparent ones. Colours are kept at 8 bits per
 * channel (no 15-bit truncation or dithering), so gradients are smooth at any scale. */
#include "gpu_hw.h"
#include "gpu.h"
#include "hdtext.h"
#include "portraits.h"
#include "castles.h"
#include "events.h"
#include "pictures.h"
#include "gl_funcs.h"
#include "state.h"
#include <SDL.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

void rt_log(const char *fmt, ...);
extern u32 g_vblank_count;

int g_hw_on;
static int s_scale = 1, s_max_scale = 8, s_ready, s_need_resync = 1;
static GLuint s_native, s_scaled, s_fbo, s_tmp, s_tmp_fbo, s_disp, s_disp_fbo;
static int s_disp_w, s_disp_h, s_tmp_w, s_tmp_h;
static GLuint s_prog, s_copy_prog, s_text_prog, s_pic_prog, s_vao, s_vbo;
static GLint up_pic, up_gnd, up_pvram, up_mode, up_pass, up_scale, up_xf, up_wide;
static GLint ut_vram, ut_mode, ut_pass, ut_scale, ut_xf, ut_wide, ut_atlas;
static GLint u_vram, u_mode, u_pass, u_hscale, uc_vram, uc_scale, u_xf, uc_xf, u_wide, uc_wide;

/* Widescreen ("wide canvas", like bsnes-hd): the two 320x240 display buffers (VRAM 0,0 and 0,240)
 * are mirrored into a separate, wider target (320 + 2E) x 480, everything drawn into them shifted E
 * pixels right and not clipped at x 0 / 319. The game's picture stays the centre; on screens where
 * the game draws past its 320 pixels (see widescreen.c) the sides show more. VRAM itself is
 * unchanged (it is full of textures right of the buffers), so readbacks and effects keep working. */
int g_ws_extra;                     /* E: extra native pixels on each side, 0 = off */
static GLuint s_wide, s_wide_fbo;
static int s_wide_e, s_wide_s;      /* E and scale the wide target was made for */
static int s_wide_stale;            /* 4:3 screens draw to the scaled VRAM only: the wide canvas's centre is
                                     * old until a wide screen starts (then it is refreshed from VRAM once) */
/* a state without sides (older, or saved on a 4:3 screen): the picture shown before the load is held
 * until the game has drawn both sides of the buffer shown (a few frames: the first ones after a load
 * show buffers drawn before the save), instead of showing black or old sides */
static int s_side_wait;              /* displays left to hold (0 = none) */
static u8 s_side_seen[2];            /* per buffer: bit 0 left side drawn since the load, bit 1 right */
static int s_last_wide;             /* the last hw_display_texture returned the wide picture */
/* per display buffer: drawn on a 4:3 screen since its wide sides were last drawn, so they hold an older
 * screen's picture (SELECT RULER's blue, a rune stone). A screen that turns wide shows each buffer as the
 * game drew it before, and the game draws into one while showing the other: the first frame shown wide
 * was the 4:3 one with those old sides (a flash of blue at both edges of the black loading screen).
 * Shown wide, such a buffer gets black sides, as on its 4:3 screen */
static u8 s_side_old[2];              /* bit 0 the left side, bit 1 the right */
static int s_side_trust;              /* sides restored with a state: kept until a batch is drawn wide (the
                                         first frame after the load is drawn 4:3, as ws_frame has not run) */
static void side_old_mark(int y0, int y1) {
    if (s_side_trust) return;
    if (y0 < 240 && y1 > 0) s_side_old[0] = 3;
    if (y0 < 480 && y1 > 240) s_side_old[1] = 3;
}
static int s_vram_stale;            /* buffer batches went to the wide canvas only: the scaled VRAM's
                                       display buffers are out of date (refreshed before they are read) */
#define WS_BUF_W 320
#define WS_BUF_H 480                /* both buffers, stacked as in VRAM */

/* ------------------------------------------------------------------ shaders */
static const char VS[] =
    "#version 330 core\n"
    "layout(location = 0) in vec2 a_pos;\n"
    "layout(location = 1) in vec4 a_col;\n"
    "layout(location = 2) in vec2 a_uv;\n"
    "layout(location = 3) in uvec4 a_info;\n"
    "flat out uvec4 v_info; noperspective out vec4 v_col; noperspective out vec2 v_uv;\n"
    "uniform vec4 u_xf;\n"   /* target: (x offset, y offset, width, height) in native pixels */
    "uniform float u_wide;\n" /* wide canvas pass: E, else 0 */
    "void main() {\n"
    "  vec2 q = a_pos;\n"
    /* screen-wide untextured primitives (gradients, fades): their x 0 / 320 edges reach the canvas edges */
    "  if (u_wide > 0.0 && ((a_info.x >> 16) & 16u) != 0u) { if (q.x <= 0.0) q.x -= u_wide; else if (q.x >= 320.0) q.x += u_wide; }\n"
    "  vec2 p = (q + u_xf.xy) / u_xf.zw * 2.0 - 1.0;\n"
    "  gl_Position = vec4(p, 0.0, 1.0);\n"
    "  v_col = a_col; v_uv = a_uv; v_info = a_info;\n"
    "}\n";

/* info.x: tpage (9 bits) | flags << 16 (1 textured, 2 raw, 4 semi, 8 set mask)
 * info.y: clut   info.z: texture window (mw | mh<<5 | ox<<10 | oy<<15)
 * info.w: UV limits u0 | v0<<8 | u1<<16 | v1<<24 */
static const char FS[] =
    "#version 330 core\n"
    "flat in uvec4 v_info; noperspective in vec4 v_col; noperspective in vec2 v_uv;\n"
    "uniform usampler2D u_vram; uniform int u_mode; uniform int u_pass; uniform float u_scale;\n"
    "layout(location = 0, index = 0) out vec4 o_col;\n"
    "layout(location = 0, index = 1) out vec4 o_fac;\n"
    "uint vram(int x, int y) { return texelFetch(u_vram, ivec2(x & 1023, y & 511), 0).r; }\n"
    /* one PS1 texel: UV limits, texture window, 4/8/15-bit decode through the CLUT */
    "uint texel(int u, int v) {\n"
    "  uint tp = v_info.x & 0x1FFu, clut = v_info.y, tw = v_info.z, lim = v_info.w;\n"
    "  u = clamp(u, int(lim & 255u), int((lim >> 16) & 255u)) & 255;\n"
    "  v = clamp(v, int((lim >> 8) & 255u), int(lim >> 24)) & 255;\n"
    "  int mw = int(tw & 31u), mh = int((tw >> 5) & 31u), ox = int((tw >> 10) & 31u), oy = int((tw >> 15) & 31u);\n"
    "  u = (u & ~(mw * 8)) | ((ox & mw) * 8);\n"
    "  v = (v & ~(mh * 8)) | ((oy & mh) * 8);\n"
    "  int bx = int(tp & 15u) * 64, by = int((tp >> 4) & 1u) * 256, depth = int((tp >> 7) & 3u);\n"
    "  int cx = int(clut & 63u) * 16, cy = int((clut >> 6) & 511u);\n"
    "  if (depth == 0) { uint w = vram(bx + u / 4, by + v); return vram(cx + int((w >> uint((u & 3) * 4)) & 15u), cy); }\n"
    "  if (depth == 1) { uint w = vram(bx + u / 2, by + v); return vram(cx + int((w >> uint((u & 1) * 8)) & 255u), cy); }\n"
    "  return vram(bx + u, by + v);\n"
    "}\n"
    "vec3 rgb8(uint t) { return vec3(float(t & 31u), float((t >> 5) & 31u), float((t >> 10) & 31u)) * 8.0; }\n"
    "void main() {\n"
    /* geometry is not shifted (edges line up with sprites), but the PS1 evaluates UV and colour
     * at the pixel's top-left corner: take the value half a native pixel up-left */
    "  vec2 gx = dFdx(v_uv) * u_scale, gy = dFdy(v_uv) * u_scale;\n"   /* UV change per native pixel */
    "  vec2 uv = v_uv - 0.5 * (gx + gy);\n"
    /* axis-aligned one-texel-per-pixel mappings (UI, text, sprites drawn as polygons): round, so
     * texel edges stay on native pixel edges; a coordinate that runs backwards over the screen (a
     * mirrored sprite): round too, or a mirrored Roc / Wyvern wing frame, 41 px over 40 texels,
     * shows the neighbouring frame's dark outline column at its last pixel; everything else
     * (skewed terrain, 3D, scaled sprites): floor (rounded, the map's scaled flags and the quill
     * showed their own frame's next column / row) */
    "  bvec2 unit = bvec2(abs(abs(gx.x) + abs(gy.x) - 1.0) < 0.002 && min(abs(gx.x), abs(gy.x)) < 0.002,\n"
    "                     abs(abs(gx.y) + abs(gy.y) - 1.0) < 0.002 && min(abs(gx.y), abs(gy.y)) < 0.002);\n"
    "  float su = abs(gx.x) >= abs(gy.x) ? gx.x : gy.x, sv = abs(gy.y) >= abs(gx.y) ? gy.y : gx.y;\n"
    "  uv = floor(uv + vec2(unit.x || su < 0.0 ? 0.5 : 0.0, unit.y || sv < 0.0 ? 0.5 : 0.0));\n"
    "  vec3 vc = v_col.rgb - (dFdx(v_col.rgb) + dFdy(v_col.rgb)) * (0.5 * u_scale);\n"
    "  uint flags = v_info.x >> 16;\n"
    "  bool semi = (flags & 4u) != 0u, mbit = (flags & 8u) != 0u, st;\n"
    "  vec3 c;\n"
    "  if ((flags & 1u) != 0u) {\n"
    "    uint t = texel(int(uv.x), int(uv.y));\n"
    "    if (t == 0u) discard;\n"
    "    vec3 tc = rgb8(t);\n"
    "    c = (flags & 2u) != 0u ? tc : min(tc * floor(clamp(vc, 0.0, 1.0) * 255.0 + 0.5) / 128.0, vec3(255.0));\n"
    "    st = semi && (t & 0x8000u) != 0u;\n"
    "    mbit = mbit || (t & 0x8000u) != 0u;\n"
    "  } else {\n"
    "    c = floor(clamp(vc, 0.0, 1.0) * 255.0 + 0.5);\n"
    "    st = semi;\n"
    "  }\n"
    /* the PS1 truncates computed (non-raw) colours to 5 bits per channel, 3.5/255 lost on
     * average: keep 8-bit smoothness but match its average brightness */
    "  if ((flags & 3u) != 3u) c = max(c - BIAS, vec3(0.0));\n"
    "  if (u_pass == 1 && st) discard;\n"
    "  if (u_pass == 2 && !st) discard;\n"
    "  c /= 255.0;\n"
    "  float a = mbit ? 1.0 : 0.0;\n"
    "  o_col = vec4(c, a); o_fac = vec4(0.0);\n"
    "  if (st && u_pass == 0) {\n"
    "    if (u_mode == 0) { o_col.rgb = c * 0.5; o_fac = vec4(0.5); }\n"
    "    else if (u_mode == 1) { o_fac = vec4(1.0); }\n"
    "    else { o_col.rgb = c * 0.25; o_fac = vec4(1.0); }\n"
    "  }\n"
    "}\n";

/* HD text (hdtext.c): primitives sampling a glyph cell or font image drawn from its HD version, a
 * palette index per HD pixel looked up in the primitive's CLUT (so the game's colours and fades
 * apply). Only these primitives use this program; the rest keep FS untouched.
 * hd.x atlas x | y << 16, hd.y HD pixels per texel, hd.z the area's texel origin in the page
 * (u | v << 16), hd.w its size in texels. */
static const char VS_TEXT[] =
    "#version 330 core\n"
    "layout(location = 0) in vec2 a_pos;\n"
    "layout(location = 1) in vec4 a_col;\n"
    "layout(location = 2) in vec2 a_uv;\n"
    "layout(location = 3) in uvec4 a_info;\n"
    "layout(location = 4) in uvec4 a_hd;\n"
    "flat out uvec4 v_info; flat out uvec4 v_hd; noperspective out vec4 v_col; noperspective out vec2 v_uv;\n"
    "uniform vec4 u_xf;\n"
    "uniform float u_wide;\n"
    "void main() {\n"
    "  vec2 p = (a_pos + u_xf.xy) / u_xf.zw * 2.0 - 1.0;\n"
    "  gl_Position = vec4(p, 0.0, 1.0);\n"
    "  v_col = a_col; v_uv = a_uv; v_info = a_info; v_hd = a_hd;\n"
    "}\n";
static const char FS_TEXT[] =
    "#version 330 core\n"
    "flat in uvec4 v_info; flat in uvec4 v_hd; noperspective in vec4 v_col; noperspective in vec2 v_uv;\n"
    "uniform usampler2D u_vram; uniform sampler2D u_atlas; uniform int u_mode; uniform int u_pass; uniform float u_scale;\n"
    "layout(location = 0, index = 0) out vec4 o_col;\n"
    "layout(location = 0, index = 1) out vec4 o_fac;\n"
    "uint vram(int x, int y) { return texelFetch(u_vram, ivec2(x & 1023, y & 511), 0).r; }\n"
    "vec3 rgb8(uint t) { return vec3(float(t & 31u), float((t >> 5) & 31u), float((t >> 10) & 31u)) * 8.0; }\n"
    "void main() {\n"
    "  uint lim = v_info.w;\n"
    "  vec2 lo = vec2(float(lim & 255u), float((lim >> 8) & 255u)), hi = vec2(float((lim >> 16) & 255u), float(lim >> 24)) + 1.0;\n"
    "  vec2 uc = clamp(v_uv, lo, hi - 0.001);\n"
    "  ivec2 org = ivec2(int(v_hd.z & 0xFFFFu), int(v_hd.z >> 16)), sz = ivec2(int(v_hd.w & 0xFFFFu), int(v_hd.w >> 16));\n"
    "  int k = int(v_hd.y);\n"
    "  ivec2 p = ivec2(floor((uc - vec2(org)) * float(k)));\n"
    "  if (any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, sz * k))) discard;\n"   /* (a blank margin of the sprite past the redrawn area) */
    "  uint ix = uint(texelFetch(u_atlas, ivec2(int(v_hd.x & 0xFFFFu), int(v_hd.x >> 16)) + p, 0).r * 255.0 + 0.5);\n"
    "  if (ix == 0u) discard;\n"
    "  uint clut = v_info.y;\n"
    "  uint t = vram(int(clut & 63u) * 16 + int(ix), int((clut >> 6) & 511u));\n"
    "  if (t == 0u) discard;\n"
    "  vec3 vc = v_col.rgb - (dFdx(v_col.rgb) + dFdy(v_col.rgb)) * (0.5 * u_scale);\n"
    "  uint flags = v_info.x >> 16;\n"
    "  bool semi = (flags & 4u) != 0u, mbit = (flags & 8u) != 0u || (t & 0x8000u) != 0u;\n"
    "  vec3 tc = rgb8(t);\n"
    "  vec3 c = (flags & 2u) != 0u ? tc : min(tc * floor(clamp(vc, 0.0, 1.0) * 255.0 + 0.5) / 128.0, vec3(255.0));\n"
    "  bool st = semi && (t & 0x8000u) != 0u;\n"
    "  if ((flags & 3u) != 3u) c = max(c - BIAS, vec3(0.0));\n"
    "  if (u_pass == 1 && st) discard;\n"
    "  if (u_pass == 2 && !st) discard;\n"
    "  c /= 255.0;\n"
    "  o_col = vec4(c, mbit ? 1.0 : 0.0); o_fac = vec4(0.0);\n"
    "  if (st && u_pass == 0) {\n"
    "    if (u_mode == 0) { o_col.rgb = c * 0.5; o_fac = vec4(0.5); }\n"
    "    else if (u_mode == 1) { o_fac = vec4(1.0); }\n"
    "    else { o_col.rgb = c * 0.25; o_fac = vec4(1.0); }\n"
    "  }\n"
    "}\n";

/* HD portraits (portraits.c): a primitive sampling an uploaded portrait drawn from its HD image
 * (RGBA, cut to the render scale, transparent background), coloured like the game's texel would be
 * (vertex colour, the CLUT's fade as a colour scale). hd.x unused (the texture is bound per batch),
 * hd.y the portrait's texel origin in the page (u | v << 16, signed), hd.z its size in texels,
 * hd.w colour scale r | g << 10 | b << 20 (256 = 1.0); bit 30 set: 5-bit levels subtracted instead
 * (pictures.c: a CLUT darkened so); bit 31 set: the image is premultiplied and its alpha blends
 * (pictures.c: a logo's soft shadow), else alpha under a half is a transparent texel (portraits).
 * HD castles (castles.c): bit 15 of hd.z set: u_pic is the castle (premultiplied RGBA) over the
 * ground, a palette index per pixel in u_gnd (same layout), coloured through the primitive's CLUT
 * in VRAM; the castle toned by hd.w. */
static const char FS_PIC[] =
    "#version 330 core\n"
    "flat in uvec4 v_info; flat in uvec4 v_hd; noperspective in vec4 v_col; noperspective in vec2 v_uv;\n"
    "uniform sampler2D u_pic; uniform sampler2D u_gnd; uniform usampler2D u_vram;\n"
    "uniform int u_mode; uniform int u_pass; uniform float u_scale;\n"
    "layout(location = 0, index = 0) out vec4 o_col;\n"
    "layout(location = 0, index = 1) out vec4 o_fac;\n"
    "void main() {\n"
    "  uint lim = v_info.w;\n"
    "  vec2 lo = vec2(float(lim & 255u), float((lim >> 8) & 255u)), hi = vec2(float((lim >> 16) & 255u), float(lim >> 24)) + 1.0;\n"
    "  vec2 uc = clamp(v_uv, lo, hi - 0.001);\n"
    "  vec2 org = vec2(float(int(v_hd.y << 16) >> 16), float(int(v_hd.y) >> 16));\n"
    "  bool castle = (v_hd.z & 0x8000u) != 0u;\n"
    "  vec2 sz = vec2(float(v_hd.z & 0x7FFFu), float(v_hd.z >> 16));\n"
    "  vec2 tuv = (uc - org) / sz;\n"
    "  vec4 t = texture(u_pic, tuv);\n"
    "  vec3 fade = vec3(float(v_hd.w & 1023u), float((v_hd.w >> 10) & 1023u), float((v_hd.w >> 20) & 1023u)) / 256.0;\n"
    "  vec3 tc; bool soft = !castle && (v_hd.w & 0x80000000u) != 0u;\n"
    "  if (castle) {\n"
    "    uint gi = uint(texture(u_gnd, tuv).r * 255.0 + 0.5), clut = v_info.y;\n"
    "    uint g = texelFetch(u_vram, ivec2(int(clut & 63u) * 16 + int(gi), int((clut >> 6) & 511u)), 0).r;\n"
    "    vec3 gc = vec3(float(g & 31u), float((g >> 5) & 31u), float((g >> 10) & 31u)) * 8.0;\n"
    "    tc = gc * (1.0 - t.a) + min(t.rgb * fade, vec3(1.0)) * 255.0;\n"
    "  } else {\n"
    "    if (soft ? t.a < 0.004 : t.a < 0.5) discard;\n"
    "    float pa = soft ? t.a : 1.0;\n"            /* (premultiplied: the colour's own top) */
    "    if ((v_hd.w & 0x40000000u) != 0u) tc = max(t.rgb * 255.0 - fade * 256.0 * 8.0 * pa, vec3(0.0));\n"   /* levels subtracted */
    "    else tc = min(t.rgb * fade, vec3(pa)) * 255.0;\n"
    "  }\n"
    "  vec3 vc = v_col.rgb - (dFdx(v_col.rgb) + dFdy(v_col.rgb)) * (0.5 * u_scale);\n"
    "  uint flags = v_info.x >> 16;\n"
    "  vec3 c = (flags & 2u) != 0u ? tc : min(tc * floor(clamp(vc, 0.0, 1.0) * 255.0 + 0.5) / 128.0, vec3(255.0));\n"
    "  if (u_pass == 2) discard;\n"
    "  o_col = vec4(c / 255.0, (flags & 8u) != 0u ? 1.0 : 0.0); o_fac = vec4(soft ? 1.0 - t.a : 0.0);\n"
    "}\n";

/* native VRAM -> scaled target (uploads, resync): nearest upscale */
static const char FS_COPY[] =
    "#version 330 core\n"
    "uniform usampler2D u_vram; uniform float u_scale;\n"
    "out vec4 o;\n"
    "void main() {\n"
    "  ivec2 p = ivec2(floor(gl_FragCoord.xy / u_scale));\n"
    "  uint t = texelFetch(u_vram, ivec2(p.x & 1023, p.y & 511), 0).r;\n"
    "  o = vec4(vec3(float(t & 31u), float((t >> 5) & 31u), float((t >> 10) & 31u)) * 8.0 / 255.0,\n"
    "           (t & 0x8000u) != 0u ? 1.0 : 0.0);\n"
    "}\n";

/* 4:3 screens with widescreen on (event pictures, the title...): the picture is a 320x240 image the
 * game uploads, nothing exists past it. The sides are filled from the picture's own edges, mirrored,
 * blurred more and darker further out (like a portrait video on a TV), so they take the scene's
 * colours without competing with it. Drawn into the display texture: native pixel coordinates. */
static const char VS_SIDE[] =
    "#version 330 core\n"
    "layout(location = 0) in vec2 a_pos;\n"
    "void main() { gl_Position = vec4(a_pos, 0.0, 1.0); }\n";
static const char FS_SIDE[] =
    "#version 330 core\n"
    "uniform sampler2D u_src; uniform sampler2D u_pic; uniform ivec4 u_area;\n"   /* source x0, y0 (native) | E | scale */
    "uniform usampler2D u_vram; uniform int u_kind; uniform ivec4 u_p8; uniform int u_p8clut;\n"
    "uniform sampler2D u_hd; uniform float u_hds;\n"   /* an HD picture and its reach past each side of the screen (0: none) */
    "uniform vec2 u_hdm; uniform vec4 u_hdf;\n"        /* its texture's x = (x - u_hdm.x) / u_hdm.y; its palette fade (pictures.h) */
    "uniform int u_pass; uniform sampler2D u_fade;\n"  /* 1: the fade fit (1x1) | 0: the screen, the fit in u_fade */
    "out vec4 o;\n"
    "vec3 fade(vec3 c, float f, vec3 k, bool sub) { return sub ? clamp(c - k, 0.0, 1.0) : c * f; }\n"
    "vec3 hd(float x, float y) {\n"
    "  vec3 t = texture(u_hd, vec2((x - u_hdm.x) / u_hdm.y, y / 240.0)).rgb;\n"
    "  return u_hdf.w > 0.5 ? max(t - u_hdf.rgb * 8.0 / 255.0, vec3(0.0)) : min(t * u_hdf.rgb, vec3(1.0));\n"
    "}\n"
    "uint vram(int x, int y) { return texelFetch(u_vram, ivec2(x & 1023, y & 511), 0).r; }\n"
    "vec3 at(float x, float y) {\n"                   /* the bare picture: no text box, no portrait, no text */
    "  int px = int(clamp(x, 0.0, 319.0)), py = int(clamp(y, 0.0, 239.0));\n"
    "  if (u_kind == 0) return texelFetch(u_pic, ivec2(px, py), 0).rgb;\n"   /* as uploaded */
    "  bool r = px >= u_p8.z;\n"                      /* from its 8-bit VRAM slot: left part, right part */
    "  int tp = r ? u_p8.w : u_p8.y, u = clamp(px - (r ? u_p8.z : u_p8.x), 0, 255);\n"
    "  int bx = (tp & 15) * 64, by = ((tp >> 4) & 1) * 256;\n"
    "  uint w = vram(bx + u / 2, by + py);\n"
    "  uint t = vram((u_p8clut & 63) * 16 + int((w >> uint((u & 1) * 8)) & 255u), (u_p8clut >> 6) & 511);\n"
    "  return vec3(float(t & 31u), float((t >> 5) & 31u), float((t >> 10) & 31u)) * 8.0 / 255.0;\n"
    "}\n"
    /* fades are drawn over the picture too: the shown against the bare picture on the upper half (no
     * text box or portraits there), 32 points. A fade scales the colours (f) or takes a colour off them
     * (k: the event pictures' fades, the dark parts go black first) or adds one (a flash): whichever
     * fits them better */
    /* (each point the mean of a span 29 pixels across: rows the game sways sideways, the burning castle's
     * heat shimmer, read the same; single texels made the sides' fade jump) */
    "vec3 shown(int S, int n) { ivec2 q = ivec2(20 + (n & 7) * 40, 8 + (n >> 3) * 30); vec3 c = vec3(0.0);\n"
    "  for (int i = 0; i < 16; i++) c += texelFetch(u_src, (u_area.xy + q + ivec2(i * 2 - 15, 0)) * S + S / 2, 0).rgb;\n"
    "  return c / 16.0; }\n"
    "vec3 bare(int n) {\n"   /* (an HD picture: the HD image itself, else its other colours read as a fade) */
    "  float x = float(20 + (n & 7) * 40), y = float(8 + (n >> 3) * 30); vec3 c = vec3(0.0);\n"
    "  for (int i = 0; i < 16; i++) { float u = x + float(i * 2 - 15); c += u_hds > 0.0 ? hd(u + 0.5, y + 0.5) : at(u, y); }\n"
    "  return c / 16.0;\n"
    "}\n"
    "void fade_fit(int S, out float f, out vec3 k, out bool sub) {\n"
    "  vec3 a = vec3(0.0), b = vec3(0.0), ks = vec3(0.0), kn = vec3(0.0);\n"
    "  for (int n = 0; n < 32; n++) {\n"
    "    vec3 sh = shown(S, n), bb = bare(n);\n"
    "    a += sh; b += bb;\n"
    "    vec3 w = step(0.004, sh) * step(sh, vec3(0.996));\n"   /* not cut at black or white */
    "    ks += (bb - sh) * w; kn += w;\n"
    "  }\n"
    "  f = dot(b, vec3(1.0)) > 0.5 ? clamp(dot(a, vec3(1.0)) / dot(b, vec3(1.0)), 0.0, 1.5) : 1.0;\n"
    "  k = mix(vec3(1.0), ks / max(kn, vec3(1.0)), step(0.5, kn));\n"
    "  float em = 0.0, es = 0.0;\n"
    "  for (int n = 0; n < 32; n++) {\n"
    "    vec3 sh = shown(S, n), bb = bare(n);\n"
    "    em += dot(abs(clamp(bb * f, 0.0, 1.0) - sh), vec3(1.0));\n"
    "    es += dot(abs(clamp(bb - k, 0.0, 1.0) - sh), vec3(1.0));\n"
    "  }\n"
    "  sub = es < em - 0.01;\n"
    /* none at all within the fit's own error (an HD picture never matches the shown one exactly: its
     * error wandering, 2-3%, made the sides step up and down on a still picture) */
    "  if (sub ? max(max(abs(k.r), abs(k.g)), abs(k.b)) < 0.02 : abs(f - 1.0) < 0.04) { f = 1.0; k = vec3(0.0); sub = false; }\n"
    "}\n"
    "void main() {\n"
    "  int S = u_area.w; float E = float(u_area.z);\n"
    "  vec2 n = gl_FragCoord.xy / float(S);\n"
    "  float x = n.x - E, y = n.y;\n"
    "  if (u_pass == 0 && x >= 0.0 && x < 320.0) {\n"
    "    o = vec4(texelFetch(u_src, ivec2(u_area.x * S, u_area.y * S) + ivec2(gl_FragCoord.xy) - ivec2(u_area.z * S, 0), 0).rgb, 1.0);\n"
    "    return;\n"
    "  }\n"
    "  float f = 1.0; vec3 k = vec3(0.0); bool sub = false;\n"
    "  if (u_pass == 1) {\n"                          /* once a frame, into a 1x1 texture: the fade */
    "    fade_fit(S, f, k, sub);\n"
    "    o = vec4(sub ? 0.0 : (min(f, 1.49) * 170.0 + 1.0) / 255.0, (k + 1.0) * 0.5);\n"   /* (1.0 exact) */
    "    return;\n"
    "  }\n"
    "  { vec4 t = texelFetch(u_fade, ivec2(0, 0), 0);\n"
    "    sub = t.r < 0.5 / 255.0; f = (t.r * 255.0 - 1.0) / 170.0; k = t.gba * 2.0 - 1.0; }\n"
    "  float d = x < 0.0 ? -x : x - 320.0;\n"          /* native pixels out from the picture's edge */
    "  if (u_hds > 0.0) {\n"                            /* the HD picture's own sides (fades as the middle) */
    "    if (d <= u_hds) { o = vec4(fade(hd(x, y), f, k, sub), 1.0); return; }\n"
    "    float e = d - u_hds, xm = x < 0.0 ? -u_hds + e : 320.0 + u_hds - e;\n"   /* past them: mirrored, */
    "    float r = 4.0 + e * 0.6;\n"                                             /* blurred, darker */
    "    vec3 c = vec3(0.0);\n"
    "    for (int j = -4; j <= 4; j++) for (int i = -4; i <= 4; i++)\n"
    "      c += hd(xm + float(i) * r / 4.0, clamp(y + float(j) * r / 4.0, 0.0, 240.0));\n"
    "    float t = clamp(e / E, 0.0, 1.0);\n"      /* (darker with the way out, not the gap left: a few pixels short stay near the HD edge) */
    "    o = vec4(fade(c / 81.0, f, k, sub) * mix(1.0, 0.3, t), 1.0);\n"
    "    return;\n"
    "  }\n"
    "  float sx = x < 0.0 ? d : 319.0 - d;\n"          /* mirrored about the edge */
    "  float r = 4.0 + d * 0.6;\n"                     /* blur radius, wider further out */
    "  vec3 c = vec3(0.0);\n"
    "  for (int j = -4; j <= 4; j++) for (int i = -4; i <= 4; i++)\n"
    "    c += at(sx + float(i) * r / 4.0, y + float(j) * r / 4.0);\n"
    "  c /= 81.0;\n"
    "  float t = clamp(d / E, 0.0, 1.0);\n"
    "  o = vec4(fade(c, f, k, sub) * mix(0.8, 0.25, sqrt(t)), 1.0);\n"
    "}\n";
static GLuint s_side_prog; static GLint us_src, us_pic, us_area, us_vram, us_kind, us_p8, us_p8clut, us_hd, us_hds, us_hdm, us_hdf, us_pass, us_fade;
static GLuint s_fade_tex, s_fade_fbo;   /* the fade fit of the frame (FS_SIDE pass 1) */
/* an HD event picture (events.c) over the game's in the scaled VRAM, as it is uploaded: the 320 pixels
 * of the buffer from the middle of the HD image (its height the 240 rows) */
static const char FS_EVHD[] =
    "#version 330 core\n"
    "uniform sampler2D u_hd; uniform vec4 u_g;\n"     /* the buffer's first row (scaled pixels) | scale | reach | VRAM pixels per picture pixel (2: hi-res) */
    "out vec4 o;\n"
    "void main() {\n"
    "  vec2 n = vec2(gl_FragCoord.x / u_g.w, gl_FragCoord.y - u_g.x) / u_g.y;\n"
    "  o = vec4(texture(u_hd, vec2((n.x + u_g.z) / (320.0 + 2.0 * u_g.z), n.y / 240.0)).rgb, 1.0);\n"
    "}\n";
static GLuint s_evhd_prog; static GLint ue_hd, ue_g;
/* the title's castle with widescreen on: a 640x240 picture (hi-res mode) the game uploads every frame,
 * with black bands of its own above and below (rows outside u_rows). The sides and the bands are filled
 * from the picture as shown (fades and flashes included), as the event pictures' sides: mirrored about
 * its edge, blurred more and darker further out. Made at native size (320 units + the sides), then
 * stretched over the screen around the picture. An HD castle wider than the picture (TITLE-000) gives
 * the sides as far as it reaches, sharp (FS_HPSHOW), faded as the middle; past it as before */
static const char FS_HPFILL[] =
    "#version 330 core\n"
    "uniform sampler2D u_src; uniform ivec4 u_area; uniform ivec4 u_rows;\n"   /* x0 y0 E S | first, last row */
    "uniform sampler2D u_hd; uniform float u_hds;\n"   /* the HD castle (events.c) and its reach past each side (0: none) */
    "uniform int u_pass; uniform sampler2D u_fade;\n"  /* 1: the fade fit (1x1) | 0: the fill, the fit in u_fade */
    "out vec4 o;\n"
    "vec3 at(float x, float y) {\n"
    "  int px = int(clamp(x, 0.0, 319.0)) * 2, py = int(clamp(y, float(u_rows.x), float(u_rows.y)));\n"
    "  return texelFetch(u_src, (u_area.xy + ivec2(px, py)) * u_area.w + u_area.w / 2, 0).rgb;\n"
    "}\n"
    "vec3 hdt(float x, float y) {\n"
    "  y = clamp(y, float(u_rows.x) + 0.5, float(u_rows.y) + 0.5);\n"
    "  return texture(u_hd, vec2((x + u_hds) / (320.0 + 2.0 * u_hds), y / 240.0)).rgb;\n"
    "}\n"
    "vec3 fade(vec3 c, float f, vec3 k, bool sub) { return sub ? clamp(c - k, 0.0, 1.0) : c * f; }\n"
    /* the fades (the fade-in, the flash) as FS_SIDE: the shown picture against the HD image, 32 points in
     * its outer columns, where nothing is drawn over it (the logo, PUSH START BUTTON blinking, the menu:
     * read as a fade they made the sides flicker) */
    "vec2 pt(int n) { int c = n & 7; return vec2(float(c < 4 ? 4 + c * 9 : 289 + (c - 4) * 9),\n"
    "  clamp(float(30 + (n >> 3) * 55), float(u_rows.x), float(u_rows.y))); }\n"
    "void fade_fit(out float f, out vec3 k, out bool sub) {\n"
    "  vec3 a = vec3(0.0), b = vec3(0.0), ks = vec3(0.0), kn = vec3(0.0);\n"
    "  for (int n = 0; n < 32; n++) {\n"
    "    vec2 q = pt(n); vec3 sh = at(q.x, q.y), bb = hdt(q.x + 0.25, q.y + 0.5);\n"
    "    a += sh; b += bb;\n"
    "    vec3 w = step(0.004, sh) * step(sh, vec3(0.996));\n"
    "    ks += (bb - sh) * w; kn += w;\n"
    "  }\n"
    "  f = dot(b, vec3(1.0)) > 0.5 ? clamp(dot(a, vec3(1.0)) / dot(b, vec3(1.0)), 0.0, 1.5) : 1.0;\n"
    "  k = mix(vec3(1.0), ks / max(kn, vec3(1.0)), step(0.5, kn));\n"
    "  float em = 0.0, es = 0.0;\n"
    "  for (int n = 0; n < 32; n++) {\n"
    "    vec2 q = pt(n); vec3 sh = at(q.x, q.y), bb = hdt(q.x + 0.25, q.y + 0.5);\n"
    "    em += dot(abs(clamp(bb * f, 0.0, 1.0) - sh), vec3(1.0));\n"
    "    es += dot(abs(clamp(bb - k, 0.0, 1.0) - sh), vec3(1.0));\n"
    "  }\n"
    "  sub = es < em - 0.01;\n"
    /* none at all within the fit's own error (an HD picture never matches the shown one exactly: its
     * error wandering, 2-3%, made the sides step up and down on a still picture) */
    "  if (sub ? max(max(abs(k.r), abs(k.g)), abs(k.b)) < 0.02 : abs(f - 1.0) < 0.04) { f = 1.0; k = vec3(0.0); sub = false; }\n"
    "}\n"
    "void main() {\n"
    "  float E = float(u_area.z), top = float(u_rows.x), bot = float(u_rows.y) + 1.0;\n"
    "  float f = 1.0; vec3 k = vec3(0.0); bool sub = false;\n"
    "  if (u_pass == 1) {\n"
    "    fade_fit(f, k, sub);\n"
    "    o = vec4(sub ? 0.0 : (min(f, 1.49) * 170.0 + 1.0) / 255.0, (k + 1.0) * 0.5);\n"
    "    return;\n"
    "  }\n"
    "  float R = u_hds > 0.0 ? min(u_hds, E) : 0.0;\n"   /* the HD sides: as far as drawn, then as before */
    "  if (R > 0.0) { vec4 t = texelFetch(u_fade, ivec2(0, 0), 0);\n"
    "    sub = t.r < 0.5 / 255.0; f = (t.r * 255.0 - 1.0) / 170.0; k = t.gba * 2.0 - 1.0; }\n"
    "  float x = gl_FragCoord.x - E, y = gl_FragCoord.y;\n"
    "  float dx = x < -R ? -R - x : max(x - 320.0 - R, 0.0), dy = y < top ? top - y : max(y - bot, 0.0);\n"
    "  float sx = x < -R ? -2.0 * R - x : x > 320.0 + R ? 640.0 + 2.0 * R - x : x;\n"   /* mirrored about the edge */
    "  float sy = y < top ? 2.0 * top - y : y > bot ? 2.0 * bot - y : y;\n"
    "  float d = length(vec2(dx, dy));\n"
    "  float r = 4.0 + d * 0.6;\n"
    "  vec3 c = vec3(0.0);\n"
    "  for (int j = -4; j <= 4; j++) for (int i = -4; i <= 4; i++) {\n"
    "    float u = sx + float(i) * r / 4.0, v = sy + float(j) * r / 4.0;\n"
    "    c += R > 0.0 && (u < 0.0 || u >= 320.0) ? fade(hdt(clamp(u, -R, 320.0 + R), v), f, k, sub) : at(u, v);\n"
    "  }\n"
    "  c /= 81.0;\n"
    "  if (R > 0.0 && dx > 0.0) { float t = clamp(dx / max(E - R, 1.0), 0.0, 1.0); o = vec4(c * mix(1.0, 0.3, sqrt(t)), 1.0); return; }\n"
    "  float t = clamp(d / E, 0.0, 1.0);\n"
    "  o = vec4(c * mix(0.8, 0.25, sqrt(t)), 1.0);\n"
    "}\n";
static const char FS_HPSHOW[] =
    "#version 330 core\n"
    "uniform sampler2D u_src; uniform sampler2D u_fill; uniform ivec4 u_area; uniform ivec4 u_rows;\n"
    "uniform sampler2D u_hd; uniform float u_hds; uniform sampler2D u_fade;\n"
    "out vec4 o;\n"
    "void main() {\n"
    "  int S = u_area.w; float E = float(u_area.z);\n"
    "  float x = gl_FragCoord.x / float(2 * S) - E, y = gl_FragCoord.y / float(S);\n"   /* 320 units */
    "  bool rows = y >= float(u_rows.x) && y < float(u_rows.y + 1);\n"
    "  if (x >= 0.0 && x < 320.0 && rows) {\n"
    "    o = vec4(texelFetch(u_src, u_area.xy * S + ivec2(gl_FragCoord.xy) - ivec2(u_area.z * 2 * S, 0), 0).rgb, 1.0);\n"
    "    return;\n"
    "  }\n"
    "  float R = u_hds > 0.0 ? min(u_hds, E) : 0.0;\n"
    "  if (rows && x >= -R && x < 320.0 + R) {\n"   /* the HD sides, sharp, faded as the middle */
    "    vec4 t = texelFetch(u_fade, ivec2(0, 0), 0);\n"
    "    vec3 c = texture(u_hd, vec2((x + u_hds) / (320.0 + 2.0 * u_hds), y / 240.0)).rgb;\n"
    "    c = t.r < 0.5 / 255.0 ? clamp(c - (t.gba * 2.0 - 1.0), 0.0, 1.0) : c * ((t.r * 255.0 - 1.0) / 170.0);\n"
    "    o = vec4(c, 1.0);\n"
    "    return;\n"
    "  }\n"
    "  o = vec4(texture(u_fill, vec2((x + E) / (320.0 + 2.0 * E), y / 240.0)).rgb, 1.0);\n"
    "}\n";
static GLuint s_hpfill_prog, s_hpshow_prog, s_hp_tex, s_hp_fbo; static int s_hp_tw;
static GLint uh_src, uh_area, uh_rows, uh2_src, uh2_fill, uh2_area, uh2_rows;
static GLint uh_hd, uh_hds, uh_pass, uh_fade, uh2_hd, uh2_hds, uh2_fade;
/* per display buffer: the event picture as the game uploaded it (native 320x240), before the text box
 * and portraits are drawn over it. The sides are made from this, so they hold still while those change */
static GLuint s_pic_tex[2], s_pic_fbo[2];

static GLuint build(const char *vs, const char *fs) {
    GLuint p = glCreateProgram(), sh[2];
    /* fs starts with its #version line: insert the defines after it */
    static char fsbuf[16384];
    const char *nl = strchr(fs, '\n');
    const char *bias = getenv("BRIG_HW_BIAS");
    snprintf(fsbuf, sizeof fsbuf, "%.*s#define BIAS %s\n%s", (int)(nl - fs + 1), fs, bias ? bias : "3.5", nl + 1);
    const char *src[2] = { vs, fsbuf };
    GLenum type[2] = { GL_VERTEX_SHADER, GL_FRAGMENT_SHADER };
    for (int i = 0; i < 2; i++) {
        sh[i] = glCreateShader(type[i]);
        glShaderSource(sh[i], 1, &src[i], NULL);
        glCompileShader(sh[i]);
        GLint ok = 0; glGetShaderiv(sh[i], GL_COMPILE_STATUS, &ok);
        if (!ok) { char log[2048]; glGetShaderInfoLog(sh[i], sizeof log, NULL, log); rt_log("[hw] shader: %s", log); return 0; }
        glAttachShader(p, sh[i]);
    }
    glLinkProgram(p);
    glDeleteShader(sh[0]); glDeleteShader(sh[1]);
    GLint ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; glGetProgramInfoLog(p, sizeof log, NULL, log); rt_log("[hw] link: %s", log); return 0; }
    return p;
}

/* ------------------------------------------------------------------ rect lists */
typedef struct { int x0, y0, x1, y1; } Rc;          /* [x0,x1) x [y0,y1) */
#define MAX_RC 16
typedef struct { Rc r[MAX_RC]; int n; } RcList;
static RcList s_dirty, s_reads;

static Rc rc_make(int x, int y, int w, int h) {
    Rc r = { x, y, x + w, y + h };
    if (r.x0 < 0) r.x0 = 0;
    if (r.y0 < 0) r.y0 = 0;
    if (r.x1 > VRAM_W) r.x1 = VRAM_W;
    if (r.y1 > VRAM_H) r.y1 = VRAM_H;
    return r;
}
static int rc_empty(Rc a) { return a.x0 >= a.x1 || a.y0 >= a.y1; }
static int rc_hit(Rc a, Rc b) { return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1; }
static Rc rc_union(Rc a, Rc b) {
    Rc r = { a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1, a.y1 > b.y1 ? a.y1 : b.y1 };
    return r;
}
static void list_add(RcList *l, Rc r) {
    if (rc_empty(r)) return;
    for (int i = 0; i < l->n; i++)
        if (r.x0 >= l->r[i].x0 && r.y0 >= l->r[i].y0 && r.x1 <= l->r[i].x1 && r.y1 <= l->r[i].y1) return;
    if (l->n == MAX_RC) {                             /* full: collapse into one box */
        Rc u = l->r[0];
        for (int i = 1; i < l->n; i++) u = rc_union(u, l->r[i]);
        l->r[0] = u; l->n = 1;
    }
    l->r[l->n++] = r;
}
static int list_hit(const RcList *l, Rc r) {
    for (int i = 0; i < l->n; i++) if (rc_hit(l->r[i], r)) return 1;
    return 0;
}

/* ------------------------------------------------------------------ batch */
typedef struct { float x, y; u8 r, g, b, a; float u, v; u32 info[4]; u32 hd[4]; } Vert;
static Vert *s_verts;
static int s_nverts, s_cap;
static int s_batch_mode = -1;                       /* -1 opaque only, else the semi mode in use */
static int s_batch_text;                            /* the batch is HD text (1, s_text_prog) or an HD portrait (2, s_pic_prog) */
static GLuint s_batch_pic;                          /* the HD portrait's texture (batch kind 2) */
static u32 s_cur_hd[4];                             /* HD text words for the vertices being put */
static int s_ax0, s_ay0, s_ax1, s_ay1;              /* draw area of the batch */

static void sync_native(void) {
    if (!s_dirty.n) return;
    glBindTexture(GL_TEXTURE_2D, s_native);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, VRAM_W);
    for (int i = 0; i < s_dirty.n; i++) {
        Rc r = s_dirty.r[i];
        glTexSubImage2D(GL_TEXTURE_2D, 0, r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0, GL_RED_INTEGER, GL_UNSIGNED_SHORT,
                        &g_vram[r.y0 * VRAM_W + r.x0]);
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    s_dirty.n = 0;
}

static void bind_target(void) {
    glBindFramebuffer(GL_FRAMEBUFFER, s_fbo);
    glViewport(0, 0, VRAM_W * s_scale, VRAM_H * s_scale);
    glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
    glColorMask(1, 1, 1, 1);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, s_native);
    glBindVertexArray(s_vao);
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
}

static void draw_verts(const Vert *v, int n) {
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(n * sizeof(Vert)), v, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, n);
}

static GLuint make_rgba_target(int w, int h, GLuint *fbo, int linear);
/* ---- wide canvas */
static int wide_on(void) { return g_ws_extra > 0 && s_wide && s_wide_e == g_ws_extra && s_wide_s == s_scale; }
static int wide_ensure(void) {
    if (g_ws_extra <= 0) return 0;
    if (s_wide && s_wide_e == g_ws_extra && s_wide_s == s_scale) return 1;
    if (s_wide_fbo) glDeleteFramebuffers(1, &s_wide_fbo);
    if (s_wide) glDeleteTextures(1, &s_wide);
    s_wide = make_rgba_target((WS_BUF_W + 2 * g_ws_extra) * s_scale, WS_BUF_H * s_scale, &s_wide_fbo, 0);
    s_wide_e = g_ws_extra; s_wide_s = s_scale;
    if (!s_wide) return 0;
    glBindFramebuffer(GL_FRAMEBUFFER, s_wide_fbo);
    glClearColor(0, 0, 0, 0); glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    s_wide_stale = 1;
    return 1;
}
/* a draw area that is one display buffer */
static int is_buffer_area(int x0, int y0, int x1, int y1) {
    return x0 == 0 && x1 == WS_BUF_W - 1 && (y0 == 0 || y0 == 240) && y1 == y0 + 239;
}
/* copy a scaled-VRAM rect inside the buffers into the wide target's centre */
static void wide_from_vram(Rc r) {
    if (!wide_on() || s_wide_stale) return;
    if (r.x1 > WS_BUF_W) r.x1 = WS_BUF_W;
    if (r.y1 > WS_BUF_H) r.y1 = WS_BUF_H;
    if (rc_empty(r)) return;
    int S = s_scale, E = s_wide_e;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_wide_fbo);
    glBlitFramebuffer(r.x0 * S, r.y0 * S, r.x1 * S, r.y1 * S, (r.x0 + E) * S, r.y0 * S, (r.x1 + E) * S, r.y1 * S,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/* a wide screen starts: bring the canvas's centre up to date with the scaled VRAM */
static void wide_refresh(void) {
    if (!s_wide_stale || !wide_on()) return;
    s_wide_stale = 0;
    wide_from_vram(rc_make(0, 0, WS_BUF_W, WS_BUF_H));
}

/* the reverse, for the rect of the buffers about to be read from the scaled VRAM */
static void vram_from_wide(Rc r) {
    if (!s_vram_stale || !s_wide) return;
    if (r.x1 > WS_BUF_W) r.x1 = WS_BUF_W;
    if (r.y1 > WS_BUF_H) r.y1 = WS_BUF_H;
    if (rc_empty(r)) return;
    int S = s_scale, E = s_wide_e;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s_wide_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_fbo);
    glBlitFramebuffer((r.x0 + E) * S, r.y0 * S, (r.x1 + E) * S, r.y1 * S, r.x0 * S, r.y0 * S, r.x1 * S, r.y1 * S,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

static void lay_emit(void);
static void lay_emit_sprites(void);
static int s_nlay;   /* glyphs held for laying out (lay_emit) */
static int s_npq;    /* glyph quads held for laying out (poly_emit) */
static int s_npblank; /* ... and blank quads (spaces) skipped among them */
static struct { int x, y; u32 clut; } s_lblank[64];   /* blank sprites (spaces) skipped among the held glyph sprites */
static int s_nlblank;
/* the line drawn last (kept between holds: a space the game draws as a blank sprite ends a hold) */
static struct { int on, y, h, end, lx; float pen; } s_ll;   /* lx: the last glyph's x */
/* the lines laid out this frame, each where the game's ended and where the HD letters end: a small
 * sprite the game sets right after a line's last letter (the A / B mark after a magic's name, "Healing
 * Word" then its mark) follows the HD letters, else it sat on the last letter or off it; one set just
 * before a line's first letter (sx: the circled troop number before a knight in the deploy list) rises
 * with the HD letters */
typedef struct { int y, h, end, lx, sx; float pen, rise; } LineEnd;
static LineEnd s_le[128];
static int s_nle;
/* the laid lines of the last two frames drawn (one per display buffer: the game draws to each in turn) */
static LineEnd s_lold[2][128];
static int s_nlold[2];
static void wave_flush(void);
static void flush(void) {
    wave_flush();   /* (held rows of the burning castle: see wave_flush) */
    lay_emit();
    if (!s_nverts) { s_reads.n = 0; s_batch_mode = -1; s_batch_text = 0; return; }
    int to_wide = wide_ensure() && is_buffer_area(s_ax0, s_ay0, s_ax1, s_ay1);
    /* each batch is drawn once: a screen shown wide into the wide canvas only, a 4:3 screen into the
     * scaled VRAM only (drawing both halved the frame rate at high scales) */
    extern int g_ws_screen;
    if (to_wide && !g_ws_screen) { to_wide = 0; s_wide_stale = 1; side_old_mark(s_ay0, s_ay0 + 240); }
    if (to_wide) s_side_trust = 0;
    if (to_wide && s_side_old[s_ay0 >= 240]) {   /* a side drawn on (upper half, half its width out): new */
        u8 *o = &s_side_old[s_ay0 >= 240];         /* (the battle map's tiles end short of the canvas edge) */
        float top = (float)(s_ay0 + 120), l = -0.5f * s_wide_e, r = WS_BUF_W + 0.5f * s_wide_e;
        for (int i = 0; i < s_nverts && *o; i++) {
            if (s_verts[i].y >= top) continue;
            if (s_verts[i].x <= l) *o &= ~1;
            if (s_verts[i].x >= r) *o &= ~2;
        }
    }
    if (to_wide) wide_refresh();
    /* a screen that never clears its buffer (its picture covers the 320 pixels): when drawing moves to
     * the other buffer, its wide sides are cleared first, or what is drawn there piles up frame on frame */
    extern int g_ws_clear_sides;
    static int last_ay0 = -1;
    if (to_wide && g_ws_clear_sides && s_ay0 != last_ay0) {
        int E = s_wide_e, S = s_scale;
        glBindFramebuffer(GL_FRAMEBUFFER, s_wide_fbo);
        glEnable(GL_SCISSOR_TEST);
        glClearColor(0, 0, 0, 0);
        glScissor(0, s_ay0 * S, E * S, 240 * S); glClear(GL_COLOR_BUFFER_BIT);
        glScissor((WS_BUF_W + E) * S, s_ay0 * S, E * S, 240 * S); glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    if (to_wide) last_ay0 = s_ay0;
    if (to_wide && s_side_wait) {        /* which sides of this buffer the batch reaches (see s_side_wait) */
        /* counted in the buffer's upper half only: a panel at the bottom drawn on to the sides (the battle
         * map's stone panel) does not mean the picture above it is there */
        int b = s_ay0 >= 240;
        float top = (float)(s_ay0 + 120), l = (float)-s_wide_e, r = (float)(WS_BUF_W + s_wide_e);
        for (int i = 0; i < s_nverts; i++) {
            if (s_verts[i].y >= top) continue;
            if (s_verts[i].x <= l) s_side_seen[b] |= 1;
            if (s_verts[i].x >= r) s_side_seen[b] |= 2;
        }
    }
    sync_native();
    bind_target();
    glEnable(GL_SCISSOR_TEST);
    glScissor(s_ax0 * s_scale, s_ay0 * s_scale, (s_ax1 - s_ax0 + 1) * s_scale, (s_ay1 - s_ay0 + 1) * s_scale);
    /* the uniforms of the program in use (normal or HD text) */
    GLint L_vram = u_vram, L_mode = u_mode, L_pass = u_pass, L_scale = u_hscale, L_xf = u_xf, L_wide = u_wide;
    if (s_batch_text == 2) {
        L_vram = up_pvram; L_mode = up_mode; L_pass = up_pass; L_scale = up_scale; L_xf = up_xf; L_wide = up_wide;
        glUseProgram(s_pic_prog);
        glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, s_batch_pic);
        glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, cs_ground_tex()); glActiveTexture(GL_TEXTURE0);
        glUniform1i(up_pic, 1); glUniform1i(up_gnd, 2);
    } else if (s_batch_text) {
        L_vram = ut_vram; L_mode = ut_mode; L_pass = ut_pass; L_scale = ut_scale; L_xf = ut_xf; L_wide = ut_wide;
        glUseProgram(s_text_prog);
        glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, ht_atlas()); glActiveTexture(GL_TEXTURE0);
        glUniform1i(ut_atlas, 1);
    } else glUseProgram(s_prog);
    if (L_vram >= 0) glUniform1i(L_vram, 0);
    glUniform1i(L_mode, s_batch_mode < 0 ? 0 : s_batch_mode);
    glUniform1f(L_scale, (float)s_scale);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(s_nverts * sizeof(Vert)), s_verts, GL_STREAM_DRAW);
    int first = to_wide ? 1 : 0;
    if (first) s_vram_stale = 1;
    for (int pass = first; pass < 1 + to_wide; pass++) {
    if (pass == 0) { glUniform4f(L_xf, 0, 0, VRAM_W, VRAM_H); glUniform1f(L_wide, 0); }
    else {                                         /* the same batch into the wide canvas, sides unclipped */
        int E = s_wide_e, S = s_scale;
        glBindFramebuffer(GL_FRAMEBUFFER, s_wide_fbo);
        glViewport(0, 0, (WS_BUF_W + 2 * E) * S, WS_BUF_H * S);
        glScissor(0, s_ay0 * S, (WS_BUF_W + 2 * E) * S, (s_ay1 - s_ay0 + 1) * S);
        glUniform4f(L_xf, (float)E, 0, (float)(WS_BUF_W + 2 * E), (float)WS_BUF_H);
        glUniform1f(L_wide, (float)E);
    }
    if (s_batch_mode == 2) {
        glDisable(GL_BLEND);
        glUniform1i(L_pass, 1);
        glDrawArrays(GL_TRIANGLES, 0, s_nverts);
        glEnable(GL_BLEND);
        glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_ADD);
        glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ZERO);
        glUniform1i(L_pass, 2);
        glDrawArrays(GL_TRIANGLES, 0, s_nverts);
    } else if (s_batch_mode >= 0) {
        glEnable(GL_BLEND);
        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        glBlendFuncSeparate(GL_ONE, GL_SRC1_ALPHA, GL_ONE, GL_ZERO);
        glUniform1i(L_pass, 0);
        glDrawArrays(GL_TRIANGLES, 0, s_nverts);
    } else if (s_batch_text == 2) {               /* HD pictures: their soft edges blend (FS_PIC o_fac) */
        glEnable(GL_BLEND);
        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        glBlendFuncSeparate(GL_ONE, GL_SRC1_ALPHA, GL_ONE, GL_ZERO);
        glUniform1i(L_pass, 0);
        glDrawArrays(GL_TRIANGLES, 0, s_nverts);
    } else {
        glDisable(GL_BLEND);
        glUniform1i(L_pass, 0);
        glDrawArrays(GL_TRIANGLES, 0, s_nverts);
    }
    glDisable(GL_BLEND);
    }
    glDisable(GL_SCISSOR_TEST);
    glUseProgram(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    s_nverts = 0;
    s_reads.n = 0;
    s_batch_mode = -1;
    if (s_batch_text) { glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, 0); glActiveTexture(GL_TEXTURE0); }
    s_batch_text = 0;
}

/* hdtext.c: queued text primitives are drawn before atlas places are reused */
void hw_text_flush(void) { if (s_nverts && s_batch_text) flush(); }

/* copy native VRAM rect into the scaled target (after a CPU upload, or a full resync) */
static void copy_native_to_scaled(Rc r) {
    sync_native();
    bind_target();
    glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST);
    glUseProgram(s_copy_prog);
    glUniform1i(uc_vram, 0);
    glUniform1f(uc_scale, (float)s_scale);
    glUniform4f(uc_xf, 0, 0, VRAM_W, VRAM_H);
    glUniform1f(uc_wide, 0);
    Vert q[6]; memset(q, 0, sizeof q);
    float x0 = (float)r.x0, y0 = (float)r.y0, x1 = (float)r.x1, y1 = (float)r.y1;
    float xy[6][2] = { { x0, y0 }, { x1, y0 }, { x0, y1 }, { x1, y0 }, { x1, y1 }, { x0, y1 } };
    for (int i = 0; i < 6; i++) { q[i].x = xy[i][0]; q[i].y = xy[i][1]; }
    draw_verts(q, 6);
    glUseProgram(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    wide_from_vram(r);
}

/* ---- the wide sides in save states. VRAM (in the state) holds only the 320 pixels of each buffer;
 * the sides exist only in the wide canvas. A state saved on a wide screen carries them at native size
 * (2E x 480: the canvas's sides, one sample per native pixel), so the first frames after a load, which
 * show buffers the game drew before the save, have their sides too instead of black or an old picture */
#define SIDES_MAGIC 0x31445357u   /* "WSD1" */
static u8 *s_sides; static int s_sides_e;   /* loaded, applied at the resync that follows the load */
static int sides_restore(void) {
    if (!s_sides || s_sides_e != s_wide_e) return 0;
    int E = s_wide_e, S = s_scale, w = 2 * E, h = WS_BUF_H;
    GLuint fbo = 0, t = make_rgba_target(w, h, &fbo, 0);
    if (!t) return 0;
    glBindTexture(GL_TEXTURE_2D, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, s_sides);
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_wide_fbo);
    glBlitFramebuffer(0, 0, E, h, 0, 0, E * S, h * S, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBlitFramebuffer(E, 0, w, h, (WS_BUF_W + E) * S, 0, (WS_BUF_W + 2 * E) * S, h * S, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo); glDeleteTextures(1, &t);
    return 1;
}
static void flush(void);
static inline int ready(void);
void hw_wide_state(StateIO *s) {
    if (s->err) return;
    if (!s->load) {
        u32 magic = SIDES_MAGIC, e = 0, h = WS_BUF_H;
        u8 *px = NULL;
        if (ready() && wide_on() && s_last_wide) {
            flush();
            int E = s_wide_e, S = s_scale, w = 2 * E;
            GLuint fbo = 0, t = make_rgba_target(w, (int)h, &fbo, 0);
            px = t ? (u8 *)malloc((size_t)w * h * 4) : NULL;
            if (px) {
                glDisable(GL_SCISSOR_TEST);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, s_wide_fbo);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
                glBlitFramebuffer(0, 0, E * S, (int)h * S, 0, 0, E, (int)h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
                glBlitFramebuffer((WS_BUF_W + E) * S, 0, (WS_BUF_W + 2 * E) * S, (int)h * S, E, 0, w, (int)h,
                                  GL_COLOR_BUFFER_BIT, GL_NEAREST);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
                glPixelStorei(GL_PACK_ALIGNMENT, 4);
                glReadPixels(0, 0, w, (int)h, GL_RGBA, GL_UNSIGNED_BYTE, px);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                e = (u32)E;
            }
            if (t) { glDeleteFramebuffers(1, &fbo); glDeleteTextures(1, &t); }
        }
        ST(s, magic); ST(s, e); ST(s, h);
        if (e) st_io(s, px, (size_t)2 * e * h * 4);
        free(px);
        return;
    }
    u32 magic = 0, e = 0, h = 0;   /* optional: older states end before it */
    free(s_sides); s_sides = NULL;
    if (fread(&magic, 4, 1, s->f) != 1 || magic != SIDES_MAGIC || fread(&e, 4, 1, s->f) != 1 ||
        fread(&h, 4, 1, s->f) != 1 || h != WS_BUF_H || e == 0 || e > 128) return;
    size_t n = (size_t)2 * e * h * 4;
    s_sides = (u8 *)malloc(n);
    if (s_sides && fread(s_sides, 1, n, s->f) != n) { free(s_sides); s_sides = NULL; }
    s_sides_e = (int)e;
}

static void resync(void) {
    s_need_resync = 0;
    s_nverts = 0; s_reads.n = 0; s_batch_mode = -1; s_batch_text = 0;
    s_dirty.n = 0;
    list_add(&s_dirty, rc_make(0, 0, VRAM_W, VRAM_H));
    copy_native_to_scaled(rc_make(0, 0, VRAM_W, VRAM_H));
    /* the whole VRAM was replaced (a state loaded, a reset): what the wide sides hold belongs to the
     * pictures before it. Cleared, or they showed the old picture until the game drew there again */
    if (wide_on()) {
        int E = s_wide_e, S = s_scale;
        glBindFramebuffer(GL_FRAMEBUFFER, s_wide_fbo);
        glEnable(GL_SCISSOR_TEST);
        glClearColor(0, 0, 0, 0);
        glScissor(0, 0, E * S, WS_BUF_H * S); glClear(GL_COLOR_BUFFER_BIT);
        glScissor((WS_BUF_W + E) * S, 0, E * S, WS_BUF_H * S); glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        s_side_wait = sides_restore() ? 0 : 6;
        s_side_seen[0] = s_side_seen[1] = 0;
        s_side_old[0] = s_side_old[1] = 0; s_side_trust = !s_side_wait;
    }
    free(s_sides); s_sides = NULL;
    ht_on_reset();
    pt_on_reset();
    px_on_reset();
    ev_on_reset();
}

static inline int ready(void) {
    if (!g_hw_on) return 0;
    if (s_need_resync) resync();
    return 1;
}

/* ------------------------------------------------------------------ setup */
static void free_targets(void) {
    if (s_fbo) glDeleteFramebuffers(1, &s_fbo);
    if (s_scaled) glDeleteTextures(1, &s_scaled);
    if (s_disp_fbo) glDeleteFramebuffers(1, &s_disp_fbo);
    if (s_disp) glDeleteTextures(1, &s_disp);
    if (s_tmp_fbo) glDeleteFramebuffers(1, &s_tmp_fbo);
    if (s_tmp) glDeleteTextures(1, &s_tmp);
    if (s_wide_fbo) glDeleteFramebuffers(1, &s_wide_fbo);
    if (s_wide) glDeleteTextures(1, &s_wide);
    s_wide = s_wide_fbo = 0; s_wide_e = s_wide_s = 0; s_vram_stale = 0; s_wide_stale = 0;
    for (int i = 0; i < 2; i++) {
        if (s_pic_fbo[i]) glDeleteFramebuffers(1, &s_pic_fbo[i]);
        if (s_pic_tex[i]) glDeleteTextures(1, &s_pic_tex[i]);
        s_pic_fbo[i] = s_pic_tex[i] = 0;
    }
    if (s_fade_fbo) glDeleteFramebuffers(1, &s_fade_fbo);
    if (s_fade_tex) glDeleteTextures(1, &s_fade_tex);
    s_fade_fbo = s_fade_tex = 0;
    s_fbo = s_scaled = s_disp_fbo = s_disp = s_tmp_fbo = s_tmp = 0;
    s_disp_w = s_disp_h = s_tmp_w = s_tmp_h = 0;
}

static GLuint make_rgba_target(int w, int h, GLuint *fbo, int linear) {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (st != GL_FRAMEBUFFER_COMPLETE) { rt_log("[hw] framebuffer %dx%d incomplete (%x)", w, h, st); return 0; }
    return t;
}

static int init_once(void) {
    if (s_ready) return s_ready > 0;
    s_ready = -1;
    GLint maxtex = 0;
    glGetIntegerv(0x0D33 /* GL_MAX_TEXTURE_SIZE */, &maxtex);
    s_max_scale = maxtex >= 8192 ? 8 : maxtex / VRAM_W;
    if (s_max_scale < 2) { rt_log("[hw] max texture size %d too small", maxtex); return 0; }
    s_prog = build(VS, FS);
    s_copy_prog = build(VS, FS_COPY);
    s_side_prog = build(VS_SIDE, FS_SIDE);
    s_evhd_prog = build(VS_SIDE, FS_EVHD);
    ue_hd = glGetUniformLocation(s_evhd_prog, "u_hd"); ue_g = glGetUniformLocation(s_evhd_prog, "u_g");
    s_hpfill_prog = build(VS_SIDE, FS_HPFILL);
    s_hpshow_prog = build(VS_SIDE, FS_HPSHOW);
    uh_src = glGetUniformLocation(s_hpfill_prog, "u_src"); uh_area = glGetUniformLocation(s_hpfill_prog, "u_area");
    uh_rows = glGetUniformLocation(s_hpfill_prog, "u_rows");
    uh2_src = glGetUniformLocation(s_hpshow_prog, "u_src"); uh2_fill = glGetUniformLocation(s_hpshow_prog, "u_fill");
    uh2_area = glGetUniformLocation(s_hpshow_prog, "u_area"); uh2_rows = glGetUniformLocation(s_hpshow_prog, "u_rows");
    uh_hd = glGetUniformLocation(s_hpfill_prog, "u_hd"); uh_hds = glGetUniformLocation(s_hpfill_prog, "u_hds");
    uh_pass = glGetUniformLocation(s_hpfill_prog, "u_pass"); uh_fade = glGetUniformLocation(s_hpfill_prog, "u_fade");
    uh2_hd = glGetUniformLocation(s_hpshow_prog, "u_hd"); uh2_hds = glGetUniformLocation(s_hpshow_prog, "u_hds");
    uh2_fade = glGetUniformLocation(s_hpshow_prog, "u_fade");
    s_text_prog = build(VS_TEXT, FS_TEXT);
    s_pic_prog = build(VS_TEXT, FS_PIC);
    if (!s_prog || !s_copy_prog || !s_side_prog || !s_text_prog || !s_pic_prog) return 0;
    up_pic = glGetUniformLocation(s_pic_prog, "u_pic"); up_gnd = glGetUniformLocation(s_pic_prog, "u_gnd");
    up_pvram = glGetUniformLocation(s_pic_prog, "u_vram"); up_mode = glGetUniformLocation(s_pic_prog, "u_mode");
    up_pass = glGetUniformLocation(s_pic_prog, "u_pass"); up_scale = glGetUniformLocation(s_pic_prog, "u_scale");
    up_xf = glGetUniformLocation(s_pic_prog, "u_xf"); up_wide = glGetUniformLocation(s_pic_prog, "u_wide");
    ut_vram = glGetUniformLocation(s_text_prog, "u_vram");
    ut_atlas = glGetUniformLocation(s_text_prog, "u_atlas");
    ut_mode = glGetUniformLocation(s_text_prog, "u_mode");
    ut_pass = glGetUniformLocation(s_text_prog, "u_pass");
    ut_scale = glGetUniformLocation(s_text_prog, "u_scale");
    ut_xf = glGetUniformLocation(s_text_prog, "u_xf");
    ut_wide = glGetUniformLocation(s_text_prog, "u_wide");
    us_src = glGetUniformLocation(s_side_prog, "u_src");
    us_area = glGetUniformLocation(s_side_prog, "u_area");
    us_pic = glGetUniformLocation(s_side_prog, "u_pic");
    us_vram = glGetUniformLocation(s_side_prog, "u_vram");
    us_kind = glGetUniformLocation(s_side_prog, "u_kind");
    us_p8 = glGetUniformLocation(s_side_prog, "u_p8");
    us_p8clut = glGetUniformLocation(s_side_prog, "u_p8clut");
    us_hd = glGetUniformLocation(s_side_prog, "u_hd");
    us_hds = glGetUniformLocation(s_side_prog, "u_hds");
    us_hdm = glGetUniformLocation(s_side_prog, "u_hdm");
    us_hdf = glGetUniformLocation(s_side_prog, "u_hdf");
    us_pass = glGetUniformLocation(s_side_prog, "u_pass");
    us_fade = glGetUniformLocation(s_side_prog, "u_fade");
    u_vram = glGetUniformLocation(s_prog, "u_vram");
    u_mode = glGetUniformLocation(s_prog, "u_mode");
    u_pass = glGetUniformLocation(s_prog, "u_pass");
    u_hscale = glGetUniformLocation(s_prog, "u_scale");
    uc_vram = glGetUniformLocation(s_copy_prog, "u_vram");
    uc_scale = glGetUniformLocation(s_copy_prog, "u_scale");
    u_xf = glGetUniformLocation(s_prog, "u_xf");
    uc_xf = glGetUniformLocation(s_copy_prog, "u_xf");
    u_wide = glGetUniformLocation(s_prog, "u_wide");
    uc_wide = glGetUniformLocation(s_copy_prog, "u_wide");

    glGenTextures(1, &s_native);
    glBindTexture(GL_TEXTURE_2D, s_native);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16UI, VRAM_W, VRAM_H, 0, GL_RED_INTEGER, GL_UNSIGNED_SHORT, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    glGenVertexArrays(1, &s_vao);
    glBindVertexArray(s_vao);
    glGenBuffers(1, &s_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, 0, sizeof(Vert), (const void *)offsetof(Vert, x));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vert), (const void *)offsetof(Vert, r));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, 0, sizeof(Vert), (const void *)offsetof(Vert, u));
    glEnableVertexAttribArray(3);
    glVertexAttribIPointer(3, 4, GL_UNSIGNED_INT, sizeof(Vert), (const void *)offsetof(Vert, info));
    glEnableVertexAttribArray(4);
    glVertexAttribIPointer(4, 4, GL_UNSIGNED_INT, sizeof(Vert), (const void *)offsetof(Vert, hd));
    glBindVertexArray(0);
    s_ready = 1;
    return 1;
}

int hw_set_scale(int scale) {
    if (scale < 2) {
        if (g_hw_on) { free_targets(); g_hw_on = 0; }
        s_scale = 1;
        return 1;
    }
    if (!init_once()) { g_hw_on = 0; s_scale = 1; return 1; }
    if (scale > s_max_scale) scale = s_max_scale;
    if (g_hw_on && scale == s_scale) return s_scale;
    free_targets();
    s_scale = scale;
    s_scaled = make_rgba_target(VRAM_W * scale, VRAM_H * scale, &s_fbo, 0);
    if (!s_scaled) { free_targets(); g_hw_on = 0; s_scale = 1; return 1; }
    g_hw_on = 1;
    s_need_resync = 1;
    ht_set_scale(scale);
    pt_set_scale(scale);
    px_set_scale(scale);
    ev_set_scale(scale);
    cs_set_scale(scale);
    rt_log("[hw] hardware renderer on, %dx (%dx%d)", scale, VRAM_W * scale, VRAM_H * scale);
    return s_scale;
}

int hw_scale(void) { return g_hw_on ? s_scale : 1; }
int hw_max_scale(void) { init_once(); return s_max_scale; }
static int s_nwave;
void hw_invalidate(void) { s_nwave = 0; s_nle = 0; s_nlold[0] = s_nlold[1] = 0; s_nlay = 0; s_nlblank = 0; s_npq = 0; s_npblank = 0; s_ll.on = 0; s_need_resync = 1; s_nverts = 0; s_reads.n = 0; s_batch_mode = -1; s_batch_text = 0; }

/* ------------------------------------------------------------------ primitive intake */
static GLuint s_cur_pic;                            /* HD portrait texture of the primitive being put (kind 2) */
static void begin_prim(int semi_mode_needed, int text) {
    wave_flush();   /* held rows first (see wave_flush) */
    /* draw area change ends the batch, and so does a change between HD text, an HD portrait and the rest */
    if (s_nverts && (s_ax0 != g_gpu.area_x0 || s_ay0 != g_gpu.area_y0 || s_ax1 != g_gpu.area_x1 || s_ay1 != g_gpu.area_y1 ||
                     text != s_batch_text || (text == 2 && s_cur_pic != s_batch_pic)))
        flush();
    /* blend mode compatibility (see file comment) */
    if (s_nverts) {
        if (s_batch_mode == 2 && semi_mode_needed != 2) flush();
        else if (semi_mode_needed >= 0 && s_batch_mode >= 0 && semi_mode_needed != s_batch_mode) flush();
    }
    if (!s_nverts) { s_ax0 = g_gpu.area_x0; s_ay0 = g_gpu.area_y0; s_ax1 = g_gpu.area_x1; s_ay1 = g_gpu.area_y1; s_batch_text = text; s_batch_pic = s_cur_pic; }
    if (semi_mode_needed >= 0) s_batch_mode = semi_mode_needed;
}

static Vert *alloc_verts(int n) {
    if (s_nverts + n > s_cap) {
        s_cap = s_cap ? s_cap * 2 : 8192;
        while (s_cap < s_nverts + n) s_cap *= 2;
        s_verts = (Vert *)realloc(s_verts, (size_t)s_cap * sizeof(Vert));
    }
    Vert *v = s_verts + s_nverts;
    s_nverts += n;
    return v;
}

static u32 tw_bits(void) {
    return (u32)g_gpu.tw_mw | ((u32)g_gpu.tw_mh << 5) | ((u32)g_gpu.tw_ox << 10) | ((u32)g_gpu.tw_oy << 15);
}

/* texture page + CLUT area a primitive samples, narrowed to its UV box */
static void add_reads(u32 tp, u32 clut, int umin, int vmin, int umax, int vmax) {
    int bx = (tp & 15) * 64, by = ((tp >> 4) & 1) * 256, depth = (tp >> 7) & 3;
    if (g_gpu.tw_mw || g_gpu.tw_mh) { umin = vmin = 0; umax = vmax = 255; }
    if (depth == 0) list_add(&s_reads, rc_make(bx + umin / 4, by + vmin, umax / 4 - umin / 4 + 1, vmax - vmin + 1));
    else if (depth == 1) list_add(&s_reads, rc_make(bx + umin / 2, by + vmin, umax / 2 - umin / 2 + 1, vmax - vmin + 1));
    else list_add(&s_reads, rc_make(bx + umin, by + vmin, umax - umin + 1, vmax - vmin + 1));
    if (depth < 2) {
        int cx = (clut & 63) * 16, cy = (clut >> 6) & 511;
        list_add(&s_reads, rc_make(cx, cy, depth == 0 ? 16 : 256, 1));
    }
}

/* the software rasteriser is about to write `r`: flush if queued primitives read it */
static void before_sw_write(Rc r) {
    if (list_hit(&s_reads, r)) flush();
    list_add(&s_dirty, r);
    if (!rc_empty(r)) { ht_on_write(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0); pt_on_write(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0);
                        px_on_write(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0); }
}

static Rc prim_bounds(const HwV *v, int n) {
    int x0 = v[0].x, y0 = v[0].y, x1 = v[0].x, y1 = v[0].y;
    for (int i = 1; i < n; i++) {
        if (v[i].x < x0) x0 = v[i].x;
        if (v[i].x > x1) x1 = v[i].x;
        if (v[i].y < y0) y0 = v[i].y;
        if (v[i].y > y1) y1 = v[i].y;
    }
    if (x0 < g_gpu.area_x0) x0 = g_gpu.area_x0;
    if (y0 < g_gpu.area_y0) y0 = g_gpu.area_y0;
    if (x1 > g_gpu.area_x1) x1 = g_gpu.area_x1;
    if (y1 > g_gpu.area_y1) y1 = g_gpu.area_y1;
    return rc_make(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
}

static void put_vert(Vert *o, float x, float y, int r, int g, int b, float u, float v, const u32 info[4]) {
    o->x = x; o->y = y; o->r = (u8)r; o->g = (u8)g; o->b = (u8)b; o->a = 255;
    o->u = u; o->v = v;
    memcpy(o->info, info, sizeof o->info);
    memcpy(o->hd, s_cur_hd, sizeof o->hd);
}

/* HD glyphs laid out in their lines. The game sets each letter at the advance of its own pixel font
 * (often a fixed one); the HD letters, at their own widths, look uneven there (an 'l' alone in an
 * 8-pixel slot). Consecutive glyph sprites are held back, then each line (glyphs on a row, touching or
 * a space apart) is drawn from where the game's first letter is, letter after letter at the HD font's
 * own advances, words a game space apart. (Held: the game may draw a word right to left.) */
typedef struct {
    int x, y, w, h, r, g, b, raw, semi, v0, cw, cu, gl, gr, cls, semi_mode, mask, ax0, ay0, ax1, ay1;
    u32 clut, tp, tw, hd[4];
    float ox, adv, rise;
} LayG;
static LayG s_lay[1024];
#define P_W(P) ((P) ? (P)->w : 1)   /* (touching letters: the next starts after the last's start) */
static int int_cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static int lay_cmp(const void *a, const void *b) {
    const LayG *p = (const LayG *)a, *q = (const LayG *)b;
    return p->y != q->y ? p->y - q->y : p->x - q->x;
}
static int lay_cmp_clut(const void *a, const void *b) {
    const LayG *p = (const LayG *)a, *q = (const LayG *)b;
    return p->clut != q->clut ? (p->clut > q->clut) - (p->clut < q->clut) : p->x - q->x;
}
static void lay_emit_sprites(void) {
    if (!s_nlay) return;
    int n = s_nlay; s_nlay = 0;
    /* the spaces held with them (a copy: drawing below may lay out again, with nothing held) */
    int nbl = s_nlblank; s_nlblank = 0;
    struct { int x, y; u32 clut; } bl[64];
    memcpy(bl, s_lblank, sizeof bl[0] * (size_t)nbl);
    qsort(s_lay, (size_t)n, sizeof s_lay[0], lay_cmp);
    /* two texts on the same row, each in its own palette (the castle screen: its title drawn twice,
     * two strings set letter between letter), sorted by x came out one line of both: a row whose
     * palette changes back and forth many times is laid out one palette after the other. (A word in
     * another colour inside a sentence changes it twice.) So is a row where a letter of one palette
     * stands less than 3 px after one of another: no two letters of a line are that close, two strings
     * over each other are (the castle screen keeps the last page's line drawn, unseen, on the next
     * one's row: its few letters left in the line took their place, "th e ir fate") */
    for (int a = 0, b; a < n; a = b) {
        int sw = 0, close = 0;
        for (b = a + 1; b < n && s_lay[b].y == s_lay[a].y; b++)
            if (s_lay[b].clut != s_lay[b - 1].clut) { sw++; close |= s_lay[b].x - s_lay[b - 1].x < 3; }
        if (sw > 8 || close) qsort(&s_lay[a], (size_t)(b - a), sizeof s_lay[0], lay_cmp_clut);
    }
    int sx0 = g_gpu.area_x0, sy0 = g_gpu.area_y0, sx1 = g_gpu.area_x1, sy1 = g_gpu.area_y1, ssm = g_gpu.semi_mode;
    float pen = s_ll.pen, nshift = 0, pshift = 0;   /* pshift: how far the last glyph moved off the game's place */
    int nrun = 0;   /* in a number that follows its words: moved with them by nshift */
    /* each glyph's place, and its run of glyphs laid one after another (a line, or the part of one
     * after a column's gap) with that run's game ink and HD extent and its line end */
    static float qxs[1024];
    static int seg[1024];
    static struct { int a, b, y, h, gx0, gx1, le, cont0; float hx0, hx1; } sg[1024];
    int nsg = 0;
    for (int i = 0; i < n; i++) {
        LayG *L = &s_lay[i];
        /* the same line: letters touching (a word), or after a space as wide as the game's (the next
         * word follows the HD words at the game's space); a wider gap (another column) starts again
         * where the game's letter is */
        const LayG *P = i > 0 ? &s_lay[i - 1] : NULL;
        int py = P ? P->y : s_ll.y, ph = P ? P->h : s_ll.h, pend = P ? P->x + P->w : s_ll.end, px = P ? P->x : s_ll.lx;
        int gap = L->x - pend;
        int cont = (P || s_ll.on) && py == L->y && ph == L->h && gap > -P_W(P) && gap <= 12;
        /* the first glyph held: its line may have been drawn before something else (the prologue's
         * last word after a castle on the map), so the last line drawn is not its; one of the frame's
         * laid lines it goes on */
        /* (or, drawn before the rest of its line - the game sets "land" first, then the castle, then the
         * other lines - the same line laid a frame or two ago, in this buffer) */
        if (!P && !cont)
            for (int f = 0; f < 3 && !cont; f++) {
                const LineEnd *le = f == 0 ? s_le : s_lold[f - 1];
                int nl = f == 0 ? s_nle : s_nlold[f - 1];
                for (int k = nl - 1, e = nl > 128 ? nl - 128 : 0; k >= e; k--) {
                    const LineEnd *q = &le[k % 128];
                    int g = L->x - q->end;
                    if (q->y == L->y && q->h == L->h && g > -L->w && g <= 12 && L->x > q->lx) {
                        cont = 1; gap = g; pen = q->pen; px = q->lx; break;
                    }
                }
            }
        /* a space the patch set inside a punctuation glyph (a comma and its space in one sprite): the
         * ink gap after it beyond a pixel or two */
        float sp = 0;
        if (cont && gap <= 1 && P && P->cls == 2) {
            int ig = (L->x + L->gl) - (P->x + P->gr + 1) - 1;
            if (ig >= 2) sp = (float)ig;
        }
        /* ... or before a sign (the game's '+' carries its space on its left: "RunePow +30" came out
         * "RunePow+30", the sign laid against the word) */
        if (cont && gap <= 1 && P && P->cls == 3 && L->cls == 0) {
            int ig = (L->x + L->gl) - (P->x + P->gr + 1) - 1;
            if (ig >= 3) sp = (float)ig;
        }
        /* ... or the game's space sprite between the two: letters set in cells wider than their advance
         * overlap (the prologue: 12-px sprites 6-7 px apart), so no gap tells the space; it is the space
         * sprite's own advance, its left edge to the next letter's */
        if (cont && gap <= 1)
            for (int k = 0; k < nbl; k++)
                if (bl[k].y == L->y && bl[k].x > px && bl[k].x < L->x && (bl[k].clut == L->clut || (P && bl[k].clut == P->clut))) { sp = (float)(L->x - bl[k].x); break; }
        /* digits, and what follows one ("676/676", "4-6"), stay where the game sets them: columns of
         * figures, right-aligned numbers. A number inside a sentence (a word, a space, the number:
         * "by around 18") follows its words, all its figures moved as one (left where the game set
         * it, the HD words being narrower, it stood off them by a wide gap) */
        int fig = L->cls == 1 || (P && P->cls == 1), run = 0;
        /* (a word after a number the line moved, a space between: "Up To 3 Units" - the sentence goes
         * on at the HD space, else the word kept the game's place off the HD figure: "3Units") */
        if (fig && cont && nrun && P && P->cls == 1 && L->cls == 3 && ((gap > 1 && gap <= 6) || sp > 0)) fig = 0;
        if (fig && cont) {
            /* (a letter, a space, a figure: "around 18", "Lv 27"; not a column of figures a wider gap
             * off its label, "HP   676", "Exp.   11620", nor what follows a figure, "676/676", "4- 6") */
            if (L->cls == 1 && P && P->cls == 3 && ((gap > 1 && gap <= 6) || sp > 0)) { run = 1; nshift = pen + (gap > 1 ? (float)gap : sp) - L->ox - (float)L->x; }
            /* (a sign the line moved, then its figures: "+30", "+1", set after it at the HD advances) */
            else if (L->cls == 1 && P && P->cls == 0 && gap <= 6 && !nrun && pshift != 0) { run = 1; nshift = pen + (gap > 1 ? (float)gap : 0) - L->ox - (float)L->x; }
            /* (the number's next figure: where the game's cells overlap - the prologue's font, its '1'
             * narrow, "215" set 6 then 4 px apart - at the HD advances after the last, else the
             * HD figures, all one width, stood apart and together: "21 5") */
            else if (nrun && L->cls == 1 && P && P->cls == 1 && gap < 0) { run = 1; nshift = pen - L->ox - (float)L->x; }
            else if (nrun) run = 1;
        }
        nrun = run;
        if (fig) cont = 0;
        float qx = run ? (float)L->x + nshift : cont ? pen + (gap > 1 ? (float)gap : sp) - L->ox : (float)L->x;
        pen = qx + L->ox + L->adv;
        pshift = qx - (float)L->x;
        s_ll.on = 1; s_ll.y = L->y; s_ll.h = L->h; s_ll.end = L->x + L->w; s_ll.lx = L->x; s_ll.pen = pen;
        {   /* (the same line goes on: its end moves; else a new line) */
            int k = s_nle ? (s_nle - 1) % 128 : -1;
            if (!(k >= 0 && cont && s_le[k].y == L->y && s_le[k].h == L->h)) { k = s_nle++ % 128; s_le[k].sx = L->x + L->gl; }
            s_le[k].y = L->y; s_le[k].h = L->h; s_le[k].end = L->x + L->w; s_le[k].lx = L->x; s_le[k].pen = pen; s_le[k].rise = L->rise;
            if (!(cont || run) || !nsg) { sg[nsg].a = i; sg[nsg].y = L->y; sg[nsg].h = L->h; sg[nsg].gx0 = L->x + L->gl; sg[nsg].hx0 = qx + L->ox; sg[nsg].cont0 = cont; nsg++; }
            sg[nsg - 1].b = i + 1; sg[nsg - 1].gx1 = L->x + L->gr + 1; sg[nsg - 1].hx1 = pen; sg[nsg - 1].le = k;
        }
        qxs[i] = qx; seg[i] = nsg - 1;
        {   /* debug: BRIG_LAYTRACE=<vblank>: each glyph laid in that frame */
            static long lt = -2; if (lt == -2) { const char *e = getenv("BRIG_LAYTRACE"); lt = e ? atol(e) : -1; }
            if (lt >= 0 && ((long)g_vblank_count == lt || (long)g_vblank_count == lt + 1))
                rt_log("[lay] y%d x%d w%d clut%04x cls%d ox%.2f adv%.2f gap%d sp%.1f cont%d run%d qx%.2f pen%.2f", L->y, L->x, L->w, L->clut & 0xFFFF, L->cls, L->ox, L->adv, gap, sp, cont, run, qx, pen);
        }
    }
    /* lines the game centres (the place cards: "Kingdom of Almekia" over "Royal Capital Logres"):
     * laid from the game's first letter, the HD line, narrower or wider than the game's, stood off
     * its centre. A line sharing its centre with a line near it, their left edges apart, is centred
     * where the game's was (left-aligned lines share their left edge, not centred ones; a line with
     * its shadow under it, a pixel off, is not two lines) */
    for (int a = 0; a < nsg; a++) {
        if (sg[a].cont0 || sg[a].b - sg[a].a < 4) continue;
        int c2 = sg[a].gx0 + sg[a].gx1, centred = 0, cb = 0;
        for (int b = 0; b < nsg && !centred; b++) {
            if (b == a || sg[b].cont0 || sg[b].b - sg[b].a < 4 || sg[b].h != sg[a].h || sg[b].y == sg[a].y) continue;
            int dy = sg[b].y - sg[a].y; if (dy < 0) dy = -dy;
            int d2 = sg[b].gx0 + sg[b].gx1 - c2, dl = sg[b].gx0 - sg[a].gx0;
            if (dy <= 4 * sg[a].h && d2 >= -2 && d2 <= 2 && (dl >= 2 || dl <= -2)) { centred = 1; cb = c2 + d2; }
        }
        if (!centred) continue;
        /* (on the pair's one centre: the game's lines, centred by their advances, have their ink a pixel
         * apart - the space after a '!' wider than after a ')' - the HD lines stood off by it) */
        float d = 0.25f * (float)(c2 + cb) - 0.5f * (sg[a].hx0 + sg[a].hx1);
        for (int i = sg[a].a; i < sg[a].b; i++) qxs[i] += d;
        s_le[sg[a].le].pen += d;
        if (a == nsg - 1) s_ll.pen += d;
    }
    for (int i = 0; i < n; i++) {
        LayG *L = &s_lay[i];
        float qx = qxs[i];
        g_gpu.area_x0 = L->ax0; g_gpu.area_y0 = L->ay0; g_gpu.area_x1 = L->ax1; g_gpu.area_y1 = L->ay1; g_gpu.semi_mode = L->semi_mode;
        memcpy(s_cur_hd, L->hd, sizeof s_cur_hd);
        begin_prim(L->semi ? L->semi_mode : -1, 1);
        u32 flags = 1u | (L->raw ? 2u : 0) | (L->semi ? 4u : 0) | (L->mask ? 8u : 0);
        int lu0 = L->cu, lu1 = L->cu + L->cw - 1, lv0 = L->v0, lv1 = L->v0 + L->h - 1;
        u32 info[4] = { (L->tp & 0x1FF) | (flags << 16), L->clut & 0xFFFF, L->tw,
                        (u32)lu0 | ((u32)lv0 << 8) | ((u32)lu1 << 16) | ((u32)lv1 << 24) };
        float x0 = qx, x1 = qx + (float)L->cw, y0 = (float)L->y, y1 = (float)(L->y + L->h);
        float ul = (float)L->cu, ur = (float)(L->cu + L->cw), vt = (float)L->v0, vb = (float)(L->v0 + L->h);
        Vert *o = alloc_verts(6);
        put_vert(&o[0], x0, y0, L->r, L->g, L->b, ul, vt, info);
        put_vert(&o[1], x1, y0, L->r, L->g, L->b, ur, vt, info);
        put_vert(&o[2], x0, y1, L->r, L->g, L->b, ul, vb, info);
        put_vert(&o[3], x1, y0, L->r, L->g, L->b, ur, vt, info);
        put_vert(&o[4], x1, y1, L->r, L->g, L->b, ur, vb, info);
        put_vert(&o[5], x0, y1, L->r, L->g, L->b, ul, vb, info);
        add_reads(L->tp, L->clut, lu0, lv0, lu1, lv1);
    }
    memset(s_cur_hd, 0, sizeof s_cur_hd);
    g_gpu.area_x0 = sx0; g_gpu.area_y0 = sy0; g_gpu.area_x1 = sx1; g_gpu.area_y1 = sy1; g_gpu.semi_mode = ssm;
}

/* Glyph cells drawn by quads (the castle name before a battle: each letter a sheared quad, at the
 * advances of the game's pixel font) are laid out in their line too, like the glyph sprites above: the
 * HD letters at the HD font's advances, the line kept centred where the game's was. Only quads with an
 * HD image are held, so with HD text off nothing changes. */
typedef struct {
    HwV v[4];
    int gouraud, raw, semi, semi_mode, mask, ax0, ay0, ax1, ay1, gl, gr, cls;
    u32 tpage, clut, hd[4];
    float ox, adv, cx;   /* cx: the cell's left edge on the quad's top row */
} PolyG;
static PolyG s_pq[128];
static struct { int y; float cx; } s_pblank[32];   /* blank quads (spaces) skipped among the held ones */
static void poly_draw(const HwV *v, int nv, int gouraud, int textured, int raw, int semi, u32 tpage, u32 clut, int held, float dy);
static int pq_cmp(const void *a, const void *b) {
    const PolyG *p = (const PolyG *)a, *q = (const PolyG *)b;
    return p->v[0].y != q->v[0].y ? p->v[0].y - q->v[0].y : (p->cx > q->cx) - (p->cx < q->cx);
}
static void poly_emit(void) {
    if (!s_npq) { s_npblank = 0; return; }
    int n = s_npq; s_npq = 0;
    qsort(s_pq, (size_t)n, sizeof s_pq[0], pq_cmp);
    int sx0 = g_gpu.area_x0, sy0 = g_gpu.area_y0, sx1 = g_gpu.area_x1, sy1 = g_gpu.area_y1, ssm = g_gpu.semi_mode;
    for (int a = 0; a < n; ) {
        /* a line: quads on the same row, each letter close after the last */
        int b = a + 1;
        while (b < n && s_pq[b].v[0].y == s_pq[a].v[0].y && s_pq[b].v[2].y == s_pq[a].v[2].y &&
               s_pq[b].cx - s_pq[b - 1].cx <= 40) b++;
        float dx[128] = { 0 };
        if (b - a > 1) {
            /* the game's ink gaps: the usual one between letters, a wider one is a word space */
            int gaps[128], ng = 0;
            for (int i = a + 1; i < b; i++)
                gaps[ng++] = (int)(s_pq[i].cx + s_pq[i].gl) - (int)(s_pq[i - 1].cx + s_pq[i - 1].gr + 1);
            int sorted[128]; memcpy(sorted, gaps, sizeof(int) * (size_t)ng);
            qsort(sorted, (size_t)ng, sizeof(int), int_cmp);
            int med = sorted[ng / 2];
            float pen = s_pq[a].cx + s_pq[a].ox, start = pen;
            for (int i = a; i < b; i++) {
                PolyG *G = &s_pq[i];
                if (i > a) {
                    /* a space: the game's space quad between the two letters, at its own advance (its left
                     * edge to the next letter's); else a wider ink gap than usual */
                    float sp = -1;
                    for (int k = 0; k < s_npblank; k++)
                        if (s_pblank[k].y == G->v[0].y && s_pblank[k].cx > s_pq[i - 1].cx && s_pblank[k].cx < G->cx)
                            sp = G->cx - s_pblank[k].cx;
                    int g = gaps[i - a - 1];
                    if (sp > 0) pen += sp;
                    else if (g > med + 3) pen += (float)(g - med);
                }
                float qx = pen - G->ox;
                dx[i - a] = qx - G->cx;
                pen = qx + G->ox + G->adv;
            }
            /* centred where the game's line was (ink to ink) */
            float game_c = 0.5f * ((s_pq[a].cx + s_pq[a].gl) + (s_pq[b - 1].cx + s_pq[b - 1].gr + 1));
            float shift = game_c - 0.5f * (start + pen);
            for (int i = a; i < b; i++) dx[i - a] += shift;
        }
        for (int i = a; i < b; i++) {
            PolyG *G = &s_pq[i];
            HwV q[4];
            int d = (int)lroundf(dx[i - a]);
            for (int k = 0; k < 4; k++) { q[k] = G->v[k]; q[k].x += d; }
            g_gpu.area_x0 = G->ax0; g_gpu.area_y0 = G->ay0; g_gpu.area_x1 = G->ax1; g_gpu.area_y1 = G->ay1;
            g_gpu.semi_mode = G->semi_mode;
            int ms = g_gpu.mask_set; g_gpu.mask_set = G->mask;
            memcpy(s_cur_hd, G->hd, sizeof s_cur_hd);
            poly_draw(q, 4, G->gouraud, 1, G->raw, G->semi, G->tpage, G->clut, 1, 0);
            g_gpu.mask_set = ms;
        }
        a = b;
    }
    s_npblank = 0;
    memset(s_cur_hd, 0, sizeof s_cur_hd);
    g_gpu.area_x0 = sx0; g_gpu.area_y0 = sy0; g_gpu.area_x1 = sx1; g_gpu.area_y1 = sy1; g_gpu.semi_mode = ssm;
}
static void lay_emit(void) { poly_emit(); lay_emit_sprites(); }

void hw_poly(const HwV *v, int nv, int gouraud, int textured, int raw, int semi, u32 tpage, u32 clut, float dy) {
    if (!ready()) return;
    lay_emit_sprites();
    poly_draw(v, nv, gouraud, textured, raw, semi, tpage, clut, 0, dy);
}

static void poly_draw(const HwV *v, int nv, int gouraud, int textured, int raw, int semi, u32 tpage, u32 clut, int held, float dy) {
    int umin = 255, vmin = 255, umax = 0, vmax = 0;
    for (int i = 0; i < nv; i++) {
        if (v[i].u < umin) umin = v[i].u;
        if (v[i].u > umax) umax = v[i].u;
        if (v[i].v < vmin) vmin = v[i].v;
        if (v[i].v > vmax) vmax = v[i].v;
    }
    /* the texels a polygon samples: its far edges are open (a quad from v 164 to 179 over 15 rows reads
     * rows 164..178), so a glyph cell drawn by a quad (the castle name's italic letters) is inside it */
    int lu1 = umax > umin ? umax - 1 : umax, lv1 = vmax > vmin ? vmax - 1 : vmax;
    int text = held;                    /* (held: its HD image was looked up when it came) */
    if (!held) {
        memset(s_cur_hd, 0, sizeof s_cur_hd);
        if (textured && !g_gpu.tw_mw && !g_gpu.tw_mh && (pt_lookup(tpage, clut, umin, vmin, lu1, lv1, s_cur_hd) ||
                                                         px_lookup(tpage, clut, umin, vmin, lu1, lv1, s_cur_hd) ||
                                                         cs_lookup(tpage, clut, umin, vmin, umax, vmax, s_cur_hd))) {
            s_cur_pic = s_cur_hd[0]; s_cur_hd[0] = 0; text = 2;   /* an HD portrait or castle: no text layout */
            if (s_npq) { u32 keep[4]; memcpy(keep, s_cur_hd, sizeof keep); poly_emit(); memcpy(s_cur_hd, keep, sizeof keep); }
            goto put;
        }
        text = textured && !g_gpu.tw_mw && !g_gpu.tw_mh && ht_lookup(tpage, clut, umin, vmin, lu1, lv1, s_cur_hd);
        /* a letter's quad (top and bottom rows level, one texel per pixel across): held for its line */
        PolyG *G = s_npq < (int)(sizeof s_pq / sizeof s_pq[0]) ? &s_pq[s_npq] : NULL;
        int cw, cu, cls, gl, gr; float ox, adv;
        if (text && G && nv == 4 && v[0].y == v[1].y && v[2].y == v[3].y && v[2].y > v[0].y &&
            v[1].x - v[0].x == umax - umin && v[3].x - v[2].x == umax - umin && v[0].u == umin && v[1].u == umax &&
            ht_lay(&ox, &adv, &cw, &cu, &gl, &gr, &cls)) {
            for (int k = 0; k < 4; k++) G->v[k] = v[k];
            G->gouraud = gouraud; G->raw = raw; G->semi = semi; G->semi_mode = g_gpu.semi_mode; G->mask = g_gpu.mask_set;
            G->ax0 = g_gpu.area_x0; G->ay0 = g_gpu.area_y0; G->ax1 = g_gpu.area_x1; G->ay1 = g_gpu.area_y1;
            G->tpage = tpage; G->clut = clut; memcpy(G->hd, s_cur_hd, sizeof G->hd);
            G->ox = ox; G->adv = adv; G->gl = gl; G->gr = gr; G->cls = cls;
            G->cx = (float)(v[0].x - (umin - cu));
            s_npq++;
            memset(s_cur_hd, 0, sizeof s_cur_hd);
            before_sw_write(prim_bounds(v, nv));
            return;
        }
        /* a blank quad between held letters (the game's space: every texel index 0, a transparent CLUT
         * colour) draws nothing: skipped, so the line goes on (drawing it could flush the batch) */
        if (s_npq && textured && !text && ht_blank(tpage, umin, vmin, lu1, lv1) &&
            g_vram[((clut >> 6) & 0x1FF) * VRAM_W + (clut & 0x3F) * 16] == 0) {
            if (s_npblank < (int)(sizeof s_pblank / sizeof s_pblank[0]) && nv == 4) {
                s_pblank[s_npblank].y = v[0].y; s_pblank[s_npblank].cx = (float)v[0].x; s_npblank++;
            }
            before_sw_write(prim_bounds(v, nv));
            return;
        }
        if (s_npq) {                    /* something else: the held line first (drawing order) */
            u32 keep[4]; memcpy(keep, s_cur_hd, sizeof keep);
            poly_emit();
            memcpy(s_cur_hd, keep, sizeof keep);
        }
    }
put:
    begin_prim(semi ? g_gpu.semi_mode : -1, text);
    u32 flags = (textured ? 1u : 0) | (raw ? 2u : 0) | (semi ? 4u : 0) | (g_gpu.mask_set ? 8u : 0);
    if (!textured) {                               /* spans the whole 320 width: widened on the wide canvas */
        int mnx = v[0].x, mxx = v[0].x;
        for (int i = 1; i < nv; i++) { if (v[i].x < mnx) mnx = v[i].x; if (v[i].x > mxx) mxx = v[i].x; }
        if (mnx <= 0 && mxx >= 320) flags |= 16u;
    }
    u32 info[4] = { (tpage & 0x1FF) | (flags << 16), clut & 0xFFFF, tw_bits(),
                    (u32)umin | ((u32)vmin << 8) | ((u32)umax << 16) | ((u32)vmax << 24) };
    static const int tris[2][3] = { { 0, 1, 2 }, { 1, 2, 3 } };
    for (int t = 0; t < (nv == 4 ? 2 : 1); t++) {
        const HwV *a = &v[tris[t][0]], *b = &v[tris[t][1]], *c = &v[tris[t][2]];
        int minx = a->x, maxx = a->x, miny = a->y, maxy = a->y;
        const HwV *p3[3] = { a, b, c };
        for (int k = 1; k < 3; k++) {
            if (p3[k]->x < minx) minx = p3[k]->x;
            if (p3[k]->x > maxx) maxx = p3[k]->x;
            if (p3[k]->y < miny) miny = p3[k]->y;
            if (p3[k]->y > maxy) maxy = p3[k]->y;
        }
        if (maxx - minx > 1023 || maxy - miny > 511) continue;    /* hardware rejects huge polys */
        Vert *o = alloc_verts(3);
        for (int k = 0; k < 3; k++) {
            const HwV *p = p3[k];
            /* no half-pixel shift: polygons must line up exactly with sprites at high resolution
             * (a shifted edge leaves a half-native-pixel gap next to a sprite); dy only for one asked */
            put_vert(&o[k], (float)p->x, (float)p->y + dy, gouraud ? p->r : v[0].r, gouraud ? p->g : v[0].g,
                     gouraud ? p->b : v[0].b, (float)p->u, (float)p->v, info);
        }
    }
    memset(s_cur_hd, 0, sizeof s_cur_hd);
    if (textured) add_reads(tpage, clut, umin, vmin, umax, vmax);
    before_sw_write(prim_bounds(v, nv));
}

/* The prologue's burning castle: the game draws its picture as rows 4 pixels high, one every 2 lines,
 * each moved -8..8 pixels on a sine (a heat shimmer). The moves are whole pixels, so the rows make bands
 * a pixel apart: on the game's soft picture that does not show, on the sharp HD picture every edge
 * breaks at each band, as hard horizontal bars. Its HD rows are held until the picture is all drawn,
 * then each is drawn sheared on the smooth wave through the game's moves (a Gaussian along the lines):
 * the same shimmer, without the steps. Only rows whose HD picture is drawn; the game's pixels are as
 * the game draws them. BRIG_HD_WAVE_SIGMA: the Gaussian's width in lines (0: the game's steps). */
int g_hw_wave_off = HW_NO_WAVE;
typedef struct { Vert v[6]; int y0, y1, off, semi, ax0, ay0, ax1, ay1; GLuint pic; } WaveRow;
static WaveRow s_wave[256];
static int s_wave_busy;
static float wave_sigma(void) {
    static float s = -1;
    if (s < 0) { const char *e = getenv("BRIG_HD_WAVE_SIGMA"); s = e ? (float)atof(e) : 6.0f; if (s < 0) s = 0; }
    return s;
}
static void wave_flush(void) {
    if (!s_nwave || s_wave_busy) return;
    s_wave_busy = 1;
    /* each line's move as the game leaves it (a row drawn later covers the rows it overlaps) */
    static float L[VRAM_H], S[VRAM_H];
    static signed char has[VRAM_H];
    memset(has, 0, sizeof has);
    for (int i = 0; i < s_nwave; i++) {
        const WaveRow *e = &s_wave[i];
        for (int y = e->y0; y < e->y1; y++)
            if (y >= 0 && y < VRAM_H && y >= e->ay0 && y <= e->ay1) { L[y] = (float)e->off; has[y] = 1; }
    }
    float sg = wave_sigma();
    int R = (int)ceilf(3 * sg);
    for (int y = 0; y < VRAM_H; y++) {
        if (!has[y]) continue;
        float sw = 0, sv = 0;
        int blk = y / 240;   /* (within its display buffer) */
        for (int k = y - R; k <= y + R; k++) {
            if (k < 0 || k >= VRAM_H || !has[k] || k / 240 != blk) continue;
            float d = (float)(k - y), wt = expf(-d * d / (2 * sg * sg));
            sw += wt; sv += wt * L[k];
        }
        S[y] = sw > 0 ? sv / sw : L[y];
    }
    GLuint keep_pic = s_cur_pic;
    int kx0 = g_gpu.area_x0, ky0 = g_gpu.area_y0, kx1 = g_gpu.area_x1, ky1 = g_gpu.area_y1, km = g_gpu.semi_mode;
    for (int i = 0; i < s_nwave; i++) {
        WaveRow *e = &s_wave[i];
        for (int j = 0; j < 6; j++) {   /* the move at the vertex's line edge: between the lines either side */
            int yy = (int)floorf(e->v[j].y + 0.5f), a = yy - 1, b = yy;
            int ha = a >= 0 && a < VRAM_H && has[a], hb = b >= 0 && b < VRAM_H && has[b];
            float m = ha && hb ? (S[a] + S[b]) * 0.5f : ha ? S[a] : hb ? S[b] : (float)e->off;
            e->v[j].x += m - (float)e->off;
        }
        s_cur_pic = e->pic;
        g_gpu.area_x0 = e->ax0; g_gpu.area_y0 = e->ay0; g_gpu.area_x1 = e->ax1; g_gpu.area_y1 = e->ay1;
        if (e->semi >= 0) g_gpu.semi_mode = e->semi;
        begin_prim(e->semi, 2);
        memcpy(alloc_verts(6), e->v, sizeof e->v);
    }
    s_cur_pic = keep_pic;
    g_gpu.area_x0 = kx0; g_gpu.area_y0 = ky0; g_gpu.area_x1 = kx1; g_gpu.area_y1 = ky1; g_gpu.semi_mode = km;
    s_nwave = 0;
    s_wave_busy = 0;
}
static void wave_add(const Vert v[6], int y0, int y1, int off, int semi) {
    if (s_nwave && (s_wave[0].pic != s_cur_pic || s_wave[0].ay0 != g_gpu.area_y0)) wave_flush();
    if (s_nwave >= (int)(sizeof s_wave / sizeof s_wave[0])) wave_flush();
    WaveRow *e = &s_wave[s_nwave++];
    memcpy(e->v, v, sizeof e->v);
    e->y0 = y0; e->y1 = y1; e->off = off; e->semi = semi; e->pic = s_cur_pic;
    e->ax0 = g_gpu.area_x0; e->ay0 = g_gpu.area_y0; e->ax1 = g_gpu.area_x1; e->ay1 = g_gpu.area_y1;
}

void hw_rect(int x, int y, int w, int h, int r, int g, int b, int textured, int raw, int semi, int u0, int v0, u32 clut) {
    int wave_off = g_hw_wave_off;
    g_hw_wave_off = HW_NO_WAVE;
    if (!ready() || w <= 0 || h <= 0) return;
    /* UV runs one texel per pixel; flipped sprites run backwards from u0 */
    float ul = (float)u0, ur = (float)(u0 + w), vt = (float)v0, vb = (float)(v0 + h);
    int umin = u0, umax = u0 + w - 1, vmin = v0, vmax = v0 + h - 1;
    if (g_gpu.flip_x) { ul = (float)(u0 + 1); ur = (float)(u0 + 1 - w); umin = u0 - w + 1; umax = u0; }
    if (g_gpu.flip_y) { vt = (float)(v0 + 1); vb = (float)(v0 + 1 - h); vmin = v0 - h + 1; vmax = v0; }
    int lu0 = umin < 0 ? 0 : umin > 255 ? 255 : umin, lu1 = umax < 0 ? 0 : umax > 255 ? 255 : umax;
    int lv0 = vmin < 0 ? 0 : vmin > 255 ? 255 : vmin, lv1 = vmax < 0 ? 0 : vmax > 255 ? 255 : vmax;
    u32 tp = g_gpu.texpage;
    memset(s_cur_hd, 0, sizeof s_cur_hd);
    int pic = textured && !g_gpu.tw_mw && !g_gpu.tw_mh && (pt_lookup(tp, clut, lu0, lv0, lu1, lv1, s_cur_hd) ||
                                                                px_lookup(tp, clut, lu0, lv0, lu1, lv1, s_cur_hd));
    if (pic) { s_cur_pic = s_cur_hd[0]; s_cur_hd[0] = 0; }
    /* a plate drawn from an HD picture with an HD label on it ("LV."): its letters drawn over it */
    u32 over[4]; int has_over = 0;
    if (pic && !g_gpu.flip_x && !g_gpu.flip_y) { ht_letters(1); has_over = ht_lookup(tp, clut, lu0, lv0, lu1, lv1, over); ht_letters(0); }
    int text = pic ? 2 : textured && !g_gpu.tw_mw && !g_gpu.tw_mh && ht_lookup(tp, clut, lu0, lv0, lu1, lv1, s_cur_hd);
    LayG *L = s_nlay < (int)(sizeof s_lay / sizeof s_lay[0]) ? &s_lay[s_nlay] : NULL;
    if (text == 1 && L && !g_gpu.flip_x && !g_gpu.flip_y && ht_lay(&L->ox, &L->adv, &L->cw, &L->cu, &L->gl, &L->gr, &L->cls)) {   /* held: laid out with its line */
        L->x = x; L->y = y; L->w = w; L->h = h; L->r = r; L->g = g; L->b = b; L->raw = raw; L->semi = semi; L->v0 = v0;
        L->semi_mode = g_gpu.semi_mode; L->mask = g_gpu.mask_set;
        L->ax0 = g_gpu.area_x0; L->ay0 = g_gpu.area_y0; L->ax1 = g_gpu.area_x1; L->ay1 = g_gpu.area_y1;
        L->clut = clut; L->tp = tp; L->tw = tw_bits(); memcpy(L->hd, s_cur_hd, sizeof L->hd); L->rise = ht_lay_rise();
        s_nlay++;
        memset(s_cur_hd, 0, sizeof s_cur_hd);
        HwV c[2] = { { x, y, 0, 0, 0, 0, 0 }, { x + w - 1, y + h - 1, 0, 0, 0, 0, 0 } };
        before_sw_write(prim_bounds(c, 2));
        return;
    }
    /* (a blank sprite between held glyphs, a space, draws nothing: the line goes on). The held line is
     * drawn first; it leaves s_cur_hd cleared, so this sprite's HD image is kept across it (else a label
     * right after held text, the deploy list's third "LV." plate under its confirm box, drew nothing) */
    if (s_nlay && textured && !text && ht_blank(tp, lu0, lv0, lu1, lv1) && s_nlblank < (int)(sizeof s_lblank / sizeof s_lblank[0])) {
        s_lblank[s_nlblank].x = x; s_lblank[s_nlblank].y = y; s_lblank[s_nlblank].clut = clut; s_nlblank++;
    }
    if (!(s_nlay && textured && !text && ht_blank(tp, lu0, lv0, lu1, lv1))) {
        u32 keep[4]; memcpy(keep, s_cur_hd, sizeof keep);
        lay_emit();
        memcpy(s_cur_hd, keep, sizeof keep);
    }
    int wave = text == 2 && wave_off != HW_NO_WAVE && wave_sigma() > 0;   /* (held: see wave_flush) */
    if (!wave) begin_prim(semi ? g_gpu.semi_mode : -1, text);
    u32 flags = (textured ? 1u : 0) | (raw ? 2u : 0) | (semi ? 4u : 0) | (g_gpu.mask_set ? 8u : 0);
    if (!textured && x <= 0 && x + w >= 320) flags |= 16u;   /* screen-wide: widened on the wide canvas */
    u32 info[4] = { (tp & 0x1FF) | (flags << 16), clut & 0xFFFF, tw_bits(),
                    (u32)lu0 | ((u32)lv0 << 8) | ((u32)lu1 << 16) | ((u32)lv1 << 24) };
    float x0 = (float)x, y0 = (float)y, x1 = (float)(x + w), y1 = (float)(y + h);
    if (textured && text != 1 && s_nle && w <= 16 && h <= 16) {   /* a mark right after a laid line (its HD picture too) */
        for (int k = 0, n = s_nle < 128 ? s_nle : 128; k < n; k++)
            if (x >= s_le[k].end - 1 && x <= s_le[k].end + 1 && y >= s_le[k].y && y + h <= s_le[k].y + s_le[k].h + 2) {
                /* (and as high as the HD letters sit; a pixel further off than the game's: its 1 px gap
                 * looked tight against the fuller HD letters. BRIG_HD_MARK_GAP: the extra, game px) */
                static float extra = -1;
                if (extra < 0) { const char *e = getenv("BRIG_HD_MARK_GAP"); extra = e ? (float)atof(e) : 1.0f; if (extra < 0) extra = 0; }
                float d = s_le[k].pen - (float)s_le[k].end + extra;
                x0 += d; x1 += d; y0 -= s_le[k].rise; y1 -= s_le[k].rise;
                if (getenv("BRIG_HD_TRACE")) rt_log("[lay] mark at %d,%d follows its line: %+.2f, %+.2f", x, y, d, -s_le[k].rise);
                break;
            }
    }
    if (textured && text != 1 && w <= 10 && h <= 10 && y0 == (float)y) {   /* a mark just before a line's first letter: as high as the HD letters */
        /* (a small mark only: the 16x16 item icons before their names stay where the game sets them) */
        /* (the game may draw it before its line: the line laid this frame or one of the last two) */
        int done = 0;
        for (int f = 0; f < 3 && !done; f++) {
            const LineEnd *le = f == 0 ? s_le : s_lold[f - 1];
            int nl = f == 0 ? s_nle : s_nlold[f - 1];
            for (int k = 0, n = nl < 128 ? nl : 128; k < n; k++) {
                const LineEnd *q = &le[k];
                if (x + w > q->sx - 1 || x + w < q->sx - 5 || y < q->y - 2 || y + h > q->y + q->h + 2 || q->rise == 0) continue;
                y0 -= q->rise; y1 -= q->rise; done = 1;
                if (getenv("BRIG_HD_TRACE")) rt_log("[lay] mark at %d,%d before its line rises %+.2f", x, y, -q->rise);
                break;
            }
        }
    }
    Vert held[6];
    Vert *o = wave ? held : alloc_verts(6);
    put_vert(&o[0], x0, y0, r, g, b, ul, vt, info);
    put_vert(&o[1], x1, y0, r, g, b, ur, vt, info);
    put_vert(&o[2], x0, y1, r, g, b, ul, vb, info);
    put_vert(&o[3], x1, y0, r, g, b, ur, vt, info);
    put_vert(&o[4], x1, y1, r, g, b, ur, vb, info);
    put_vert(&o[5], x0, y1, r, g, b, ul, vb, info);
    if (wave) wave_add(held, y, y + h, wave_off, semi ? g_gpu.semi_mode : -1);
    memset(s_cur_hd, 0, sizeof s_cur_hd);
    if (has_over && !wave) {
        memcpy(s_cur_hd, over, sizeof over);
        begin_prim(semi ? g_gpu.semi_mode : -1, 1);
        Vert *t = alloc_verts(6);
        put_vert(&t[0], x0, y0, r, g, b, ul, vt, info);
        put_vert(&t[1], x1, y0, r, g, b, ur, vt, info);
        put_vert(&t[2], x0, y1, r, g, b, ul, vb, info);
        put_vert(&t[3], x1, y0, r, g, b, ur, vt, info);
        put_vert(&t[4], x1, y1, r, g, b, ur, vb, info);
        put_vert(&t[5], x0, y1, r, g, b, ul, vb, info);
        memset(s_cur_hd, 0, sizeof s_cur_hd);
    }
    if (textured) add_reads(tp, clut, lu0, lv0, lu1, lv1);
    HwV c[2] = { { x, y, 0, 0, 0, 0, 0 }, { x + w - 1, y + h - 1, 0, 0, 0, 0, 0 } };
    before_sw_write(prim_bounds(c, 2));
}

/* a part of an HD picture's texture (pictures.h: px_reach's out) drawn as a sprite: its sides past the
 * game's picture with widescreen on. (tx, ty): the texel of the HD image's own space (0 = its left edge,
 * its sides included) at (x, y); one texel per pixel. Its UV runs 0..w-1 within the page and the origin
 * is moved instead (UV is clamped to a page's 256 texels) */
void hw_pic_rect(int x, int y, int w, int h, int r, int g, int b, int raw, int semi, const u32 hd[4], int tx, int ty) {
    if (!ready() || w <= 0 || h <= 0 || w > 256 || h > 256 || !hd[0]) return;
    lay_emit();
    memset(s_cur_hd, 0, sizeof s_cur_hd);
    s_cur_pic = (GLuint)hd[0];
    s_cur_hd[1] = ((u32)(-tx & 0xFFFF)) | ((u32)(-ty & 0xFFFF) << 16);
    s_cur_hd[2] = hd[2]; s_cur_hd[3] = hd[3];
    begin_prim(semi ? g_gpu.semi_mode : -1, 2);
    u32 flags = 1u | (raw ? 2u : 0) | (semi ? 4u : 0) | (g_gpu.mask_set ? 8u : 0);
    u32 info[4] = { (g_gpu.texpage & 0x1FF) | (flags << 16), 0, 0, (u32)(w - 1) << 16 | (u32)(h - 1) << 24 };
    float x0 = (float)x, y0 = (float)y, x1 = (float)(x + w), y1 = (float)(y + h), uw = (float)w, vh = (float)h;
    Vert *o = alloc_verts(6);
    put_vert(&o[0], x0, y0, r, g, b, 0, 0, info);
    put_vert(&o[1], x1, y0, r, g, b, uw, 0, info);
    put_vert(&o[2], x0, y1, r, g, b, 0, vh, info);
    put_vert(&o[3], x1, y0, r, g, b, uw, 0, info);
    put_vert(&o[4], x1, y1, r, g, b, uw, vh, info);
    put_vert(&o[5], x0, y1, r, g, b, 0, vh, info);
    memset(s_cur_hd, 0, sizeof s_cur_hd);
    HwV c[2] = { { x, y, 0, 0, 0, 0, 0 }, { x + w - 1, y + h - 1, 0, 0, 0, 0, 0 } };
    before_sw_write(prim_bounds(c, 2));
}

void hw_line(HwV a, HwV b, int gouraud, int semi) {
    if (!ready()) return;
    lay_emit();
    int dx = abs(b.x - a.x), dy = abs(b.y - a.y);
    int n = dx > dy ? dx : dy;
    if (n > 1023) return;
    begin_prim(semi ? g_gpu.semi_mode : -1, 0);
    u32 flags = (semi ? 4u : 0) | (g_gpu.mask_set ? 8u : 0);
    u32 info[4] = { flags << 16, 0, 0, 0 };
    /* exactly the pixels the PS1 (and gpu.c) draws, one native-pixel quad each: a thinner or
     * wider line would leave slivers when the game later redraws just those pixels */
    Vert *o = alloc_verts((n + 1) * 6);
    for (int i = 0; i <= n; i++) {
        int x = n ? a.x + (b.x - a.x) * i / n : a.x;
        int y = n ? a.y + (b.y - a.y) * i / n : a.y;
        int r = a.r, g = a.g, bl = a.b;
        if (gouraud && n) { r += (b.r - a.r) * i / n; g += (b.g - a.g) * i / n; bl += (b.b - a.b) * i / n; }
        float x0 = (float)x, y0 = (float)y, x1 = x0 + 1, y1 = y0 + 1;
        put_vert(&o[0], x0, y0, r, g, bl, 0, 0, info);
        put_vert(&o[1], x1, y0, r, g, bl, 0, 0, info);
        put_vert(&o[2], x0, y1, r, g, bl, 0, 0, info);
        put_vert(&o[3], x1, y0, r, g, bl, 0, 0, info);
        put_vert(&o[4], x1, y1, r, g, bl, 0, 0, info);
        put_vert(&o[5], x0, y1, r, g, bl, 0, 0, info);
        o += 6;
    }
    HwV c[2] = { a, b };
    before_sw_write(prim_bounds(c, 2));
}

/* ------------------------------------------------------------------ VRAM transfers */
/* a few texels the port itself wrote into g_vram (no upload: the HD text keeps what it knows of the
 * area), copied to the scaled VRAM */
void hw_vram_changed(int x, int y, int w, int h) {
    if (!ready()) return;
    lay_emit();
    flush();
    Rc r = rc_make(x, y, w, h);
    list_add(&s_dirty, r);
    copy_native_to_scaled(r);
}
void hw_pre_write(int x, int y, int w, int h) {
    if (!ready()) return;
    lay_emit();
    Rc r = rc_make(x, y, w, h);
    if (list_hit(&s_reads, r)) flush();
}

/* display frames; per buffer: the last full-picture upload, and for how many display frames in a row
 * one came (event pictures are uploaded again every frame; a still screen uploaded once is not one) */
static unsigned s_disp_no = 1000, s_pic_up[2], s_pic_run[2];
/* the title's 640x240 picture (FS_HPFILL), per buffer: last upload, display frames in a row, and the
 * rows of the picture between its black bands (first, last; -1: none) */
static unsigned s_hp_up[2], s_hp_run[2]; static int s_hp_rows[2][2];
static void hp_uploaded(int b) {
    if (s_disp_no - s_hp_up[b] > 3) s_hp_run[b] = 0;
    else if (s_disp_no != s_hp_up[b]) s_hp_run[b]++;
    s_hp_up[b] = s_disp_no;
    int top = -1, bot = -1;
    for (int y = 0; y < 240; y++) {   /* a picture row: brighter than about a quarter on average */
        const u16 *r = &g_vram[(b * 240 + y) * VRAM_W];
        int sum = 0;
        for (int x = 0; x < 640; x++) sum += (r[x] & 31) + ((r[x] >> 5) & 31) + ((r[x] >> 10) & 31);
        if (sum * 8 > 60 * 640) { if (top < 0) top = y; bot = y; }
    }
    s_hp_rows[b][0] = top; s_hp_rows[b][1] = bot;
}
/* rows of a 320x240 picture in an 8-bit VRAM slot drawn this display frame (hw_pic_strip), and the
 * last display frame with enough of them: its left / right part's x and texture page, its CLUT */
static int s_strip_n, s_strip_lx, s_strip_ltp, s_strip_rx = 256, s_strip_rtp, s_strip_clut;
static unsigned s_strip_disp;
void hw_pic_strip(int x, int w, u32 tpage, u32 clut) {
    s_strip_n++;
    if (w == 256) { s_strip_lx = x; s_strip_ltp = (int)(tpage & 0x1FF); }
    else { s_strip_rx = x; s_strip_rtp = (int)(tpage & 0x1FF); }
    s_strip_clut = (int)clut;
}
void ws_other_draw(void);   /* widescreen.c */
/* an event picture just uploaded into display buffer b: its HD picture over the game's (events.h) */
static void ev_draw(int b) {
    unsigned tex; float side;
    if (!s_evhd_prog || !ev_lookup(b, &tex, &side)) return;
    int S = s_scale;
    glBindFramebuffer(GL_FRAMEBUFFER, s_fbo);
    int hr = ev_hires(b) ? 2 : 1;                   /* (the title's castle: 640 pixels shown as 320) */
    glViewport(0, b * 240 * S, 320 * hr * S, 240 * S);
    glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
    glColorMask(1, 1, 1, 0);                        /* (alpha holds the mask bit: the game's) */
    glUseProgram(s_evhd_prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glUniform1i(ue_hd, 0);
    glUniform4f(ue_g, (float)(b * 240 * S), (float)S, side, (float)hr);
    Vert q[6]; memset(q, 0, sizeof q);
    float xy[6][2] = { { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
    for (int i = 0; i < 6; i++) { q[i].x = xy[i][0]; q[i].y = xy[i][1]; }
    glBindVertexArray(s_vao);
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    draw_verts(q, 6);
    glUseProgram(0);
    glBindVertexArray(0);
    glColorMask(1, 1, 1, 1);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    wide_from_vram(rc_make(0, b * 240, 320 * hr, 240));
}
/* a write into the display buffers (an upload, a fill, a copy) changes the picture there */
static void ws_note_write(int x, int y, int w, int h) {
    if (x < WS_BUF_W && y < WS_BUF_H && w * h > 16) ws_other_draw();
    extern int g_ws_screen;
    if (!g_ws_screen && x < WS_BUF_W && y < WS_BUF_H) side_old_mark(y, y + h);   /* (see s_side_old) */
}
void hw_upload(int x, int y, int w, int h) {
    if (!ready()) return;
    ws_note_write(x, y, w, h);
    lay_emit();
    /* a whole 320x240 picture uploaded into a display buffer: an event picture (side fill below) */
    if (x == 0 && w == 320 && h == 240 && (y == 0 || y == 240)) {
        int b = y / 240;
        if (s_disp_no - s_pic_up[b] > 3) s_pic_run[b] = 0;      /* a gap: a new run */
        else if (s_disp_no != s_pic_up[b]) s_pic_run[b]++;
        s_pic_up[b] = s_disp_no;
    }
    if (x == 0 && w == 640 && h == 240 && (y == 0 || y == 240)) hp_uploaded(y / 240);
    flush();
    Rc r = rc_make(x, y, w, h);
    list_add(&s_dirty, r);
    copy_native_to_scaled(r);
    ht_on_upload(x, y, w, h);
    pt_on_upload(x, y, w, h);
    px_on_upload(x, y, w, h);
    int evb = ev_on_upload(x, y, w, h);
    if (evb >= 0) ev_draw(evb);
    if (g_ws_extra > 0 && x == 0 && w == 320 && h == 240 && (y == 0 || y == 240)) {
        int b = y / 240, S = s_scale;
        if (!s_pic_tex[b]) s_pic_tex[b] = make_rgba_target(320, 240, &s_pic_fbo[b], 0);
        if (s_pic_tex[b]) {   /* keep the bare picture (each native pixel is a uniform SxS block) */
            glBindFramebuffer(GL_READ_FRAMEBUFFER, s_fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_pic_fbo[b]);
            glDisable(GL_SCISSOR_TEST);
            glBlitFramebuffer(0, y * S, 320 * S, (y + 240) * S, 0, 0, 320, 240, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
    }
    /* writes that wrap past the VRAM edge: resync the wrapped part too */
    if (x + w > VRAM_W) { Rc r2 = rc_make(0, y, x + w - VRAM_W, h); list_add(&s_dirty, r2); copy_native_to_scaled(r2); }
    if (y + h > VRAM_H) { Rc r2 = rc_make(x, 0, w, y + h - VRAM_H); list_add(&s_dirty, r2); copy_native_to_scaled(r2); }
}

void hw_fill(int x, int y, int w, int h, u16 c) {
    if (!ready()) return;
    ws_note_write(x, y, w, h);
    flush();
    Rc r = rc_make(x, y, w, h);
    list_add(&s_dirty, r);
    ht_on_write(x, y, w, h);
    pt_on_write(x, y, w, h);
    px_on_write(x, y, w, h);
    if (rc_empty(r)) return;
    glBindFramebuffer(GL_FRAMEBUFFER, s_fbo);
    glEnable(GL_SCISSOR_TEST);
    glScissor(r.x0 * s_scale, r.y0 * s_scale, (r.x1 - r.x0) * s_scale, (r.y1 - r.y0) * s_scale);
    glColorMask(1, 1, 1, 1);
    glClearColor((c & 31) * 8 / 255.0f, ((c >> 5) & 31) * 8 / 255.0f, ((c >> 10) & 31) * 8 / 255.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (wide_ensure() && r.x0 < WS_BUF_W && r.y0 < WS_BUF_H) {   /* the wide canvas: a full-width clear covers the sides */
        int E = s_wide_e, S = s_scale;
        int x0 = r.x0 == 0 && r.x1 >= WS_BUF_W ? 0 : r.x0 + E, x1 = r.x0 == 0 && r.x1 >= WS_BUF_W ? WS_BUF_W + 2 * E : r.x1 + E;
        int y1 = r.y1 > WS_BUF_H ? WS_BUF_H : r.y1;
        glBindFramebuffer(GL_FRAMEBUFFER, s_wide_fbo);
        glScissor(x0 * S, r.y0 * S, (x1 - x0) * S, (y1 - r.y0) * S);
        glClear(GL_COLOR_BUFFER_BIT);
        if (r.x0 == 0 && r.x1 >= WS_BUF_W)   /* (sides cleared with the buffer: not old) */
            for (int b = 0; b < 2; b++) if (r.y0 <= b * 240 && y1 >= b * 240 + 240) s_side_old[b] = 0;
    }
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void hw_copy(int sx, int sy, int dx, int dy, int w, int h) {
    if (!ready()) return;
    ws_note_write(dx, dy, w, h);
    flush();
    Rc d = rc_make(dx, dy, w, h);
    list_add(&s_dirty, d);
    ht_on_copy(sx, sy, dx, dy, w, h);
    pt_on_copy(sx, sy, dx, dy, w, h);
    px_on_copy(sx, sy, dx, dy, w, h);
    if (sx + w > VRAM_W || sy + h > VRAM_H || dx + w > VRAM_W || dy + h > VRAM_H) {   /* wrapping: take native */
        copy_native_to_scaled(rc_make(0, 0, VRAM_W, VRAM_H));
        return;
    }
    if (sx < WS_BUF_W && sy < WS_BUF_H) vram_from_wide(rc_make(sx, sy, w, h));
    int S = s_scale, tw = w * S, th = h * S;
    if (tw > s_tmp_w || th > s_tmp_h) {             /* temp target for overlapping copies */
        if (s_tmp_fbo) glDeleteFramebuffers(1, &s_tmp_fbo);
        if (s_tmp) glDeleteTextures(1, &s_tmp);
        s_tmp_w = tw > s_tmp_w ? tw : s_tmp_w; s_tmp_h = th > s_tmp_h ? th : s_tmp_h;
        s_tmp = make_rgba_target(s_tmp_w, s_tmp_h, &s_tmp_fbo, 0);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_tmp_fbo);
    glBlitFramebuffer(sx * S, sy * S, (sx + w) * S, (sy + h) * S, 0, 0, tw, th, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s_tmp_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_fbo);
    glBlitFramebuffer(0, 0, tw, th, dx * S, dy * S, (dx + w) * S, (dy + h) * S, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (dx < WS_BUF_W && dy < WS_BUF_H) wide_from_vram(d);   /* (the wide sides are not copied) */
}

/* ------------------------------------------------------------------ debug */
/* Write the scaled VRAM (sampled at each native pixel's centre), the software VRAM and a
 * difference image as BMPs, to find where the two renderers disagree. */
int hw_debug_dump(const char *dir) {
    if (!ready()) return 0;
    flush();
    int S = s_scale, W = VRAM_W * S;
    u8 *hi = (u8 *)malloc((size_t)W * 4 * S);      /* S rows at a time */
    SDL_Surface *a = SDL_CreateRGBSurfaceWithFormat(0, VRAM_W, VRAM_H, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Surface *b = SDL_CreateRGBSurfaceWithFormat(0, VRAM_W, VRAM_H, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Surface *d = SDL_CreateRGBSurfaceWithFormat(0, VRAM_W, VRAM_H, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!hi || !a || !b || !d) { free(hi); return 0; }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s_fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    int ndiff = 0;
    for (int y = 0; y < VRAM_H; y++) {
        glReadPixels(0, y * S, W, S, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, hi);
        u32 *ra = (u32 *)((u8 *)a->pixels + y * a->pitch), *rb = (u32 *)((u8 *)b->pixels + y * b->pitch);
        u32 *rd = (u32 *)((u8 *)d->pixels + y * d->pitch);
        for (int x = 0; x < VRAM_W; x++) {
            u32 h = ((u32 *)hi)[(S / 2) * W + x * S + S / 2];
            u16 v = g_vram[y * VRAM_W + x];
            u32 n = 0xFF000000u | ((u32)((v & 31) << 3) << 16) | ((u32)(((v >> 5) & 31) << 3) << 8) | (u32)(((v >> 10) & 31) << 3);
            ra[x] = h | 0xFF000000u; rb[x] = n;
            int dr = abs((int)((h >> 16) & 255) - (int)((n >> 16) & 255)), dg = abs((int)((h >> 8) & 255) - (int)((n >> 8) & 255)),
                db = abs((int)(h & 255) - (int)(n & 255));
            int m = dr > dg ? dr : dg; m = m > db ? m : db;
            rd[x] = m > 40 ? 0xFFFF0000u : (0xFF000000u | (u32)(m * 3) << 8);
            ndiff += m > 40;
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    char p[1100];
    snprintf(p, sizeof p, "%svram_hw.bmp", dir); SDL_SaveBMP(a, p);
    snprintf(p, sizeof p, "%svram_sw.bmp", dir); SDL_SaveBMP(b, p);
    snprintf(p, sizeof p, "%svram_diff.bmp", dir); SDL_SaveBMP(d, p);
    rt_log("[hw] debug dump to %s: %d native pixels differ strongly; display %d,%d %dx%d; area %d,%d-%d,%d",
           dir, ndiff, g_gpu.disp_x, g_gpu.disp_y, g_gpu.disp_w, g_gpu.disp_h,
           g_gpu.area_x0, g_gpu.area_y0, g_gpu.area_x1, g_gpu.area_y1);
    SDL_FreeSurface(a); SDL_FreeSurface(b); SDL_FreeSurface(d); free(hi);
    return 1;
}

/* ------------------------------------------------------------------ display */
int hw_display_is_wide(void) { return s_last_wide; }

int hw_display_texture(unsigned *tex, int *w, int *h, int show_vram) {
    if (!ready()) return 0;
    flush();
    if (s_nle) {   /* (a game at 30 fps shows each frame twice: only frames that laid lines count) */
        memcpy(s_lold[1], s_lold[0], sizeof s_lold[0]); s_nlold[1] = s_nlold[0];
        memcpy(s_lold[0], s_le, sizeof s_le); s_nlold[0] = s_nle;
    }
    s_ll.on = 0; s_nle = 0;
    int was_wide = s_last_wide;
    s_last_wide = 0;
    extern int g_ws_screen;   /* widescreen.c: this screen draws past its 320 pixels */
    if (!show_vram && g_ws_screen && wide_on() && g_gpu.disp_x == 0 && g_gpu.disp_w == WS_BUF_W && g_gpu.disp_h == 240 &&
        (g_gpu.disp_y == 0 || g_gpu.disp_y == 240) && g_gpu.disp_enabled) {
        wide_refresh();
        int S = s_scale, E = s_wide_e, tw = (WS_BUF_W + 2 * E) * S, th = 240 * S;
        if (s_side_wait) {                /* after loading a state without sides: hold the last picture */
            if (s_side_seen[g_gpu.disp_y / 240] == 3) s_side_wait = 0;
            else if (was_wide && s_disp && tw == s_disp_w && th == s_disp_h) {
                s_side_wait--;
                *tex = s_disp; *w = tw; *h = th;
                s_last_wide = 1;
                return 1;
            } else s_side_wait = 0;
        }
        if (s_side_old[g_gpu.disp_y / 240]) {   /* (see s_side_old) */
            int b = g_gpu.disp_y / 240;
            glBindFramebuffer(GL_FRAMEBUFFER, s_wide_fbo);
            glEnable(GL_SCISSOR_TEST);
            glClearColor(0, 0, 0, 0);
            if (s_side_old[b] & 1) { glScissor(0, b * 240 * S, E * S, 240 * S); glClear(GL_COLOR_BUFFER_BIT); }
            if (s_side_old[b] & 2) { glScissor((WS_BUF_W + E) * S, b * 240 * S, E * S, 240 * S); glClear(GL_COLOR_BUFFER_BIT); }
            glDisable(GL_SCISSOR_TEST);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            s_side_old[b] = 0;
        }
        if (tw != s_disp_w || th != s_disp_h) {
            if (s_disp_fbo) glDeleteFramebuffers(1, &s_disp_fbo);
            if (s_disp) glDeleteTextures(1, &s_disp);
            s_disp = make_rgba_target(tw, th, &s_disp_fbo, 0);
            s_disp_w = tw; s_disp_h = th;
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, s_wide_fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_disp_fbo);
        glBlitFramebuffer(0, g_gpu.disp_y * S, tw, (g_gpu.disp_y + 240) * S, 0, 0, tw, th, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        *tex = s_disp; *w = tw; *h = th;
        s_last_wide = 1;
        return 1;
    }
    if (s_vram_stale) { vram_from_wide(rc_make(0, 0, WS_BUF_W, WS_BUF_H)); s_vram_stale = 0; }
    /* an event picture with widescreen on (the game uploads the whole 320x240 picture into the buffer
     * shown, every frame): the picture in the middle, the sides filled from its edges. Other 4:3
     * screens (NOW LOADING...) keep black sides: their edges are not a picture to continue */
    s_disp_no++;
    if (s_strip_n >= 60) s_strip_disp = s_disp_no;   /* the picture's rows cover the screen */
    s_strip_n = 0;
    int kind = -1;
    if (g_gpu.disp_y == 0 || g_gpu.disp_y == 240) {
        int b = g_gpu.disp_y / 240;
        if (s_disp_no - s_pic_up[b] <= 4 && s_pic_run[b] >= 2 && s_pic_tex[b]) kind = 0;   /* uploaded */
        else if (s_disp_no - s_strip_disp <= 3) kind = 1;                                     /* rows */
    }
    int hb = g_gpu.disp_y / 240;
    if (!show_vram && g_ws_extra > 0 && s_hpfill_prog && s_hpshow_prog && g_gpu.disp_enabled && g_gpu.disp_x == 0 &&
        g_gpu.disp_w == 640 && g_gpu.disp_h == 240 && (g_gpu.disp_y == 0 || g_gpu.disp_y == 240) &&
        s_disp_no - s_hp_up[hb] <= 4 && s_hp_run[hb] >= 2 && s_hp_rows[hb][0] >= 0 &&
        s_hp_rows[hb][1] - s_hp_rows[hb][0] >= 120) {
        int S = s_scale, E = g_ws_extra, fw = 320 + 2 * E, tw = (640 + 4 * E) * S, th = 240 * S;
        if (fw != s_hp_tw) {   /* the fill, native size, stretched (linear) */
            if (s_hp_fbo) glDeleteFramebuffers(1, &s_hp_fbo);
            if (s_hp_tex) glDeleteTextures(1, &s_hp_tex);
            s_hp_tex = make_rgba_target(fw, 240, &s_hp_fbo, 1);
            s_hp_tw = fw;
        }
        if (tw != s_disp_w || th != s_disp_h) {
            if (s_disp_fbo) glDeleteFramebuffers(1, &s_disp_fbo);
            if (s_disp) glDeleteTextures(1, &s_disp);
            s_disp = make_rgba_target(tw, th, &s_disp_fbo, 0);
            s_disp_w = tw; s_disp_h = th;
        }
        if (!s_fade_tex) s_fade_tex = make_rgba_target(1, 1, &s_fade_fbo, 0);   /* (made before any is bound) */
        glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
        glColorMask(1, 1, 1, 1);
        sync_native();
        Vert q[6]; memset(q, 0, sizeof q);
        float xy[6][2] = { { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
        for (int i = 0; i < 6; i++) { q[i].x = xy[i][0]; q[i].y = xy[i][1]; }
        glBindVertexArray(s_vao);
        glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
        glActiveTexture(GL_TEXTURE0);
        /* the HD castle's own sides (its file wider than the picture), faded as the middle */
        unsigned htex = 0; float hside = 0;
        if (!ev_lookup(hb, &htex, &hside)) hside = 0;
        /* (an HD castle covers the game's black bands too: its whole height is the picture) */
        int r0 = hside > 0 ? 0 : s_hp_rows[hb][0], r1 = hside > 0 ? 239 : s_hp_rows[hb][1];
        glUseProgram(s_hpfill_prog);
        glBindTexture(GL_TEXTURE_2D, s_scaled);
        glUniform1i(uh_src, 0);
        glUniform4i(uh_area, g_gpu.disp_x, g_gpu.disp_y, E, S);
        glUniform4i(uh_rows, r0, r1, 0, 0);
        glUniform1f(uh_hds, hside);
        glUniform1i(uh_hd, 2); glUniform1i(uh_fade, 3);
        glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, hside > 0 ? htex : 0);
        glActiveTexture(GL_TEXTURE0);
        if (hside > 0) {                                /* the fade fit, once a frame */
            glBindFramebuffer(GL_FRAMEBUFFER, s_fade_fbo);
            glViewport(0, 0, 1, 1);
            glUniform1i(uh_pass, 1);
            draw_verts(q, 6);
        }
        glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, s_fade_tex);
        glActiveTexture(GL_TEXTURE0);
        glUniform1i(uh_pass, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, s_hp_fbo);
        glViewport(0, 0, fw, 240);
        draw_verts(q, 6);
        glBindFramebuffer(GL_FRAMEBUFFER, s_disp_fbo);
        glViewport(0, 0, tw, th);
        glUseProgram(s_hpshow_prog);
        glUniform1i(uh2_src, 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, s_hp_tex);
        glUniform1i(uh2_fill, 1);
        glActiveTexture(GL_TEXTURE0);
        glUniform4i(uh2_area, g_gpu.disp_x, g_gpu.disp_y, E, S);
        glUniform4i(uh2_rows, r0, r1, 0, 0);
        glUniform1f(uh2_hds, hside);
        glUniform1i(uh2_hd, 2); glUniform1i(uh2_fade, 3);
        draw_verts(q, 6);
        glUseProgram(0);
        glBindVertexArray(0);
        glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        *tex = s_disp; *w = tw; *h = th;
        s_last_wide = 1;
        return 1;
    }
    if (!show_vram && g_ws_extra > 0 && g_gpu.disp_enabled && g_gpu.disp_x == 0 && g_gpu.disp_w == 320 && g_gpu.disp_h == 240 &&
        kind >= 0) {
        int S = s_scale, E = g_ws_extra, tw = (320 + 2 * E) * S, th = 240 * S;
        if (tw != s_disp_w || th != s_disp_h) {
            if (s_disp_fbo) glDeleteFramebuffers(1, &s_disp_fbo);
            if (s_disp) glDeleteTextures(1, &s_disp);
            s_disp = make_rgba_target(tw, th, &s_disp_fbo, 0);
            s_disp_w = tw; s_disp_h = th;
        }
        /* (textures made before any is bound for the draw: making one binds it) */
        if (!s_fade_tex) s_fade_tex = make_rgba_target(1, 1, &s_fade_fbo, 0);
        unsigned evt = 0; float evs = 0;   /* an HD picture: its own sides */
        float hm0 = 0, hm1 = 320, hf[4] = { 1, 1, 1, 0 };
        if (kind == 0) {                     /* an event picture: 320 + its reach each side */
            if (!ev_lookup(g_gpu.disp_y / 240, &evt, &evs)) evs = 0;
            hm0 = -evs; hm1 = 320 + 2 * evs;
        } else {                             /* rows of an 8-bit picture (the burning castle, pictures.h) */
            u32 hd[4]; int R = 0, w8 = 0;
            if (px_reach((u32)s_strip_ltp, (u32)s_strip_clut, 0, 0, 255, 239, hd, &R, &w8) && R > 0) {
                float off = (w8 - 320) * 0.5f;    /* (its texel at x 0: as many past each side as it is wider) */
                evt = hd[0]; evs = R - off;
                hm0 = -off - R; hm1 = (float)(w8 + 2 * R);
                u32 sc = hd[3];
                for (int k = 0; k < 3; k++) hf[k] = (sc & (1u << 30)) ? (float)((sc >> (10 * k)) & 1023) : ((sc >> (10 * k)) & 1023) / 256.0f;
                hf[3] = (sc & (1u << 30)) ? 1.0f : 0.0f;
                if (evs <= 0) evs = 0;
            }
        }
        glBindFramebuffer(GL_FRAMEBUFFER, s_disp_fbo);
        glViewport(0, 0, tw, th);
        glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
        glColorMask(1, 1, 1, 1);
        glActiveTexture(GL_TEXTURE0);
        sync_native();
        glUseProgram(s_side_prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, s_scaled);
        glUniform1i(us_src, 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, kind == 0 ? s_pic_tex[g_gpu.disp_y / 240] : 0);
        glUniform1i(us_pic, 1);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, s_native);
        glUniform1i(us_vram, 2);
        glActiveTexture(GL_TEXTURE0);
        glUniform1i(us_kind, kind);
        glUniform4i(us_p8, s_strip_lx, s_strip_ltp, s_strip_rx, s_strip_rtp);
        glUniform1i(us_p8clut, s_strip_clut);
        glUniform4i(us_area, g_gpu.disp_x, g_gpu.disp_y, E, S);
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, evs > 0 ? evt : 0);
        glActiveTexture(GL_TEXTURE0);
        glUniform1i(us_hd, 3);
        glUniform1f(us_hds, evs);
        glUniform2f(us_hdm, hm0, hm1);
        glUniform4f(us_hdf, hf[0], hf[1], hf[2], hf[3]);
        Vert q[6]; memset(q, 0, sizeof q);
        float xy[6][2] = { { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
        for (int i = 0; i < 6; i++) { q[i].x = xy[i][0]; q[i].y = xy[i][1]; }
        glBindVertexArray(s_vao);
        glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
        glBindFramebuffer(GL_FRAMEBUFFER, s_fade_fbo);   /* the fade, once */
        glViewport(0, 0, 1, 1);
        glUniform1i(us_pass, 1);
        draw_verts(q, 6);
        glBindFramebuffer(GL_FRAMEBUFFER, s_disp_fbo);
        glViewport(0, 0, tw, th);
        glUniform1i(us_pass, 0);
        glActiveTexture(GL_TEXTURE4);
        glBindTexture(GL_TEXTURE_2D, s_fade_tex);
        glActiveTexture(GL_TEXTURE0);
        glUniform1i(us_fade, 4);
        draw_verts(q, 6);
        glUseProgram(0);
        glBindVertexArray(0);
        glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE4); glBindTexture(GL_TEXTURE_2D, 0); glActiveTexture(GL_TEXTURE0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        *tex = s_disp; *w = tw; *h = th;
        s_last_wide = 1;
        return 1;
    }
    int x0 = show_vram ? 0 : g_gpu.disp_x, y0 = show_vram ? 0 : g_gpu.disp_y;
    int dw = show_vram ? VRAM_W : g_gpu.disp_w, dh = show_vram ? VRAM_H : g_gpu.disp_h;
    if (x0 + dw > VRAM_W) dw = VRAM_W - x0;
    if (y0 + dh > VRAM_H) dh = VRAM_H - y0;
    if (dw <= 0 || dh <= 0) return 0;
    int S = s_scale, tw = dw * S, th = dh * S;
    if (tw != s_disp_w || th != s_disp_h) {
        if (s_disp_fbo) glDeleteFramebuffers(1, &s_disp_fbo);
        if (s_disp) glDeleteTextures(1, &s_disp);
        s_disp = make_rgba_target(tw, th, &s_disp_fbo, 0);
        s_disp_w = tw; s_disp_h = th;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_disp_fbo);
    glBlitFramebuffer(x0 * S, y0 * S, (x0 + dw) * S, (y0 + dh) * S, 0, 0, tw, th, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!g_gpu.disp_enabled && !show_vram) {        /* display blanked: show black */
        glBindFramebuffer(GL_FRAMEBUFFER, s_disp_fbo);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    *tex = s_disp; *w = tw; *h = th;
    return 1;
}
