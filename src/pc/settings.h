#pragma once

typedef struct {
    int bgm, sfx, movie;          /* percent, 0..100 */
    int vsync;                    /* 1 = present on vsync */
    int frameskip;                /* 0 off, 1 auto, 2..4 = draw 1 of N frames */
    int show_perf;                /* performance overlay */
    int fast_load;                /* 0 = original CD timing, 1 = instant loading */
    int ff_toggle;                /* Tab: 1 = a press switches fast-forward on / off, 0 = held while it is down */
    int ff_speed;                 /* fast-forward (hold Tab): 2 / 3 / 4 = that many times the game's speed, 0 = as fast as it can */
    int autosave;                 /* save states at each phase change and battle start */
    int slot;                     /* save slot used by F5 / F9 (1..10) */
    int mouse;                    /* mouse control (1 = on) */
    int mouse_speed;              /* game pointer speed, percent of the OS pointer */
    int mouse_capture;            /* 1 = game pointer (mouse captured), 0 = OS pointer */
    int render_scale;             /* 1 = native software renderer, 2..8 = hardware renderer at N x */
    int disc;                     /* disc in the drive at the last session (1 / 2): the next start boots it */
    int screen_fit;               /* 0 = original 4:3 (fit), 1 = integer scale, 2 = stretch, 3 = native 1x (320x240) */
    int fullscreen;               /* 0 = window, 1 = fullscreen (desktop resolution) */
    int window_scale;             /* window size: 1..4 x 320x240 */
    int widescreen;               /* 0 = off, 1 = 16:9, 2 = 16:10 (hardware renderer, screens that support it) */
    int hd_text;                  /* 1 = text redrawn with a vector font (hardware renderer, hdtext.c) */
    int hd_font;                  /* HD text font family: 0 PT Sans Narrow, 1 Noto Sans, 2 Inter */
    int hd_castles;               /* 1 = strategy-map castles drawn from HD images in <data>/hd/castles (castles.c) */
    int hd_pictures;              /* 1 = title, prologue, SELECT RULER, credits pictures from HD images in <data>/hd/pictures (pictures.c) */
    int hd_events;                /* 1 = event pictures drawn from HD images in <data>/hd/events (events.c) */
    int hd_portraits;             /* 1 = portraits drawn from HD images in <data>/hd/portraits (hardware renderer, portraits.c) */
    int no_time_limit;            /* 1 = the campaign has no deadline, as in Squirrel mode (timelimit.c) */
    int golden_brigandine;        /* 1 = the armor Brigandine is in the game (items.c); off by default */
    int ruler_gear;               /* 1 = the special classes (rulers, Cador, Iria, Dinadan) use a base class's equipment (items.c) */
    int start_level1;             /* 1 = a new game's player ruler and lieutenant start at level 1 (startlv.c); off by default */
    int special_class_change;     /* 1 = the player's special-class knights may change class and come back (classchg.c); off by default */
    int rebirth_elixir;           /* 1 = the item Rebirth Elixir (a knight's level -1, stats kept) is in the game (items.c); off by default */
    int rebirth_ai;               /* 1 = computer kingdoms get Rebirth Elixir from quest 47 too and use it (items.c); off by default */
} Settings;
extern Settings g_settings;

void settings_load(void);    /* file + env overrides, then apply */
void settings_apply(void);   /* push g_settings into the audio mixer */
void settings_save(void);
const char *settings_path(void);
