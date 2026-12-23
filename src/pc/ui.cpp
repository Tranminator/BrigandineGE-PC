// Settings window (F2): tabs for Graphics, Sound, Controls, Save, System and Cheats, built with Dear ImGui.
// Changes apply immediately; closing the window (F2 / Esc / Close) saves settings.cfg.
#include "ui.h"
extern "C" void rt_log(const char *fmt, ...);
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_opengl3.h"
#include "video_gl.h"
#include "gpu_hw.h"
#include "mouse.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

extern "C" {
#include "settings.h"
#include "hdtext.h"
#include "portraits.h"
#include "castles.h"
#include "events.h"
#include "pictures.h"
#include "state.h"
#include "cheats.h"
void platform_apply_video(void);
void platform_apply_display(void);
void platform_ui_window(int open);
int ws_picture_w(void);
}
#include <time.h>

static SDL_Window *s_win;
static bool s_open;
static bool s_ready;
static char s_toast[128];
static Uint32 s_toast_until;

static const char *FONT_CANDIDATES[] = {
    "/System/Library/Fonts/Supplemental/Arial.ttf",      // macOS
    "/System/Library/Fonts/Helvetica.ttc",
    "C:\\Windows\\Fonts\\segoeui.ttf",                   // Windows
    "C:\\Windows\\Fonts\\arial.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",   // Linux
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
};

extern "C" void ui_init(SDL_Window *win, void *gl_context) {
    s_win = win;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;                                   // no imgui.ini next to the game
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.ConfigNavSwapGamepadButtons = true;                      // B confirms, A goes back: as in the game (Circle / Cross)
    ImGui::StyleColorsDark();
    ImGuiStyle &st = ImGui::GetStyle();
    st.WindowRounding = 8; st.FrameRounding = 4; st.TabRounding = 4; st.GrabRounding = 4;
    st.WindowPadding = ImVec2(16, 14); st.ItemSpacing = ImVec2(10, 9);

    // crisp text on HiDPI: rasterise the font at pixel density, then scale back
    int ww, wh, ow, oh;
    SDL_GetWindowSize(win, &ww, &wh);
    vgl_drawable_size(&ow, &oh);
    float dpi = ww ? (float)ow / ww : 1.0f;
    for (const char *path : FONT_CANDIDATES) {
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        fclose(f);
        if (io.Fonts->AddFontFromFileTTF(path, 17.0f * dpi)) { io.FontGlobalScale = 1.0f / dpi; break; }
    }
    ImGui_ImplSDL2_InitForOpenGL(win, gl_context);
    ImGui_ImplOpenGL3_Init("#version 150");
    s_ready = true;
}

/* s contains t, letters in either case (strcasestr is not on Windows) */
static bool has_text(const char *s, const char *t) {
    for (; *s; s++) {
        size_t i = 0;
        while (t[i] && s[i] && tolower((unsigned char)s[i]) == tolower((unsigned char)t[i])) i++;
        if (!t[i]) return true;
    }
    return !*t;
}

extern "C" int ui_is_open(void) { return s_open; }
/* tests (BRIG_KEYS Text=...): type into the focused text box */
extern "C" void ui_type_text(const char *s) { if (ImGui::GetCurrentContext()) ImGui::GetIO().AddInputCharactersUTF8(s); }

extern "C" void ui_toast(const char *msg) {
    snprintf(s_toast, sizeof s_toast, "%s", msg);
    s_toast_until = SDL_GetTicks() + 2000;
}

static void toast_overlay(void) {
    if (!s_toast[0] || SDL_GetTicks() > s_toast_until) return;
    ImGuiIO &io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 12, io.DisplaySize.y - 12), ImGuiCond_Always, ImVec2(1, 1));
    ImGui::SetNextWindowBgAlpha(0.7f);
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                          ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##toast", nullptr, fl)) ImGui::TextUnformatted(s_toast);
    ImGui::End();
}

static void close_ui(void) { s_open = false; settings_save(); vgl_save_config(); platform_ui_window(0); }

extern "C" int ui_event(const SDL_Event *e) {
    if (!s_ready) return 0;
    if (e->type == SDL_KEYDOWN && !e->key.repeat) {
        if (e->key.keysym.sym == SDLK_F2) { if (s_open) close_ui(); else { s_open = true; platform_ui_window(1); } return 1; }
        if (s_open && e->key.keysym.sym == SDLK_ESCAPE) { close_ui(); return 1; }
    }
    ImGui_ImplSDL2_ProcessEvent(e);
    if (!s_open) return 0;
    // while open, the UI owns keyboard, mouse and controller input
    switch (e->type) {
    case SDL_KEYDOWN: case SDL_KEYUP: case SDL_TEXTINPUT:
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: case SDL_MOUSEWHEEL: case SDL_MOUSEMOTION:
    case SDL_CONTROLLERBUTTONDOWN: case SDL_CONTROLLERBUTTONUP: case SDL_CONTROLLERAXISMOTION:
        return 1;
    }
    return 0;
}

static bool slider_pct(const char *label, int *v) {
    bool ch = ImGui::SliderInt(label, v, 0, 100, "%d%%");
    if (ch) settings_apply();
    return ch;
}

/* mouse help, shown by the ? button next to "Mouse control" */
static const char *MOUSE_BUTTONS[][2] = {
    { "Left", "Circle (confirm)" }, { "Right", "Cross (back)" }, { "Middle", "Triangle" },
    { "Wheel", "Up / Down" }, { "Side button", "Start" },
};
static const char *MOUSE_SCREENS[][2] = {
    { "Battle map", "Move to a hex, click to select; attack / spell targets the same way." },
    { "Strategy map", "The quill follows the mouse; click a castle." },
    { "Both maps", "Push against an edge to scroll; it keeps scrolling at the game's Cursor Speed until you move back. Right click with the free cursor = Start." },
    { "Menus, lists", "Organize grids, attacks, magic, skills, SUMMON...: point, click. Push past the end or use the wheel to scroll." },
    { "Troop lists", "Ctrl / Shift / middle click marks a troop." },
    { "Yes / No", "Move left / right, click." },
    { "Unit status", "Point at an attack / spell / skill to read it." },
    { "Events", "Click for the next line; hold the left button to fast-forward (also during the enemy's battle turn)." },
    { "UNITS", "Push sideways for the other columns. Above the first knight is the header row: pick a column, click to sort." },
    { "DOMAIN", "The box follows the mouse; click to jump." },
    { "SAVE / LOAD", "Point at a file, click." },
    { "EQUIP / ITEM", "Point at an item, click." },
    { "NAME", "Point at a letter or command, click." },
    { "Title", "Click for PUSH START, then point and click." },
    { "SELECT RULER", "Push sideways or use the wheel." },
};
static void help_rows(const char *id, const char *c1, const char *c2, const char *(*rows)[2], int n, float w1) {
    if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) return;
    ImGui::TableSetupColumn(c1, ImGuiTableColumnFlags_WidthFixed, w1);
    ImGui::TableSetupColumn(c2, ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();
    for (int i = 0; i < n; i++) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn(); ImGui::TextColored(ImVec4(0.85f, 0.88f, 1, 1), "%s", rows[i][0]);
        ImGui::TableNextColumn(); ImGui::TextWrapped("%s", rows[i][1]);
    }
    ImGui::EndTable();
}

