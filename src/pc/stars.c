/* Starred monsters: a monster whose summon roll is among the best 1% possible gets a star, kept in a
 * free bit of its record (saved with the game), and its level-ups keep the best of 3 rolls.
 *
 * Game facts (main EXE / strategy overlay ov1, PS1 RAM):
 *   - RNG: main 8001FD94, returns 0..32767.
 *   - summon: ov1 800D2808(rec a0, type a1, castle a2), for the player's SUMMON menu and the computer's
 *     kingdoms alike. Each stat = the type's base (table 0x8009AC2C, 16 bytes a type: +2 HP, +4 MP,
 *     +6 STR, +7 INT, +8 AGI) + an even roll in -d..+d (HP 12, MP 10, STR/INT/AGI 5), floored at 0;
 *     a base of 0 stays 0 (no roll).
 *   - monster records: 0x800A79D0 + kingdom * 3080 + index * 22. +C HP, +E MP (u16), +10 STR,
 *     +11 INT, +12 AGI, +15 flags: bit 0 used, bit 1 with a knight. Bit 2 (unused by the game) = star.
 *     The game clears the byte when a record is freed and sets it to 1 when one is filled.
 *   - 8003B8EC(rec, kingdom) moves a monster to another kingdom's table (new byte 1): the star is
 *     copied over here.
 *   - level-up: main 800358A4(battle unit a0). Unit +0 bit 1 = a knight, else a monster: +27 kingdom,
 *     +28 index in its table. Every RNG call in it is a gain (HP, MP, STR, INT, AGI) that grows with
 *     the value, so keeping the best of 3 values keeps the best of 3 gains, within the type's range.
 *
 * Rating a roll: score = sum of each rolled stat's offset over its range (weights 5, 6, 12, 12, 12 =
 * 60 / d, so each stat counts the same); a star when at most 1% of the rolls of those stats score as
 * high or higher.
 *
 * Debug: BRIG_STAR_TRACE=1 logs each summon's rating and each boosted level-up; BRIG_STAR_FORCE=1 stars
 * every summon; BRIG_STARS=0 turns it all off (as the game); BRIG_RNGTRACE=1 logs the RNG's callers. */
#include "stars.h"
#include "timelimit.h"
#include "items.h"
#include "layout.h"
#include "rt.h"
#include <stdlib.h>
#include <string.h>

void f_main_8001FD94(Ctx *c);
void f_main_800358A4(Ctx *c);
void f_main_8003B8EC(Ctx *c);
void f_ov1_800D2808(Ctx *c);

#define MON_TABLE   0x800A79D0u
#define MON_KINGDOM 3080u
#define MON_SIZE    22u
#define TYPE_TABLE  0x8009AC2Cu

static const int SPREAD[5] = { 12, 10, 5, 5, 5 };   /* HP, MP, STR, INT, AGI */
static const int WEIGHT[5] = { 5, 6, 12, 12, 12 };  /* 60 / spread */
#define SCORE_MAX 300                                /* 5 * 60 */

static int env_on(const char *name, int def) {
    const char *e = getenv(name);
    return e ? atoi(e) != 0 : def;
}
static int stars_on(void) { static int on = -1; if (on < 0) on = env_on("BRIG_STARS", 1); return on; }
static int trace_on(void) { static int on = -1; if (on < 0) on = env_on("BRIG_STAR_TRACE", 0); return on; }

int star_of(u32 rec) { return (rd8(rec + 0x15) & STAR_BIT) != 0; }

