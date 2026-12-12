/* New items: the game's item table moved to free RAM with room after its 148 items, and the first new
 * one, Golden Brigandine (a gold star before its name: STAR_CHAR below), always worn by Dryst,
 * Iscalio's ruler.
 *
 * The game: the item table is main EXE data at 0x80081BCC, 148 items x 20 bytes:
 *   +0 name (pointer), +4 type (0 = used from the ITEM menu, 1..27 = equipment: 0x0F heavy armor ...),
 *   +5 special effect (0xFF = none), +6 STR, +7 INT, +8 AGI, +9 evasion, +10 DEF, +11 HP, +12 MP,
 *   +13 movement, +16 Trait (attack element), +18 Resist (u16 each: 5 elements x 3 bits, white, black, red,
 *   blue, green; low 2 bits the level, bit 2 negative).
 * Other data follows it at once, so the table cannot grow where it is. The game reaches it at 33 places,
 * each `lui 0x8008` + `addiu 0x1BCC`; those addiu are hook_list "imm:" entries and here give the base of
 * a copy in low RAM the game never uses (0x8000A000, room for 256 items), so item ids up to 255 (a
 * knight's item slot is one byte) can be read like the game's own.
 * Stock counts are 148 bytes in each ruler's 158-byte block (0x800ADD38 + ruler * 158, +8 + id); the
 * count of id 148 would be the block's byte +156, which is other data. A new item therefore never goes
 * to the stock: Golden Brigandine is exclusive, put on Dryst and kept on him.
 *
 * Knights (static table, 40 bytes each, Dryst at 0x80097478): +0 name, +4 class, +28 the weapon slot,
 * +29 the armor / accessory slot (0xFF = empty; the UNITS list shows them as its Weapon and
 * Armor/Accessory columns, and EQUIP puts an item in the slot of its kind). Golden Brigandine is armor, so
 * it is kept in the second slot. A ruler's class (Prince ... Emperor) may only wear accessories, which
 * use that slot too: Dryst wears nothing else. The EQUIP screen (ov1 800C8530) lists only ids < 148, so
 * the armor is not in its list and cannot be taken off; for its wearer every item of the list is shown
 * as not wearable (hook on the list builder ov1 800CA71C), so nothing replaces it there.
 * Every frame here: while Dryst wears it, bytes +156 / +157 of each ruler block are noted; if anything
 * takes it off (the game may then count it into byte +156), they are put back and the armor goes on
 * again; an item found in its slot goes back to Iscalio's stock.
 * Like Pureblood Pin (id 23, effect 0x10) it makes its wearer immune to abnormal status: every status
 * (Beguile, Poison, Stun, Dumb, Solid ...) goes on through main 800365E0, which first asks main
 * 800365AC(battle unit, id) whether the unit holds item 23 (+70 / +71 its two items); that function is
 * replaced here so Golden Brigandine counts as the Pin.
 * It also flies, like Volundr's Wings (30) and Wind Riders (136): the game gives flight by those ids, in
 * main 8003C114 (a battle unit from its items: movement type +74 = 0, and unit +0 |= 0x200000 when it
 * was another type) and main 8002C78C (the STATUS / EQUIP copy at 0x800ADC48: items +36 / +37,
 * movement type +28 = 0, changed-marks +34 |= 0x40). Both are replaced here by the game's function and
 * then the same for Golden Brigandine.
 * F2 > System > Golden Brigandine (settings golden_brigandine, on by default; BRIG_GOLDEN=0/1 overrides): when
 * unticked the armor comes off Dryst (his slot is left empty) and counts for nothing.
 * Debug: BRIG_ITEMS_TRACE=1 logs the moves (2: every battle unit); BRIG_GOLDEN_KNIGHT=<name> puts the armor on another knight
 * instead (tests: one in a castle at hand). */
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
#define TABLE_LUI    0x80080000u                    /* the game's lui; its addiu 0x1BCC becomes TABLE - this */

#define GOLDEN_ID       148
#define GOLDEN_NAME     "Golden Brigandine"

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

#define DRYST        0x80097478u                    /* Dryst's knight record (knights: 40 bytes each) */
#define KNIGHT_SIZE  40
#define WEAPON       28                             /* item slots in a knight record */
#define ARMOR        29
#define EQUIP_UNIT   0x800ADC48u                    /* the EQUIP screen's copy of the knight (+0 name) */
#define EMPTY        0xFFu
#define RULERS       0x800ADD38u
#define RULER_SIZE   158
#define ISCALIO      4

static int trace(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("BRIG_ITEMS_TRACE"); on = e && *e ? atoi(e) : 0; }
    return on;
}

static void wr_str(u32 a, const char *s) { do wr8(a++, (u8)*s); while (*s++); }

/* the copy is made (again) whenever it is missing or out of date: at boot, after anything that clears low
 * RAM, and after a save state made by a build whose new items differed (KEEP_VER is bumped then) */