static void hint(const char *t) {   /* wrapped, dimmed help text */
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", t);
    ImGui::PopStyleColor();
}

/* "?" after the item before it: hovering names it, a click opens a popup with a title and body() */
template <class F> static void help(const char *id, const char *title, F body, float width = 480) {
    ImGui::SameLine();
    ImGui::PushID(id);
    if (ImGui::SmallButton("?")) ImGui::OpenPopup("help");
    static const char *want_help = getenv("BRIG_UI_HELP");   /* debug: BRIG_UI_HELP=<id> opens that "?" once (screenshots) */
    if (want_help && !strcmp(want_help, id)) { ImGui::OpenPopup("help"); want_help = nullptr; }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("About: %s", title);
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_PopupBg);
    bg.w = 1;                                       /* opaque: nothing of the window under it shows through */
    ImGui::PushStyleColor(ImGuiCol_PopupBg, bg);
    bool open = ImGui::BeginPopup("help");
    ImGui::PopStyleColor();
    if (open) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 6));
        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1), "%s", title);
        ImGui::Separator();
        ImGui::Spacing();
        body();
        ImGui::PopStyleVar();
        ImGui::EndPopup();
    }
    ImGui::PopID();
}
static void help_text(const char *t) { ImGui::TextWrapped("%s", t); }
static void help_point(const char *label, const char *t) {   /* a bullet, the label brighter, its text under it */
    ImGui::Bullet();
    ImGui::TextColored(ImVec4(0.85f, 0.88f, 1, 1), "%s", label);
    ImGui::Indent(ImGui::GetTreeNodeToLabelSpacing());   /* the text under the label, lined up */
    ImGui::TextWrapped("%s", t);
    ImGui::Unindent(ImGui::GetTreeNodeToLabelSpacing());
}
static void help_note(const char *t) {
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", t);
    ImGui::PopStyleColor();
}

