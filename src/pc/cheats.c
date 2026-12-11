/* Cheats for testing: give items to a kingdom, fill its mana (the settings window's Cheats tab).
 *
 * Unlike an emulator cheat, which writes its value again every frame while it is on (an item used
 * comes straight back), each action here writes the game's RAM once, when the button is pressed.
 *
 * Game data (main EXE, PS1 RAM):
 *   - kingdom block: 0x800ADD38 + kingdom * 158. +0 = mana (u16), +8 .. +8+147 = count of each item
 *     id (u8). Kingdoms: 0 New Almekia, 1 Norgard, 2 Leonia, 3 Caerleon, 4 Iscalio, 5 Esgares.
 *   - the player's kingdom: 0x800A5FEC (s32), written at SELECT RULER (overlay 3, 800B8xxx).
 *   - item table 0x80081BCC, 20 bytes per id: +0 name pointer, +4 type (0 = ITEM menu, 1..27 = the
 *     equipment kinds of the EQUIP menu).
 *   - overlay id 0x800B6838: 5 = strategy, 6 = battle. */
#include "cheats.h"
#include "rt.h"

#define KINGDOM_BLOCK 0x800ADD38u
#define KINGDOM_SIZE  158u
#define PLAYER_KINGDOM 0x800A5FECu
#define ITEM_TABLE    0x80081BCCu
#define OVERLAY_ID    0x800B6838u

static const char *const NAMES[CHEAT_KINGDOMS] = { "New Almekia", "Norgard", "Leonia", "Caerleon", "Iscalio", "Esgares" };

int cheat_in_game(void) {
    u32 ov = rd32(OVERLAY_ID);
    return ov == 5 || ov == 6;
}

int cheat_player_kingdom(void) {
    s32 k = (s32)rd32(PLAYER_KINGDOM);
    return cheat_in_game() && k >= 0 && k < CHEAT_KINGDOMS ? k : -1;
}

const char *cheat_kingdom_name(int k) { return k >= 0 && k < CHEAT_KINGDOMS ? NAMES[k] : "?"; }

const char *cheat_item_name(int id) {
    static char buf[CHEAT_ITEMS][32];
    if (id < 0 || id >= CHEAT_ITEMS) return "";
    u32 p = rd32(ITEM_TABLE + (u32)id * 20);
    int n = 0;
    if (p >= 0x80010000u && p < 0x80200000u)
        for (; n < 31; n++) { u8 c = (u8)rd8(p + (u32)n); if (c < 0x20 || c > 0x7E) break; buf[id][n] = (char)c; }
    buf[id][n] = 0;
    return buf[id];
}

int cheat_item_type(int id) { return id >= 0 && id < CHEAT_ITEMS ? (int)rd8(ITEM_TABLE + (u32)id * 20 + 4) : -1; }

static u32 block(int k) { return KINGDOM_BLOCK + (u32)k * KINGDOM_SIZE; }

int cheat_item_count(int k, int id) {
    if (k < 0 || k >= CHEAT_KINGDOMS || id < 0 || id >= CHEAT_ITEMS) return 0;
    return (int)rd8(block(k) + 8 + (u32)id);
}

int cheat_mana(int k) { return k >= 0 && k < CHEAT_KINGDOMS ? (int)rd16(block(k)) : 0; }

int cheat_give_items(int k, const int add[CHEAT_ITEMS]) {
    if (k < 0 || k >= CHEAT_KINGDOMS || !cheat_in_game()) return 0;
    int total = 0;
    for (int id = 0; id < CHEAT_ITEMS; id++) {
        if (add[id] <= 0) continue;
        int have = cheat_item_count(k, id), now = have + add[id];
        if (now > CHEAT_ITEM_MAX) now = CHEAT_ITEM_MAX;
        if (now > have) { wr8(block(k) + 8 + (u32)id, (u8)now); total += now - have; }
    }
    rt_log("[cheat] %s: %d items added", NAMES[k], total);
    return total;
}

void cheat_max_mana(int k) {
    if (k < 0 || k >= CHEAT_KINGDOMS || !cheat_in_game()) return;
    wr16(block(k), CHEAT_MANA_MAX);
    rt_log("[cheat] %s: mana %d", NAMES[k], CHEAT_MANA_MAX);
}
