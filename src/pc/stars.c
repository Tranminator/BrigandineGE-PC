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