/* share of rolls (of the stats in mask) scoring >= s, from the exact distribution */
static double share_at_least(int mask, int s) {
    static double tail[32][2 * SCORE_MAX + 2];
    static int done[32];
    if (!done[mask]) {
        static double cnt[2 * SCORE_MAX + 1], nxt[2 * SCORE_MAX + 1];
        memset(cnt, 0, sizeof cnt);
        cnt[SCORE_MAX] = 1;
        double total = 1;
        for (int i = 0; i < 5; i++) {
            if (!(mask >> i & 1)) continue;
            memset(nxt, 0, sizeof nxt);
            for (int v = 0; v <= 2 * SCORE_MAX; v++) {
                if (cnt[v] == 0) continue;
                for (int d = -SPREAD[i]; d <= SPREAD[i]; d++) {
                    int w = v + d * WEIGHT[i];
                    if (w >= 0 && w <= 2 * SCORE_MAX) nxt[w] += cnt[v];
                }
            }
            memcpy(cnt, nxt, sizeof cnt);
            total *= 2 * SPREAD[i] + 1;
        }
        tail[mask][2 * SCORE_MAX + 1] = 0;
        for (int v = 2 * SCORE_MAX; v >= 0; v--) tail[mask][v] = tail[mask][v + 1] + cnt[v] / total;
        done[mask] = 1;
    }
    int v = s + SCORE_MAX;
    if (v < 0) v = 0;
    if (v > 2 * SCORE_MAX) return 0;
    return tail[mask][v];
}