#define TABLE_VER    0x8000B3FCu                    /* last word before the names: the copy's version */
#define KEEP_VER     0x49544D04u                    /* "ITM" + 4: Golden Brigandine, star in its name, no Resist (bump on table changes) */
static void table_ready(void) {
    if (rd32(TABLE_VER) == KEEP_VER && rd32(TABLE) == rd32(GAME_TABLE)) return;
    for (u32 i = 0; i < GAME_COUNT * ITEM_SIZE; i += 4) wr32(TABLE + i, rd32(GAME_TABLE + i));
    for (u32 i = GAME_COUNT * ITEM_SIZE; i < 256 * ITEM_SIZE; i += 4) wr32(TABLE + i, 0);
    wr8(NAMES, STAR_CHAR);                          /* "\x80Golden Brigandine": the star, then the name */
    wr_str(NAMES + 1, GOLDEN_NAME);
    u32 e = TABLE + GOLDEN_ID * ITEM_SIZE;
    wr32(e, NAMES);
    wr8(e + 4, 0x0F);                               /* heavy armor */
    wr8(e + 5, 0x10);                               /* "Immune to abnormal status" (as Pureblood Pin; 800365AC below) */
    wr8(e + 10, 15);                                /* DEF +15 */
    wr8(e + 11, 15);                                /* HP +15 */
    wr32(TABLE_VER, KEEP_VER);                      /* in id 255's record: 0xFF is an empty slot, never read */
    if (trace()) rt_log("[items] table at %08X, %s = id %d", TABLE, GOLDEN_NAME, GOLDEN_ID);
}

/* hook_list "imm:" addiu 0x1BCC (the item table's low half): the moved table */
int items_imm(u32 addr, s32 *value) {
    (void)addr;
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

/* the wearer's record: Dryst, or (tests) BRIG_GOLDEN_KNIGHT=<name> for a knight of the same table */
static u32 wearer(void) {
    static const char *name;
    static u32 rec;
    if (!name) { name = getenv("BRIG_GOLDEN_KNIGHT"); if (!name || !*name) name = "Dryst"; }
    if (rec && name_is(rec, name)) return rec;
    for (int k = 0; k < 160; k++) {
        u32 a = DRYST + (u32)((k & 1 ? -1 : 1) * (k + 1) / 2 * KNIGHT_SIZE);
        if (name_is(a, name)) return rec = a;
    }
    return 0;
}

static void star_cell(void);
void items_vblank(void) {
    if (g_settings.golden_brigandine) {
        star_cell();
        if (rd8(WIDTHS + STAR_CHAR) != STAR_WIDTH) wr8(WIDTHS + STAR_CHAR, STAR_WIDTH);   /* (main EXE code there: never run from RAM) */
    }
    static u8 tail[6][2];
    static int tail_ok;
    u32 k = cheat_in_game() ? wearer() : 0;
    if (!k) { tail_ok = 0; return; }
    table_ready();
    u8 a = rd8(k + WEAPON), b = rd8(k + ARMOR);
    if (!g_settings.golden_brigandine) {               /* unticked: off him, the slot left empty */
        if (b == GOLDEN_ID) {
            wr8(k + ARMOR, EMPTY);
            if (trace()) rt_log("[items] %s taken off", GOLDEN_NAME);
        }
        if (a == GOLDEN_ID) wr8(k + WEAPON, EMPTY);
        tail_ok = 0;
        return;
    }
    if (b == GOLDEN_ID) {
        for (int r = 0; r < 6; r++)
            for (int i = 0; i < 2; i++) tail[r][i] = rd8(RULERS + r * RULER_SIZE + 156 + i);
        tail_ok = 1;
        return;
    }
    if (tail_ok)                                    /* undo a count the game may have made for it */
        for (int r = 0; r < 6; r++)
            for (int i = 0; i < 2; i++) wr8(RULERS + r * RULER_SIZE + 156 + i, tail[r][i]);
    if (a == GOLDEN_ID) wr8(k + WEAPON, EMPTY);        /* an earlier build put it in the weapon slot */
    if (b != EMPTY) {
        u32 c = RULERS + ISCALIO * RULER_SIZE + 8 + b;
        if (b < GAME_COUNT && rd8(c) < 99) wr8(c, rd8(c) + 1);
        if (trace()) rt_log("[items] item %u back to Iscalio's stock", b);
    }
    wr8(k + ARMOR, GOLDEN_ID);
    if (trace()) rt_log("[items] %s put on %s (slots were %02X %02X)", GOLDEN_NAME, (const char *)g_ram + (rd32(k) & (RAM_SIZE - 1)), a, b);
}

/* ov1 800CA71C(type, not wearable): adds the stock items of one type to the EQUIP list. For the armor's
 * wearer all are not wearable: the one slot a ruler may use is the armor's. */
void hook_f_ov1_800CA71C(Ctx *c) {
    u32 k = wearer();
    if (k && rd8(k + ARMOR) == GOLDEN_ID && rd32(EQUIP_UNIT) == rd32(k)) c->r[5] = 1;
}

/* main 800365AC(battle unit, id): 1 when one of the unit's two items (+70 / +71) is id. Replaced: asked
 * for Pureblood Pin (23), Golden Brigandine answers too while ticked. */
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

/* stars.c: a string led by the star character (Golden Brigandine's name, wherever the game has it): its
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
