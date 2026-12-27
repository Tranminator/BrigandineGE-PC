/* User settings (sound volumes), persisted in the OS per-user config folder:
 *   macOS: ~/Library/Application Support/PortGamePC/Brigandine/settings.cfg
 *   Windows: %APPDATA%\PortGamePC\Brigandine\settings.cfg
 * Priority: environment variable (BRIG_BGM_VOLUME / BRIG_SFX_VOLUME / BRIG_MOVIE_VOLUME) > file > default. */
#include "settings.h"
#include "hdtext.h"
#include "portraits.h"
#include "castles.h"
#include "events.h"
#include "pictures.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* by name: a field added anywhere in Settings can't shift the others' defaults (fields not named: 0) */
Settings g_settings = {
    .bgm = 30, .sfx = 100, .movie = 50, .vsync = 1, .frameskip = 0, .show_perf = 0, .fast_load = 0,
    .ff_toggle = 1, .ff_speed = 0,
    .autosave = 1, .slot = 1, .mouse = 1, .mouse_speed = 50, .mouse_capture = 1, .render_scale = 1, .disc = 1,
    .screen_fit = 0, .fullscreen = 0, .window_scale = 3, .widescreen = 0, .hd_text = 1, .hd_font = 0, .hd_portraits = 1, .hd_castles = 1, .hd_events = 1, .hd_pictures = 1,
    .no_time_limit = 1, .golden_brigandine = 0, .ruler_gear = 1, .start_level1 = 0, .special_class_change = 0,
    .rebirth_elixir = 0, .rebirth_ai = 0,
};   /* BGM 30% matches the emulator balance (user-tested); movies 50% (user choice) */
extern float g_bgm_gain, g_sfx_gain, g_movie_gain;   /* audio.c */

static char g_path[1024];

