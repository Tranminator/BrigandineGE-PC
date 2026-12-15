/* Rulers start at level 1 (F2 > System, off by default): in a new game, the player's ruler and the
 * ruler's lieutenant start at level 1, EXP 0. Computer kingdoms are left exactly as in the game.
 *
 * The game: knight table 0x800973B0, 40 bytes each (+4 class, +5 level, +6 EXP u16 (a running total),
 * +8 HP u16, +10 MP u16, +12/13/14 STR/INT/AGI, +32 kingdom). Level-ups (main 800358A4) grow a unit by
 * its class's row of D_8009C5B4 (HP index, MP index, STR, INT, AGI grade); HP and MP rolls are
 * min + 0..span from D_8009D93C / D_8009D948 (2 bytes per index). Class tiers change at level 10 and 20
 * (every knight of the game's data sits in tier 1 at levels 1-9, tier 2 at 10-19, tier 3 from 20).
 * SELECT RULER (overlay 3, 800B881C) writes the player's kingdom to 0x800A5FEC and sets bit 0 of the
 * kingdom record's +7 (g_Kingdoms 0x800ADD38, 158 bytes each): a kingdom a player commands.
 *
 * The level-1 values (a fixed rule, the same in every game):
 *   - HP / MP: each level above 1 taken back at the class's average roll, along the class line the game
 *     built the knight with (tier 1 class for levels 1-9, tier 2 for 10-19, tier 3 from 20): the rulers'
 *     own classes grow faster than the knights they were made from, so they are not used for this.
 *     The game's class lines (ov1 800CBED8): Black Knight <- Berserker, Paladin <- Knight, Shogun <-
 *     Samurai, each from Fighter or Barbarian. Dryst keeps Fighter, Knight, Black Knight (more HP).
 *   - STR + INT + AGI = 192 (Lance's level-1 total, the anchor), split in proportion to the knight's own
 *     STR / INT / AGI.
 *   - Rune Power (+16 u16: with the 2 items' +14 it bounds the total Cost of the monsters the knight
 *     leads, ov1 800C44A0 / 800C43DC): each level taken back at its average gain. A level-up adds
 *     0..2 + 7 / 6 / 5 / 3 by the high nibble 1 / 2 / 3 / 4 of +15 (main 800358A4), so 1 + that.
 *     Low results are the game's own design: knights like Esclados or Shred come out as low.
 *   - Class: a knight of a base class (Gereint, Guinglain, Kiloph) takes the tier-1 class of its line,
 *     like any knight at level 1 (Samurai and Knight go back to Fighter), and its class line byte
 *     (+0x18 + line, high nibble its place in the line, low nibble its stars, D_8009B32C) gets that
 *     class's place and no stars; an item the class may not wear goes to the kingdom's stock, as the
 *     game does after a class change (ov1 800C8374). Special classes are kept.
 * Later level-ups are the game's own.
 *
 * When: SELECT RULER's Yes / No (state 20) arms it, with a copy of the 12 knights' records as they are
 * then; the first frame in the game (strategy or battle overlay) applies it if those records are still
 * that copy (a new game's table, not a continued game or a loaded state). Debug: BRIG_STARTLV_TRACE=1. */
#include "rt.h"
#include "settings.h"
#include "cheats.h"
#include "startlv.h"
#include <stdlib.h>
#include <string.h>

#define KNIGHTS      0x800973B0u
#define KNIGHT_SIZE  40u
#define GROWTH       0x8009C5B4u   /* 5 bytes per class */
#define HP_ROLL      0x8009D93Cu   /* min, span per index */
#define MP_ROLL      0x8009D948u
#define KINGDOMS     0x800ADD38u
#define KINGDOM_SIZE 158u
#define OVERLAY_ID   0x800B6838u
#define TITLE_OVL    7u
#define RULER_STATE  0x800C6B44u   /* SELECT RULER: 10 = choosing, 20 = the Yes / No */
#define ANCHOR       192           /* Lance's STR + INT + AGI at level 1 */
#define CLASS_LINE   0x8009B32Cu   /* per base class: high nibble its place in its line, low the line */
#define N_BASE       36            /* classes 0-35 are the base classes */
#define ITEMS        0x80081BCCu   /* 20 bytes per item, +4 type */
#define CLASS_MASK   0x800DA768u   /* ov1: per class, a bit per item type it may wear */
#define FIGHTER_MASK 0x003A800Au   /* class 0's mask: ov1 is in */

