# Brigandine: Grand Edition — native PC port (work in progress)

Native build of the PS1 game (SLPS-02661/02662 + English patch) — no emulator.
The original MIPS code is **statically recompiled to C** (`tools/recomp.py`), and the
Sony PsyQ libraries that touch hardware are replaced by native implementations (HLE)
on top of SDL2. Game data is read from **your own disc image** at runtime; nothing
from the game is stored in this repository.

## What you need
- **Your own copy** of *Brigandine: Grand Edition* (PS1, SLPS-02661/02662) as a raw `.bin/.cue`
  (MODE2/2352) image, with the community English translation patch applied
  (the port is built against the patched EXE — the patch inserts code into it).
- macOS (Apple Silicon or Intel). The code is portable C + SDL2; Windows/Linux builds are planned.

> **Legal:** this repository contains only original code, tools and documentation.
> It does not include any game code, data, graphics, audio or video. Disassembly (`decomp/asm/`)
> and recompiled C (`build/gen/`) are generated locally from *your* disc and must not be redistributed.
> Brigandine is a trademark of its respective owners; this project is not affiliated with them.

## Status
Boots and plays natively: title, menus, story/scenario, strategy map, unit organisation, dialogue,
FMV movies (with voice), XA + sequenced music, sound effects, reverb, settings window (F2), save / load.
Memory card saves (standard 128 KB card images, compatible with emulators). High-resolution renderer.
Both discs: the port swaps to Disc 2 / Disc 1 by itself when the game asks for it.
Not done yet: long play-through testing, Windows build.

## Build (macOS)
```sh
brew install cmake sdl2          # Dear ImGui is fetched automatically by CMake
python3 -m venv .venv && .venv/bin/pip install splat64[mips] spimdisasm m2c   # analysis tools
# 0) put your disc images in iso/  (e.g. "iso/Disc 1/<disc1>.bin" + .cue)
# 1) extract the disc once (needed by the recompiler: EXE + OVER*.BIN)
python3 -I tools/extract_disc.py "iso/Disc 1/<disc1>.bin" extracted/disc1
# 2) disassemble for function boundaries / names
(cd decomp && ../.venv/bin/splat split brigandine.yaml && for n in 1 2 3 4 5; do ../.venv/bin/splat split over$n.yaml; done)
# 3) recompile + build
python3 -I tools/recomp.py .
cmake -S . -B build/cmake && cmake --build build/cmake -j8
```

## Run
```sh
./build/cmake/brigandine "iso/Disc 1/<disc1>.bin"                       # Disc 2 is found in "iso/Disc 2/"
./build/cmake/brigandine "<disc1>.bin" "<disc2>.bin"                     # or name it explicitly
```
The game needs Disc 2 for some story movies (and a new game needs Disc 1). Where the console would stop on
"Insert disk 2", the port puts the other disc image in the drive itself and the game goes straight on: no disc
screen, only a small "Disc 2" note. Disc 2 is looked for at the Disc 1 path with "Disc 1" changed to "Disc 2"
(that file, or the first `.bin` in that folder). Without it the game shows its own "Insert disk 2" screen.
The port also starts with the disc that was in the drive at the end of the last session. Save states
(F5 / F9) and memory card saves load on either disc.
| PS1 | Keyboard | Controller |
|---|---|---|
| D-pad | Arrow keys | D-pad |
| ○ (confirm) | X | B |
| × (cancel) | Z | A |
| △ | S | Y |
| □ | A | X |
| L1 / R1 | Q / E | LB / RB |
| L2 / R2 | 1 / 3 | LT / RT |
| Start / Select | Enter / Backspace | Start / Back |

