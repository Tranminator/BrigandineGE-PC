/* Special classes change class (F2 > System, off by default): the player's rulers and the special-class
 * lieutenants (Lance, Lyonesse, Vaynard, Cai, Zemeckis, Dryst, Cador, Iria, Dinadan) may take a base
 * class like any knight, train it to expert, go up its line, and come back to their own class at any
 * time. Computer kingdoms keep the game's rule (their special classes never change).
 *
 * The game: CLASS (ov1 800CB23C) lists the classes a knight may take with ov1 800CBED8(knight): the
 * current class first, then each class line's (knight +0x18 warriors, +0x19 mages, +0x1A priests, +0x1B
 * rangers; high nibble = the knight's place in that line, low = its stars) next classes, by stats for a
 * base class, by level 10 / 20 and 5 / 10 stars for the next tiers (ov1 800CC55C adds one; D_800DC644
 * bit 1 = a sideways change, bit 2 = a higher tier, the function's result). Right after the current
 * class it stops for a special class (class table 0x800999EC, 48 bytes, +0x2D bit 8): this file lets
 * the lines through for the knights above, then adds their own class when they wear another.
 * A level-up gives a star to the line of a base class only (main 80035EB8, class < 36); in battle the
 * spells and skills of every class with enough stars join the current class's (main 8003115C), for any
 * class, so what was trained stays when the knight comes back.
 * ov1 800CBCBC(knight, class) puts a class on and moves the line byte by D_8009B32C[class], a table of
 * the 36 base classes only: a special class is put on here without touching the lines.
 *
 * Their own class: Lance is Prince until the story crowns him (ov1 800BD620 sets story flag 0x3F and
 * writes King to his class, whatever he wears), then King. Dryst is Mad Monarch until the same check
 * finds him at level 30 or more on the strategy map (flag 0x55, Mad Tyrant written the same way).
 * Story flags: main 80034308, bits from 0x800ADB30. Debug: BRIG_CLASSCHG_TRACE=1. */
#include "rt.h"
#include "settings.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KNIGHTS      0x800973B0u
#define KNIGHT_SIZE  40u
#define CLASSES      0x800999ECu   /* 48 bytes per class */
#define KINGDOMS     0x800ADD38u
#define KINGDOM_SIZE 158u
#define STORY_FLAGS  0x800ADB30u
#define CHANGE_BITS  0x800DC644u   /* ov1: D_800DC644, the list's result */
#define LIST_COUNT   0x800DC890u
#define LIST         0x800DC870u
#define SPECIAL_BIT  0x08          /* class +0x2D */

static const struct { u8 knight, own, crowned, flag; } KNIGHT[] = {
    {  0,  36, 103, 0x3F },   /* Lance: Prince, King once crowned */
    {  1,  38,   0,    0 },   /* Lyonesse: Queen */
    {  2,  37,   0,    0 },   /* Vaynard: Lord */
    {  3,  39,   0,    0 },   /* Cai: Runeweaver */
    {  4,  41,   0,    0 },   /* Zemeckis: Emperor */
    {  5,  40, 104, 0x55 },   /* Dryst: Mad Monarch, Mad Tyrant from level 30 */
    {  6,  42,   0,    0 },   /* Cador: Death Knight */
    {  9, 105,   0,    0 },   /* Iria: Killer Doll */
    { 14, 106,   0,    0 },   /* Dinadan: Blade Master */
};
#define N_KNIGHT (int)(sizeof KNIGHT / sizeof KNIGHT[0])

static int trace(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("BRIG_CLASSCHG_TRACE"); on = e && *e && *e != '0'; }
    return on;
}

static int story_flag(int f) { return (rd32(STORY_FLAGS + (u32)(f >> 5) * 4) >> (f & 31)) & 1; }

/* the knight's place in KNIGHT[], or -1 */
static int find(u32 k) {
    if (k < KNIGHTS) return -1;
    u32 off = k - KNIGHTS;
    if (off % KNIGHT_SIZE) return -1;
    for (int i = 0; i < N_KNIGHT; i++)
        if (KNIGHT[i].knight == off / KNIGHT_SIZE) return i;
    return -1;
}

