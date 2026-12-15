/* New items: the game's item table moved to free RAM with room after its 148 items, and the first new
 * one, Brigandine (a gold star before its name: STAR_CHAR below), a heavy armor nobody wears at first.
 *
 * The game: the item table is main EXE data at 0x80081BCC, 148 items x 20 bytes:
 *   +0 name (pointer), +4 type (0 = used from the ITEM menu, 1..27 = equipment: 2 sword, 0x0F heavy
 *   armor ...), +5 special effect (0xFF = none), +6 STR, +7 INT, +8 AGI, +9 evasion, +10 DEF, +11 HP,
 *   +12 MP, +13 movement, +16 Trait (attack element), +18 Resist.
 * Other data follows it at once, so the table cannot grow where it is. The game reaches it at 33 places,
 * each `lui 0x8008` + `addiu 0x1BCC`; those addiu are hook_list "imm:" entries and here give the base of
 * a copy in low RAM the game never uses (0x8000A000, room for 256 items), so item ids up to 255 (a
 * knight's item slot is one byte) can be read like the game's own.
 *
 * Stock: each ruler's 158-byte block (0x800ADD38 + ruler * 158) has 148 counts, +8 + id; the count of
 * id 148 would be the block's +156, which is other data. Every count is read and written as a byte at
 * offset 8 from block + id, so recomp.py makes each byte access at offset 8 rt.h rd8_o8 / wr8_o8, which
 * send block + 156 reached that way to items_stock148() here (6 bytes in low RAM, STOCK). Lists of the
 * stock stop at id 148 (slti 148): the EQUIP list's (ov1 800CA7D4, hook_list imm:) goes to 149. The
 * game's card save holds 148 counts: the 6 counts of id 148 are kept in the save file after it
 * (items_card_*, called from stars.c, which does the same for the monsters' stars).
 *
 * Knights (static table 0x800973B0, 114 x 40 bytes): +0 name, +4 class, +28 the weapon
 * slot, +29 the armor / accessory slot (0xFF = empty). Brigandine is on no one at first (how it comes
 * into the game is the user's own story, to be added). EQUIP (ov1 800C8530) takes it off and puts it on
 * like any item; who may wear it is the class mask of heavy armor. The computer's AI never picks ids
 * past 147 from the stock.
 * Its description line (EQUIP, ov1 800C9DE4: the item's stats, then the text of its effect code +5 from
 * the table 0x800DA714, drawn by main 800205B4) has one effect text an item; Brigandine's is its own,
 * DESC ("Status immune, Flying"): items_desc() swaps the string when that draw is for its record.
 * Like Pureblood Pin (id 23, effect 0x10) it makes its wearer immune to abnormal status: every status
 * goes on through main 800365E0, which first asks main 800365AC(battle unit, id) whether the unit holds
 * item 23 (+70 / +71 its two items); that function is replaced here so Brigandine counts as the Pin.
 * It also flies, like Volundr's Wings (30) and Wind Riders (136): the game gives flight by those ids, in
 * main 8003C114 (a battle unit from its items: movement type +74 = 0, and unit +0 |= 0x200000 when it
 * was another type) and main 8002C78C (the STATUS / EQUIP copy at 0x800ADC48: items +36 / +37,
 * movement type +28 = 0, changed-marks +34 |= 0x40). Both are replaced here by the game's function and
 * then the same for Brigandine.
 * F2 > System > Brigandine armor (settings golden_brigandine, off by default; BRIG_GOLDEN=0/1): when
 * unticked the armor is taken out of the game (off every knight, out of every stock).
 *
 * Special classes' gear: the classes' item masks are ov1 data 0x800DA768 + class * 4, bit n = item type
 * n. The classes only one knight has (the rulers' 36..41 and their promotions 103 King / 104 Mad Tyrant,
 * 42 Death Knight Cador, 105 Killer Doll Iria, 106 Blade Master Dinadan) have 0x200002, accessories only
 * (types 1 and 0x15). F2 > System > "Special classes: base class equipment" (ruler_gear, on by default;
 * BRIG_RULER_GEAR) gives each the equipment of a base class, plus / minus one item type (SPECIAL_GEAR),
 * for the player's EQUIP and the computer's alike. Nothing else of the class changes.
 * Debug: BRIG_ITEMS_TRACE=1 logs the moves (2: every battle unit); BRIG_GOLDEN_KNIGHT=<name> gives the
 * armor to that knight whenever it is nowhere (tests). */
