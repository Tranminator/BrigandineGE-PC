/* New items: the game's item table moved to free RAM with room after its 148 items, and the new ones
 * (a gold star before their names: STAR_CHAR below): Brigandine (id 148), an armor nobody wears at
 * first (heavy armor, or a robe in Leonia and Caerleon: golden_kind below; worn
 * by rulers only: hook_f_ov1_800CA71C; one in the game at most: the cheat gives none while one is anywhere), and Rebirth Elixir (id 149), used from the ITEM menu: a knight's level -1, its stats kept (see
 * rebirth_used at the end). Each has its own F2 > System box, off by default.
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
 * send block + 156 and + 157 (ids 148, 149) reached that way to items_stock148() here (12 bytes in low
 * RAM, STOCK; no other access of the game reaches those bytes at offset 8: checked with
 * BRIG_ITEMS_TRACE=3 over a turn). Lists of the stock stop at id 148 (slti 148): the EQUIP / ITEM list's
 * (ov1 800CA7D4, hook_list imm:) goes past the last new item that is on. The game's card save holds 148
 * counts: the new items' counts are kept in the save file after it (items_card_*, called from stars.c,
 * which does the same for the monsters' stars).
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
#define REBIRTH_ID      149
#define REBIRTH_NAME    "Rebirth Elixir"
#define REBIRTH_NAMES   (NAMES + 12)                /* after "\x80Brigandine": 16 bytes, to 0x8000B41C */
#define REBIRTH_DESC    (DESC + 0x20)
#define REBIRTH_TEXT    "Level -1, current stats are kept"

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

/* the story / message text (quests, events: main 80033F68, each letter by 8001D428) is another font:
 * the patch (8006F8B8) makes an ASCII byte c the code 0x88 << 8 | c + 0x7F of the game's 11x11 font,
 * its width from the byte table 0x8006F7E8 + c. 0x80 there is an empty glyph of width 0; the font's
 * own star is Shift-JIS 0x819A (11 px). A 0x80 drawn there is built from that pair (hdtext.c, its
 * hook of 8001D428: items_talk_char), at 12 px, its cell (more would draw past the cell). */
#define TALK_WIDTHS  0x8006F7E8u
#define TALK_STAR_W  12
#define TALK_STAR    0x8000B4F0u                    /* 2 bytes of low RAM: 81 9A */

#define KNIGHTS      0x800973B0u                   /* the knight table: 114 x 40 bytes */
#define KNIGHT_COUNT 114
#define KNIGHT_SIZE  40
#define WEAPON       28                             /* item slots in a knight record */
#define ARMOR        29
#define EQUIP_UNIT   0x800ADC48u                    /* the EQUIP screen's copy of the knight (+0 name) */
#define EMPTY        0xFFu
#define RULERS       0x800ADD38u
#define RULER_SIZE   158
#define ISCALIO      4
#define STOCK        0x8000B480u                    /* the 6 rulers' counts of id 148, then of id 149 (after the names) */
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
#define KEEP_VER     0x49544D08u                    /* "ITM" + 8: Rebirth Elixir; Brigandine's own effect text, star in its name, no Resist (bump on table changes) */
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
    wr8(REBIRTH_NAMES, STAR_CHAR);                  /* "\x80Rebirth Elixir": used from the ITEM menu */
    wr_str(REBIRTH_NAMES + 1, REBIRTH_NAME);
    wr_str(REBIRTH_DESC, REBIRTH_TEXT);
    e = TABLE + REBIRTH_ID * ITEM_SIZE;
    wr32(e, REBIRTH_NAMES);
    wr8(e + 4, 0);                                  /* type 0: the ITEM menu's (its effect: rebirth_used below) */
    wr8(e + 5, 0);                                  /* a text line (items_desc gives its own; the ITEM menu acts by id) */
    wr32(TABLE_VER, KEEP_VER);                      /* in id 255's record: 0xFF is an empty slot, never read */
    if (trace()) rt_log("[items] table at %08X, %s = id %d", TABLE, GOLDEN_NAME, GOLDEN_ID);
}

/* hook_list "imm:" addiu 0x1BCC (the item table's low half): the moved table; ov1 800CA7D4 slti 148
 * (the EQUIP / ITEM list of the stock): past the last new item that is on (an item that is off has no
 * stock, so it is never listed) */