static void tab_graphics(void) {
    bool vsync = g_settings.vsync != 0;
    if (ImGui::Checkbox("VSync", &vsync)) { g_settings.vsync = vsync; platform_apply_video(); }
    hint("On: no tearing. Off: best on variable-refresh displays (ProMotion, G-Sync, FreeSync).");

    ImGui::Spacing();
    static const char *skip_names[] = { "Off", "Auto (when the game falls behind)", "Draw 1 of 2 frames",
                                        "Draw 1 of 3 frames", "Draw 1 of 4 frames" };
    int fs = g_settings.frameskip;
    if (ImGui::Combo("Frame skip", &fs, skip_names, IM_ARRAYSIZE(skip_names))) g_settings.frameskip = fs;
    hint("Skips drawing on slow machines so the game keeps its normal speed.");
    static const char *disp_names[] = { "Window", "Fullscreen" };
    if (ImGui::Combo("Display", &g_settings.fullscreen, disp_names, IM_ARRAYSIZE(disp_names))) platform_apply_display();
    ImGui::BeginDisabled(g_settings.fullscreen != 0);
    /* window sizes follow the picture: 4:3, or wider with widescreen chosen */
    char size_buf[4][48]; const char *size_names[4];
    for (int i = 0; i < 4; i++) {
        snprintf(size_buf[i], sizeof size_buf[i], "%dx (%dx%d%s)", i + 1, ws_picture_w() * (i + 1), 240 * (i + 1),
                 i == 0 ? ", original size" : i == 2 ? ", default" : "");
        size_names[i] = size_buf[i];
    }
    int ws = g_settings.window_scale - 1;
    if (ImGui::Combo("Window size", &ws, size_names, 4)) { g_settings.window_scale = ws + 1; platform_apply_display(); }
    ImGui::EndDisabled();
    hint("At 1x and 2x the window grows while this settings window is open, and shrinks back when it closes.");
    static const char *ws_names[] = { "Off (4:3)", "16:9", "16:10" };
    if (ImGui::Combo("Widescreen", &g_settings.widescreen, ws_names, IM_ARRAYSIZE(ws_names))) platform_apply_display();
    hint("Shows more of the strategy map at the sides; menus, events and movies stay 4:3. Needs an internal "
         "resolution of 2x or more (Renderer below).");
    static const char *fit_names[] = { "Original (4:3)", "Integer scale", "Stretch", "Native 1x (320x240)" };
    ImGui::Combo("Screen fit", &g_settings.screen_fit, fit_names, IM_ARRAYSIZE(fit_names));
    hint("F3 switches in game. Original: the 4:3 picture as large as fits. Integer: whole multiples of 320x240, "
         "sharp and even pixels (a border may remain). Stretch: fills the window. Native 1x: the original 320x240, centred.");

    ImGui::SeparatorText("Renderer");
    {
        static const char *names[] = { "Native (software, 320x240)", "2x", "3x", "4x", "5x", "6x", "7x", "8x" };
        int maxs = hw_max_scale(), cur_s = g_settings.render_scale < 1 ? 1 : g_settings.render_scale;
        if (ImGui::BeginCombo("Internal resolution", names[cur_s - 1])) {
            for (int s = 1; s <= maxs && s <= 8; s++)
                if (ImGui::Selectable(names[s - 1], s == cur_s)) { g_settings.render_scale = s; platform_apply_video(); }
            ImGui::EndCombo();
        }
        hint("2x and up draw the game with the graphics card at a higher resolution: sharper 3D, smooth "
             "colour gradients. Native is the exact PS1 picture. Scanline/CRT shaders look best at Native.");
        ImGui::BeginDisabled(cur_s < 2);
        bool ht = g_settings.hd_text != 0;
        if (ImGui::Checkbox("HD text", &ht)) { g_settings.hd_text = ht; settings_apply(); }
        ImGui::BeginDisabled(!ht);
        const char *fn = kanji_hd_family_name(g_settings.hd_font);
        if (ImGui::BeginCombo("HD text font", fn ? fn : "?")) {
            for (int i = 0; kanji_hd_family_name(i); i++)
                if (ImGui::Selectable(kanji_hd_family_name(i), i == g_settings.hd_font)) { g_settings.hd_font = i; settings_apply(); }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        char st[160]; ht_stats(st, sizeof st);
        char msg[400];
        snprintf(msg, sizeof msg, "Draws the game's text (dialogue, menus, names, numbers) with a vector font at the internal "
                 "resolution instead of the dot font: same layout and colours. Text already on screen changes the next "
                 "time it is drawn. (%s)", st);
        hint(msg);

        ImGui::Spacing();
        ImGui::BeginDisabled(cur_s < 2);
        bool hp = g_settings.hd_portraits != 0;
        if (ImGui::Checkbox("HD portraits", &hp)) { g_settings.hd_portraits = hp; settings_apply(); }
        ImGui::EndDisabled();
        static int pt_have = -1; static Uint32 pt_when;      /* the folder is counted at most every 2 s */
        if (pt_have < 0 || SDL_GetTicks() - pt_when > 2000) { pt_count(&pt_have); pt_when = SDL_GetTicks(); }
        int pt_all = pt_count(nullptr);
        help("portraits", "HD portraits", [pt_all] {
            help_text("Knight and monster portraits are drawn from large redrawn images instead of the "
                      "game's small ones: same place, size and colours, including fades.");
            help_point("Where the images go", pt_dir());
            char t[160];
            snprintf(t, sizeof t, "%d of %d portraits have an image there (NNN.png, 000 to %03d, numbered as in "
                     "ETC/FACE.BIN). Portraits without one keep the game's pixels.", pt_have, pt_all, pt_all - 1);
            help_point("Found", t);
            help_note("Needs Internal resolution 2x or more. The images are not part of the game or of this "
                      "port: you supply them.");
        });

        ImGui::BeginDisabled(cur_s < 2);
        bool hc = g_settings.hd_castles != 0;
        if (ImGui::Checkbox("HD castles", &hc)) { g_settings.hd_castles = hc; settings_apply(); }
        ImGui::EndDisabled();
        static int cs_have = -1; static Uint32 cs_when;
        if (cs_have < 0 || SDL_GetTicks() - cs_when > 2000) { cs_count(&cs_have); cs_when = SDL_GetTicks(); }
        help("castles", "HD castles", [] {
            help_text("The castles on the strategy map are drawn from large redrawn images instead of the "
                      "game's small ones. Each castle stands on its own map ground (grass, road, sand or water, "
                      "the game's pixels); light and fog stay the game's.");
            help_point("Where the images go", cs_dir());
            char t[300];
            snprintf(t, sizeof t, "%d of 2 images there: square.png (the square castle, 32x32 map texels: "
                     "the castle in the middle of its four map cells) and hex.png (the hexagon castle, 48x32). "
                     "The castle alone on a transparent background.", cs_have);
            help_point("Found", t);
            help_note("Needs Internal resolution 2x or more. The images are not part of the game or of this "
                      "port: you supply them. A castle without its image keeps the game's pixels.");
        });

        ImGui::BeginDisabled(cur_s < 2);
        bool he = g_settings.hd_events != 0;
        if (ImGui::Checkbox("HD event pictures", &he)) { g_settings.hd_events = he; settings_apply(); }
        ImGui::EndDisabled();
        static int ev_have = -1; static Uint32 ev_when;
        if (ev_have < 0 || SDL_GetTicks() - ev_when > 2000) { ev_count(&ev_have); ev_when = SDL_GetTicks(); }
        int ev_all = ev_count(nullptr);
        help("events", "HD event pictures", [ev_all] {
            help_text("The story's event pictures are drawn from large redrawn images instead of the game's "
                      "320x240 ones. The text box, portraits and fades stay the game's, drawn over them.");
            help_point("Widescreen", "A 16:9 image fills the whole screen: its middle 4:3 is the picture, "
                       "what is left and right of it the sides (no mirrored, blurred sides). A 4:3 image "
                       "keeps those.");
            help_point("Where the images go", ev_dir());
            char t[260];
            snprintf(t, sizeof t, "%d of %d pictures have an image there (NNN.jpg or NNN.png, 000 to %03d, numbered "
                     "as in ETC/VISUAL.BIN). Pictures without one keep the game's pixels.", ev_have, ev_all, ev_all - 1);
            help_point("Found", t);
            help_note("Needs Internal resolution 2x or more. The images are not part of the game or of this "
                      "port: you supply them.");
        });

        ImGui::BeginDisabled(cur_s < 2);
        bool hpx = g_settings.hd_pictures != 0;
        if (ImGui::Checkbox("HD other pictures", &hpx)) { g_settings.hd_pictures = hpx; settings_apply(); }
        ImGui::EndDisabled();
        static int px_have = -1; static Uint32 px_when;
        if (px_have < 0 || SDL_GetTicks() - px_when > 2000) { px_count(&px_have); px_when = SDL_GetTicks(); }
        int px_all = px_count(nullptr);
        help("pictures", "HD other pictures", [px_all] {
            help_text("The game's other painted pictures are drawn from large redrawn images: the title "
                      "screen (castle, logo, menu), the rune wall of NEW GAME and RECOLLECTION, the prologue's "
                      "burning castle, SELECT RULER's map and rulers, the multiplayer prologue's and the "
                      "ending credits' sepia pictures.");
            help_point("Where the images go", px_dir());
            char t[400];
            snprintf(t, sizeof t, "%d of %d pictures have an image there, named after the game's file and the "
                     "picture's place in it: TITLE-000.jpg, TITLE-001.png, WALL-000.jpg, RUIN-000.jpg, "
                     "OPEN_BG-NNN.jpg, LORDSEL-NNN.png, STAFF_X-NNN.jpg. An image wider than the picture has "
                     "the picture in its middle and gives the widescreen sides; transparency comes from the "
                     "image's own alpha.", px_have, px_all);
            help_point("Found", t);
            help_note("Needs Internal resolution 2x or more. The images are not part of the game or of this "
                      "port: you supply them. A picture without its image keeps the game's pixels.");
        });
    }

    ImGui::SeparatorText("Shader");
    int cur = vgl_shader_current();
    if (ImGui::BeginCombo("Shader", vgl_shader_name(cur))) {
        for (int i = 0; i < vgl_shader_count(); i++) {
            if (i > 0 && vgl_shader_is_builtin(i - 1) && !vgl_shader_is_builtin(i)) ImGui::Separator();
            if (ImGui::Selectable(vgl_shader_name(i), i == cur)) vgl_select_shader(i);
            if (i == cur) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Reload")) vgl_rescan_shaders();
    static const char *descs[] = {
        "Crisp pixels without uneven widths at any window size (default).",
        "Raw nearest-neighbour pixels.",
        "Bilinear filtering: soft image.",
        "Dark gaps between lines, like a TV.",
        "Curved CRT screen: scanlines, shadow mask, glow.",
    };
    cur = vgl_shader_current();
    if (cur >= 0 && cur < (int)IM_ARRAYSIZE(descs) && vgl_shader_is_builtin(cur)) hint(descs[cur]);
    else {
        bool lin = vgl_filter_linear() != 0;
        if (ImGui::Checkbox("Bilinear texture filter", &lin)) vgl_set_filter_linear(lin);
    }
    for (int i = 0; i < vgl_param_count(); i++) {
        VglParam *p = vgl_param(i);
        ImGui::PushID(i);
        if (ImGui::SliderFloat(p->desc, &p->value, p->min, p->max, "%.2f")) {
            if (p->step > 0) p->value = p->min + (float)(int)((p->value - p->min) / p->step + 0.5f) * p->step;
            vgl_param_changed(i);
        }
        ImGui::PopID();
    }
    if (vgl_param_count() > 0 && ImGui::Button("Reset to defaults")) vgl_reset_params();
    hint("More shaders: put RetroArch single-pass .glsl files in the shaders folder, then press Reload.");
    if (ImGui::Button("Open shaders folder")) {
        char url[1200]; snprintf(url, sizeof url, "file://%s", vgl_shader_dir());
        SDL_OpenURL(url);
    }

    ImGui::Spacing();
    bool perf = g_settings.show_perf != 0;
    if (ImGui::Checkbox("Show performance", &perf)) g_settings.show_perf = perf;
}

static void tab_sound(void) {
    slider_pct("Music (BGM)", &g_settings.bgm);
    slider_pct("Sound effects (SFX)", &g_settings.sfx);
    slider_pct("Movies", &g_settings.movie);
    ImGui::Spacing();
    ImGui::TextDisabled("Mono / Stereo is in the game's own Options menu.");
}

static void tab_controls(void) {
    static const char *rows[][3] = {
        { "D-pad", "Arrow keys", "D-pad" }, { "Circle (confirm)", "X", "B" }, { "Cross (cancel)", "Z", "A" },
        { "Triangle", "S", "Y" }, { "Square", "A", "X" }, { "L1 / R1", "Q / E", "LB / RB" },
        { "L2 / R2", "1 / 3", "LT / RT" }, { "Start / Select", "Enter / Backspace", "Start / Back" },
        { "Fast-forward (on / off, or hold: System tab)", "Tab", "" }, { "Quick save / load", "F5 / F9", "Back + LB / RB" }, { "Change save slot", "Left Shift + Left / Right", "Back + D-pad L / R" },
        { "Screen fit (original / integer / stretch / 1x)", "F3", "" }, { "This window", "F2", "" },
        { "This window: confirm / back", "Enter / Esc", "B / A (as in the game)" },
    };
    bool m = g_settings.mouse != 0;
    if (ImGui::Checkbox("Mouse control", &m)) g_settings.mouse = m;
    help("mouse", "Mouse control", [] {
        help_text("The mouse drives the game's own cursor (one pointer). It is released while this window "
                  "is open or the game is in the background.");
        ImGui::Spacing();
        help_rows("buttons", "Mouse", "PS1 button", MOUSE_BUTTONS, IM_ARRAYSIZE(MOUSE_BUTTONS), 130);
        ImGui::Spacing(); ImGui::Spacing();
        help_rows("screens", "Where", "How", MOUSE_SCREENS, IM_ARRAYSIZE(MOUSE_SCREENS), 130);
    }, 600);
    ImGui::BeginDisabled(!m);
    bool cap = g_settings.mouse_capture != 0;
    if (ImGui::Checkbox("Game pointer (captures the mouse)", &cap)) g_settings.mouse_capture = cap;
    ImGui::BeginDisabled(!cap);
    ImGui::SliderInt("Pointer speed", &g_settings.mouse_speed, 5, 100, "%d%%");
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::Spacing();
    if (ImGui::BeginTable("keys", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableSetupColumn("PS1"); ImGui::TableSetupColumn("Keyboard"); ImGui::TableSetupColumn("Controller");
        ImGui::TableHeadersRow();
        for (auto &r : rows) {
            ImGui::TableNextRow();
            for (int c = 0; c < 3; c++) { ImGui::TableSetColumnIndex(c); ImGui::TextUnformatted(r[c]); }
        }
        ImGui::EndTable();
    }
}

static void tab_system(void) {
    static const char *names[] = { "Original CD speed", "Fast" };
    int fl = g_settings.fast_load;
    ImGui::SetNextItemWidth(220);
    if (ImGui::Combo("Loading", &fl, names, IM_ARRAYSIZE(names))) g_settings.fast_load = fl;
    help("loading", "Loading", [] {
        help_point("Original CD speed", "Disc reads take as long as on a PS1 (2x CD drive), so loading "
                   "screens such as the castle name and \"Now Loading\" stay up like on the console.");
        help_point("Fast", "Data loads instantly.");
    });
    ImGui::Spacing();

    static const char *ffk_names[] = { "Press to switch on / off", "Hold" };
    int ffk = g_settings.ff_toggle ? 0 : 1;
    ImGui::SetNextItemWidth(220);
    if (ImGui::Combo("Fast-forward key (Tab)", &ffk, ffk_names, IM_ARRAYSIZE(ffk_names))) g_settings.ff_toggle = ffk == 0;
    help("ffkey", "Fast-forward key (Tab)", [] {
        help_point("Press to switch on / off", "Press Tab once: the game runs fast until you press Tab again. "
                   "\">>\" and the speed show at the top right while it runs.");
        help_point("Hold", "The game runs fast only while Tab is held down.");
        help_note("Default: Press to switch on / off. Tab does nothing here while this window is open.");
    });
    ImGui::Spacing();

    static const char *ff_names[] = { "2x", "3x", "4x", "As fast as it can" };
    int ffi = g_settings.ff_speed >= 2 && g_settings.ff_speed <= 4 ? g_settings.ff_speed - 2 : 3;
    ImGui::SetNextItemWidth(220);
    if (ImGui::Combo("Fast-forward speed", &ffi, ff_names, IM_ARRAYSIZE(ff_names))) g_settings.ff_speed = ffi < 3 ? ffi + 2 : 0;
    help("ffspeed", "Fast-forward speed", [] {
        help_text("How fast the game runs while fast-forward is on (Tab).");
        ImGui::Spacing();
        help_point("2x / 3x / 4x", "That many times the game's own speed, steady.");
        help_point("As fast as it can", "No limit: as fast as your computer runs it (it may vary from screen to screen).");
        help_note("Default: As fast as it can. Turning it off goes back to the normal speed at once.");
    });
    ImGui::Spacing();

    bool ntl = g_settings.no_time_limit != 0;
    if (ImGui::Checkbox("No time limit", &ntl)) g_settings.no_time_limit = ntl;
    help("ntl", "No time limit", [] {
        help_text("The campaign has no deadline, as in the game's own Squirrel mode.");
        help_note("The game's turns left are kept (also in memory card saves) and count again when unticked.");
    });
    ImGui::Spacing();

    bool golden = g_settings.golden_brigandine != 0;
    if (ImGui::Checkbox("Brigandine armor", &golden)) g_settings.golden_brigandine = golden;
    help("golden", "Brigandine armor", [] {
        help_text("A new armor for rulers, shown with a gold star before its name. One in the game.");
        ImGui::Spacing();
        if (ImGui::BeginTable("stats", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 110);
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
            static const char *rows[][2] = { { "Type", "Heavy armor; a robe in Leonia, Caerleon" }, { "DEF", "+15" }, { "HP", "+15" },
                                             { "Effect", "Immune to abnormal status" }, { "Movement", "Flies" } };
            for (auto &r : rows) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextDisabled("%s", r[0]);
                ImGui::TableNextColumn(); ImGui::TextUnformatted(r[1]);
            }
            ImGui::EndTable();
        }
        ImGui::Spacing();
        help_point("At the start", "Nobody has it.");
        help_point("Found", "The first kingdom to hold 24 castles, yours or the computer's, gets it: its ruler puts it on at once "
                   "(what was in that slot goes to the stock). Saves already past 24 castles get nothing.");
        help_point("In EQUIP", "Taken off and put on like any item, by rulers only.");
        help_point("Computer", "A computer kingdom with it in stock puts it on its ruler.");
        help_point("Battle", "Its wearer may drop it when beaten, as the game drops items.");
        help_point("Kingdom gone", "It goes to the stock of the kingdom that took the last castle.");
        help_point("Kind", "Heavy armor or robe follows the kingdom holding it, whenever it changes hands.");
        help_note("Off by default. Unticked, it is out of the game: off every knight, out of every stock.");
    });
    ImGui::Spacing();

    bool rebirth = g_settings.rebirth_elixir != 0;
    if (ImGui::Checkbox("Rebirth Elixir", &rebirth)) g_settings.rebirth_elixir = rebirth;
    help("rebirth", "Rebirth Elixir", [] {
        help_text("A new item, used from the ITEM menu, shown with a gold star before its name.");
        ImGui::Spacing();
        help_point("Effect", "The knight's level goes down by one. HP, MP, STR, INT, AGI and Rune Power stay as they are, "
                   "so its later level-ups add to them again.");
        help_point("EXP", "The EXP made toward the next level is kept (up to the lower level's next level).");
        help_point("Class", "The class and its stars stay, even below level 10 or 20.");
        help_point("Who", "Knights only. On a monster or a knight at level 1 it does nothing and goes back to the stock.");
        help_point("At the start", "Nobody has it.");
        help_note("Off by default. Unticked, it is out of every stock.");
    });
    ImGui::SameLine(0, 24);
    ImGui::BeginDisabled(!rebirth);
    bool rai = g_settings.rebirth_ai != 0;
    if (ImGui::Checkbox("Computer too", &rai)) g_settings.rebirth_ai = rai;
    ImGui::EndDisabled();
    help("rebirth_ai", "Rebirth Elixir: Computer too", [] {
        help_text("Whether the computer's kingdoms get the Rebirth Elixir and use it, as you do.");
        ImGui::Spacing();
        help_point("Getting it", "A computer knight back from the quest \"The Stone Face 2\" brings one to his kingdom's stock "
                   "(the game shows no story for the computer's quests).");
        help_point("Using it", "Each Organize turn, a computer kingdom with one in stock uses one on its knight of the highest level.");
        help_point("Not wasted", "Knights whose STR, INT and AGI are all at 200, the cap, are skipped: more levels would add only "
                   "HP, MP and Rune Power. With nobody left, the kingdom keeps the Elixir for later.");
        help_point("Unticked", "Only you get it: the computer's quest gives nothing, and the computer never uses one.");
        help_note("Off by default. Works only while Rebirth Elixir is ticked.");
    });
    ImGui::Spacing();

    bool rg = g_settings.ruler_gear != 0;
    if (ImGui::Checkbox("Special classes: base class equipment", &rg)) g_settings.ruler_gear = rg;
    help("gear", "Special classes: base class equipment", [] {
        help_text("The classes only one knight has may wear only accessories in the game. Ticked, each uses "
                  "the equipment of a base class (accessories still included). Only the equipment changes: "
                  "the class, its stats and its spells stay the same.");
        ImGui::Spacing();
        static const char *rows[][3] = {
            { "Lance", "Prince, King", "Paladin + great swords" },
            { "Vaynard", "Lord", "Samurai + axes" },
            { "Lyonesse", "Queen", "Saint + whips" },
            { "Cai", "Runeweaver", "Rune Caster + maces" },
            { "Dryst", "Mad Monarch, Mad Tyrant", "Black Knight + axes" },
            { "Zemeckis", "Emperor", "Black Knight + great swords" },
            { "Cador", "Death Knight", "Black Knight, axes instead of swords" },
            { "Iria", "Killer Doll", "Valkyrie" },
            { "Dinadan", "Blade Master", "Paladin" },
        };
        if (ImGui::BeginTable("gear", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("Knight");
            ImGui::TableSetupColumn("Class");
            ImGui::TableSetupColumn("Equipment of", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();
            for (auto &r : rows) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(r[0]);
                ImGui::TableNextColumn(); ImGui::TextDisabled("%s", r[1]);
                ImGui::TableNextColumn(); ImGui::TextUnformatted(r[2]);
            }
            ImGui::EndTable();
        }
        help_note("The game has no Wizard or Avenger class: Rune Caster and Black Knight stand for them. "
                  "Computer knights follow the same rule. Unticked: the game's own rule (what they already "
                  "wear stays on).");
    }, 560);
    ImGui::Spacing();

    bool s1 = g_settings.start_level1 != 0;
    if (ImGui::Checkbox("Rulers start at level 1", &s1)) g_settings.start_level1 = s1;
    help("startlv", "Rulers start at level 1", [] {
        help_text("In a new game, the ruler you pick and the ruler's lieutenant start at level 1, EXP 0, "
                  "with stats fit for level 1. Computer kingdoms keep the game's own levels and stats.");
        ImGui::Spacing();
        static const char *rows[][2] = {
            { "Lance", "Gereint" }, { "Vaynard", "Guinglain" }, { "Lyonesse", "Kiloph" },
            { "Cai", "Dinadan" }, { "Dryst", "Iria" }, { "Zemeckis", "Cador" },
        };
        help_rows("startlv_rows", "Ruler", "Lieutenant", rows, 6, 120);
        ImGui::Spacing();
        help_point("HP and MP", "Each level above 1 is taken back at its average gain, along the classes the "
                                "knight would have grown through (a base class up to level 9, the next tier "
                                "to 19, the last tier from 20).");
        help_point("STR, INT, AGI", "Together 192, as Lance's at level 1, shared in the knight's own "
                                    "proportions.");
        help_point("Rune Power", "Each level above 1 is taken back at its average gain. It bounds the total "
                                 "Cost of the monsters a knight leads; some knights have little of it by "
                                 "design (Cador, as Esclados or Shred).");
        help_point("Level-ups", "The game's own, in the knight's own class.");
        help_note("Used when a new game starts (after SELECT RULER): ticking it later does not change a game "
                  "in progress.");
    }, 520);
    ImGui::Spacing();

    bool sc = g_settings.special_class_change != 0;
    if (ImGui::Checkbox("Special classes change class", &sc)) g_settings.special_class_change = sc;
    help("classchg", "Special classes change class", [] {
        help_text("Your rulers and the special-class lieutenants may take a base class in CLASS, train it "
                  "like any knight, and come back to their own class at any time. Computer kingdoms keep "
                  "the game's rule.");
        ImGui::Spacing();
        static const char *rows[][2] = {
            { "Lance", "Prince, King once crowned" }, { "Lyonesse", "Queen" }, { "Vaynard", "Lord" },
            { "Cai", "Runeweaver" }, { "Zemeckis", "Emperor" }, { "Dryst", "Mad Monarch, Mad Tyrant from level 30" },
            { "Cador", "Death Knight" }, { "Iria", "Killer Doll" }, { "Dinadan", "Blade Master" },
        };
        help_rows("classchg_rows", "Knight", "Own class", rows, 9, 110);
        ImGui::Spacing();
        help_point("Taking a class", "The game's own rules: a base class by stats (Fighter STR 60, "
                                     "Pyromancer INT 60...), the next tiers at level 10 and 20 with 5 and 10 "
                                     "stars in that line.");
        help_point("Stars and expert", "Each level-up in a base class gives a star to its line; 5 stars "
                                       "make a base class expert (10 and 15 for the next tiers). Its spells and skills stay with the knight in "
                                       "any class, the own class too.");
        help_point("Meanwhile", "Level-ups grow the knight by the class worn (less than the own class). "
                                "HP / MP bonus, look and equipment follow the class worn.");
        help_point("Story", "Lance's crowning and Dryst at level 30 put on King and Mad Tyrant whatever the "
                            "class worn, as in the game; the class trained can be taken again in CLASS.");
    }, 560);
}

/* ---------------------------------------------------------------- Save tab */
#define NSLOTS (10 + AUTO_COUNT)
struct SlotView { int slot; int status; StateHeader h; unsigned tex; };
static SlotView *s_slots;          /* index 0..9 manual, 10.. autosaves */
static int s_slots_version = -1;

static int slot_of(int i) { return i < 10 ? i + 1 : AUTO_BASE + (i - 9); }

static void refresh_slots(void) {
    if (!s_slots) s_slots = (SlotView *)calloc(NSLOTS, sizeof(SlotView));
    s_slots_version = state_files_version();
    for (int i = 0; i < NSLOTS; i++) {
        SlotView &v = s_slots[i];
        v.slot = slot_of(i);
        v.status = state_read_info(v.slot, &v.h);
        if (v.status != 1) continue;
        if (!v.tex) v.tex = vgl_create_rgb_texture(THUMB_W, THUMB_H, v.h.thumb);
        else vgl_update_rgb_texture(v.tex, THUMB_W, THUMB_H, v.h.thumb);
    }
}

static void slot_info(const SlotView &v, char *line1, char *line2, size_t n) {
    if (v.status == 0) { snprintf(line1, n, "Empty"); line2[0] = 0; return; }
    if (v.status < 0) { snprintf(line1, n, "Made by another version of the port"); line2[0] = 0; return; }
    time_t t = (time_t)v.h.time;
    struct tm *lt = localtime(&t);
    char when[64] = "";
    if (lt) strftime(when, sizeof when, "%Y-%m-%d  %H:%M", lt);
    snprintf(line1, n, "%s", when);
    if (!v.h.in_game) snprintf(line2, n, "Title / menu");
    else snprintf(line2, n, "Year %u, Month %u  -  %s", v.h.year, v.h.month,
                  v.h.battle ? "Battle" : v.h.phase ? "Attack phase" : "Organize phase");
}

static void tab_save(void) {
    if (s_slots_version != state_files_version() || !s_slots) refresh_slots();
    static int confirm_slot = 0, confirm_kind = 0;    /* 1 overwrite, 2 delete */

    bool as = g_settings.autosave != 0;
    if (ImGui::Checkbox("Autosave", &as)) { g_settings.autosave = as; state_reset_autosave_tracking(); }
    ImGui::SameLine();
    ImGui::TextDisabled("at each new phase and when a battle starts (3 rotating slots)");
    hint("F5 saves to the selected slot, F9 loads it. Click a slot to select it, or press Left Shift + Left / Right in game. "
         "Memory card saves in the game's own menu still work and stay compatible with emulators.");

    const float th = 72.0f, tw = th * THUMB_W / THUMB_H;
    const float pad = 6.0f, rh = th + 2 * pad;        /* row: thumbnail with a margin above and below */
    int last = -1;                                    /* newest save, manual or autosave: "Last saved" */
    for (int i = 0; i < NSLOTS; i++)
        if (s_slots[i].status == 1 && (last < 0 || s_slots[i].h.time > s_slots[last].h.time)) last = i;
    /* the slot list takes the rest of the tab (the settings window follows the game window's height) */
    float list_h = ImGui::GetContentRegionAvail().y;
    ImGui::BeginChild("slots", ImVec2(0, list_h > 200 ? list_h : 200), ImGuiChildFlags_Borders);
    for (int i = 0; i < NSLOTS; i++) {
        SlotView &v = s_slots[i];
        bool manual = v.slot <= 10;
        if (i == 10) { ImGui::Spacing(); ImGui::SeparatorText("Autosaves"); }
        ImGui::PushID(v.slot);
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        bool selected = manual && v.slot == state_slot();
        /* the row keeps its highlight while the pointer is on its buttons too (the Selectable alone loses
         * hover there and the row blinks): draw it ourselves, the Selectable stays transparent */
        ImVec2 p1(p0.x + ImGui::GetContentRegionAvail().x, p0.y + rh);
        bool row_hot = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(p0, p1);
        /* hover: a light fill only; which slot is what is told by text tags ("Last saved", "Selected") */
        if (row_hot) {
            ImVec4 col = ImGui::GetStyleColorVec4(ImGuiCol_HeaderHovered); col.w *= 0.45f;
            ImGui::GetWindowDrawList()->AddRectFilled(p0, p1, ImGui::GetColorU32(col), ImGui::GetStyle().FrameRounding);
        }
        ImGui::PushStyleColor(ImGuiCol_Header, 0); ImGui::PushStyleColor(ImGuiCol_HeaderHovered, 0);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImGui::GetColorU32(ImGuiCol_HeaderActive));
        if (ImGui::Selectable("##row", selected, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, rh)) && manual)
            state_set_slot(v.slot);
        ImGui::PopStyleColor(3);
        ImVec2 after = ImGui::GetCursorScreenPos();       /* where the next row starts */
        ImGui::SetCursorScreenPos(ImVec2(p0.x + pad, p0.y + pad));
        if (v.status == 1 && v.tex) ImGui::Image((ImTextureID)(intptr_t)v.tex, ImVec2(tw, th));
        else {
            ImVec2 a = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddRect(a, ImVec2(a.x + tw, a.y + th), ImGui::GetColorU32(ImGuiCol_Border), 3.0f);
            ImGui::Dummy(ImVec2(tw, th));
        }
        /* the text block and the buttons are centred in the row */
        char name[32], l1[96], l2[96];
        state_slot_name(v.slot, name, sizeof name);
        slot_info(v, l1, l2, sizeof l1);
        float lh = ImGui::GetTextLineHeightWithSpacing(), text_h = (l2[0] ? 3 : 2) * lh - ImGui::GetStyle().ItemSpacing.y;
        ImGui::SetCursorScreenPos(ImVec2(p0.x + pad + tw + ImGui::GetStyle().ItemSpacing.x + 4, p0.y + (rh - text_h) * 0.5f));
        ImGui::BeginGroup();
        ImGui::TextUnformatted(name);
        if (i == last) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1.0f), "Last saved"); }
        if (selected) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.12f, 1.0f), "Selected"); }
        ImGui::TextDisabled("%s", l1);
        if (l2[0]) ImGui::TextUnformatted(l2);
        ImGui::EndGroup();

        float bw = 64.0f;
        ImGui::SetCursorScreenPos(ImVec2(p1.x - bw * 3 - 2 * ImGui::GetStyle().ItemSpacing.x - 12,   /* a little in from the edge */
                                         p0.y + (rh - ImGui::GetFrameHeight()) * 0.5f));
        ImGui::BeginGroup();
        if (manual) {
            if (ImGui::Button("Save", ImVec2(bw, 0))) {
                state_set_slot(v.slot);
                if (v.status == 0) state_request_save(v.slot);
                else { confirm_slot = v.slot; confirm_kind = 1; ImGui::OpenPopup("confirm"); }
            }
        } else ImGui::Dummy(ImVec2(bw, 0));
        ImGui::SameLine();
        ImGui::BeginDisabled(v.status != 1);
        if (ImGui::Button("Load", ImVec2(bw, 0))) {
            if (manual) state_set_slot(v.slot);
            state_request_load(v.slot);
            close_ui();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(v.status == 0);
        if (ImGui::Button("Delete", ImVec2(bw, 0))) { confirm_slot = v.slot; confirm_kind = 2; ImGui::OpenPopup("confirm"); }
        ImGui::EndDisabled();
        ImGui::EndGroup();
        ImGui::SetCursorScreenPos(ImVec2(after.x, after.y - ImGui::GetStyle().ItemSpacing.y));
        ImGui::Dummy(ImVec2(0, 0));                       /* ends the row; the next one starts at 'after' */

        if (ImGui::BeginPopupModal("confirm", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            char nm[32]; state_slot_name(confirm_slot, nm, sizeof nm);
            ImGui::Text(confirm_kind == 1 ? "Overwrite %s?" : "Delete %s?", nm);
            if (ImGui::Button(confirm_kind == 1 ? "Overwrite" : "Delete", ImVec2(110, 0))) {
                if (confirm_kind == 1) state_request_save(confirm_slot); else state_request_delete(confirm_slot);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(110, 0))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

/* the game pointer (mouse captured): a small arrow with an outline */
static void cursor_overlay(float x, float y) {
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    const float s = 1.0f;
    ImVec2 p[7] = { { x, y }, { x, y + 17 * s }, { x + 4.5f * s, y + 13 * s }, { x + 7.5f * s, y + 19.5f * s },
                    { x + 10 * s, y + 18.5f * s }, { x + 7 * s, y + 12 * s }, { x + 12.5f * s, y + 12 * s } };
    dl->AddConcavePolyFilled(p, 7, IM_COL32(255, 255, 255, 255));
    dl->AddPolyline(p, 7, IM_COL32(0, 0, 0, 255), ImDrawFlags_Closed, 1.5f);
}

/* fast-forward running: ">> 3x" at the top right */
static void ff_overlay(void) {
    if (!platform_ff_on()) return;
    char t[32];
    if (g_settings.ff_speed >= 2) snprintf(t, sizeof t, ">> %dx", g_settings.ff_speed); else snprintf(t, sizeof t, ">> max");
    ImGuiIO &io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 10, 10), ImGuiCond_Always, ImVec2(1, 0));
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                          ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##ff", nullptr, fl)) ImGui::TextUnformatted(t);
    ImGui::End();
}

static void perf_overlay(void) {
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                          ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##perf", nullptr, fl)) {
        ImGui::Text("%.1f fps", g_stats.fps);
        ImGui::Text("frame work %.1f ms (max %.1f)", g_stats.busy_avg_ms, g_stats.busy_max_ms);
        ImGui::Text("skipped %d / s", g_stats.skipped_per_s);
    }
    ImGui::End();
}