#include "rt.h"
#include "cheats.h"
#include "settings.h"
#include "gpu.h"
#include "gpu_hw.h"
#include "items.h"
#include <stdlib.h>
#include <string.h>

#define GAME_TABLE   0x80081BCCu
#define GAME_COUNT   148
#define ITEM_SIZE    20
#define TABLE        0x8000A000u                    /* 256 items: up to 0x8000B400 */
#define NAMES        0x8000B400u                    /* the new items' names */
#define DESC         0x8000B420u                    /* Brigandine's effect text */
#define GOLDEN_DESC  "Status immune, Flying"
#define TABLE_LUI    0x80080000u                    /* the game's lui; its addiu 0x1BCC becomes TABLE - this */

#define GOLDEN_ID       148
#define GOLDEN_NAME     "Brigandine"

/* the gold star before its name: the game's ASCII text (the English patch, main 8006F6BC: a character's
 * width from the byte table 0x8006F6C8 + c, its 8x12 cell from the STAY.BIN font sheet at VRAM 960,256,
 * 32 cells a row from 0x21) has an empty last cell, 0x80 (row 3, texel u 248). The star is drawn there
 * (white 1, dark edge 2, as the letters) and given a width, so 0x80 in a name is a star on every
 * screen; stars.c tints it gold (the leftmost sprite of the name), the HD text draws U+2605 there. */
#define STAR_CHAR    0x80
#define WIDTHS       0x8006F6C8u
#define STAR_WIDTH   9
#define SHEET_X      960                            /* the font sheet in VRAM (halfwords) */
#define SHEET_Y      256
#define CELL_X       (SHEET_X + 248 / 4)            /* cell 0x80: row 3 (v 24), u 248: 2 halfwords */
#define CELL_Y       (SHEET_Y + 24)

#define KNIGHTS      0x800973B0u                    /* the knight table: 114 x 40 bytes */
#define KNIGHT_COUNT 114
#define KNIGHT_SIZE  40
#define WEAPON       28                             /* item slots in a knight record */
#define ARMOR        29
#define EQUIP_UNIT   0x800ADC48u                    /* the EQUIP screen's copy of the knight (+0 name) */
#define EMPTY        0xFFu
#define RULERS       0x800ADD38u
#define RULER_SIZE   158
#define ISCALIO      4
#define STOCK        0x8000B480u                    /* the 6 rulers' counts of id 148 (after the names) */
#define CLASS_MASKS  0x800DA768u                    /* ov1 data: item types each class may use */
#define RULER_MASK   0x00200002u                    /* the game's for these classes: accessories (types 1, 0x15) */
#define OLD_GEAR     (RULER_MASK | 1u << 2 | 1u << 0x0F)   /* an earlier build's: + swords, heavy armor */
#define NONE         0xFF
/* the special classes (one knight each) take a base class's equipment, plus one item type and minus one
 * (user's choices, 2026-12-14); the game has no Wizard / Avenger: Rune Caster and Black Knight stand for them */
static const struct { u8 cls, base, extra, drop; } SPECIAL_GEAR[] = {
    { 36, 6, 3, NONE },      /* Prince (Lance): Paladin + great swords */
    { 103, 6, 3, NONE },     /* King (Lance, promoted): as Prince */
    { 37, 3, 5, NONE },      /* Lord (Vaynard): Samurai + axes */
    { 38, 35, 11, NONE },    /* Queen (Lyonesse): Saint + whips */
    { 39, 10, 10, NONE },    /* Runeweaver (Cai): Rune Caster + maces */
    { 40, 7, 5, NONE },      /* Mad Monarch (Dryst): Black Knight + axes */
    { 104, 7, 5, NONE },     /* Mad Tyrant (Dryst, promoted): as Mad Monarch */
    { 41, 7, 3, NONE },      /* Emperor (Zemeckis): Black Knight + great swords */
    { 42, 7, 5, 2 },         /* Death Knight (Cador): Black Knight, axes instead of swords */
    { 105, 27, NONE, NONE }, /* Killer Doll (Iria): Valkyrie */
    { 106, 6, NONE, NONE },  /* Blade Master (Dinadan): Paladin */
};