/* the rulers and their lieutenants: knight, its class at the start (a check), and the class line by
 * tier the game built it with */
static const struct { u8 knight, cls, line[3]; } KNIGHT[] = {
    {  0,  36, {  36,  36,  36 } },  /* Lance (Prince), level 1 already */
    {  1,  38, {  33,  34,  35 } },  /* Lyonesse (Queen): Cleric, Lector, Saint */
    {  2,  37, {   0,   3,   4 } },  /* Vaynard (Lord): Fighter, Samurai, Shogun */
    {  3,  39, {   8,   9,  10 } },  /* Cai (Runeweaver): Pyromancer, Elementist, Rune Caster */
    {  4,  41, {   0,   2,   7 } },  /* Zemeckis (Emperor): Fighter, Berserker, Black Knight (the game's line) */
    {  5,  40, {   0,   5,   7 } },  /* Dryst (Mad Monarch): Fighter, Knight, Black Knight (kept so: user's choice) */
    {  6,  42, {   0,   2,   7 } },  /* Cador (Death Knight), Zemeckis's lieutenant: as Zemeckis */
    {  9, 105, {  23,  26,  27 } },  /* Iria (Killer Doll), Dryst's: Scout, Lancer, Valkyrie */
    { 10,   3, {   0,   3,   4 } },  /* Gereint (Samurai), Lance's: back to Fighter */
    { 12,   1, {   1,   2,   2 } },  /* Kiloph (Barbarian), Lyonesse's: stays Barbarian */
    { 13,   5, {   0,   5,   6 } },  /* Guinglain (Knight), Vaynard's: back to Fighter */
    { 14, 106, {   0,   5,   6 } },  /* Dinadan (Blade Master), Cai's: Fighter, Knight, Paladin */
};
#define N_KNIGHT (int)(sizeof KNIGHT / sizeof KNIGHT[0])

static int trace(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("BRIG_STARTLV_TRACE"); on = e && *e && *e != '0'; }
    return on;
}

static u32 rec(int i) { return KNIGHTS + KNIGHT[i].knight * KNIGHT_SIZE; }

/* twice the average roll of a growth index (min + span / 2) */
static int avg2(u32 table, int idx) { return idx ? 2 * rd8(table + idx * 2) + rd8(table + idx * 2 + 1) : 0; }

/* the HP / MP taken back from level lv to 1 along the knight's class line, rounded half up */
static void level_back(int i, int lv, int *hp, int *mp) {
    int h = 0, m = 0;
    for (int from = lv - 1; from >= 1; from--) {          /* the level-up from `from` to from + 1 */
        int c = KNIGHT[i].line[from < 10 ? 0 : from < 20 ? 1 : 2];
        h += avg2(HP_ROLL, rd8(GROWTH + c * 5));
        m += avg2(MP_ROLL, rd8(GROWTH + c * 5 + 1));
    }
    *hp = (h + 1) / 2;
    *mp = (m + 1) / 2;
}

/* STR / INT / AGI scaled to the anchor's total, largest remainders get the rounding */
static void split(const int in[3], int out[3]) {
    int sum = in[0] + in[1] + in[2], left = ANCHOR, rem[3];
    if (sum <= 0) { out[0] = out[1] = ANCHOR / 3; out[2] = ANCHOR - 2 * (ANCHOR / 3); return; }
    for (int k = 0; k < 3; k++) {
        out[k] = in[k] * ANCHOR / sum;
        rem[k] = in[k] * ANCHOR % sum;
        left -= out[k];
    }
    while (left-- > 0) {
        int best = 0;
        for (int k = 1; k < 3; k++) if (rem[k] > rem[best]) best = k;
        out[best]++; rem[best] = -1;
    }
}

/* the average Rune Power a level-up adds (main 800358A4) */
static int rune_gain(u32 r) {
    switch (rd8(r + 15) & 0xF0) {
    case 0x10: return 8;
    case 0x20: return 7;
    case 0x30: return 6;
    case 0x40: return 4;
    default:   return 1;
    }
}

/* as the game after a class change (ov1 800C8374): an item the new class may not wear goes back to the
 * kingdom's stock (kingdom record +8 + item) */