/* Cheats: items for the player's kingdom (amounts, a slider for all rows, Apply gives them once) and its
 * mana. Every write happens once, on a button; nothing is held (cheats.c) */
static int s_cheat_add[CHEAT_ITEMS];
#define EXCL_MAX 8                                  /* rows of the Exclusive list (the port's new items) */
static int s_excl_add[EXCL_MAX];
static int s_cheat_kingdom = -1;                    /* -1: the player's kingdom (SELECT RULER) */

static void cheat_rows(const char *id, bool equip, int k, float h) {
    static char filter[32];
    static int all_item = 0, all_equip = 0;
    int *all = equip ? &all_equip : &all_item;
    ImGui::PushID(id);
    if (equip) {
        ImGui::SetNextItemWidth(180);
        ImGui::InputTextWithHint("##filter", "Filter by name", filter, sizeof filter);
        ImGui::SameLine();
    }
    ImGui::SetNextItemWidth(220);
    if (ImGui::SliderInt("Amount for all", all, 0, CHEAT_ITEM_MAX)) {
        for (int i = 0; i < CHEAT_ITEMS; i++) {
            int t = cheat_item_type(i);
            if ((t == 0) == equip || t < 0) continue;
            if (equip && filter[0] && !has_text(cheat_item_name(i), filter)) continue;
            s_cheat_add[i] = *all;
        }
    }
    ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY;
    if (ImGui::BeginTable("rows", 3, tf, ImVec2(0, h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Have", ImGuiTableColumnFlags_WidthFixed, 50);
        ImGui::TableSetupColumn("Add", ImGuiTableColumnFlags_WidthFixed, 110);
        ImGui::TableHeadersRow();
        for (int i = 0; i < CHEAT_ITEMS; i++) {
            int t = cheat_item_type(i);
            if ((t == 0) == equip || t < 0) continue;
            const char *name = cheat_item_name(i);
            if (equip && filter[0] && !has_text(name, filter)) continue;
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(name[0] ? name : "?");
            ImGui::TableNextColumn(); ImGui::Text("%d", cheat_item_count(k, i));
            ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-1);
            if (ImGui::InputInt("##n", &s_cheat_add[i], 1, 10)) {
                if (s_cheat_add[i] < 0) s_cheat_add[i] = 0;
                if (s_cheat_add[i] > CHEAT_ITEM_MAX) s_cheat_add[i] = CHEAT_ITEM_MAX;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::PopID();
}

/* the port's new items (items.c): not the game's, so listed on their own; same Have / Add columns */
static void exclusive_rows(int k, int n, float h) {
    ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY;
    if (!ImGui::BeginTable("exclusive", 3, tf, ImVec2(0, h))) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Have", ImGuiTableColumnFlags_WidthFixed, 50);
    ImGui::TableSetupColumn("Add", ImGuiTableColumnFlags_WidthFixed, 110);
    ImGui::TableHeadersRow();
    for (int i = 0; i < n; i++) {
        ImGui::PushID(i);
        ImGui::TableNextRow();
        ImGui::TableNextColumn(); ImGui::TextUnformatted(items_exclusive_name(i));
        ImGui::TableNextColumn(); ImGui::Text("%d", items_exclusive_have(k, i));
        ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-1);
        if (ImGui::InputInt("##n", &s_excl_add[i], 1, 10)) {
            if (s_excl_add[i] < 0) s_excl_add[i] = 0;
            if (s_excl_add[i] > CHEAT_ITEM_MAX) s_excl_add[i] = CHEAT_ITEM_MAX;
        }
        if (s_excl_add[i] > items_exclusive_limit(i)) s_excl_add[i] = items_exclusive_limit(i);   /* (Brigandine: one in the game) */
        ImGui::PopID();
    }
    ImGui::EndTable();
}

static void tab_cheats(void) {
    hint("For testing. Each button changes the game once, when pressed: an item used up is not given back. "
         "Press Apply again for more.");
    if (!cheat_in_game()) {
        ImGui::Spacing();
        ImGui::TextDisabled("Load a game first: the cheats work on the strategy map and in battle.");
        return;
    }
    int player = cheat_player_kingdom();
    char auto_label[48];
    snprintf(auto_label, sizeof auto_label, "Player: %s", cheat_kingdom_name(player));
    int k = s_cheat_kingdom >= 0 ? s_cheat_kingdom : player;
    ImGui::SetNextItemWidth(200);
    if (ImGui::BeginCombo("Kingdom", s_cheat_kingdom >= 0 ? cheat_kingdom_name(s_cheat_kingdom) : auto_label)) {
        if (ImGui::Selectable(auto_label, s_cheat_kingdom < 0)) s_cheat_kingdom = -1;
        for (int i = 0; i < CHEAT_KINGDOMS; i++)
            if (ImGui::Selectable(cheat_kingdom_name(i), s_cheat_kingdom == i)) s_cheat_kingdom = i;
        ImGui::EndCombo();
    }
    if (k < 0) { ImGui::TextDisabled("No kingdom found."); return; }

    ImGui::SeparatorText("Mana");
    ImGui::Text("%s: %d", cheat_kingdom_name(k), cheat_mana(k));
    ImGui::SameLine();
    if (ImGui::Button("Max mana")) {
        cheat_max_mana(k);
        char m[64]; snprintf(m, sizeof m, "%s: mana %d", cheat_kingdom_name(k), CHEAT_MANA_MAX); ui_toast(m);
    }

    ImGui::SeparatorText("ITEM menu (stat items)");
    cheat_rows("item", false, k, 160);
    ImGui::SeparatorText("EQUIP menu (equipment)");
    int excl = items_exclusive_count();
    if (excl > EXCL_MAX) excl = EXCL_MAX;
    const ImGuiStyle &st = ImGui::GetStyle();
    float excl_h = excl ? (excl + 1) * (ImGui::GetFrameHeight() + st.CellPadding.y * 2) + 2 : 0;
    float excl_block = excl ? excl_h + ImGui::GetTextLineHeightWithSpacing() + st.ItemSpacing.y * 2 : 0;   /* separator + table */
    float rest = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 2 - st.ItemSpacing.y * 4 - excl_block;   /* (Apply row below) */
    cheat_rows("equip", true, k, rest > 160 ? rest : 160);
    if (excl) {
        ImGui::SeparatorText("Exclusive (this port's new items)");
        exclusive_rows(k, excl, excl_h);
    }

    ImGui::Spacing();
    int n = 0;
    for (int i = 0; i < CHEAT_ITEMS; i++) n += s_cheat_add[i];
    for (int i = 0; i < excl; i++) n += s_excl_add[i];
    ImGui::BeginDisabled(n == 0);
    if (ImGui::Button("Apply")) {
        int got = cheat_give_items(k, s_cheat_add);
        for (int i = 0; i < excl; i++) got += items_exclusive_give(k, i, s_excl_add[i], CHEAT_ITEM_MAX);
        char m[96]; snprintf(m, sizeof m, "%s: %d items added", cheat_kingdom_name(k), got); ui_toast(m);
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear amounts")) {
        for (int i = 0; i < CHEAT_ITEMS; i++) s_cheat_add[i] = 0;
        for (int i = 0; i < EXCL_MAX; i++) s_excl_add[i] = 0;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("adds the amounts to %s's stock (at most %d of an item)", cheat_kingdom_name(k), CHEAT_ITEM_MAX);
}

/* SDL starts text input with the window: on macOS the window then takes keys as typing, and holding a
 * letter key (Z = Cross) brings up the system's accent picker over the game. On only while a text box of
 * the F2 menu has the focus (ImGui's want of last frame). */
static void text_input_sync(void) {
    static int on = -1;
    int want = s_ready && s_open && ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;
    if (want == on) return;
    if (want) SDL_StartTextInput(); else SDL_StopTextInput();
    on = want;
    if (getenv("BRIG_TRACE")) rt_log("[ui] text input %s (SDL: %d)", want ? "on" : "off", (int)SDL_IsTextInputActive());
}

extern "C" void ui_frame(void) {
    text_input_sync();
    bool toast = s_toast[0] && SDL_GetTicks() <= s_toast_until;
    float cx, cy;
    bool cursor = mouse_cursor_pos(&cx, &cy) != 0;
    bool ff = platform_ff_on() != 0;
    if (!s_ready || (!s_open && !g_settings.show_perf && !toast && !cursor && !ff)) return;
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();
    if (g_settings.show_perf) perf_overlay();
    ff_overlay();
    toast_overlay();
    if (cursor) cursor_overlay(cx, cy);
    if (s_open) {
        ImGuiIO &io = ImGui::GetIO();
        /* a tab's content: the space between the tab bar and the footer, scrolling when taller */
        auto tab_body = [](void (*fn)(void)) {
            float footer = ImGui::GetStyle().ItemSpacing.y * 2 + ImGui::GetTextLineHeightWithSpacing() + 2;
            ImGui::BeginChild("tab_body", ImVec2(0, -footer));
            fn();
            ImGui::EndChild();
        };
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        /* fixed size: the game window's (or the screen's) height less a margin, so switching tabs never
         * makes it jump; a tab taller than that scrolls inside, tabs and footer stay put */
        const float margin = 16.0f;
        float sw = io.DisplaySize.x - 2 * margin, sh = io.DisplaySize.y - 2 * margin;
        ImGui::SetNextWindowSize(ImVec2(sw < 620 ? sw : 620, sh), ImGuiCond_Always);
        bool keep = true;
        if (ImGui::Begin("Settings", &keep, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize)) {
            if (ImGui::BeginTabBar("tabs")) {
                static int want = -2;   /* debug: BRIG_UI_TAB=0..5 preselects a tab (screenshots) */
                if (want == -2) { const char *e = getenv("BRIG_UI_TAB"); want = e ? atoi(e) : -1; }
                auto sel = [&](int i) { ImGuiTabItemFlags f = want == i ? ImGuiTabItemFlags_SetSelected : 0; return f; };
                if (ImGui::BeginTabItem("Graphics", nullptr, sel(0))) { tab_body(tab_graphics); ImGui::EndTabItem(); }
                if (ImGui::BeginTabItem("Sound", nullptr, sel(1))) { tab_body(tab_sound); ImGui::EndTabItem(); }
                if (ImGui::BeginTabItem("Controls", nullptr, sel(2))) { tab_body(tab_controls); ImGui::EndTabItem(); }
                if (ImGui::BeginTabItem("Save", nullptr, sel(3))) { tab_body(tab_save); ImGui::EndTabItem(); }
                if (ImGui::BeginTabItem("System", nullptr, sel(4))) { tab_body(tab_system); ImGui::EndTabItem(); }
                if (ImGui::BeginTabItem("Cheats", nullptr, sel(5))) { tab_body(tab_cheats); ImGui::EndTabItem(); }
                want = -1;
                ImGui::EndTabBar();
            }
            ImGui::Separator();
            ImGui::TextDisabled("F2 / Esc to close. Settings are saved automatically.");
        }
        ImGui::End();
        if (!keep) close_ui();
    }
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}