int items_imm(u32 addr, s32 *value) {
    if (addr == 0x800CA7D4u && *value == GAME_COUNT) {
        *value = g_settings.rebirth_elixir ? REBIRTH_ID + 1 : g_settings.golden_brigandine ? GOLDEN_ID + 1 : GAME_COUNT;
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

/* rt.h rd8_o8 / wr8_o8: a ruler's count of a new item (slot = ruler + 6 * (id - 148)) */
u8 *items_stock148(u32 slot) {
    if (slot >= 6 && trace() >= 3) rt_log("[items] stock of id 149, ruler %u, reached", slot - 6);
    return (u8 *)ram_ptr(STOCK + slot);
}
static u32 stock_of(int id, int ruler) { return STOCK + (u32)(id - GOLDEN_ID) * 6 + (u32)ruler; }

/* F2 > Cheats > Exclusive: the new items (not the game's 148), each with its own stock count, while it is
 * on and the table copy is in place */
static int excl_ids(int out[2]) {
    int n = 0;
    if (g_settings.golden_brigandine && rd32(TABLE + GOLDEN_ID * ITEM_SIZE) == NAMES) out[n++] = GOLDEN_ID;
    if (g_settings.rebirth_elixir && rd32(TABLE + REBIRTH_ID * ITEM_SIZE) == REBIRTH_NAMES) out[n++] = REBIRTH_ID;
    return n;
}
static int excl_id(int i) { int ids[2], n = excl_ids(ids); return i >= 0 && i < n ? ids[i] : -1; }
int items_exclusive_count(void) { int ids[2]; return excl_ids(ids); }
const char *items_exclusive_name(int i) {
    int id = excl_id(i);
    return id == GOLDEN_ID ? GOLDEN_NAME : id == REBIRTH_ID ? REBIRTH_NAME : "";
}
int items_exclusive_have(int ruler, int i) {
    int id = excl_id(i);
    return id >= 0 && ruler >= 0 && ruler < 6 ? rd8(stock_of(id, ruler)) : 0;
}
/* Brigandine: one in the game at most (user, 2026-12-17: every copy is one record, one kind - heavy
 * armor or robe - so two kingdoms of two kinds cannot each have theirs). Anywhere: a stock, a knight */
static int golden_anywhere(void) {
    int n = 0;
    for (int r = 0; r < 6; r++) n += rd8(STOCK + r);
    for (int k = 0; k < KNIGHT_COUNT; k++) n += rd8(KNIGHTS + (u32)k * KNIGHT_SIZE + ARMOR) == GOLDEN_ID;
    return n;
}
int items_exclusive_limit(int i) {
    int id = excl_id(i);
    return id == GOLDEN_ID ? (golden_anywhere() ? 0 : 1) : CHEAT_ITEM_MAX;
}
int items_exclusive_give(int ruler, int i, int n, int max) {
    int id = excl_id(i);
    if (id < 0 || ruler < 0 || ruler >= 6 || n <= 0) return 0;
    if (id == GOLDEN_ID) { if (golden_anywhere()) return 0; n = 1; }
    u32 c = stock_of(id, ruler);
    int now = rd8(c) + n > max ? max : rd8(c) + n, got = now - rd8(c);
    if (got > 0) { wr8(c, (u8)now); rt_log("[items] cheat: %d %s to ruler %d (stock %d)", got, items_exclusive_name(i), ruler, now); }
    return got > 0 ? got : 0;
}

static const char *knight_name(u32 k) { return (const char *)ram_ptr(rd32(k)); }

/* on knight k (its armor / accessory slot; what was there goes to kingdom r's stock) */
static void put_on(u32 k, int r) {
    u8 b = rd8(k + ARMOR);
    if (b != EMPTY && b < GAME_COUNT) {
        u32 c = RULERS + (u32)r * RULER_SIZE + 8 + b;
        if (rd8(c) < 99) wr8(c, rd8(c) + 1);
        if (trace()) rt_log("[items] item %u back to kingdom %d's stock", b, r);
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

/* Heavy armor or robe: the armor takes the kind its holder's ruler wears - a robe in Leonia (Lyonesse,
 * Queen: a Saint's gear) and Caerleon (Cai, Runeweaver: a Rune Caster's), heavy armor in the other four
 * (user, 2026-12-17). The holder: the kingdom of the knight who wears it (knight +32; not the owner
 * of his castle +36, which in a battle is the castle he attacks), else the kingdom with it in stock;
 * neither (the EQUIP screen holding it in its own copy): as it was. Kingdoms (the ruler blocks, in the game's order): 0 Almekia (Lance),
 * 1 Norgard (Vaynard), 2 Leonia (Lyonesse), 3 Caerleon (Cai), 4 Iscalio (Dryst), 5 Esgares (Zemeckis) */
#define CASTLES      0x80096760u
#define CASTLE_SIZE  28
#define CASTLE_COUNT 41
#define CASTLE_OWNER 9
#define HEAVY        0x0F
#define ROBE         0x10
static int robe_kingdom(int r) { return r == 2 || r == 3; }
static void golden_kind(int holder) {
    if (holder < 0 || holder >= 6) return;
    u32 t = TABLE + GOLDEN_ID * ITEM_SIZE + 4;
    u8 want = robe_kingdom(holder) ? ROBE : HEAVY;
    if (rd8(t) == want) return;
    wr8(t, want);
    if (trace()) rt_log("[items] %s now a %s (kingdom %d)", GOLDEN_NAME, want == ROBE ? "robe" : "heavy armor", holder);
}

static void star_cell(void);
void items_vblank(void) {
    int on = g_settings.golden_brigandine;
    if (on || g_settings.rebirth_elixir) {
        star_cell();
        if (rd8(WIDTHS + STAR_CHAR) != STAR_WIDTH) wr8(WIDTHS + STAR_CHAR, STAR_WIDTH);   /* (main EXE code there: never run from RAM) */
        if (rd8(TALK_WIDTHS + STAR_CHAR) != TALK_STAR_W) wr8(TALK_WIDTHS + STAR_CHAR, TALK_STAR_W);
        if (rd16(TALK_STAR) != 0x9A81) wr16(TALK_STAR, 0x9A81);
    }
    ruler_gear();
    static int nowhere;                             /* frames with the armor nowhere */
    if (!cheat_in_game()) { nowhere = 0; return; }
    table_ready();
    int worn = 0, stocked = 0, holder = -1;
    for (int i = 0; i < KNIGHT_COUNT; i++) {
        u32 k = KNIGHTS + (u32)i * KNIGHT_SIZE;
        if (rd8(k + WEAPON) == GOLDEN_ID) wr8(k + WEAPON, EMPTY);       /* (never a weapon) */
        if (rd8(k + ARMOR) != GOLDEN_ID) continue;
        if (on) {
            if (holder < 0 && rd8(k + 32) < 6) holder = rd8(k + 32);
            worn++; continue;
        }
        wr8(k + ARMOR, EMPTY);
        if (trace()) rt_log("[items] %s taken off %s (unticked)", GOLDEN_NAME, knight_name(k));
    }
    for (int r = 0; r < 6; r++) {
        if (!on && rd8(STOCK + r)) wr8(STOCK + r, 0);
        stocked += rd8(STOCK + r);
        if (holder < 0 && on && rd8(STOCK + r)) holder = r;
        if (!g_settings.rebirth_elixir && rd8(stock_of(REBIRTH_ID, r))) wr8(stock_of(REBIRTH_ID, r), 0);   /* unticked: out of every stock */
    }
    if (!on) { nowhere = 0; return; }
    golden_kind(holder);
    if (rd8(EQUIP_UNIT + 36) == GOLDEN_ID || rd8(EQUIP_UNIT + 37) == GOLDEN_ID) worn++;
    u32 k = wearer();                               /* (tests only) */
    if (!k || worn || stocked) { nowhere = 0; return; }
    if (++nowhere < 3) return;
    nowhere = 0;
    put_on(k, ISCALIO);
}

/* the card save: after the game's data, at the file's end, the counts of the new items (stars.c calls
 * these). Tag 'C' (20 bytes): the save's XOR byte and size low byte, 6 counts of id 148, 6 of id 149,
 * 2 spare, XOR. An earlier build wrote tag 'B' (12 bytes: 6 counts of id 148, 2 spare), which is then
 * the last 12 of these 20. */
#define CARD_TAIL 20
#define OLD_TAIL  12
u32 items_card_room(void) { return CARD_TAIL; }
void items_card_block(u8 *blk, u8 save_xor, u8 save_size) {
    memset(blk, 0, CARD_TAIL);
    blk[0] = 'C'; blk[1] = save_xor; blk[2] = save_size;
    for (int r = 0; r < 12; r++) blk[3 + r] = rd8(STOCK + r);
    for (int i = 0; i < CARD_TAIL - 1; i++) blk[CARD_TAIL - 1] ^= blk[i];
    if (trace()) rt_log("[items] card save: %s in stock %u %u %u %u %u %u, %s %u %u %u %u %u %u", GOLDEN_NAME, blk[3], blk[4], blk[5],
                        blk[6], blk[7], blk[8], REBIRTH_NAME, blk[9], blk[10], blk[11], blk[12], blk[13], blk[14]);
}
static int card_ok(const u8 *blk, int n, u8 tag, u8 save_xor, u8 save_size) {
    u8 x = 0;
    for (int i = 0; i < n; i++) x ^= blk[i];
    return blk[0] == tag && blk[1] == save_xor && blk[2] == save_size && x == 0;
}
void items_card_read(const u8 *blk, u8 save_xor, u8 save_size) {
    int now = blk && card_ok(blk, CARD_TAIL, 'C', save_xor, save_size);
    const u8 *old = blk ? blk + CARD_TAIL - OLD_TAIL : NULL;
    int was = !now && old && card_ok(old, OLD_TAIL, 'B', save_xor, save_size);
    for (int r = 0; r < 6; r++) wr8(STOCK + r, now ? blk[3 + r] : was ? old[3 + r] : 0);
    for (int r = 0; r < 6; r++) wr8(STOCK + 6 + r, now ? blk[9 + r] : 0);
    if (trace()) rt_log("[items] card load: %s", now ? "stock of ids 148, 149 read" : was ? "an earlier build's block: stock of id 148 read" : "no block, new items' stock empty");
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

/* stars.c, before a string draw of main 800205B4: the new items' effect texts (ov1 800C9DE4 draws an
 * item's, s4 = its record, in EQUIP and ITEM alike) */
void items_desc(Ctx *c) {
    if (c->r[31] != 0x800C9E00u) return;
    if (c->r[20] == TABLE + GOLDEN_ID * ITEM_SIZE && g_settings.golden_brigandine && rd32(TABLE + GOLDEN_ID * ITEM_SIZE) == NAMES)
        c->r[4] = DESC;
    if (c->r[20] == TABLE + REBIRTH_ID * ITEM_SIZE && g_settings.rebirth_elixir && rd32(TABLE + REBIRTH_ID * ITEM_SIZE) == REBIRTH_NAMES)
        c->r[4] = REBIRTH_DESC;
}

/* stars.c: a string led by the star character (Brigandine's name, wherever the game has it): its
 * first sprite is tinted gold */
int items_star_name(u32 str) { return rd8(str) == STAR_CHAR; }

/* hdtext.c, before the story font's glyph builder 8001D428 (a0 = the letter): the star there is the
 * font's Shift-JIS star (TALK_WIDTHS above) */
void items_talk_char(Ctx *c) {
    if (rd8(c->r[4]) == STAR_CHAR && rd16(TALK_STAR) == 0x9A81 &&
        (g_settings.golden_brigandine || g_settings.rebirth_elixir)) c->r[4] = TALK_STAR;
}

/* the star into the font sheet's cell 0x80, each frame (the sheet is uploaded again with STAY.BIN):
 * only when the cell before it (0x7F) is the sheet's own, and the cell is not already the star */
static const char *const STAR_ROWS[12] = {   /* the star's 8x12 cell: 1 white, 2 its dark edge (as the letters) */
    "........", "........", "...12...", "...12...", "11111112", "21111122",
    ".211122.", ".112112.", ".122212.", ".22..22.", "........", "........",
};
/* hdtext.c: the star's texels, for the HD copy of the sheet (made from the upload, before the star is in) */
int items_star_glyph(u8 cell[12][8]) {
    if (!g_settings.golden_brigandine && !g_settings.rebirth_elixir) return 0;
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

/* Rebirth Elixir: used from the ITEM menu on a knight, its level goes down by one, its stats stay.
 * The game: the ITEM menu (ov1 800C8FC4, each frame) asks "<item> will be used?"; on Yes it takes one
 * from the stock of the castle's owner (D_800DC67C: its ruler block +8 + id) and does the effect of
 * ids 0..11 (a jump table; others: nothing), on the STATUS copy 0x800ADC48 (+4 0 = a knight, +6 its
 * index, +0x10 EXP, +0x12 level) and on the knight's record (+5 level, +6 EXP). The used item's id is
 * D_800DC674. Here: after the game's frame, one Rebirth Elixir fewer in that stock = it was used.
 * A knight's EXP is a running total: at level L it is at least need(class, L - 1), where need(class, n)
 * = sum over v < n of (class +0x18 u16 + class +0x1A * v + (v + 1)^2) (main 8002E714; level 30 = the
 * cap). Level L - 1 keeps the EXP made in level L (not past its next level). Class, stars, HP, MP,
 * STR / INT / AGI, Rune Power stay. On a monster or a knight at level 1 the list shows it greyed (as
 * the game's items it may not use); should it be used anyway, it does nothing and goes back to the stock. */
#define USED_ID     0x800DC674u
#define OWNER       0x800DC67Cu
#define CLASSES     0x800999ECu
#define UNIT_COPY   EQUIP_UNIT

static u32 need(int cls, int lv) {
    u32 base = rd16(CLASSES + (u32)cls * 48 + 0x18), slope = rd8(CLASSES + (u32)cls * 48 + 0x1A), t = 0;
    for (int v = 0; v < lv; v++) t += base + slope * (u32)v + (u32)(v + 1) * (u32)(v + 1);
    return t;
}

/* the Elixir's effect on the knight record k (level >= 2): level - 1, EXP as above; returns the new EXP */
static u32 level_down(u32 k) {
    int cls = rd8(k + 4), lv = rd8(k + 5);
    u32 exp = rd16(k + 6), from = need(cls, lv - 1), to = need(cls, lv - 2);
    u32 made = exp > from ? exp - from : 0, room = from - to - 1;
    u32 nexp = to + (made < room ? made : room);
    wr8(k + 5, (u8)(lv - 1));
    wr16(k + 6, (u16)nexp);
    if (trace()) rt_log("[items] %s on %s: level %d -> %d, EXP %u -> %u", REBIRTH_NAME, knight_name(k), lv, lv - 1, exp, nexp);
    return nexp;
}

static void rebirth_used(u32 stock) {
    int knight = rd8(UNIT_COPY + 4) == 0;
    u32 k = KNIGHTS + rd8(UNIT_COPY + 6) * (u32)KNIGHT_SIZE;
    int lv = knight ? rd8(k + 5) : 0;
    if (!knight || lv < 2) {
        wr8(stock, (u8)(rd8(stock) + 1));
        if (trace()) rt_log("[items] %s on %s: no effect, back to the stock", REBIRTH_NAME, knight ? "a level-1 knight" : "a monster");
        return;
    }
    u32 nexp = level_down(k);
    wr8(UNIT_COPY + 0x12, (u8)(lv - 1));
    wr16(UNIT_COPY + 0x10, (u16)nexp);
}

/* ov1 800CA7E8: the ITEM list of the stock (ids D_800DC690 + i * 2, D_800DC680 of them) and whether
 * each may be used on the unit (D_800DC7B8 + i: 0 yes, 1 no; ids it does not know: no). Rebirth Elixir:
 * on a knight above level 1. */
#define LIST_IDS    0x800DC690u
#define LIST_N      0x800DC680u
#define LIST_OFF    0x800DC7B8u
static int rebirth_usable(void) {
    return rd8(UNIT_COPY + 4) == 0 && rd8(KNIGHTS + rd8(UNIT_COPY + 6) * (u32)KNIGHT_SIZE + 5) >= 2;
}
void f_ov1_800CA7E8(Ctx *c);
int hook_f_ov1_800CA7E8(Ctx *c) {
    static int inside;
    if (inside) return 0;
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_ov1_800CA7E8(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    int n = (int)rd32(LIST_N);
    for (int i = 0; i < n && i < 148; i++)
        if (rd8(LIST_IDS + (u32)i * 2) == REBIRTH_ID) wr8(LIST_OFF + (u32)i, rebirth_usable() ? 0 : 1);
    return 1;
}

/* ov1 800CA71C(type, off): the EQUIP list adds the stock's items of one type (ids at LIST_IDS, whether
 * each may not be worn at LIST_OFF: 1 greys it, ○ does nothing). Brigandine: worn by rulers only (user,
 * 2026-12-17; knight +38 bit 0x80, the six rulers - a ruler training in another class too), each in the
 * kind their class wears (the class masks: a robe for Lyonesse and Cai, heavy armor for the others) */
#define RULER_BIT   0x80u
static int unit_is_ruler(void) {
    return rd8(UNIT_COPY + 4) == 0 && (rd16(KNIGHTS + rd8(UNIT_COPY + 6) * (u32)KNIGHT_SIZE + 38) & RULER_BIT);
}
void f_ov1_800CA71C(Ctx *c);
int hook_f_ov1_800CA71C(Ctx *c) {
    static int inside;
    if (inside) return 0;
    int from = (int)rd32(LIST_N);
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_ov1_800CA71C(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    int n = (int)rd32(LIST_N);
    for (int i = from < 0 ? 0 : from; i < n && i < 256; i++)
        if (rd8(LIST_IDS + (u32)i * 2) == GOLDEN_ID && !unit_is_ruler()) {
            wr8(LIST_OFF + (u32)i, 1);
            if (trace()) rt_log("[items] EQUIP: %s greyed (not a ruler)", GOLDEN_NAME);
        }
    return 1;
}

void f_ov1_800C8FC4(Ctx *c);
int hook_f_ov1_800C8FC4(Ctx *c) {
    static int inside;
    if (inside) return 0;
    int owner = (int)rd32(OWNER);
    u32 stock = owner >= 0 && owner < 6 ? stock_of(REBIRTH_ID, owner) : 0;
    int before = stock ? rd8(stock) : 0;
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_ov1_800C8FC4(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    if (!stock || !g_settings.rebirth_elixir || rd32(USED_ID) != REBIRTH_ID || rd8(stock) != before - 1) return 1;
    rebirth_used(stock);
    f_ov1_800CA7E8(c);                              /* the ITEM list again, with the count (the game does it for ids 0..11) */
    c->r[29] = sp; c->r[31] = ra;
    return 1;
}

/* A computer kingdom uses Rebirth Elixir too, while F2 "Computer too" (rebirth_ai) is ticked (user,
 * 2026-12-18): one a turn, on its knight of the highest
 * level (the first of them; a knight at the cap, level 30, gains nothing more by levelling, so it goes
 * first). The game's own item use, ov1 800D6918 (one step of a computer's Organize, kingdom
 * D_800A6978), only knows the stat items 0..6; after it, here: a knight in service (+38 bit 0) in a
 * castle the kingdom owns (knight +36, castle +9), at level 2 or more, with STR, INT or AGI (+12/13/14)
 * still under 200, the cap a level-up stops them at (main 800358A4): with all three there, more
 * levels only add HP, MP and Rune Power, so the Elixir would be wasted (user, 2026-12-19). With no
 * such knight the kingdom keeps it for a later turn. */
#define AI_KINGDOM   0x800A6978u
#define IN_SERVICE   0x01u
#define STAT_CAP     200
static int stats_maxed(u32 k) { return rd8(k + 12) >= STAT_CAP && rd8(k + 13) >= STAT_CAP && rd8(k + 14) >= STAT_CAP; }
void f_ov1_800D6918(Ctx *c);
int hook_f_ov1_800D6918(Ctx *c) {
    static int inside;
    if (inside) return 0;
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_ov1_800D6918(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    int r = (int)rd32(AI_KINGDOM);
    if (!g_settings.rebirth_elixir || !g_settings.rebirth_ai || r < 0 || r >= 6 || rd8(RULERS + (u32)r * RULER_SIZE + 7)) return 1;
    if (rd32(TABLE + REBIRTH_ID * ITEM_SIZE) != REBIRTH_NAMES) return 1;
    u32 st = stock_of(REBIRTH_ID, r);
    if (!rd8(st)) return 1;
    u32 best = 0;
    for (int i = 0; i < KNIGHT_COUNT; i++) {
        u32 k = KNIGHTS + (u32)i * KNIGHT_SIZE;
        int cs = rd8(k + 36);
        if (!(rd16(k + 38) & IN_SERVICE) || cs >= CASTLE_COUNT ||
            rd8(CASTLES + (u32)cs * CASTLE_SIZE + CASTLE_OWNER) != r || rd8(k + 5) < 2) continue;
        if (stats_maxed(k)) {
            if (trace()) rt_log("[items] kingdom %d (computer): %s (knight %d, level %d) skipped, STR/INT/AGI at %d", r, knight_name(k), i, rd8(k + 5), STAT_CAP);
            continue;
        }
        if (!best || rd8(k + 5) > rd8(best + 5)) best = k;
    }
    if (!best) return 1;
    wr8(st, (u8)(rd8(st) - 1));
    if (trace()) rt_log("[items] kingdom %d (computer) uses %s, %u left:", r, REBIRTH_NAME, rd8(st));
    level_down(best);
    return 1;
}

/* Where Brigandine comes from (user's scenario, 2026-12-19): the first kingdom, the player's or the
 * computer's, to hold 24 castles gets it, on its ruler at once (what the ruler had in the armor /
 * accessory slot goes to the stock). The game has no event at 24 castles (the story ones, ov1 800BD620,
 * are at 4..22, 26 and 29). Only while the F2 box is ticked, and only if no Brigandine is anywhere yet:
 * one in the game, ever. Saves already past 24 get nothing.
 * Castles change hands in main 8002A4C0 (castle gp+2500, taker gp+2356; the castle's old owner loses
 * one, the taker gains one). A kingdom left with none is gone: ruler block +7 = 0xFF, and main 8002AC44
 * sends its knights away (+38 bit 0 cleared) with their gear still on them; its stock stays where it
 * is. A Brigandine there, worn or in the stock, goes to the taker's stock.
 * A computer kingdom with it in stock puts it on its ruler: after the game's own equip step of a
 * computer's Organize (ov1 800D6DE0, kingdom D_800A6978), which only knows ids 12..147. Battle drops are
 * the game's (main 80037BF4). Its kind follows the holder: golden_kind. */
#define TAKER        0x800A68FCu                    /* gp+2356 */
#define TAKEN        0x800A698Cu                    /* gp+2500 */
#define GOLDEN_AT    24
#define RULER_BIT_K  0x80u
static int kingdom_state(int r) { return rd8(RULERS + (u32)r * RULER_SIZE + 7); }   /* 0 computer, 1 player, 0xFF gone */
static int castles_of(int r) { return rd8(RULERS + (u32)r * RULER_SIZE + 156); }
static u32 ruler_of(int r) {
    for (int i = 0; i < KNIGHT_COUNT; i++) {
        u32 k = KNIGHTS + (u32)i * KNIGHT_SIZE;
        if ((rd16(k + 38) & (RULER_BIT_K | IN_SERVICE)) == (RULER_BIT_K | IN_SERVICE) && rd8(k + 32) == r) return k;
    }
    return 0;
}
static void golden_to_stock(int r, const char *why) {
    if (rd8(STOCK + r) < 99) wr8(STOCK + r, (u8)(rd8(STOCK + r) + 1));
    rt_log("[items] %s to kingdom %d's stock (%s)", GOLDEN_NAME, r, why);
}
void f_main_8002A4C0(Ctx *c);
int hook_f_main_8002A4C0(Ctx *c) {
    static int inside;
    if (inside) return 0;
    int taker = (int)rd32(TAKER), castle = (int)rd32(TAKEN);
    int ok = g_settings.golden_brigandine && taker >= 0 && taker < 6 && castle >= 0 && castle < CASTLE_COUNT;
    int from = ok ? rd8(CASTLES + (u32)castle * CASTLE_SIZE + CASTLE_OWNER) : -1;
    int had = ok ? castles_of(taker) : 0, alive = from >= 0 && from < 6 && kingdom_state(from) != 0xFF;
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_main_8002A4C0(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    if (trace() && ok) rt_log("[items] castle %d: kingdom %d -> %d (%d castles; kingdom %d: %d%s)", castle, from, taker,
                              castles_of(taker), from, from >= 0 && from < 6 ? castles_of(from) : -1,
                              alive && kingdom_state(from) == 0xFF ? ", gone" : "");
    if (!ok || rd32(TABLE + GOLDEN_ID * ITEM_SIZE) != NAMES) return 1;
    if (alive && kingdom_state(from) == 0xFF) {     /* gone: its Brigandine to the taker */
        int n = rd8(STOCK + from);
        if (n) { wr8(STOCK + from, 0); while (n--) golden_to_stock(taker, "the kingdom it took held it in stock"); }
        for (int i = 0; i < KNIGHT_COUNT; i++) {
            u32 k = KNIGHTS + (u32)i * KNIGHT_SIZE;
            if (rd8(k + ARMOR) != GOLDEN_ID || (rd16(k + 38) & IN_SERVICE)) continue;
            wr8(k + ARMOR, EMPTY);
            golden_to_stock(taker, knight_name(k));
        }
    }
    if (had < GOLDEN_AT && castles_of(taker) >= GOLDEN_AT && !golden_anywhere()) {
        u32 k = ruler_of(taker);
        rt_log("[items] kingdom %d holds %d castles first: %s for its ruler", taker, castles_of(taker), GOLDEN_NAME);
        if (k) put_on(k, taker); else golden_to_stock(taker, "no ruler in service");
    }
    return 1;
}

void f_ov1_800D6DE0(Ctx *c);
int hook_f_ov1_800D6DE0(Ctx *c) {
    static int inside;
    if (inside) return 0;
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_ov1_800D6DE0(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    int r = (int)rd32(AI_KINGDOM);
    if (!g_settings.golden_brigandine || r < 0 || r >= 6 || kingdom_state(r) != 0 || !rd8(STOCK + r)) return 1;
    if (rd32(TABLE + GOLDEN_ID * ITEM_SIZE) != NAMES) return 1;
    u32 k = ruler_of(r);
    if (!k) return 1;
    wr8(STOCK + r, (u8)(rd8(STOCK + r) - 1));
    if (trace()) rt_log("[items] kingdom %d (computer) equips its ruler:", r);
    put_on(k, r);
    return 1;
}

/* Where Rebirth Elixir is found: the quest "The Stone Face 2" (quest 47 of 53, its name in the game's
 * Recollection list) gives nothing in the game: the knight finds an item in a stone face's mouth, the
 * mouth snaps shut, the knight lets go and goes home. While the item is ticked it gives one Rebirth
 * Elixir, and its story ends with the line the item quests end with ("<knight> takes the <item>!").
 * "The Stone Face 1" (quest 46: one of the stat items 0..6) is not touched.
 * The game: ov1 800C0C00 works out a quest (s3 = quest, s1 = the kingdom, s6 = a player's kingdom):
 * its effect by the table jtbl_800B6D2C (quest 47: none), an item it gives in D_800A667C (and the
 * kingdom's stock, ov1 800C2734), then for a player loads ETC/QUEST.BIN to 0x801BC000 and shows the
 * quest's script: main 800320BC(quest) -> 80032004(quest, base): script = base + the u16 table at base,
 * text offsets from base (D_800A6A80), the script pointer D_800A6A10. A script's item line, as quest
 * 46's: 14 1B 01 FF <0x0BE1: "\xF0\xF6 takes the \xF7!" (F6 the knight, F7 the item D_800A667C)> 06,
 * after its 18 00 06. Here, when that call is for quest 47: the Elixir goes into the stock, D_800A667C
 * names it, and the script runs from a copy (QUEST_COPY) with that line put in. */
#define QUEST_FROM   0x800C23C0u                    /* return address of the quest's call of main 800320BC */
#define STONE_FACE_2 47
#define QUEST_ITEM   0x800A667Cu
#define SCRIPT_PTR   0x800A6A10u
#define QUEST_COPY   0x8000B500u                    /* 96 bytes of low RAM for the copy */
#define SCRIPT_BASE  0x800A6A80u                    /* the file's base (text offsets from it) */
#define LAST_TEXT    0x632Bu                        /* quest 47's last text (its script: 14 0B ... 01 FF 2B 63) */
void f_main_800320BC(Ctx *c);
int hook_f_main_800320BC(Ctx *c) {
    static int inside;
    if (inside) return 0;
    if (c->r[31] != QUEST_FROM || c->r[4] != STONE_FACE_2 || !g_settings.rebirth_elixir ||
        rd32(TABLE + REBIRTH_ID * ITEM_SIZE) != REBIRTH_NAMES)
        return 0;
    int k = (int)c->r[17];                          /* s1: the kingdom */
    if (k < 0 || k >= 6) return 0;
    u32 st = stock_of(REBIRTH_ID, k);
    if (rd8(st) < 99) wr8(st, (u8)(rd8(st) + 1));
    wr32(QUEST_ITEM, REBIRTH_ID);
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_main_800320BC(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    /* the script, with the item line after its 18 00 06 */
    static const u8 END[] = { 0x18, 0x00, 0x06, 0x06, 0x0C, 0x15, 0x19 };
    static const u8 LINE[] = { 0x14, 0x1B, 0x01, 0xFF, 0xE1, 0x0B, 0x06 };
    u32 s = rd32(SCRIPT_PTR);
    int at = -1;
    for (int i = 0; i < 64 && at < 0; i++) {
        int same = 1;
        for (unsigned j = 0; j < sizeof END && same; j++) same = rd8(s + i + j) == END[j];
        if (same) at = i;
    }
    if (at < 0) { rt_log("[items] Stone Face 2: script not as known, %s in the stock without its line", REBIRTH_NAME); return 1; }
    /* the story's last text (pages split by 02): "... Is this a cruel joke?" 02 "<knight> tries to remove
     * the item / again and again with the same outcome." 02 "Disappointed, <knight> gives up and / heads
     * home." The knight now gets the item: its second page says so, the third goes (the file is loaded
     * again for each quest; the new page is shorter than the two it takes the place of) */
    static const char OLD[] = "\x02\xF6 tries to remove the item\xF0" "again and again with the same outcome.\x02";
    static const char NEW[] = "\x02\xF6 tries again and again,\xF0" "and at last pulls the item free!";
    u32 t = rd32(SCRIPT_BASE) + LAST_TEXT;
    int k2 = -1;
    for (int i = 0; i < 80 && k2 < 0; i++) {
        int same = 1;
        for (unsigned j = 0; j < sizeof OLD - 1 && same; j++) same = rd8(t + i + j) == (u8)OLD[j];
        if (same) k2 = i;
    }
    if (k2 >= 0) for (unsigned j = 0; j < sizeof NEW; j++) wr8(t + k2 + j, (u8)NEW[j]);   /* (with its 0) */
    else rt_log("[items] Stone Face 2: its last text not as known, kept");
    u32 d = QUEST_COPY;
    for (int i = 0; i < at + 3; i++) wr8(d++, rd8(s + i));
    for (unsigned j = 0; j < sizeof LINE; j++) wr8(d++, LINE[j]);
    for (int i = at + 3; i < at + (int)sizeof END + 2; i++) wr8(d++, rd8(s + i));   /* through 19 00 00 */
    wr32(SCRIPT_PTR, QUEST_COPY);
    if (trace()) rt_log("[items] Stone Face 2: %s to kingdom %d (stock %u), its line in the story", REBIRTH_NAME, k, rd8(st));
    return 1;
}

/* debug: BRIG_QUEST_FORCE=<0..52> makes every quest that one (ov1 800C2774 picks a quest by the weights
 * D_800D9F24, 53 bytes, some cut by story flags) */
void f_ov1_800C2774(Ctx *c);
/* (and a computer's knight on quest 47 gets the Elixir too: the game works out a computer's quest the
 * same way - its effect, its item into the stock - but shows no story (ov1 800C0C00: s6 = a player's,
 * else straight to its end), so the Elixir given with the story above never came. The quest is picked
 * here, called from 800C1D28 with s1 = the kingdom, s6 = a player's (user, 2026-12-18: the computer
 * does quests and gets their items too; only while F2 "Computer too", rebirth_ai, is ticked)) */
#define PICK_FROM    0x800C1D30u                    /* return address of the resolver's call of 800C2774 */
int hook_f_ov1_800C2774(Ctx *c) {
    static int inside, force = -2;
    if (force == -2) { const char *e = getenv("BRIG_QUEST_FORCE"); force = e && *e ? atoi(e) : -1; }
    if (inside) return 0;
    u32 sp = c->r[29], ra = c->r[31];
    inside = 1; f_ov1_800C2774(c); inside = 0;
    c->r[29] = sp; c->r[31] = ra;
    if (force >= 0 && force <= 52) {
        rt_log("[items] quest %u -> %d (BRIG_QUEST_FORCE)", c->r[2], force);
        c->r[2] = (u32)force;
    }
    int k = (int)c->r[17], player = c->r[22] != 0;
    if (ra == PICK_FROM && c->r[2] == STONE_FACE_2 && !player && k >= 0 && k < 6 && g_settings.rebirth_elixir && g_settings.rebirth_ai &&
        rd32(TABLE + REBIRTH_ID * ITEM_SIZE) == REBIRTH_NAMES) {
        u32 st = stock_of(REBIRTH_ID, k);
        if (rd8(st) < 99) wr8(st, (u8)(rd8(st) + 1));
        if (trace()) rt_log("[items] quest 47 by kingdom %d (computer): %s into its stock (%u)", k, REBIRTH_NAME, rd8(st));
    }
    return 1;
}
