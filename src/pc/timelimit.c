/* No time limit (F2 > Cheats, on by default): the campaign runs without its deadline, as in the game's
 * own Squirrel mode.
 *
 * The game: D_800A63E4 = turns left (each turn is half a month; 0xFF = no limit, Squirrel mode). The
 * turn advance (ov1 800BCB28) takes 1 off unless it is 0xFF, and when it reaches 0 the campaign ends
 * (D_800A67BC |= 0x10001; main 8001A68C then plays the time-up ending, func_800B793C). With 0xFF the
 * year also stops at 220 (as in Squirrel mode), and the screens that show the time left show none.
 *
 * Here: while the box is ticked, the game sees 0xFF. The real count is kept, unchanged, in a word of
 * RAM the game never uses (so save states keep it too), and it is what a memory card save gets (the
 * packer, main 80047D58, runs with it in place): a save keeps the deadline it had, and the original game
 * or an emulator loads it as it was. Untick the box and the count is put back where it stopped.
 * A count of 0 is never touched: the game sets it to 0 itself to end a campaign for other reasons.
 * The kept count is forgotten when the title's game start runs (ov3 800B9724: a new game, Squirrel
 * mode sets 0xFF there) and when a card save is unpacked (it brings its own count), so a Squirrel
 * game never gets another game's deadline.
 * Debug: BRIG_TIMELIMIT_TRACE=1 logs each change. */
#include "rt.h"
#include "settings.h"
#include "cheats.h"
#include "timelimit.h"
#include <stdlib.h>

#define TURNS_LEFT  0x800A63E4u
#define NO_LIMIT    0xFFu
#define KEEP        0x800090F8u   /* magic, real count: low RAM the game leaves unused (stars.c uses 0x80009000..7F) */
#define KEEP_MAGIC  0x544C494Du   /* "TLIM" */

static int trace(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("BRIG_TIMELIMIT_TRACE"); on = e && *e && *e != '0'; }
    return on;
}
static int kept(u32 *v) {
    if (rd32(KEEP) != KEEP_MAGIC) return 0;
    *v = rd32(KEEP + 4);
    return 1;
}

/* every frame: the game's count swapped for "no limit" while the box is ticked, back when it isn't */
void timelimit_vblank(void) {
    if (!cheat_in_game()) return;
    u32 v = rd32(TURNS_LEFT), real;
    static u32 last = 0xFFFFFFFF, last_hm = 0xFFFFFFFF;
    u32 hm = rd32(0x800A6930);
    if ((v != last || hm != last_hm) && trace())
        rt_log("[timelimit] turns left %u (year %u, half-month %u)", v, rd32(0x800A68E8), hm);
    last = v; last_hm = hm;
    if (g_settings.no_time_limit) {
        if (v == NO_LIMIT || v == 0) return;
        wr32(KEEP, KEEP_MAGIC); wr32(KEEP + 4, v);
        wr32(TURNS_LEFT, NO_LIMIT);
        if (trace()) rt_log("[timelimit] %u turns left kept, no limit now", v);
    } else if (v == NO_LIMIT && kept(&real)) {
        wr32(TURNS_LEFT, real);
        wr32(KEEP, 0);
        if (trace()) rt_log("[timelimit] limit back: %u turns left", real);
    }
}

/* a memory card save: written with the real count */
void f_main_80047D58(Ctx *c);
int hook_f_main_80047D58(Ctx *c) {
    static int inside;
    u32 real;
    if (inside || rd32(TURNS_LEFT) != NO_LIMIT || !kept(&real)) return 0;
    u32 sp = c->r[29], ra = c->r[31];
    wr32(TURNS_LEFT, real);
    inside = 1; f_main_80047D58(c); inside = 0;
    wr32(TURNS_LEFT, NO_LIMIT);
    c->r[29] = sp; c->r[31] = ra;
    if (trace()) rt_log("[timelimit] saved with %u turns left", real);
    return 1;
}

void timelimit_forget(void) { wr32(KEEP, 0); }
void hook_f_ov3_800B9724(Ctx *c) { (void)c; timelimit_forget(); }