Mouse (`F2` → **Controls**): one pointer — the mouse drives the game's own cursor (captured, with an
adjustable speed so a high-DPI mouse stays usable on the 320×240 picture; released while `F2` is open or the
window is in the background). Battle map: move to a hex, click to select (the game still checks every
choice), push against a screen edge to scroll (it keeps scrolling at
the game's cursor speed until you move the mouse back); when the game moves its cursor itself (menu closed, keyboard,
pad) the mouse continues from there; attack / spell targets are picked the same way. Strategy map: the
quill follows the mouse (push past the edge to scroll, same as on the battle map), click a castle to open its menu. Icon menus
(battle commands, castle, Organize), the Organize squad / stock grids and the scrolling lists (attacks,
magic, skills, items, SUMMON monsters, UNITS knights...): point, click to choose, push past the last row or use the wheel to
scroll. Yes / No boxes: point at Yes or No (or wheel), click to answer. Unit status: point at an attack,
spell or skill to read its description, click for the next page.
In the MOVE / QUEST troop lists, Ctrl+click, Shift+click or middle click marks a troop (□ Select). Right click = × (back), middle click = △, wheel =
up/down; on other screens left click = ○. Start: right click on a map with the free cursor (strategy or
battle), or a side (back / forward) button anywhere. DOMAIN map: the box follows the mouse, click to jump
there. Events: click for the next line, hold the left button to fast-forward (Square); the
same while the enemy moves on the battle map.
Title screen: click
for PUSH START BUTTON, point and click in the menu. SELECT RULER: push the mouse sideways (or the wheel) for
the next ruler, click to pick. Organize EQUIP / ITEM: point at an item
(push past the grid or use the wheel to scroll), click. NAME: point at a letter (or
Kana / Eng. / Space / Cancel / Finish), click. SAVE / LOAD: point at a file, click. UNITS list: push the mouse sideways for the other columns
(without the game pointer: click the red corner arrows); push above the first knight for the header row, where
the mouse picks the column and a click sorts.

`F3` switches the screen fit, like RetroArch: original 4:3, integer scale (whole multiples of 320×240),
stretch or native 1x (320×240 in the middle). `F2` → **Graphics** also has Display (window, the default, or fullscreen) and the window size
(1x = the original 320×240 up to 4x; at 1x / 2x the window grows while `F2` is open).
**Widescreen** (`F2` → Graphics, 16:9 or 16:10, needs an internal resolution of 2x or more): the strategy map
and the battle map show more at the sides, drawn by the game itself (no stretching; the interface stays 4:3 in
the middle). On both maps the mouse and the camera use the whole width. Menu screens on the rune stone
background (Organize, UNITS, SAVE, OPTION, unit status...) keep its lit circle in the middle with dark
sides; the circle, cut at the right edge in the original picture, is completed. DOMAIN and SELECT RULER
run full width too. Event pictures (story scenes, quest reports) are 4:3 images: their sides are filled
from the picture's own edges, mirrored, blurred and darkened. The title screen and movies stay 4:3.
**Cheats** (`F2` → Cheats, for testing; a game must be loaded): the player's kingdom is found by itself
(the one picked at SELECT RULER; another can be chosen). Max mana fills its mana (9999, to summon). The ITEM
menu items (Tonics...) and the EQUIP menu equipment are listed with how many the kingdom has; set an amount
per row, or for all rows with the slider (the equipment list has a name filter), and Apply adds them to the
kingdom's stock (at most 99 of an item). The port's own new items (Brigandine, while F2 > System > Brigandine
armor is ticked) are in a separate Exclusive list under them, apart from the game's items. Each button changes the game once: unlike an emulator cheat, an
item used up is not given back until Apply is pressed again.
**No time limit** (F2 > System, on by default): the campaign has no deadline, as in the game's own Squirrel
mode (the year stops at 220 and the months go on). The game's turns left are kept, also in memory card saves,
so unticking the box (or loading the save in the original game) brings the deadline back where it stopped.

