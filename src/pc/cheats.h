/* Cheats for testing (the settings window's Cheats tab): give items to a kingdom, fill its mana.
 * Each action writes the game's RAM once, when asked; nothing is held or rewritten afterwards. */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

#define CHEAT_ITEMS     148      /* item ids 0..147 */
#define CHEAT_ITEM_MAX  99       /* most of one item a kingdom gets from a cheat */
#define CHEAT_MANA_MAX  9999
#define CHEAT_KINGDOMS  6

int cheat_in_game(void);                 /* a campaign is running (strategy map or battle) */
int cheat_player_kingdom(void);          /* the kingdom chosen at SELECT RULER (0..5), -1 if none */
const char *cheat_kingdom_name(int k);
const char *cheat_item_name(int id);     /* the game's own name ("" if unknown) */
int cheat_item_type(int id);             /* 0 = ITEM menu (stat items), 1..27 = equipment */
int cheat_item_count(int k, int id);
int cheat_mana(int k);
/* adds add[id] of each item to kingdom k (each count capped at CHEAT_ITEM_MAX); returns the items added */
int cheat_give_items(int k, const int add[CHEAT_ITEMS]);
void cheat_max_mana(int k);

#ifdef __cplusplus
}
#endif