static int trace(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("BRIG_ITEMS_TRACE"); on = e && *e ? atoi(e) : 0; }
    return on;
}

static void wr_str(u32 a, const char *s) { do wr8(a++, (u8)*s); while (*s++); }

/* the copy is made (again) whenever it is missing or out of date: at boot, after anything that clears low
 * RAM, and after a save state made by a build whose new items differed (KEEP_VER is bumped then) */
#define TABLE_VER    0x8000B3FCu                    /* last word before the names: the copy's version */
#define KEEP_VER     0x49544D06u                    /* "ITM" + 6: its own effect text; Brigandine, star in its name, no Resist (bump on table changes) */
static void table_ready(void) {
    if (rd32(TABLE_VER) == KEEP_VER && rd32(TABLE) == rd32(GAME_TABLE)) return;
    for (u32 i = 0; i < GAME_COUNT * ITEM_SIZE; i += 4) wr32(TABLE + i, rd32(GAME_TABLE + i));
    for (u32 i = GAME_COUNT * ITEM_SIZE; i < 256 * ITEM_SIZE; i += 4) wr32(TABLE + i, 0);
    wr8(NAMES, STAR_CHAR);                          /* "\x80Brigandine": the star, then the name */
    wr_str(NAMES + 1, GOLDEN_NAME);
    wr_str(DESC, GOLDEN_DESC);
    u32 e = TABLE + GOLDEN_ID * ITEM_SIZE;
    wr32(e, NAMES);
    wr8(e + 4, 0x0F);                               /* heavy armor */
    wr8(e + 5, 0x10);                               /* "Immune to abnormal status" (as Pureblood Pin; 800365AC below) */
    wr8(e + 10, 15);                                /* DEF +15 */
    wr8(e + 11, 15);                                /* HP +15 */
    wr32(TABLE_VER, KEEP_VER);                      /* in id 255's record: 0xFF is an empty slot, never read */
    if (trace()) rt_log("[items] table at %08X, %s = id %d", TABLE, GOLDEN_NAME, GOLDEN_ID);
}

/* hook_list "imm:" addiu 0x1BCC (the item table's low half): the moved table; ov1 800CA7D4 slti 148
 * (the EQUIP / ITEM list of the stock): 149 with Brigandine */
int items_imm(u32 addr, s32 *value) {
    if (addr == 0x800CA7D4u && *value == GAME_COUNT) {
        *value = GAME_COUNT + (g_settings.golden_brigandine ? 1 : 0);
        return 1;
    }
    if (*value != 0x1BCC) return 0;
    table_ready();
    *value = (s32)(TABLE - TABLE_LUI);
    return 1;
}

static int name_is(u32 rec, const char *name) {
    u32 p = rd32(rec);
    if (p < 0x80010000u || p >= 0x80200000u) return 0;
    for (int i = 0; ; i++) {
        if (rd8(p + i) != (u8)name[i]) return 0;
        if (!name[i]) return 1;
    }
}

/* tests: BRIG_GOLDEN_KNIGHT=<name>, a knight who gets the armor when it is nowhere (0: none) */
static u32 wearer(void) {
    static const char *name;
    static u32 rec;
    if (!name) { name = getenv("BRIG_GOLDEN_KNIGHT"); if (!name) name = ""; }
    if (!*name) return 0;
    if (rec && name_is(rec, name)) return rec;
    for (int k = 0; k < KNIGHT_COUNT; k++)
        if (name_is(KNIGHTS + (u32)k * KNIGHT_SIZE, name)) return rec = KNIGHTS + (u32)k * KNIGHT_SIZE;
    return 0;
}

/* rt.h rd8_o8 / wr8_o8: a ruler's count of id 148 */
u8 *items_stock148(u32 ruler) { return (u8 *)ram_ptr(STOCK + ruler); }

/* F2 > Cheats > Exclusive: the new items (not the game's 148), each with its own stock count.
 * Only Brigandine for now, while it is on and the table copy is in place. */