**New items**: the game's item table is moved to free memory with room after its 148 items. The first new
one is **★Brigandine** (heavy armor, DEF +15, HP +15, immune to abnormal status like Pureblood Pin, flies
like Wind Riders; a gold star before its name; its description reads "Status immune, Flying"). Nobody
wears it at first (how it comes into the game is still to be added). EQUIP takes it off into the
kingdom's stock and puts it on like any item, on any knight whose class may wear heavy armor (its stock
count is kept apart from the game's 148, also in memory card saves). F2 > System > Brigandine armor (off
by default) ticks it in; unticked, it is taken out of the game.
F2 > System > **Special classes: base class equipment** (on by default): the classes only one knight has,
who may only wear accessories in the game, use the equipment of a base class (the class itself is
unchanged): Prince and King (Lance) = Paladin + great swords, Lord (Vaynard) = Samurai + axes, Queen
(Lyonesse) = Saint + whips, Runeweaver (Cai) = Rune Caster + maces, Mad Monarch and Mad Tyrant (Dryst) =
Black Knight + axes, Emperor (Zemeckis) = Black Knight + great swords, Death Knight (Cador) = Black Knight
with axes instead of swords, Killer Doll (Iria) = Valkyrie, Blade Master (Dinadan) = Paladin (the game has
no Wizard or Avenger class); computer knights too. Unticked, what they already wear stays on.
F2 > System > **Rulers start at level 1** (off by default): in a new game, the ruler you pick and the
ruler's lieutenant (Lance–Gereint, Vaynard–Guinglain, Lyonesse–Kiloph, Cai–Dinadan, Dryst–Iria,
Zemeckis–Cador) start at level 1, EXP 0; computer kingdoms keep the game's own levels and stats. HP and MP:
each level above 1 taken back at its average gain along the classes the knight would have grown through
(base class to level 9, next tier to 19, last tier from 20). STR + INT + AGI = 192 (Lance's at level 1),
shared in the knight's own proportions. Rune Power (the total Cost of monsters a knight may lead): each
level taken back at its average gain. Level-ups afterwards are the game's own.
F2 > System > **Special classes change class** (off by default): your rulers and the special-class
lieutenants (Lance, Lyonesse, Vaynard, Cai, Zemeckis, Dryst, Cador, Iria, Dinadan) may take a base class in
CLASS by the game's own rules (stats for a base class, level 10 / 20 and 5 / 10 stars for the next tiers),
train it to expert, and come back to their own class at any time, keeping what they learned (the game joins
the spells and skills of every expert class in battle). Their own class: Lance Prince, King once the story
crowns him; Dryst Mad Monarch, Mad Tyrant from level 30 (both events put that class on whatever is worn, as
in the game). Computer kingdoms keep the game's rule. The original game would not know the new item in a
card save.

**Starred monsters** (a gameplay change, for every kingdom): a summoned monster whose stats came out among
the best 1% possible (each stat is the kind's base ± a roll: HP ±12, MP ±10, STR/INT/AGI ±5) gets a gold ★ in
front of its name, on every screen that shows the name. Its level-ups keep the best of 3 rolls of the
game's own gains (never past the kind's maximum). The star stays with the monster, also when it changes
kingdom, and is kept in memory card saves after the game's data (the original game and emulators ignore
it; such a save still loads there, without stars).
`F5` quick save, `F9` quick load (see below). `F1` shows all of VRAM (debug). Hold `Tab` to fast-forward.

Settings: press `F2` (mouse, keyboard or controller; `F2`/`Esc` closes and saves). Game input is
paused while the window is open.
- **Graphics** — VSync (on: no tearing; off: best for variable-refresh displays), Frame skip
  (Off / Auto / draw 1 of 2–4: keeps normal game speed on slow machines), display shader (below),
  performance overlay.
- **Sound** — Music 30%, Sound effects 100%, Movies 50% by default (music level matches the
  emulator balance between music and menu sounds).
- **Controls** — key / controller reference.
- **Save** — the save slots (below) and the Autosave switch.
- **System** — Loading: Original CD speed (default; loading screens last as long as on a PS1) or Fast. No time limit (on by default, see above).

The game logic always runs at the PS1's 59.94 Hz (it counts frames), whatever the display refresh.
Saved to `~/Library/Application Support/PortGamePC/Brigandine/settings.cfg` (Windows: `%APPDATA%`).
Environment variables `BRIG_BGM_VOLUME`, `BRIG_SFX_VOLUME`, `BRIG_MOVIE_VOLUME` (percent),
`BRIG_VSYNC` (0/1), `BRIG_FRAMESKIP` (0–4) and `BRIG_FAST_LOAD` (0/1) override the file.