static int clamp_pct(int v) { return v < 0 ? 0 : v > 100 ? 100 : v; }
static int clamp_range(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void settings_apply(void) {
    g_bgm_gain = g_settings.bgm / 100.0f;
    g_sfx_gain = g_settings.sfx / 100.0f;
    g_movie_gain = g_settings.movie / 100.0f;
    ht_configure(g_settings.hd_text);
    ht_set_font(g_settings.hd_font);
    pt_configure(g_settings.hd_portraits);
    cs_configure(g_settings.hd_castles);
    ev_configure(g_settings.hd_events);
    px_configure(g_settings.hd_pictures);
    ev_configure_title(g_settings.hd_pictures);
}

void settings_load(void) {
    char *dir = SDL_GetPrefPath("PortGamePC", "Brigandine");
    if (dir) { snprintf(g_path, sizeof g_path, "%ssettings.cfg", dir); SDL_free(dir); }
    FILE *f = g_path[0] ? fopen(g_path, "r") : NULL;
    if (f) {
        char line[128];
        while (fgets(line, sizeof line, f)) {
            int v;
            if (sscanf(line, "bgm=%d", &v) == 1) g_settings.bgm = clamp_pct(v);
            else if (sscanf(line, "sfx=%d", &v) == 1) g_settings.sfx = clamp_pct(v);
            else if (sscanf(line, "movie=%d", &v) == 1) g_settings.movie = clamp_pct(v);
            else if (sscanf(line, "vsync=%d", &v) == 1) g_settings.vsync = v != 0;
            else if (sscanf(line, "frameskip=%d", &v) == 1) g_settings.frameskip = clamp_range(v, 0, 4);
            else if (sscanf(line, "show_perf=%d", &v) == 1) g_settings.show_perf = v != 0;
            else if (sscanf(line, "fast_load=%d", &v) == 1) g_settings.fast_load = v != 0;
            else if (sscanf(line, "ff_toggle=%d", &v) == 1) g_settings.ff_toggle = v != 0;
            else if (sscanf(line, "ff_speed=%d", &v) == 1) g_settings.ff_speed = v == 2 || v == 3 || v == 4 ? v : 0;
            else if (sscanf(line, "autosave=%d", &v) == 1) g_settings.autosave = v != 0;
            else if (sscanf(line, "slot=%d", &v) == 1) g_settings.slot = clamp_range(v, 1, 10);
            else if (sscanf(line, "mouse=%d", &v) == 1) g_settings.mouse = v != 0;
            else if (sscanf(line, "mouse_speed=%d", &v) == 1) g_settings.mouse_speed = clamp_range(v, 5, 200);
            else if (sscanf(line, "mouse_capture=%d", &v) == 1) g_settings.mouse_capture = v != 0;
            else if (sscanf(line, "render_scale=%d", &v) == 1) g_settings.render_scale = clamp_range(v, 1, 8);
            else if (sscanf(line, "disc=%d", &v) == 1) g_settings.disc = clamp_range(v, 1, 2);
            else if (sscanf(line, "screen_fit=%d", &v) == 1) g_settings.screen_fit = clamp_range(v, 0, 3);
            else if (sscanf(line, "fullscreen=%d", &v) == 1) g_settings.fullscreen = v != 0;
            else if (sscanf(line, "window_scale=%d", &v) == 1) g_settings.window_scale = clamp_range(v, 1, 4);
            else if (sscanf(line, "widescreen=%d", &v) == 1) g_settings.widescreen = clamp_range(v, 0, 2);
            else if (sscanf(line, "hd_text=%d", &v) == 1) g_settings.hd_text = v != 0;
            else if (sscanf(line, "hd_font=%d", &v) == 1) g_settings.hd_font = clamp_range(v, 0, 3);
            else if (sscanf(line, "hd_portraits=%d", &v) == 1) g_settings.hd_portraits = v != 0;
            else if (sscanf(line, "hd_castles=%d", &v) == 1) g_settings.hd_castles = v != 0;
            else if (sscanf(line, "hd_events=%d", &v) == 1) g_settings.hd_events = v != 0;
            else if (sscanf(line, "hd_pictures=%d", &v) == 1) g_settings.hd_pictures = v != 0;
            else if (sscanf(line, "no_time_limit=%d", &v) == 1) g_settings.no_time_limit = v != 0;
            else if (sscanf(line, "golden_brigandine=%d", &v) == 1) g_settings.golden_brigandine = v != 0;
            else if (sscanf(line, "ruler_gear=%d", &v) == 1) g_settings.ruler_gear = v != 0;
            else if (sscanf(line, "start_level1=%d", &v) == 1) g_settings.start_level1 = v != 0;
            else if (sscanf(line, "special_class_change=%d", &v) == 1) g_settings.special_class_change = v != 0;
            else if (sscanf(line, "rebirth_elixir=%d", &v) == 1) g_settings.rebirth_elixir = v != 0;
            else if (sscanf(line, "rebirth_ai=%d", &v) == 1) g_settings.rebirth_ai = v != 0;
        }
        fclose(f);
    }
    const char *e;
    if ((e = getenv("BRIG_BGM_VOLUME"))) g_settings.bgm = atoi(e);
    if ((e = getenv("BRIG_SFX_VOLUME"))) g_settings.sfx = atoi(e);
    if ((e = getenv("BRIG_MOVIE_VOLUME"))) g_settings.movie = atoi(e);
    if ((e = getenv("BRIG_VSYNC"))) g_settings.vsync = atoi(e) != 0;
    if ((e = getenv("BRIG_FRAMESKIP"))) g_settings.frameskip = clamp_range(atoi(e), 0, 4);
    if ((e = getenv("BRIG_FAST_LOAD"))) g_settings.fast_load = atoi(e) != 0;
    if ((e = getenv("BRIG_FF_TOGGLE"))) g_settings.ff_toggle = atoi(e) != 0;
    if ((e = getenv("BRIG_FF_SPEED"))) { int v = atoi(e); g_settings.ff_speed = v == 2 || v == 3 || v == 4 ? v : 0; }
    if ((e = getenv("BRIG_SCALE"))) g_settings.render_scale = clamp_range(atoi(e), 1, 8);
    if ((e = getenv("BRIG_WIDESCREEN"))) g_settings.widescreen = clamp_range(atoi(e), 0, 2);
    if ((e = getenv("BRIG_HD_TEXT"))) g_settings.hd_text = atoi(e) != 0;
    if ((e = getenv("BRIG_HD_PORTRAIT"))) g_settings.hd_portraits = atoi(e) != 0;
    if ((e = getenv("BRIG_HD_CASTLE"))) g_settings.hd_castles = atoi(e) != 0;
    if ((e = getenv("BRIG_HD_EVENT"))) g_settings.hd_events = atoi(e) != 0;
    if ((e = getenv("BRIG_HD_PICTURE"))) g_settings.hd_pictures = atoi(e) != 0;
    if ((e = getenv("BRIG_NO_TIME_LIMIT"))) g_settings.no_time_limit = atoi(e) != 0;
    if ((e = getenv("BRIG_GOLDEN"))) g_settings.golden_brigandine = atoi(e) != 0;
    if ((e = getenv("BRIG_RULER_GEAR"))) g_settings.ruler_gear = atoi(e) != 0;
    if ((e = getenv("BRIG_START_LEVEL1"))) g_settings.start_level1 = atoi(e) != 0;
    if ((e = getenv("BRIG_SPECIAL_CLASS"))) g_settings.special_class_change = atoi(e) != 0;
    if ((e = getenv("BRIG_REBIRTH"))) g_settings.rebirth_elixir = atoi(e) != 0;
    if ((e = getenv("BRIG_REBIRTH_AI"))) g_settings.rebirth_ai = atoi(e) != 0;
    if ((e = getenv("BRIG_HD_FONT_FAMILY"))) g_settings.hd_font = clamp_range(atoi(e), 0, 3);
    settings_apply();
}

void settings_save(void) {
    if (!g_path[0]) return;
    FILE *f = fopen(g_path, "w");
    if (!f) return;
    fprintf(f, "# Brigandine GE native port settings\n# volumes 0-100\nbgm=%d\nsfx=%d\nmovie=%d\n"
               "# video: vsync 0/1, frameskip 0 off / 1 auto / 2-4 draw 1 of N, show_perf 0/1,\n"
               "# render_scale 1 = native (software) / 2-8 = hardware renderer at N x, screen_fit 0 = original 4:3 / 1 = integer / 2 = stretch / 3 = native 1x,\n"
               "# fullscreen 0 = window / 1 = fullscreen, window_scale 1-4 = window size in multiples of 320x240, widescreen 0 off / 1 16:9 / 2 16:10\n"
               "vsync=%d\nframeskip=%d\nshow_perf=%d\nrender_scale=%d\nscreen_fit=%d\nfullscreen=%d\nwindow_scale=%d\nwidescreen=%d\n"
               "# system: fast_load 0 = original CD speed / 1 = instant, autosave 0/1, slot = save slot for F5/F9 (1-10), mouse 0/1, mouse_speed 5-200 (%%), mouse_capture 0/1\nfast_load=%d\nautosave=%d\nslot=%d\nmouse=%d\nmouse_speed=%d\nmouse_capture=%d\n"
               "# ff_toggle 1 = Tab switches fast-forward on / off, 0 = fast-forward while Tab is held\nff_toggle=%d\n"
               "# ff_speed = fast-forward (hold Tab): 2 / 3 / 4 = times the game's speed, 0 = as fast as it can\nff_speed=%d\n"
               "# disc in the drive at the last session (1 / 2): the next start boots that disc\ndisc=%d\n"
               "# hd_text 0/1 = the game's text drawn with a vector font at the render scale (2x and up)\nhd_text=%d\n"
               "# hd_font = its font: 0 PT Sans Narrow / 1 Noto Sans / 2 Inter / 3 BG Fantasy\nhd_font=%d\n"
               "# hd_portraits 0/1 = portraits drawn from HD images in hd/portraits of this folder (2x and up)\nhd_portraits=%d\n"
               "# hd_castles 0/1 = strategy-map castles drawn from HD images in hd/castles of this folder (2x and up)\nhd_castles=%d\n"
               "# hd_events 0/1 = event pictures drawn from HD images in hd/events of this folder (2x and up)\nhd_events=%d\n"
               "# hd_pictures 0/1 = title, prologue, SELECT RULER and credits pictures drawn from HD images in hd/pictures of this folder (2x and up)\nhd_pictures=%d\n"
               "# no_time_limit 0/1 = the campaign has no deadline, as in Squirrel mode\nno_time_limit=%d\n"
               "# golden_brigandine 0/1 = the armor Brigandine (DEF +15, HP +15, immune to abnormal status, flies), in the game\ngolden_brigandine=%d\n"
               "# ruler_gear 0/1 = the special classes (rulers, Cador, Iria, Dinadan) use a base class's equipment\nruler_gear=%d\n"
               "# start_level1 0/1 = in a new game, the player's ruler and lieutenant start at level 1\nstart_level1=%d\n"
               "# special_class_change 0/1 = your special-class knights may take a base class and come back\nspecial_class_change=%d\n"
               "# rebirth_elixir 0/1 = the item Rebirth Elixir (ITEM menu: a knight's level -1, stats kept), in the game\nrebirth_elixir=%d\n"
               "# rebirth_ai 0/1 = computer kingdoms get Rebirth Elixir from quest 47 too, and use it\nrebirth_ai=%d\n",
            g_settings.bgm, g_settings.sfx, g_settings.movie, g_settings.vsync, g_settings.frameskip, g_settings.show_perf, g_settings.render_scale, g_settings.screen_fit, g_settings.fullscreen, g_settings.window_scale, g_settings.widescreen,
            g_settings.fast_load, g_settings.autosave, g_settings.slot, g_settings.mouse, g_settings.mouse_speed, g_settings.mouse_capture, g_settings.ff_toggle, g_settings.ff_speed, g_settings.disc, g_settings.hd_text, g_settings.hd_font, g_settings.hd_portraits, g_settings.hd_castles, g_settings.hd_events, g_settings.hd_pictures, g_settings.no_time_limit, g_settings.golden_brigandine, g_settings.ruler_gear, g_settings.start_level1, g_settings.special_class_change, g_settings.rebirth_elixir, g_settings.rebirth_ai);
    fclose(f);
}

const char *settings_path(void) { return g_path; }