int items_exclusive_count(void) {
    return g_settings.golden_brigandine && rd32(TABLE + GOLDEN_ID * ITEM_SIZE) == NAMES ? 1 : 0;
}
const char *items_exclusive_name(int i) { return i == 0 ? GOLDEN_NAME : ""; }
int items_exclusive_have(int ruler, int i) {
    return i == 0 && ruler >= 0 && ruler < 6 ? *items_stock148((u32)ruler) : 0;
}
int items_exclusive_give(int ruler, int i, int n, int max) {
    if (i != 0 || ruler < 0 || ruler >= 6 || n <= 0 || !items_exclusive_count()) return 0;
    u8 *c = items_stock148((u32)ruler);
    int now = *c + n > max ? max : *c + n, got = now - *c;
    if (got > 0) { *c = (u8)now; rt_log("[items] cheat: %d %s to ruler %d (stock %d)", got, GOLDEN_NAME, ruler, now); }
    return got > 0 ? got : 0;
}

static const char *knight_name(u32 k) { return (const char *)ram_ptr(rd32(k)); }

/* on knight k (its armor / accessory slot; what was there goes to Iscalio's stock) */
static void put_on(u32 k) {
    u8 b = rd8(k + ARMOR);
    if (b != EMPTY && b < GAME_COUNT) {
        u32 c = RULERS + ISCALIO * RULER_SIZE + 8 + b;
        if (rd8(c) < 99) wr8(c, rd8(c) + 1);
        if (trace()) rt_log("[items] item %u back to Iscalio's stock", b);
    }
    wr8(k + ARMOR, GOLDEN_ID);
    if (trace()) rt_log("[items] %s put on %s (slot was %02X)", GOLDEN_NAME, knight_name(k), b);
}

/* the ruler classes' item masks (ov1 data, when ov1 is the one loaded: its first and 36th masks) */
static void ruler_gear(void) {
    if (rd32(CLASS_MASKS) != 0x003A800Au || rd32(CLASS_MASKS + 35 * 4) != 0x003D0202u) return;
    for (unsigned i = 0; i < sizeof SPECIAL_GEAR / sizeof SPECIAL_GEAR[0]; i++) {
        u32 core = rd32(CLASS_MASKS + SPECIAL_GEAR[i].base * 4u) | RULER_MASK;
        if (SPECIAL_GEAR[i].drop != NONE) core &= ~(1u << SPECIAL_GEAR[i].drop);
        u32 gear = core | (SPECIAL_GEAR[i].extra != NONE ? 1u << SPECIAL_GEAR[i].extra : 0);
        u32 want = g_settings.ruler_gear ? gear : RULER_MASK;
        u32 a = CLASS_MASKS + SPECIAL_GEAR[i].cls * 4u, v = rd32(a), more = v & ~core;
        /* ours: the game's, an earlier build's, or this core + one type (a save state from a build whose extra type differed) */
        if (v != want && (v == RULER_MASK || v == OLD_GEAR || ((v & core) == core && !(more & (more - 1))))) {
            wr32(a, want);
            if (trace()) rt_log("[items] class %d gear %06X", SPECIAL_GEAR[i].cls, want);
        }
    }
}

static void star_cell(void);
void items_vblank(void) {
    int on = g_settings.golden_brigandine;
    if (on) {
        star_cell();
        if (rd8(WIDTHS + STAR_CHAR) != STAR_WIDTH) wr8(WIDTHS + STAR_CHAR, STAR_WIDTH);   /* (main EXE code there: never run from RAM) */
    }
    ruler_gear();
    static int nowhere;                             /* frames with the armor nowhere */
    if (!cheat_in_game()) { nowhere = 0; return; }
    table_ready();
    int worn = 0, stocked = 0;
    for (int i = 0; i < KNIGHT_COUNT; i++) {
        u32 k = KNIGHTS + (u32)i * KNIGHT_SIZE;
        if (rd8(k + WEAPON) == GOLDEN_ID) wr8(k + WEAPON, EMPTY);       /* (never a weapon) */
        if (rd8(k + ARMOR) != GOLDEN_ID) continue;
        if (on) { worn++; continue; }
        wr8(k + ARMOR, EMPTY);
        if (trace()) rt_log("[items] %s taken off %s (unticked)", GOLDEN_NAME, knight_name(k));
    }
    for (int r = 0; r < 6; r++) {
        if (!on && rd8(STOCK + r)) wr8(STOCK + r, 0);
        stocked += rd8(STOCK + r);
    }
    if (!on) { nowhere = 0; return; }
    if (rd8(EQUIP_UNIT + 36) == GOLDEN_ID || rd8(EQUIP_UNIT + 37) == GOLDEN_ID) worn++;
    u32 k = wearer();                               /* (tests only) */
    if (!k || worn || stocked) { nowhere = 0; return; }
    if (++nowhere < 3) return;
    nowhere = 0;
    put_on(k);
}