Debug env vars: `BRIG_TRACE=1` (per-second GPU stats), `BRIG_GPUTIME=1` (per-second GPU time per frame), `BRIG_HD_TRACE=1` (HD text), `BRIG_SHOT_DIR=<dir> BRIG_SHOT_EVERY=<n>`
(BMP snapshots), `BRIG_INPUT="frame:hexmask,..."` (scripted pad input), `BRIG_SHOW_VRAM=1`,
`BRIG_CDTRACE=1` (CD commands), `BRIG_SNDTRACE=1` (libsnd calls + active SPU voices), `BRIG_BGMTRACE=1` (songs loaded / sequences playing: which song of SE/BGMSEQ.BIN), `BRIG_BGM_FORCE=<0-30>` (every song load plays that song instead; see docs/disc_layout.md "Nhạc"), `BRIG_STAR_TRACE=1` (summon ratings, starred level-ups, star lists saved / loaded), `BRIG_STAR_FORCE=1` (every summon gets a star), `BRIG_STARS=0` (no stars: as the game), `BRIG_NO_TIME_LIMIT=0/1` (the F2 box), `BRIG_TIMELIMIT_TRACE=1` (turns left and each turn), `BRIG_ITEMS_TRACE=1` (new items: table, Brigandine put on / taken off, its stock in card saves, battle units it flies; 2 = every battle unit), `BRIG_GOLDEN=0/1` (the Brigandine armor F2 box), `BRIG_RULER_GEAR=0/1` (the special classes' base class equipment F2 box), `BRIG_START_LEVEL1=0/1` (the rulers start at level 1 F2 box), `BRIG_STARTLV_TRACE=1` (SELECT RULER seen, each knight brought to level 1), `BRIG_SPECIAL_CLASS=0/1` (the special classes change class F2 box), `BRIG_CLASSCHG_TRACE=1` (CLASS lists of those knights, special classes put on), `BRIG_GOLDEN_KNIGHT=<name>` (that knight gets it whenever nobody has it, for tests), `BRIG_STAR_RGB=rrggbb` (the star's tint, 80 = as drawn; default 907020 gold, 808080 white), `BRIG_RNGTRACE=1` (callers of the game's RNG), `BRIG_TEXTTRACE=1` (the game's string draws), `BRIG_WAV=<file.wav>`
(record audio output), `BRIG_MUTE_XA=1` (SPU only), `BRIG_REVERB_ONLY=1` (reverb wet signal only), `BRIG_MUTE_SPU=1` (XA only), `BRIG_KEYS="frame:KeyName,..."` (scripted keyboard keys), `BRIG_FAST=1` (unthrottled), `BRIG_SKIP_MOVIES=1`,
`BRIG_SHOT_FROM`/`BRIG_SHOT_TO` (snapshot range), `BRIG_SLOW_MS=<n>` (simulate a slow machine), `BRIG_UI_TAB=<0-4>`, `BRIG_STATE_DIR=<dir>` (save-slot folder, for tests), `BRIG_SHADER=<name>`, `BRIG_SHADER_CFG=<file>`, `BRIG_SCALE=<1-8>` (internal resolution), `BRIG_NO_CAPTURE=1` / `BRIG_FAKE_CAPTURE=1` (scripted mouse tests: OS pointer / relative motion `Rel=dx;dy`, buttons `LClick` / `RBtn` / `MBtn` / `CClick` = Ctrl+click), `BRIG_POKE="frame:addr=value"` (write RAM), `BRIG_RAMDUMP="frame,..."` (2 MB RAM to `BRIG_DEBUG_DIR/ram_<frame>.bin`). `F10` (hardware renderer only) writes renderer diagnostics to
`<pref>/debug/` (scaled vs software VRAM images) and `states/debug.state` (`BRIG_DEBUG_DIR` overrides the folder).

## Renderer (internal resolution)
`F2` → **Graphics** → **Internal resolution**:
- **Native** (default) — the software renderer, pixel-exact PS1 picture (320×240, dithered).
- **2x … 8x** — the hardware renderer: the graphics card draws every polygon, sprite and line
  again at N× resolution (sharper polygon edges and 3D, smooth colour gradients without dither
  noise). Textures, palettes and all four PS1 semi-transparency modes are reproduced; the software
  renderer keeps running underneath as the reference VRAM, so the game logic sees no difference.
  Movies are shown from the software image. Measured cost on an Apple M1: about +1 ms per frame at 4x, +2.5 ms at 8x.
- Scanline / CRT shaders are designed around 240 lines and look best at Native.
- **HD text** (2x and up, on by default): the game's text (dialogue, menus, names, numbers, the
  battle panel's figures, and the labels drawn in the interface art such as "Attack", "Organize",
  "Hp.", "EXPERT!", "Item", "Status") is drawn with a vector font at the internal resolution instead
  of the dot font. Characters the font does not have, or that the English patch draws in place of
  others, keep the game's pixels. Layout, colours, outlines, shadows and fades stay the game's own: the redrawn letters keep
  the game's palette indices, and every font gets one letter size, baseline, width and weight learnt
  from its own glyphs (the size the game's letters have, fitted so ascenders and descenders stay
  whole). The font is chosen under F2 > Graphics > HD text font (`hd_font=` in settings.cfg):
  PT Sans Narrow (default; narrow like the game's letters), Noto Sans or Inter. Sprites, portraits
  and maps keep their original pixels.
- When the picture is rendered larger than the window (8x in a small window), it is scaled down with
  an area filter, so text and edges stay smooth at any window size.

## Display shaders
The image is drawn with OpenGL 3.3 through a shader, chosen in `F2` → **Graphics**:
- **Sharp** (default) — crisp pixels with even widths at any window size.
- **Pixel** — raw nearest-neighbour. **Smooth** — bilinear.
- **Scanlines** — TV-style line gaps. **CRT** — curved screen, scanlines, shadow mask, glow.

Each shader's `#pragma parameter` values appear as sliders and are saved in `shaders.cfg`.
**Your own shaders:** shaders use RetroArch's single-pass `.glsl` format (one file with `VERTEX` /
`FRAGMENT` sections), so most single-pass shaders from the RetroArch / libretro GLSL collection work
as they are. Put them in `~/Library/Application Support/PortGamePC/Brigandine/shaders/` (the
**Open shaders folder** button) or in `shaders/` next to the executable, then press **Reload**.
Multi-pass presets (`.glslp`) are not supported yet.