static void unequip(u32 r, int cls) {
    if (rd32(CLASS_MASK) != FIGHTER_MASK) { if (trace()) rt_log("[startlv] class masks not loaded: items kept"); return; }
    u32 mask = rd32(CLASS_MASK + cls * 4u);
    for (int s = 0; s < 2; s++) {
        int it = rd8(r + 0x1C + s);
        if (it == 0xFF || it >= 148 || (mask >> rd8(ITEMS + it * 20u + 4) & 1)) continue;
        u32 stock = KINGDOMS + rd8(r + 32) * KINGDOM_SIZE + 8 + it;
        wr8(r + 0x1C + s, 0xFF);
        if (rd8(stock) < 99) wr8(stock, (u8)(rd8(stock) + 1));
        if (trace()) rt_log("[startlv] knight %u: item %d back to the stock", (r - KNIGHTS) / KNIGHT_SIZE, it);
    }
}

static void apply(int i) {
    u32 r = rec(i);
    int lv = rd8(r + 5), hp = rd16(r + 8), mp = rd16(r + 10), rp = rd16(r + 16);
    int st[3] = { rd8(r + 12), rd8(r + 13), rd8(r + 14) }, ns[3], dh, dm;
    level_back(i, lv, &dh, &dm);
    split(st, ns);
    int nhp = hp - dh > 1 ? hp - dh : 1, nmp = mp - dm > 0 ? mp - dm : 0;
    int nrp = rp - (lv - 1) * rune_gain(r);
    if (nrp < 0) nrp = 0;
    wr8(r + 5, 1);
    wr16(r + 6, 0);
    wr16(r + 8, (u16)nhp);
    wr16(r + 10, (u16)nmp);
    wr16(r + 16, (u16)nrp);
    for (int k = 0; k < 3; k++) wr8(r + 12 + k, (u8)(ns[k] > 200 ? 200 : ns[k]));
    /* a base-class knight goes back down its class tree: the tier-1 class of its line, as a knight new
     * at level 1 (its line byte at that class's place, no stars). Special classes stay as they are. */
    int cls = KNIGHT[i].cls, ncls = cls, line = -1, lb = 0;
    if (cls < N_BASE) {
        ncls = KNIGHT[i].line[0];
        int t = rd8(CLASS_LINE + ncls);
        line = t & 0x0F;
        lb = rd8(r + 0x18 + line);
        wr8(r + 4, (u8)ncls);
        wr8(r + 0x18 + line, (u8)(t & 0xF0));
        unequip(r, ncls);
    }
    if (trace() && line >= 0)
        rt_log("[startlv] knight %d: class %d -> %d, line %d byte %02x -> %02x", KNIGHT[i].knight, cls, ncls,
               line, lb, rd8(r + 0x18 + line));
    if (trace())
        rt_log("[startlv] knight %d (kingdom %d): level %d -> 1, HP %d -> %d, MP %d -> %d, STR/INT/AGI %d/%d/%d -> %d/%d/%d, Rune Power %d -> %d",
               KNIGHT[i].knight, rd8(r + 32), lv, hp, nhp, mp, nmp, st[0], st[1], st[2], ns[0], ns[1], ns[2], rp, nrp);
}

static int s_armed;
static u8 s_copy[N_KNIGHT][KNIGHT_SIZE];

static void take_copy(void) {
    for (int i = 0; i < N_KNIGHT; i++)
        for (u32 b = 0; b < KNIGHT_SIZE; b++) s_copy[i][b] = rd8(rec(i) + b);
}
static int same_as_copy(void) {
    for (int i = 0; i < N_KNIGHT; i++)
        for (u32 b = 0; b < KNIGHT_SIZE; b++) if (s_copy[i][b] != rd8(rec(i) + b)) return 0;
    return 1;
}

void startlv_vblank(void) {
    u32 ov = rd32(OVERLAY_ID);
    if (ov == TITLE_OVL) {
        if (rd32(RULER_STATE) == 20) {
            if (!s_armed && trace()) rt_log("[startlv] SELECT RULER: armed");
            s_armed = 1;
            take_copy();
        }
        return;
    }
    if (!s_armed || !cheat_in_game()) return;
    s_armed = 0;
    if (!g_settings.start_level1) { if (trace()) rt_log("[startlv] new game, option off"); return; }
    if (!same_as_copy()) { if (trace()) rt_log("[startlv] knights changed since SELECT RULER: not a new game, left alone"); return; }
    for (int i = 0; i < N_KNIGHT; i++) {
        u32 r = rec(i);
        int k = rd8(r + 32);
        if (rd8(r + 4) != KNIGHT[i].cls || k >= 6) continue;
        if (!(rd8(KINGDOMS + k * KINGDOM_SIZE + 7) & 1)) continue;   /* a computer kingdom */
        apply(i);
    }
}