/* the card save: after the game's data, at the file's end, the counts of id 148 (stars.c calls these) */
#define CARD_TAIL 12                                /* tag 'B', the save's XOR byte and size low byte, 6 counts, 2 spare, XOR */
u32 items_card_room(void) { return CARD_TAIL; }
void items_card_block(u8 *blk, u8 save_xor, u8 save_size) {
    memset(blk, 0, CARD_TAIL);
    blk[0] = 'B'; blk[1] = save_xor; blk[2] = save_size;
    for (int r = 0; r < 6; r++) blk[3 + r] = rd8(STOCK + r);
    for (int i = 0; i < CARD_TAIL - 1; i++) blk[CARD_TAIL - 1] ^= blk[i];
    if (trace()) rt_log("[items] card save: %s in stock %u %u %u %u %u %u", GOLDEN_NAME, blk[3], blk[4], blk[5], blk[6], blk[7], blk[8]);
}
void items_card_read(const u8 *blk, u8 save_xor, u8 save_size) {
    u8 x = 0;
    for (int i = 0; i < CARD_TAIL; i++) x ^= blk ? blk[i] : 0;
    int ok = blk && blk[0] == 'B' && blk[1] == save_xor && blk[2] == save_size && x == 0;
    for (int r = 0; r < 6; r++) wr8(STOCK + r, ok ? blk[3 + r] : 0);
    if (trace()) rt_log("[items] card load: %s", ok ? "stock of id 148 read" : "no block, stock of id 148 empty");
}

/* main 800365AC(battle unit, id): 1 when one of the unit's two items (+70 / +71) is id. Replaced: asked
 * for Pureblood Pin (23), Brigandine answers too while ticked. */
int hook_f_main_800365AC(Ctx *c) {
    u32 u = c->r[4], id = c->r[5];
    int has = rd8(u + 70) == id || rd8(u + 71) == id;
    if (!has && id == 23 && g_settings.golden_brigandine)
        has = rd8(u + 70) == GOLDEN_ID || rd8(u + 71) == GOLDEN_ID;
    c->r[2] = (u32)has;
    return 1;
}

/* flight (see the top): after the game's own, as it does for Wind Riders */
static int wears_golden(u32 slots) {
    return g_settings.golden_brigandine && (rd8(slots) == GOLDEN_ID || rd8(slots + 1) == GOLDEN_ID);
}

void f_main_8003C114(Ctx *c);
int hook_f_main_8003C114(Ctx *c) {                  /* a1 = battle unit: items +70 / +71 */
    static int inside;
    if (inside) return 0;
    u32 u = c->r[4];
    inside = 1; f_main_8003C114(c); inside = 0;
    if (wears_golden(u + 70)) {
        if (rd8(u + 74)) wr32(u, rd32(u) | 0x00200000u);
        if (trace()) rt_log("[items] battle unit %08X with %s: movement type %u -> 0 (flies)", u, GOLDEN_NAME, rd8(u + 74));
        wr8(u + 74, 0);
    } else if (trace() > 1) rt_log("[items] battle unit %08X items %02X %02X move %u", u, rd8(u + 70), rd8(u + 71), rd8(u + 74));
    return 1;
}

void f_main_8002C78C(Ctx *c);
int hook_f_main_8002C78C(Ctx *c) {                  /* the STATUS / EQUIP copy: items +36 / +37 */
    static int inside;
    if (inside) return 0;
    inside = 1; f_main_8002C78C(c); inside = 0;
    if (wears_golden(EQUIP_UNIT + 36)) {
        wr8(EQUIP_UNIT + 28, 0);
        wr16(EQUIP_UNIT + 34, rd16(EQUIP_UNIT + 34) | 0x40);
    }
    return 1;
}