/* summon: the game's roll, then the star when it is among the best 1% */
int hook_f_ov1_800D2808(Ctx *c) {
    static int inside;
    if (inside || !stars_on()) return 0;
    u32 rec = c->r[4], type = c->r[5] & 0xFF;
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_ov1_800D2808(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    u32 t = TYPE_TABLE + type * 16;
    int base[5] = { rd16(t + 2), rd16(t + 4), rd8(t + 6), rd8(t + 7), rd8(t + 8) };
    int got[5]  = { rd16(rec + 0xC), rd16(rec + 0xE), rd8(rec + 0x10), rd8(rec + 0x11), rd8(rec + 0x12) };
    int mask = 0, score = 0;
    for (int i = 0; i < 5; i++) {
        if (base[i] == 0) continue;                     /* no roll */
        int d = got[i] - base[i];
        if (d < -SPREAD[i]) d = -SPREAD[i];
        if (d > SPREAD[i]) d = SPREAD[i];
        mask |= 1 << i;
        score += d * WEIGHT[i];
    }
    double share = mask ? share_at_least(mask, score) : 1.0;
    int star = (mask && share <= 0.01) || env_on("BRIG_STAR_FORCE", 0);
    if (star) wr8(rec + 0x15, rd8(rec + 0x15) | STAR_BIT);
    if (trace_on())
        rt_log("[star] summon type %u rec %08X: %+d %+d %+d %+d %+d -> top %.3f%%%s", type, rec,
               got[0] - base[0], got[1] - base[1], got[2] - base[2], got[3] - base[3], got[4] - base[4],
               share * 100, star ? " STAR" : "");
    return 1;
}

/* a monster moving to another kingdom keeps its star */
int hook_f_main_8003B8EC(Ctx *c) {
    static int inside;
    if (inside || !stars_on()) return 0;
    int star = star_of(c->r[4]);
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_main_8003B8EC(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    if (star && c->r[2] == 1) {                        /* moved: a2 = its new record */
        wr8(c->r[6] + 0x15, rd8(c->r[6] + 0x15) | STAR_BIT);
        if (trace_on()) rt_log("[star] moved to %08X", c->r[6]);
    }
    return 1;
}

static int s_boost;   /* inside a starred monster's level-up */

int hook_f_main_800358A4(Ctx *c) {
    if (!stars_on()) return 0;
 u32 u = c->r[4];
    if (s_boost || (rd32(u) & 2)) return 0;             /* a knight */
    u32 rec = MON_TABLE + rd8(u + 0x27) * MON_KINGDOM + rd8(u + 0x28) * MON_SIZE;
    if (rd8(u + 0x27) >= 6 || rd8(u + 0x28) >= 140) return 0;
    if (!star_of(rec)) {
        if (trace_on()) rt_log("[star] level-up rec %08X (no star)", rec);
        return 0;
    }
    u32 sp = c->r[29], ra = c->r[31];
    s_boost = 1;
    f_main_800358A4(c);
    s_boost = 0;
    c->r[29] = sp; c->r[31] = ra;
    if (trace_on() && c->r[2])
        rt_log("[star] level-up rec %08X (best of 3): HP %+d MP %+d STR %+d INT %+d AGI %+d", rec,
               (s16)rd16(0x800AF818), (s16)rd16(0x800AF81A), rd8(0x800AF81D), rd8(0x800AF81E), rd8(0x800AF81F));
    return 1;
}

/* the game's RNG: in a starred monster's level-up, the best of 3 values */
int hook_f_main_8001FD94(Ctx *c) {
    static int inside, rtrace = -1;
    if (rtrace < 0) rtrace = env_on("BRIG_RNGTRACE", 0);
    if (inside) return 0;
    if (rtrace) rt_log("[rng] from %08X", c->r[31]);
    if (!s_boost) return 0;
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1;
    s32 best = -1;
    for (int i = 0; i < 3; i++) {
        c->r[29] = sp; c->r[31] = ra;
        f_main_8001FD94(c);
        if ((s32)c->r[2] > best) best = (s32)c->r[2];
    }
    inside = 0;
    c->r[29] = sp; c->r[31] = ra; c->r[2] = (u32)best;
    return 1;
}

/* A monster's name in front of a star.
 * Every screen that shows a monster's name first turns it into full-width text (main 80020C58: a0 = its
 * record, whose +0..7 is the name, a1 = a buffer, 24 bytes), then draws that buffer with the glyph cell
 * font, or copies it into a message (the dialogue font has no star: "Tartar is level 2 now!" stays as
 * it is). So the buffer is left as the game made it; when a string draw (8001FDE8 & co, a0 = the string)
 * is given a buffer still holding a starred monster's name, it draws a copy with the cell font's own "★"
 * (SJIS 81 9A, glyph 0x5E) in front instead: the name moves one letter right. Without a star nothing
 * changes. The copies live in low RAM the emulated BIOS leaves unused. */
#define NAME_SLOTS 8
#define NAME_COPY  0x80009000u                       /* 4 copies of 32 bytes, in turn */
static struct { u32 buf, rec; u8 text[24]; } s_names[NAME_SLOTS];

void f_main_80020C58(Ctx *c);
int hook_f_main_80020C58(Ctx *c) {
    static int inside;
    if (inside || !stars_on()) return 0;
    u32 rec = c->r[4], buf = c->r[5];
    int k = -1;
    for (int i = 0; i < NAME_SLOTS; i++) if (s_names[i].buf == buf) k = i;
    int star = rec >= MON_TABLE && rec < MON_TABLE + 6 * MON_KINGDOM && (rec - MON_TABLE) % MON_KINGDOM % MON_SIZE == 0
               && star_of(rec);
    if (!star) { if (k >= 0) s_names[k].buf = 0; return 0; }
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_main_80020C58(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    if (k < 0) { static int next; k = next; next = (next + 1) % NAME_SLOTS; }
    s_names[k].buf = buf; s_names[k].rec = rec;
    for (int i = 0; i < 24; i++) s_names[k].text[i] = (u8)rd8(buf + i);
    if (trace_on()) rt_log("[star] name of %08X into %08X (ra %08X)", rec, buf, ra);
    return 1;
}

/* a string draw: a starred monster's name is drawn from a copy with the star in front */
static void name_draw(Ctx *c) {
    u32 a = c->r[4];
    for (int i = 0; i < NAME_SLOTS; i++) {
        if (!s_names[i].buf || s_names[i].buf != a) continue;
        int n = 0, same = 1;
        while (n < 20 && s_names[i].text[n]) n++;
        for (int j = 0; j <= n && same; j++) same = rd8(a + j) == s_names[i].text[j];
        if (!same || !star_of(s_names[i].rec)) { s_names[i].buf = 0; return; }
        static int turn;
        u32 copy = NAME_COPY + (u32)(turn++ & 3) * 32;
        wr8(copy, 0x81); wr8(copy + 1, 0x9A);
        for (int j = 0; j <= n; j++) wr8(copy + 2 + j, s_names[i].text[j]);
        c->r[4] = copy;
        return;
    }
}

/* Stars on the memory card.
 * The game saves each monster in 20 bytes without its flags byte (load: main 80048864 sets it to 1),
 * so the star would be lost. A save file (BISLPS-02661BRI_GE1..3, 3 blocks) is a 0x100 header, the
 * game's data (its size at data +0xA), a 1-byte XOR of the data, then bytes the game never writes or
 * reads (it writes size + 0x101 rounded up to 128). After the game writes a save (main 80047AC0: a0
 * port, a1 file name, a2 the buffer) the star list goes there; after a save is unpacked it is read back
 * from the file the game read (main 80047B04 has the same arguments). The original game and emulators
 * ignore it.
 * Block (as small as it can be: after the biggest save, a battle's, about 109 bytes are left):
 *   the save's XOR byte and the low byte of its size (a block left from an older, longer save is not
 *   taken), a tag, the stars, an XOR of the block. Tag < 0x80: a bitmap of that many bytes, bit v for
 *   monster v = kingdom * 140 + index (840 monsters: 105 bytes, trailing zero bytes left out), so
 *   every monster of every kingdom can have its star; tag >= 0x80: tag - 0x80 monsters of 10 bits each,
 *   when fewer stars make that shorter. */
int memcard_file_bytes(u32 chan, const char *name, u32 ofs, u8 *buf, u32 bytes, int write);
#define SAVE_FILE_SIZE 0x6000u
#define MON_ALL 840
#define BLK_MAX (4 + 105 + 1)
static int save_name(u32 a, char *out) {
    static const char base[] = "BISLPS-02661BRI_GE";
    int i = 0;
    for (; i < 20; i++) { out[i] = (char)rd8(a + i); if (!out[i]) break; }
    out[20] = 0;
    return !strncmp(out, base, 18) && out[18] >= '1' && out[18] <= '3' && out[19] == 0;
}
static u32 mon_rec(u32 v) { return MON_TABLE + v / 140 * MON_KINGDOM + v % 140 * MON_SIZE; }

void f_main_80047AC0(Ctx *c);
int hook_f_main_80047AC0(Ctx *c) {
    static int inside;
    if (inside) return 0;
    char name[24];
    u32 chan = c->r[4] ? 0x10 : 0, buf = c->r[6];
    int ours = save_name(c->r[5], name);
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_main_80047AC0(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    if (!ours || c->r[2] == 0) return 1;
    u32 data = buf + 0x100, size = rd16(data + 0xA), ofs = 0x100 + size + 1;
    u32 tail = items_card_room();                      /* the file's last bytes: the stock of the new item (items.c) */
    if (ofs + tail <= SAVE_FILE_SIZE) {
        u8 ib[32];
        items_card_block(ib, (u8)rd8(data + size), (u8)size);
        memcard_file_bytes(chan, name, SAVE_FILE_SIZE - tail, ib, tail, 1);
    }
    if (!stars_on() || ofs + 4 + tail > SAVE_FILE_SIZE) return 1;
    u32 room = SAVE_FILE_SIZE - ofs - 4 - tail;         /* bytes for the stars */
    u8 bits[105] = {0}; u16 list[MON_ALL]; u32 n = 0, nb = 0;
    for (u32 v = 0; v < MON_ALL; v++) {
        u32 rec = mon_rec(v);
        if ((rd8(rec + 0x15) & 1) && star_of(rec)) { bits[v >> 3] |= (u8)(1 << (v & 7)); list[n++] = (u16)v; nb = (v >> 3) + 1; }
    }
    u32 nl = (n * 10 + 7) / 8;
    u8 blk[BLK_MAX + 8] = {0};
    blk[0] = (u8)rd8(data + size); blk[1] = (u8)size;
    u32 len, kept = n;
    if (n < 0x80 && nl < nb && nl <= room) {            /* the list: 10 bits a monster */
        blk[2] = (u8)(0x80 + n);
        for (u32 j = 0; j < n; j++)
            for (int b = 0; b < 10; b++) if (list[j] >> b & 1) blk[3 + (j * 10 + b) / 8] |= (u8)(1 << ((j * 10 + b) % 8));
        len = 3 + nl;
    } else {                                            /* the bitmap (cut where the room ends) */
        if (nb > room) { nb = room; kept = 0; for (u32 v = 0; v < nb * 8; v++) kept += bits[v >> 3] >> (v & 7) & 1; }
        blk[2] = (u8)nb;
        memcpy(blk + 3, bits, nb);
        len = 3 + nb;
    }
    u8 x = 0;
    for (u32 i = 0; i < len; i++) x ^= blk[i];
    blk[len] = x;
    int ok = memcard_file_bytes(chan, name, ofs, blk, len + 1, 1);
    if (trace_on() || kept < n)
        rt_log("[star] %s: %u stars saved (%u bytes at %X)%s%s", name, kept, len + 1, ofs, kept < n ? ", NOT ALL: no room" : "", ok ? "" : " (failed)");
    return 1;
}

static u32 s_read_chan; static char s_read_name[24]; static int s_read_ok;
void hook_f_main_80047B04(Ctx *c) {
    s_read_ok = save_name(c->r[5], s_read_name);
    s_read_chan = c->r[4] ? 0x10 : 0;
}

void f_main_80048864(Ctx *c);
int hook_f_main_80048864(Ctx *c) {
    static int inside;
    if (!inside) timelimit_forget();   /* (timelimit.c: the save brings its own turns left) */
    if (inside) return 0;
    u32 data = c->r[4];
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_main_80048864(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    {                                                   /* the new item's stock (items.c), at the file's end */
        u32 size = rd16(data + 0xA), tail = items_card_room();
        u8 ib[32];
        int got = s_read_ok && 0x100 + size + 1 + tail <= SAVE_FILE_SIZE &&
                  memcard_file_bytes(s_read_chan, s_read_name, SAVE_FILE_SIZE - tail, ib, tail, 0);
        items_card_read(got ? ib : NULL, (u8)rd8(data + size), (u8)size);
    }
    if (!stars_on()) return 1;
    for (u32 v = 0; v < MON_ALL; v++) wr8(mon_rec(v) + 0x15, rd8(mon_rec(v) + 0x15) & ~STAR_BIT);   /* only from the block */
    if (!s_read_ok) return 1;
    u32 size = rd16(data + 0xA), ofs = 0x100 + size + 1;
    u8 blk[BLK_MAX + 8];
    if (ofs + 4 > SAVE_FILE_SIZE || !memcard_file_bytes(s_read_chan, s_read_name, ofs, blk, 3, 0)) return 1;
    u32 tag = blk[2], len = 3 + (tag >= 0x80 ? ((tag - 0x80) * 10 + 7) / 8 : tag);
    if (blk[0] != (u8)rd8(data + size) || blk[1] != (u8)size || (tag < 0x80 && tag > 105) || len + 1 > BLK_MAX ||
        ofs + len + 1 > SAVE_FILE_SIZE || !memcard_file_bytes(s_read_chan, s_read_name, ofs, blk, len + 1, 0)) {
        if (trace_on()) rt_log("[star] %s: no star list", s_read_name);
        return 1;
    }
    u8 x = 0;
    for (u32 i = 0; i < len; i++) x ^= blk[i];
    if (x != blk[len]) { if (trace_on()) rt_log("[star] %s: no star list (check)", s_read_name); return 1; }
    u32 n = 0;
    if (tag >= 0x80) {
        for (u32 j = 0; j < tag - 0x80; j++) {
            u32 v = 0;
            for (int b = 0; b < 10; b++) v |= (u32)(blk[3 + (j * 10 + b) / 8] >> ((j * 10 + b) % 8) & 1) << b;
            if (v < MON_ALL && (rd8(mon_rec(v) + 0x15) & 1)) { wr8(mon_rec(v) + 0x15, rd8(mon_rec(v) + 0x15) | STAR_BIT); n++; }
        }
    } else {
        for (u32 v = 0; v < tag * 8 && v < MON_ALL; v++)
            if ((blk[3 + (v >> 3)] >> (v & 7) & 1) && (rd8(mon_rec(v) + 0x15) & 1)) { wr8(mon_rec(v) + 0x15, rd8(mon_rec(v) + 0x15) | STAR_BIT); n++; }
    }
    if (trace_on()) rt_log("[star] %s: %u stars loaded", s_read_name, n);
    return 1;
}

/* debug: BRIG_TEXTTRACE=1 logs the game's string draws (main 8001FDE8 & co: a0 = the string) */
static void text_trace(Ctx *c, const char *fn) {
    static int on = -1;
    if (on < 0) on = env_on("BRIG_TEXTTRACE", 0);
    if (!on) return;
    char s[40]; int n = 0;
    for (u32 a = c->r[4]; n < 39; a++) { u8 b = rd8(a); if (!b) break; s[n++] = b >= 32 && b < 127 ? b : '.'; }
    s[n] = 0;
    rt_log("[text] %s a0 %08X a1 %d a2 %d ra %08X \"%s\"", fn, c->r[4], (s32)c->r[5], (s32)c->r[6], c->r[31], s);
}
#define PKT_PTR 0x800A6754u   /* the game's next free GPU packet (each character's sprite is put there) */
/* the star in gold (a starred monster's name, or a new item's name: items_star_name, items.c): the
 * game draws each character as a raw textured sprite (its colour unused); the star's sprite (the leftmost of the name: a font drawn right to left puts it last) is made a
 * modulated one, its white turned gold and its dark edge kept dark. BRIG_STAR_RGB=rrggbb sets the tint
 * (0x80 = as drawn; 808080 = white, like the name) */
static void star_tint(u32 p0, u32 p1) {
    static u32 rgb = 0xFFFFFFFF;
    if (rgb == 0xFFFFFFFF) { const char *e = getenv("BRIG_STAR_RGB"); rgb = e && *e ? (u32)strtoul(e, NULL, 16) : 0x907020; }
    u32 best = 0; int bx = 0x7FFF;
    for (u32 p = p0; p + 20 <= p1 && p - p0 < 0x1000; ) {
        u32 n = rd32(p) >> 24; u8 code = rd8(p + 7);
        if ((code & 0xE4) == 0x64 && n >= 3) { int x = (s16)rd16(p + 8); if (x < bx) { bx = x; best = p; } }
        p += 4 + 4 * (n ? n : 1);
    }
    if (!best) return;
    wr8(best + 4, (u8)(rgb >> 16)); wr8(best + 5, (u8)(rgb >> 8)); wr8(best + 6, (u8)rgb);
    wr8(best + 7, rd8(best + 7) & ~1);   /* modulated, not raw */
}
#define STRING_DRAW(A) \
void f_main_##A(Ctx *c); \
int hook_f_main_##A(Ctx *c) { \
    static int inside; \
    if (inside) return 0; \
    items_desc(c); \
    if (0x##A##u == 0x80020754u) layout_string_draw(c); \
    text_trace(c, #A); \
    u32 a0 = c->r[4]; \
    if (stars_on()) name_draw(c); \
    if (c->r[4] == a0 && !items_star_name(a0)) return 0; \
    u32 sp = c->r[29], ra = c->r[31], p0 = rd32(PKT_PTR); \
    inside = 1; f_main_##A(c); inside = 0; \
    c->r[29] = sp; c->r[31] = ra; \
    star_tint(p0, rd32(PKT_PTR)); \
    return 1; \
}
STRING_DRAW(8001FDE8)
STRING_DRAW(8001FF64)
STRING_DRAW(8002025C)
STRING_DRAW(80020470)
STRING_DRAW(800205B4)
STRING_DRAW(80020754)