## Quick save / load (save anywhere)
The port's own save system works at any moment — on the map, in menus, in the middle of a battle —
and loads instantly, without going back to the title screen.
- `F5` saves to the selected slot, `F9` loads it (controller: hold Back + LB / RB). `Left Shift` + `←` / `→` (controller: hold Back + D-pad
  ← / →; a Back tap alone is still Select) changes the slot (a message shows
  its date and in-game month); the selected slot is remembered. `F2` → **Save** shows 10 slots with a screenshot,
  date / time and the in-game year, month and phase; click a slot to select it, or use its
  Save / Load / Delete buttons.
- **Autosave** (on by default): 3 rotating slots, written when you finalize the Organize phase,
  when you finalize the Attack phase (new month), and when a battle starts.
- Files: `~/Library/Application Support/PortGamePC/Brigandine/states/` (`slot1..10.state`,
  `auto1..3.state`, about 3.7 MB each). They keep working after the app is restarted, but only with
  the same disc / patch and the same version of the port.
- These are a snapshot of the whole game, not the game's own save: to take a save to an emulator,
  also save to the memory card from the game's menu.

## Memory cards (save / load)
The game saves to virtual memory cards stored as **standard 128 KB raw PS1 card images** — the same
format as ePSXe `.mcr`, DuckStation `.mcd` and RetroArch/Beetle PSX `.srm` — so saves can be moved
between this port and emulators.
- Slot 1: `~/Library/Application Support/PortGamePC/Brigandine/memcard1.mcd` (Windows: `%APPDATA%\PortGamePC\Brigandine\`),
  created (formatted, empty) the first time the game accesses the card.
- Slot 2: `memcard2.mcd` in the same folder, used only if you put a card file there.
- To continue an emulator save: copy that 128 KB card file over `memcard1.mcd` (back yours up first).
- Every write goes to disk immediately.

## Layout
- `tools/recomp.py` — MIPS → C recompiler (function discovery, jump tables, patch trampolines, overlays)
- `src/pc/` — runtime (`rt.c`), fallback interpreter (`interp.c`), GTE (`gte.c`), software GPU (`gpu.c`),
  audio mixer + XA-ADPCM (`audio.c`), SPU synth + VAB/SEQ player + reverb (`spu.c`),
  STR movie player (`movie.c`) + MDEC/BS v2 decoder (`mdec.c`), HLE (`hle_*.c`), SDL (`platform.c`)
- `src/pc/hle_list.txt` — which PsyQ/game functions are replaced natively
- `decomp/` — splat configs, symbols, struct headers, first hand-decompiled C
- `docs/` — plan, disc layout, findings
- `tools/seq_render.c` — offline renderer for the game's music (A/B against recordings)

## Third-party assets
- `assets/fonts/DotGothic16-Regular.ttf` — [DotGothic16](https://github.com/fontworks-fonts/DotGothic16)
  (Google Fonts), © The DotGothic16 Project Authors, SIL Open Font License 1.1
  (`assets/fonts/OFL-DotGothic16.txt`). Used to draw the text the English patch renders through the
  PS1 BIOS font.
- `assets/fonts/PT_Sans-Narrow-Web-Bold.ttf`, `PT_Sans-Narrow-Web-Regular.ttf` — PT Sans Narrow,
  © ParaType, SIL Open Font License 1.1 (`assets/fonts/OFL-PTSansNarrow.txt`), and
  `assets/fonts/MPLUS1p-Medium.ttf` — M PLUS 1p, © The M+ Project Authors, SIL Open Font License 1.1
  (`assets/fonts/OFL-MPLUS1p.txt`). Used for HD text.
- `assets/fonts/NotoSans-Bold.ttf`, `NotoSans-Regular.ttf` — Noto Sans, © The Noto Project Authors,
  SIL Open Font License 1.1 (`assets/fonts/OFL-NotoSans.txt`), and `assets/fonts/Inter-Bold.ttf`,
  `Inter-Regular.ttf` — Inter, © The Inter Project Authors, SIL Open Font License 1.1
  (`assets/fonts/OFL-Inter.txt`). Optional HD text fonts.
- Dear ImGui (MIT) is fetched by CMake at build time.

## License
The code in this repository is released under the [MIT License](LICENSE).
It covers only this project's own code and tools — not the game, which you must own.