/* stars.c, before a string draw of main 800205B4: Brigandine's effect text (ov1 800C9DE4 draws an
 * item's, s4 = its record) */
void items_desc(Ctx *c) {
    if (c->r[31] == 0x800C9E00u && c->r[20] == TABLE + GOLDEN_ID * ITEM_SIZE && g_settings.golden_brigandine &&
        rd32(TABLE + GOLDEN_ID * ITEM_SIZE) == NAMES)
        c->r[4] = DESC;
}

/* stars.c: a string led by the star character (Brigandine's name, wherever the game has it): its
 * first sprite is tinted gold */
int items_star_name(u32 str) { return rd8(str) == STAR_CHAR; }

/* the star into the font sheet's cell 0x80, each frame (the sheet is uploaded again with STAY.BIN):
 * only when the cell before it (0x7F) is the sheet's own, and the cell is not already the star */
static const char *const STAR_ROWS[12] = {   /* the star's 8x12 cell: 1 white, 2 its dark edge (as the letters) */
    "........", "........", "...12...", "...12...", "11111112", "21111122",
    ".211122.", ".112112.", ".122212.", ".22..22.", "........", "........",
};
/* hdtext.c: the star's texels, for the HD copy of the sheet (made from the upload, before the star is in) */
int items_star_glyph(u8 cell[12][8]) {
    if (!g_settings.golden_brigandine) return 0;
    for (int r = 0; r < 12; r++)
        for (int i = 0; i < 8; i++) cell[r][i] = STAR_ROWS[r][i] == '.' ? 0 : (u8)(STAR_ROWS[r][i] - '0');
    return 1;
}
/* hdtext.c: 1 when the star is in the font sheet's cell 0x80 now, with where the cell is (x, y in
 * halfwords, 2 x 12). A text image is known by the hash of its upload, which had that cell empty: a
 * state saved with the star in VRAM tells the sheet by that hash with the star taken out. */
int items_star_in_vram(int *x, int *y) {
    for (int r = 0; r < 12; r++)
        for (int i = 0; i < 2; i++) {
            u16 w = 0;
            for (int k = 0; k < 4; k++) { char ch = STAR_ROWS[r][i * 4 + k]; w |= (u16)((ch == '.' ? 0 : ch - '0') << (k * 4)); }
            if (g_vram[(CELL_Y + r) * VRAM_W + CELL_X + i] != w) return 0;
        }
    *x = CELL_X; *y = CELL_Y;
    return 1;
}
static const u16 CELL_7F[12][2] = {   /* the sheet's own 0x7F cell: the sheet is there */
    {0, 0}, {0, 0}, {0x1110, 0x0002}, {0x2210, 0x0021}, {0x0221, 0x0021}, {0x2121, 0x0021},
    {0x1221, 0x0022}, {0x2212, 0x0002}, {0x1120, 0x0002}, {0x2200, 0x0002}, {0, 0}, {0, 0},
};
static void star_cell(void) {
    u16 STAR_CELL[12][2];
    u8 g[12][8];
    items_star_glyph(g);
    for (int r = 0; r < 12; r++)
        for (int i = 0; i < 2; i++)
            STAR_CELL[r][i] = (u16)(g[r][i * 4] | g[r][i * 4 + 1] << 4 | g[r][i * 4 + 2] << 8 | g[r][i * 4 + 3] << 12);
    for (int r = 0; r < 12; r++)
        for (int i = 0; i < 2; i++)
            if (g_vram[(CELL_Y + r) * VRAM_W + CELL_X - 2 + i] != CELL_7F[r][i]) return;
    int same = 1;
    for (int r = 0; r < 12; r++)
        for (int i = 0; i < 2; i++) {
            u16 *p = &g_vram[(CELL_Y + r) * VRAM_W + CELL_X + i];
            if (*p != STAR_CELL[r][i]) { if (*p) return; same = 0; }   /* (a cell someone uses: left alone) */
        }
    if (same) return;
    for (int r = 0; r < 12; r++)
        for (int i = 0; i < 2; i++) g_vram[(CELL_Y + r) * VRAM_W + CELL_X + i] = STAR_CELL[r][i];
    hw_vram_changed(CELL_X, CELL_Y, 2, 12);
    if (trace()) rt_log("[items] star drawn into the font sheet");
}