static int players(u32 k) {
    u8 kd = rd8(k + 32);
    if (kd >= 6) return 0;
    u8 b = rd8(KINGDOMS + kd * KINGDOM_SIZE + 7);
    return b != 0xFF && (b & 1);
}

static int own_class(int i) {
    return KNIGHT[i].flag && story_flag(KNIGHT[i].flag) ? KNIGHT[i].crowned : KNIGHT[i].own;
}

void f_ov1_800CBED8(Ctx *c);
void f_ov1_800CC55C(Ctx *c);

/* ov1 800CBED8(knight): the classes CLASS offers */
int hook_f_ov1_800CBED8(Ctx *c) {
    static int inside;
    if (inside || !g_settings.special_class_change) return 0;
    u32 k = c->r[4];
    int i = find(k);
    if (i < 0 || !players(k)) return 0;
    u8 cls = rd8(k + 4);
    u32 flags = CLASSES + cls * 48u + 0x2D;
    u8 f = rd8(flags);
    u32 ra = c->r[31];
    wr8(flags, f & ~SPECIAL_BIT);                      /* the lines are looked at, as for any knight */
    inside = 1; f_ov1_800CBED8(c); inside = 0;
    wr8(flags, f);
    int own = own_class(i);
    if (cls != own) {                                   /* back to the knight's own class, any time */
        c->r[4] = (u32)own; c->r[5] = k;
        f_ov1_800CC55C(c);
    }
    c->r[31] = ra;
    c->r[2] = rd32(CHANGE_BITS);
    if (trace()) {
        char s[96] = ""; int n = 0, cnt = (int)rd32(LIST_COUNT);
        for (int j = 0; j < cnt && j < 24 && n < 88; j++) n += snprintf(s + n, sizeof s - (size_t)n, " %u", rd8(LIST + j));
        static char last[N_KNIGHT][96];                   /* asked every frame by the CLASS grid: changes only */
        if (strcmp(last[i], s)) {
            snprintf(last[i], sizeof last[i], "%s", s);
            rt_log("[classchg] knight %u class %u (own %d): list%s, bits %u", KNIGHT[i].knight, cls, own, s, rd32(CHANGE_BITS));
        }
    }
    return 1;
}

void f_ov1_800CBDB0(Ctx *c);
void f_main_8003115C(Ctx *c);

#define UNIT        0x800ADC48u    /* ov1: the unit CLASS is open on; +4 0 = knight, +6 knight, +7 class */
#define MENU_FLAGS  0x800A67BCu

/* ov1 800CBDB0: a monster's class list. ov1 800CAED0, opening the CLASS window, takes the monster way
 * for class 44 and up, and King, Mad Tyrant, Killer Doll and Blade Master (103-106) are past it: the
 * game never opened the window on them. Everything else there tells knight from monster by UNIT +4, so
 * a knight sent this way gets what 800CAED0 does for a knight. */
int hook_f_ov1_800CBDB0(Ctx *c) {
    if (c->r[31] != 0x800CAFA8u || rd8(UNIT + 4) != 0) return 0;
    u32 ra = c->r[31];
    u32 k = KNIGHTS + rd8(UNIT + 6) * KNIGHT_SIZE;
    c->r[4] = k; c->r[31] = 0x800CAF40u; f_ov1_800CBED8(c);
    c->r[4] = k; c->r[31] = 0x800CAF48u; f_main_8003115C(c);
    wr32(MENU_FLAGS, rd32(MENU_FLAGS) & ~0x10u);
    if (trace()) rt_log("[classchg] CLASS window on knight %u (class %u): knight way", rd8(UNIT + 6), rd8(UNIT + 7));
    c->r[31] = ra;
    return 1;
}

/* ov1 800CBCBC(knight, class): a special class goes on without moving a class line (D_8009B32C has the
 * 36 base classes only) */
int hook_f_ov1_800CBCBC(Ctx *c) {
    u32 k = c->r[4], cls = c->r[5];
    if (cls < 36) return 0;
    wr8(k + 4, (u8)cls);
    if (trace()) rt_log("[classchg] knight %u -> class %u", (k - KNIGHTS) / KNIGHT_SIZE, cls);
    return 1;
}
