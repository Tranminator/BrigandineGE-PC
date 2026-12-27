# Brigandine: Grand Edition — native PC port

A native build of the PS1 game *Brigandine: Grand Edition* (SLPS-02661/02662, with the English patch).
No emulator is involved:

- the original MIPS code is **statically recompiled to C** (`tools/recomp.py`);
- the Sony PsyQ libraries that touch hardware are replaced by native code (HLE) on top of SDL2;
- game data is read from **your own disc image** at runtime. Nothing from the game is stored in this repository.

> [!IMPORTANT]
> This repository contains only original code, tools and documentation. It includes no game code, data,
> graphics, audio or video. The disassembly (`decomp/asm/`) and the recompiled C (`build/gen/`) are
> generated locally from *your* disc and must not be redistributed. Brigandine is a trademark of its
> respective owners; this project is not affiliated with them.

**Status:** work in progress, fully playable. Title, menus, story, strategy map, battles, dialogue,
movies with voice, XA and sequenced music, sound effects with reverb, memory card saves and both discs
all work natively on macOS; Linux and Windows builds are new and experimental. Not done yet: long
play-through testing.

## Contents

- [Features](#features)
- [Requirements](#requirements)
- [Build](#build)
- [Run](#run)
- [Controls](#controls)
- [Settings (F2)](#settings-f2)
- [Graphics](#graphics)
- [Gameplay options](#gameplay-options)
- [Saving](#saving)
- [For developers](#for-developers)
- [Third-party assets](#third-party-assets) · [License](#license)

## Features

| | |
|---|---|
| **Graphics** | Internal resolution up to 8x, HD vector text, 16:9 / 16:10 widescreen, RetroArch-style shaders |
| **Controls** | Keyboard, controller, and full mouse control of every screen |
| **Saving** | Save / load anywhere (10 slots + autosave), memory cards compatible with emulators |
| **Comfort** | Fast-forward, fast loading, automatic disc swap |
| **Gameplay options** | No time limit, new items, rulers at level 1, special classes changing class, starred monsters (all optional) |

## Requirements

- **Your own copy** of *Brigandine: Grand Edition* (PS1, SLPS-02661/02662) as a raw `.bin/.cue`
  (MODE2/2352) image, with the community English translation patch applied. The port is built
  against the patched EXE (the patch inserts code into it); `build.sh` checks it.
- A computer with OpenGL 3.3:

| System | Status |
|---|---|
| macOS (Apple Silicon or Intel) | Tested, the main platform |
| Linux (x86-64 or ARM64) | Builds; experimental, please report problems |
| Windows 10 / 11 (x86-64) | Builds; experimental, please report problems |

## Build

There are no ready-made downloads: the port is made from **your** disc on your computer, because the
finished program contains the game's code. `build.sh` does every step in one go (extract the disc,
disassemble, recompile to C, compile). Everything taken from the disc stays in the project folder
(`extracted/`, `decomp/asm/`, `build/`); do not share it.

**1. Install the tools**

| System | Command |
|---|---|
| macOS | Install [Homebrew](https://brew.sh), then `brew install cmake sdl2 python git` |
| Linux (Debian / Ubuntu) | `sudo apt install build-essential cmake git python3 python3-venv libsdl2-dev` |
| Linux (Fedora) | `sudo dnf install gcc gcc-c++ cmake git python3 SDL2-devel` |
| Windows | Install [MSYS2](https://www.msys2.org), open the **MSYS2 MINGW64** shell, then `pacman -S --needed git mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake mingw-w64-x86_64-ninja mingw-w64-x86_64-SDL2 mingw-w64-x86_64-python` |

**2. Get the source and your disc in place**

```sh
git clone https://github.com/Tranminator/BrigandineGE-PC.git
cd BrigandineGE-PC
# copy your images to  iso/Disc 1/  (and Disc 2 to  iso/Disc 2/ ), each a .bin with its .cue
```

**3. Build** (in the same terminal; on Windows, the MSYS2 MINGW64 shell)

```sh
./build.sh                         # or:  ./build.sh "path/to/your Disc 1.bin"
```

The first build takes a few minutes. The program is `build/cmake/brigandine` (Windows:
`build\cmake\brigandine.exe`, with `SDL2.dll` and `assets\` beside it). After `git pull`, run
`./build.sh` again to update.

## Run

```sh
./build/cmake/brigandine "iso/Disc 1/<disc1>.bin"        # Disc 2 is found in "iso/Disc 2/"
./build/cmake/brigandine "<disc1>.bin" "<disc2>.bin"      # or name both explicitly
./build/cmake/brigandine --version                        # the build (also the first line of the log)
```

**macOS app.** `tools/make_mac_app.sh` makes `~/Applications/Brigandine.app`: double-click to play, or keep
it in the Dock. The app has its own copy of the game, fonts and SDL, so rebuilding the project does not
change it; run the script again to update it. The discs stay in `iso/` (or give another folder:
`tools/make_mac_app.sh build/cmake <disc folder>`). Saves and settings are shared with terminal runs, and
the app keeps the log of its last two runs there (`last-run.log`, `previous-run.log`).

**Disc swap.** Some story movies are on Disc 2. Where the console would stop on "Insert disk 2", the port
puts the other disc in the drive itself and the game goes straight on, with only a small "Disc 2" note.

- Disc 2 is looked for at the Disc 1 path with "Disc 1" changed to "Disc 2" (that file, or the first
  `.bin` in that folder). Without it, the game shows its own "Insert disk 2" screen.
- The port starts with the disc that was in the drive at the end of the last session.
- Save states and memory card saves load on either disc.

## Controls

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

**Port keys**

| Key | Action |
|---|---|
| `F2` | Settings window (game input is paused while it is open; `F2` / `Esc` closes it) |
| `F3` | Screen fit: original 4:3, integer scale, stretch, native 1x |
| `F5` / `F9` | Quick save / quick load (controller: hold Back + LB / RB) |
| `Left Shift` + `←` / `→` | Choose the save slot (controller: hold Back + D-pad ← / →) |
| `Tab` | Fast-forward on / off (`>> 3x` shows at the top right while it runs) |
| `F1` | Show all of VRAM (debug) |

### Mouse

On by default (`F2` → **Controls**). The mouse drives the game's own cursor. It is captured, with an
adjustable speed so a high-DPI mouse stays usable on the 320×240 picture, and released while `F2` is
open or the window is in the background. The game still checks every choice, and when the game moves its
cursor itself (keyboard, pad, a menu closing) the mouse carries on from there.

| Button | Action |
|---|---|
| Left click | ○ on screens without a pointer target |
| Right click | × (back); Start on a map with the free cursor |
| Middle click | △ |
| Wheel | Up / down |
| Side buttons | Start |

| Screen | How |
|---|---|
| Title | Click for PUSH START BUTTON, then point and click in the menu |
| SELECT RULER | Push the mouse sideways (or the wheel) for the next ruler, click to pick |
| Strategy map | The quill follows the mouse; push past the edge to scroll; click a castle to open its menu |
| Battle map | Move to a hex, click to select; push against an edge to scroll (it keeps going at the game's cursor speed until you move back). Attack and spell targets are picked the same way |
| DOMAIN map | The box follows the mouse, click to jump there |
| Menus and lists | Icon menus, the Organize grids and the scrolling lists (attacks, magic, skills, items, SUMMON, UNITS…): point and click; push past the last row or use the wheel to scroll |
| MOVE / QUEST lists | Ctrl+click, Shift+click or middle click marks a troop (□ Select) |
| Yes / No | Point at Yes or No (or the wheel), click to answer |
| Unit status | Point at an attack, spell or skill to read its description, click for the next page |
| EQUIP / ITEM | Point at an item (push past the grid or wheel to scroll), click |
| NAME | Point at a letter (or Kana / Eng. / Space / Cancel / Finish), click |
| SAVE / LOAD | Point at a file, click |
| UNITS list | Push sideways for the other columns (without the game pointer: click the red corner arrows). Push above the first knight for the header row, where a click sorts by that column |
| Events | Click for the next line; hold the left button to fast-forward (□). The same while the enemy moves on the battle map |

More detail: [docs/mouse.md](docs/mouse.md).

## Settings (F2)

Press `F2` (mouse, keyboard or controller). The options in **System** and **Controls** have a **?** button
that explains them. With a controller, B confirms and A goes back, as in the game. Settings are saved when the window closes, to
`settings.cfg` in the data folder:

| System | Data folder (settings, save states, memory cards, shaders) |
|---|---|
| macOS | `~/Library/Application Support/PortGamePC/Brigandine/` |
| Linux | `~/.local/share/PortGamePC/Brigandine/` |
| Windows | `%APPDATA%\PortGamePC\Brigandine\` |

| Tab | Options |
|---|---|
| **Graphics** | VSync, Frame skip, Display (window / fullscreen), Window size (1x–4x), Widescreen, Screen fit, Internal resolution, HD text and its font, HD portraits, HD castles, HD event pictures, HD other pictures, Shader, performance overlay |
| **Sound** | Music 30%, Sound effects 100%, Movies 50% by default (the music level matches the emulator balance between music and menu sounds) |
| **Controls** | Mouse control, game pointer, pointer speed; key and controller reference |
| **Save** | The 10 save slots and the Autosave switch |
| **System** | Loading speed, fast-forward, and the [gameplay options](#gameplay-options) |
| **Cheats** | For testing (see [Cheats](#cheats)) |

- **VSync** on: no tearing. Off: best for variable-refresh displays.
- **Frame skip** (Off / Auto / draw 1 of 2–4) keeps the normal game speed on slow machines. The game logic
  always runs at the PS1's 59.94 Hz, whatever the display refresh.
- **Loading**: Original CD speed (default: loading screens last as long as on a PS1) or Fast.
- **Fast-forward**: `Tab` switches it on / off (or set it to work only while held). Speed: 2x, 3x, 4x or as
  fast as the computer can (default).

## Graphics

### Internal resolution

`F2` → **Graphics** → **Internal resolution**:

- **Native** (default): the software renderer, the pixel-exact PS1 picture (320×240, dithered).
- **2x … 8x**: the hardware renderer. The graphics card draws every polygon, sprite and line again at
  N× resolution: sharper polygon edges and 3D, smooth colour gradients without dither noise. Textures,
  palettes and all four PS1 semi-transparency modes are reproduced. The software renderer keeps running
  underneath as the reference VRAM, so the game logic sees no difference. Movies are shown from the
  software image. Cost on an Apple M1: about +1 ms per frame at 4x, +2.5 ms at 8x.
- When the picture is rendered larger than the window (8x in a small window), it is scaled down with an
  area filter, so text and edges stay smooth at any window size.

### HD text

At 2x and up (on by default), the game's text is drawn with a vector font at the internal resolution
instead of the dot font: dialogue, menus, names, numbers, the battle panel's figures, the labels drawn in
the interface art ("Hp.", "EXPERT!", "Item", "Status"…), and the intro's "E3 STAFF" credits.

- Layout, colours, outlines, shadows and fades stay the game's own: the redrawn letters keep the game's
  palette indices.
- Every font gets one letter size, baseline, width and weight learnt from its own glyphs, fitted so
  ascenders and descenders stay whole.
- Characters the font does not have, or that the English patch draws in place of others, keep the game's
  pixels. Sprites, portraits and maps keep their original pixels.
- Font (`F2` → Graphics → HD text font, `hd_font=` in settings.cfg): **PT Sans Narrow** (default, narrow
  like the game's letters), **Noto Sans**, **Inter** or **BG Fantasy** (a fantasy face made for this port).

### HD portraits

At 2x and up, the knight and monster portraits can be drawn from large redrawn images instead of the
game's small ones (`F2` → Graphics → **HD portraits**, on by default, `hd_portraits=` in settings.cfg).
The images are not part of this repository: you supply them.

- Put them in `hd/portraits/` inside the data folder (above), one PNG per portrait named `000.png` to
  `211.png`, numbered in the order of the 212 images in `ETC/FACE.BIN`. Any size with the portrait's
  aspect works; they are shrunk to the internal resolution when first shown.
- A black background joined to the image's edge becomes transparent, as in the game.
- Place, size, cropping and colours (fades, tints) stay the game's: the portrait is recognised by its
  pixels when the game loads it, and its draws sample the HD image instead.
- Portraits without an image keep the game's pixels. `F2` → Graphics → `?` next to the box shows the folder
  and how many images it found.

### HD castles

At 2x and up, the castles on the strategy map can be drawn from large redrawn images too (`F2` → Graphics →
**HD castles**, on by default, `hd_castles=` in settings.cfg). The images are not part of this repository.

- The map has two castle kinds. Put `square.png` (the square castle, 32x32 map texels: the castle in the
  middle of its four map cells) and `hex.png` (the hexagon castle, 48x32 texels) in `hd/castles/` inside
  the data folder. Any size with that aspect works. Draw the castle alone on a transparent background: it is
  laid over each castle's own map ground. (An image without transparency is drawn only where the game's
  castle pixels are.)
- The castle cells are found in `MAP/SR_MAP.BIN` at start, in all four map textures, by the castle's stone
  pixels: copies of a castle with other roads, a moat, on a river (Lidney), on an island, or set a few pixels
  off (Thala) count too. Where the game draws one, the cell's
  own ground (grass, road, sand, water; under the castle, the ground next to it) is kept, coloured by the
  palette the game draws it with (the regions' colours, the winter map), and the HD castle is drawn over it,
  toned like that palette's stone. The map's light and fog stay the game's.
- A missing image leaves that castle kind as the game draws it.

### HD event pictures

At 2x and up, the story's event pictures can be drawn from large redrawn images too (`F2` → Graphics →
**HD event pictures**, on by default, `hd_events=` in settings.cfg). The images are not part of this
repository.

- Put them in `hd/events/` inside the data folder, one JPEG or PNG per picture named `000.jpg` to `123.jpg`
  (or `.png`), numbered in the order of the 124 pictures in `ETC/VISUAL.BIN`.
- The image's height is the picture's 240 rows and its middle 4:3 is the picture. A 16:9 image (2560x1440:
  the middle 1920x1440 is the 320x240 picture, 6 pixels for each) also gives the widescreen sides, so the
  picture fills the screen; past a 16:9 image (a wider screen) its edges are continued mirrored and blurred.
  A 4:3 image keeps the sides of the game's picture (below). Images are shrunk to the internal resolution
  when first shown, never enlarged beyond their own size.
- The picture is recognised by its pixels when the game loads it into the screen, and the HD image is
  drawn there at once, so the text box, the portraits and the fades the game draws over it stay the game's
  (the sides fade with it).
- Pictures without an image keep the game's pixels. `F2` → Graphics → `?` next to the box shows the folder
  and how many images it found.

### HD other pictures

The game's other painted screens can be drawn from redrawn images too, at 2x and up (`F2` → Graphics →
**HD other pictures**, on by default, `hd_pictures=` in settings.cfg): the title screen (castle, logo,
PUSH START, menu, the menu's sword cursor), the rune wall behind NEW GAME, RECOLLECTION and the other rune menus of the title, the
prologue's burning castle, SELECT RULER (map and rulers), the multiplayer prologue's sepia pictures,
the ending credits' pictures and the strategy map's flag with its Attack / Organize plate. The images are
not part of this repository.

- Put them in `hd/pictures/` inside the data folder, named after the disc file and the picture's place
  among its TIM images (counted from 000): `TITLE-000.jpg` (the title's castle), `TITLE-001.png` …
  `TITLE-006.png` (006: the sword cursor), `WALL-000.jpg`, `RUIN-000.jpg`, `LORDSEL-000.png` … `LORDSEL-010.png`,
  `OPEN_BG-000.jpg` … `OPEN_BG-005.jpg`, `STAFF_X-004.jpg` … `STAFF_X-105.jpg` (JPEG or PNG).
- The flag and the plates are parts of a sheet of small UI pieces (STAY.BIN image 000): an image for the
  part only, as the sheet holds it. `STAY-000-flag-1.png` … `STAY-000-flag-6.png`: the flag's 112x40
  part of the sheet (at 304,0: the scroll, its tip at 64,24 and the two tassels at 80,32 and 96,32), one
  per border colour, the player kingdom's: 1 red, 2 blue, 3 light blue, 4 teal, 5 gold, 6 purple.
  `STAY-000-attack.png`, `STAY-000-organize.png`: the 46x12 plates (at 424,88 and 424,104). What is
  written on the flag: `STAY-000-digits.png` (the year's digits: 80x7 at 256,64, digit n at 8n, 4 wide),
  `STAY-000-month.png` (the month's: 160x15 at 256,48, digit n at 16n, 14 wide), `STAY-000-dash.png`
  (8x8 at 488,112) and `STAY-001-runes.png` (the rune before the month: STAY.BIN image 001's row of 24
  runes, 192x14 at 0,40, 8 wide each).
- The command menus (a castle's, Start on the strategy map and in battle, a unit's) are parts of the
  same sheet: `STAY-000-cmd-<word>.png`, the 72x16 carved plates (`cmd-magic`, `cmd-move` … `cmd-advance`,
  27, at 0,48 / 72,48 / 144,48 down in 16-row steps), `STAY-000-icon-01.png` … `icon-24.png` (24x24, 6 a
  row from 0,160) and `icon-25.png` (MAP's, at 128,0), and the pad buttons beside "Decide", "Cancel"…:
  `STAY-000-btn-square.png`, `btn-cross`, `btn-circle`, `btn-triangle` (9x9 at 456,135 / 472,135 /
  488,135 / 440,167).
- The image is the picture at a larger size (any size of the same shape), its alpha used as is (a logo or
  a ruler cut out of its background). A wider image has the picture in its middle and what lies past its
  sides: those are drawn in the widescreen sides (as far as the image reaches; past it the edge is
  continued blurred, or black where the game's sides are black). The title's castle (640 pixels shown as
  320) counts as 320 wide: e.g. 1920x1440 for the picture alone, wider for its sides; its fade-in and flash
  apply to the sides too.
- The picture is recognised by its pixels when the game loads it, also after loading a save state. Fades
  the game makes with the picture's palette (the rune wall darkening, the credits) apply to the HD image.
- Words the HD text redraws keep their HD letters (the title's "©E3 Staff").
- Pictures without an image keep the game's pixels. `F2` → Graphics → `?` next to the box shows the folder
  and how many images it found.

### Widescreen

`F2` → Graphics → **Widescreen**: 16:9 or 16:10, needs an internal resolution of 2x or more.

- The strategy map and the battle map show more at the sides, drawn by the game itself (no stretching;
  the interface stays 4:3 in the middle). The mouse and the camera use the whole width.
- Menu screens on the rune stone background (Organize, UNITS, SAVE, OPTION, unit status…) keep the lit
  circle in the middle with dark sides; the circle, cut at the right edge in the original picture, is
  completed. DOMAIN and SELECT RULER run full width too.
- Event pictures (story scenes, quest reports) and the title screen's castle are 4:3 images: their sides
  are filled from the picture's own edges, mirrored, blurred and darkened (the title's black bands too),
  and fade with the picture. With HD event pictures 16:9 images bring their own sides instead, and so do
  the burning castle, the rune wall and the multiplayer prologue with HD other pictures. Movies stay 4:3.

### Display shaders

The image is drawn with OpenGL 3.3 through a shader chosen in `F2` → **Graphics**:

| Shader | Look |
|---|---|
| **Sharp** (default) | Crisp pixels with even widths at any window size |
| **Pixel** | Raw nearest-neighbour |
| **Smooth** | Bilinear |
| **Scanlines** | TV-style line gaps |
| **CRT** | Curved screen, scanlines, shadow mask, glow |

Scanline and CRT shaders are designed around 240 lines and look best at Native. Each shader's
`#pragma parameter` values appear as sliders and are saved in `shaders.cfg`.

**Your own shaders.** Shaders use RetroArch's single-pass `.glsl` format (one file with `VERTEX` /
`FRAGMENT` sections), so most single-pass shaders from the RetroArch / libretro GLSL collection work as
they are. Put them in `shaders/` in the data folder (the **Open shaders
folder** button) or in `shaders/` next to the executable, then press **Reload**. Multi-pass presets
(`.glslp`) are not supported yet.

## Gameplay options

In `F2` → **System** (starred monsters are always on). Each option changes the game only while ticked.

| Option | Default | What it does |
|---|---|---|
| No time limit | On | The campaign has no deadline |
| Brigandine armor | Off | A new armor for rulers: the first kingdom to hold 24 castles gets it |
| Rebirth Elixir | Off | A new item: a knight's level goes down by one (**Computer too**: the computer uses it as well) |
| Special classes: base class equipment | On | The one-knight classes wear a base class's equipment |
| Rulers start at level 1 | Off | Your ruler and lieutenant start at level 1 in a new game |
| Special classes change class | Off | Your special knights may take base classes |
| Starred monsters | Always on | The best summons get a ★ |

<details>
<summary><b>No time limit</b></summary>

As in the game's own Squirrel mode: the year stops at 220 and the months go on. The game's turns left are
kept, also in memory card saves, so unticking the box (or loading the save in the original game) brings
the deadline back where it stopped.
</details>

<details>
<summary><b>New items: ★Brigandine and ★Rebirth Elixir</b></summary>

The game's item table is moved to free memory, with room after its 148 items. The new items show a gold
star before their name and are kept apart from the game's own (their stock counts are saved after the
game's data in memory card saves). Unticked, an item is taken out of the game.

**★Brigandine**: DEF +15, HP +15, immune to abnormal status (like Pureblood Pin), flies (like Wind
Riders); its description reads "Status immune, Flying".
- Heavy armor, or a robe in the kingdoms whose rulers wear robes (Leonia, Caerleon).
- Only rulers may wear it, and there is only one in the game. Nobody has it at the start.
- The first kingdom to hold 24 castles, yours or the computer's, gets it: its ruler puts it on at once
  (what was in that slot goes to the stock). Saves already past 24 castles get nothing.
- EQUIP takes it off into the kingdom's stock and puts it on like any item. A computer kingdom with it in
  stock puts it on its ruler.
- Its wearer may drop it when beaten in battle, as the game drops items. When its kingdom is gone, it goes
  to the stock of the kingdom that took the last castle. Heavy armor or robe follows each new holder.

**★Rebirth Elixir**: used from the ITEM menu on a knight.
- The knight's level goes down by one. HP, MP, STR, INT, AGI and Rune Power stay, so later level-ups add
  to them again. EXP toward the next level is kept; the class and its stars stay.
- On a monster, or a knight at level 1, it does nothing and goes back to the stock.
- The quest "The Stone Face 2" gives one.
- **Computer too** (beside it, off by default): a computer knight back from that quest brings one to its
  kingdom, and each Organize turn a computer kingdom with one in stock uses it on its highest-level knight,
  skipping knights whose STR, INT and AGI are all at 200 (the cap: more levels would add only HP, MP and
  Rune Power). With nobody left, it keeps the Elixir for later.
</details>

<details>
<summary><b>Special classes: base class equipment</b></summary>

The classes only one knight has may wear only accessories in the game. Ticked, each uses the equipment of
a base class (the class itself is unchanged), computer knights too. Unticked, what they already wear
stays on.

| Class (knight) | Equipment of |
|---|---|
| Prince, King (Lance) | Paladin + great swords |
| Lord (Vaynard) | Samurai + axes |
| Queen (Lyonesse) | Saint + whips |
| Runeweaver (Cai) | Rune Caster + maces |
| Mad Monarch, Mad Tyrant (Dryst) | Black Knight + axes |
| Emperor (Zemeckis) | Black Knight + great swords |
| Death Knight (Cador) | Black Knight, with axes instead of swords |
| Killer Doll (Iria) | Valkyrie |
| Blade Master (Dinadan) | Paladin |

The game has no Wizard or Avenger class.
</details>

<details>
<summary><b>Rulers start at level 1</b></summary>

In a new game, the ruler you pick and the ruler's lieutenant start at level 1, EXP 0. Computer kingdoms
keep the game's own levels and stats.

Pairs: Lance–Gereint, Vaynard–Guinglain, Lyonesse–Kiloph, Cai–Dinadan, Dryst–Iria, Zemeckis–Cador.

- **HP and MP**: each level above 1 taken back at its average gain, along the classes the knight would
  have grown through (base class to level 9, next tier to 19, last tier from 20).
- **STR + INT + AGI** = 192 (Lance's at level 1), shared in the knight's own proportions.
- **Rune Power** (the total Cost of monsters a knight may lead): each level taken back at its average gain.
- Level-ups afterwards are the game's own.

More detail: [docs/start-levels-and-special-classes.md](docs/start-levels-and-special-classes.md).
</details>

<details>
<summary><b>Special classes change class</b></summary>

Your rulers and the special-class lieutenants (Lance, Lyonesse, Vaynard, Cai, Zemeckis, Dryst, Cador,
Iria, Dinadan) may take a base class in CLASS by the game's own rules (stats for a base class; level
10 / 20 and 5 / 10 stars for the next tiers), train it to expert, and come back to their own class at any
time, keeping what they learned. The game joins the spells and skills of every expert class in battle.

- Their own class: Lance is Prince, then King once the story crowns him; Dryst is Mad Monarch, then Mad
  Tyrant from level 30. Both story events put that class on, as in the game.
- Computer kingdoms keep the game's rule.
</details>

<details>
<summary><b>Starred monsters</b></summary>

A summoned monster whose stats come out among the best 1% possible gets a gold ★ before its name, on
every screen that shows the name. Each stat is the kind's base ± a roll (HP ±12, MP ±10, STR / INT / AGI ±5).

- Its level-ups keep the best of 3 rolls of the game's own gains (never past the kind's maximum).
- The star stays with the monster, also when it changes kingdom.
- Stars are kept in memory card saves after the game's data. The original game and emulators ignore
  them; such a save still loads there, without stars.
</details>

### Cheats

`F2` → **Cheats**, for testing (a game must be loaded). The player's kingdom is found by itself (the one
picked at SELECT RULER; another can be chosen).

- **Max mana** fills its mana (9999, to summon).
- The ITEM menu items and the EQUIP equipment are listed with how many the kingdom has. Set an amount per
  row, or for all rows with the slider (the equipment list has a name filter); **Apply** adds them to the
  kingdom's stock (at most 99 of an item).
- The port's new items are in a separate **Exclusive** list.
- Each button changes the game once: unlike an emulator cheat, an item used up is not given back until
  Apply is pressed again.

## Saving

### Quick save / load (anywhere)

The port's own save system works at any moment (on the map, in menus, in the middle of a battle) and
loads instantly, without going back to the title screen.

- `F5` saves to the selected slot, `F9` loads it. `Left Shift` + `←` / `→` changes the slot; a message
  shows its date and in-game month, and the slot is remembered.
- `F2` → **Save** shows the 10 slots with a screenshot, date / time and the in-game year, month and phase.
  Click a slot to select it, or use its Save / Load / Delete buttons.
- **Autosave** (on by default): 3 rotating slots, written when you finalize the Organize phase, when you
  finalize the Attack phase (new month), and when a battle starts.
- Files: `states/` in the data folder (`slot1..10.state`,
  `auto1..3.state`, about 3.7 MB each). They keep working after a restart, but only with the same disc /
  patch and the same version of the port.

> [!NOTE]
> These are snapshots of the whole game, not the game's own save. To take a save to an emulator, also
> save to the memory card from the game's menu.

### Memory cards

The game saves to virtual memory cards stored as **standard 128 KB raw PS1 card images**, the same
format as ePSXe `.mcr`, DuckStation `.mcd` and RetroArch / Beetle PSX `.srm`, so saves move freely
between this port and emulators.

- Slot 1: `memcard1.mcd` in the [data folder](#settings-f2), created empty the first time the game uses the card.
- Slot 2: `memcard2.mcd` in the same folder, used only if you put a card file there.
- To continue an emulator save, copy its 128 KB card file over `memcard1.mcd` (back yours up first).
- Every write goes to disk immediately.

## For developers

### Layout

| Path | What |
|---|---|
| `tools/recomp.py` | MIPS → C recompiler (function discovery, jump tables, patch trampolines, overlays) |
| `src/pc/` | Runtime (`rt.c`), fallback interpreter (`interp.c`), GTE (`gte.c`), software GPU (`gpu.c`), hardware renderer (`gpu_hw.c`), HD text (`hdtext.c`), HD portraits (`portraits.c`), HD castles (`castles.c`), HD event pictures (`events.c`), HD other pictures (`pictures.c`), audio mixer + XA-ADPCM (`audio.c`), SPU synth + VAB/SEQ player + reverb (`spu.c`), STR movie player (`movie.c`) + MDEC decoder (`mdec.c`), HLE (`hle_*.c`), SDL (`platform.c`), settings window (`ui.cpp`) |
| `src/pc/hle_list.txt` | Which PsyQ / game functions are replaced natively |
| `decomp/` | splat configs, symbols, struct headers, first hand-decompiled C |
| `docs/` | Plan, disc layout, mouse, gameplay option notes |
| `tools/seq_render.c` | Offline renderer for the game's music (A/B against recordings) |
| `tools/make_mac_app.sh` | Makes Brigandine.app (macOS, double-click to play) from a build |
| `tools/hd_regress.py` | Compares two builds on the same scenes (renderer / HD text changes) |

`F10` (hardware renderer only) writes renderer diagnostics to `<pref>/debug/` (scaled vs software VRAM
images) and `states/debug.state` (`BRIG_DEBUG_DIR` overrides the folder).

### Environment variables

Settings overrides: `BRIG_BGM_VOLUME`, `BRIG_SFX_VOLUME`, `BRIG_MOVIE_VOLUME` (percent), `BRIG_VSYNC`
(0/1), `BRIG_FRAMESKIP` (0–4), `BRIG_FAST_LOAD` (0/1), `BRIG_SCALE` (1–8, internal resolution),
`BRIG_FF_SPEED` (2/3/4, 0 = unlimited), `BRIG_SHADER=<name>`, `BRIG_SHADER_CFG=<file>`, `BRIG_HD_PORTRAIT`
(0/1), `BRIG_HD_PORTRAITS=<folder>` (where the HD portraits are read from), `BRIG_HD_CASTLE` (0/1),
`BRIG_HD_CASTLES=<folder>` (where the HD castles are read from), `BRIG_HD_EVENT` (0/1),
`BRIG_HD_EVENTS=<folder>` (where the HD event pictures are read from), `BRIG_HD_PICTURE` (0/1),
`BRIG_HD_PICTURES=<folder>` (where the HD other pictures are read from).

<details>
<summary><b>Debug and test variables</b></summary>

| Variable | Effect |
|---|---|
| **Tracing** | |
| `BRIG_TRACE=1` | Per-second GPU and fps stats |
| `BRIG_GPUTIME=1` | Per-second GPU time per frame |
| `BRIG_HD_TRACE=1` | HD text |
| `BRIG_PT_TRACE=1` | HD portraits (recognised, read, overwritten) |
| `BRIG_CS_TRACE=1` | HD castles (cells found in SR_MAP.BIN, images read, each cell's first draw) |
| `BRIG_EV_TRACE=1` | HD event pictures (the picture each screen buffer gets, uploads that are no picture, images read) |
| `BRIG_PX_TRACE=1` | HD other pictures (recognised, read, overwritten, drawn with another palette) |
| `BRIG_HD_WAVE_SIGMA=<lines>` | the burning castle's HD picture: width of the smooth heat-shimmer wave (default 6; 0 = the game's whole-pixel steps) |
| `BRIG_UPTRACE=1` | Every VRAM upload (place, size, hash) |
| `BRIG_SPRTRACE=1` | Big textured sprites and polygons (pictures drawn from VRAM: place, UV, CLUT, texture page) |
| `BRIG_LAYTRACE=<vblank>` | Each HD glyph laid out in that frame (place, advance, line decisions) |
| `BRIG_CDTRACE=1` | CD commands |
| `BRIG_SNDTRACE=1` | libsnd calls and active SPU voices |
| `BRIG_BGMTRACE=1` | Songs loaded / sequences playing (which song of SE/BGMSEQ.BIN) |
| `BRIG_RNGTRACE=1` | Callers of the game's RNG |
| `BRIG_TEXTTRACE=1` | The game's string draws |
| `BRIG_STAR_TRACE=1` | Summon ratings, starred level-ups, star lists saved / loaded |
| `BRIG_TIMELIMIT_TRACE=1` | Turns left and each turn |
| `BRIG_ITEMS_TRACE=1` | New items (table, put on / taken off, stock in card saves, flying units, castles changing hands, the computer's Elixir choice; 2 = every battle unit) |
| `BRIG_STARTLV_TRACE=1` | SELECT RULER seen, each knight brought to level 1 |
| `BRIG_CLASSCHG_TRACE=1` | CLASS lists of the special knights, special classes put on |
| **Capture** | |
| `BRIG_SHOT_DIR=<dir>` `BRIG_SHOT_EVERY=<n>` | BMP snapshots (`BRIG_SHOT_FROM` / `BRIG_SHOT_TO`: range) |
| `BRIG_GPUDUMP=<n>` or `<a>-<b>` | Log the GPU packets of a frame |
| `BRIG_VRAMDUMP=<n>` | Raw VRAM at frame n |
| `BRIG_RAMDUMP="frame,..."` | 2 MB RAM to `BRIG_DEBUG_DIR/ram_<frame>.bin` |
| `BRIG_WAV=<file.wav>` | Record the audio output |
| `BRIG_SHOW_VRAM=1` | Show all of VRAM |
| **Scripted input** | |
| `BRIG_INPUT="frame:hexmask,..."` | Pad input |
| `BRIG_KEYS="frame:KeyName,..."` | Keyboard keys, mouse (`Move=` / `Click=` / `RClick=x;y`), typing (`Text=`) |
| `BRIG_VPAD=1` | A virtual controller driven by `BRIG_KEYS` |
| `BRIG_NO_CAPTURE=1` / `BRIG_FAKE_CAPTURE=1` | Mouse tests: OS pointer / relative motion (`Rel=dx;dy`, `LClick`, `RBtn`, `MBtn`, `CClick` = Ctrl+click) |
| `BRIG_POKE="frame:addr=value"` | Write RAM |
| **Test setup** | |
| `BRIG_STATE_DIR=<dir>` | Save-slot folder (settings are then not saved) |
| `BRIG_MEMCARD1=<file>` | Memory card file |
| `BRIG_WINDOW=WxH` | Window size |
| `BRIG_UI_TAB=<0-5>` | Settings tab to open |
| `BRIG_UI_HELP=<id>` | Open one "?" help popup (e.g. `golden`, `rebirth_ai`) |
| `BRIG_FAST=1` | Unthrottled |
| `BRIG_SLOW_MS=<n>` | Simulate a slow machine |
| `BRIG_SKIP_MOVIES=1` | Skip movies |
| **Audio** | |
| `BRIG_MUTE_XA=1` / `BRIG_MUTE_SPU=1` | SPU only / XA only |
| `BRIG_REVERB_ONLY=1` | Reverb wet signal only |
| `BRIG_BGM_FORCE=<0-30>` | Every song load plays that song (see docs/disc_layout.md) |
| **Gameplay** | |
| `BRIG_NO_TIME_LIMIT`, `BRIG_GOLDEN`, `BRIG_REBIRTH`, `BRIG_REBIRTH_AI`, `BRIG_RULER_GEAR`, `BRIG_START_LEVEL1`, `BRIG_SPECIAL_CLASS` (0/1) | The F2 > System boxes |
| `BRIG_GOLDEN_KNIGHT=<name>` | That knight gets the Brigandine whenever nobody has it |
| `BRIG_STAR_FORCE=1` / `BRIG_STARS=0` | Every summon gets a star / no stars |
| `BRIG_STAR_RGB=rrggbb` | The star's tint (80 = as drawn; default 907020 gold, 808080 white) |

</details>

## Third-party assets

| File | Font | License |
|---|---|---|
| `assets/fonts/DotGothic16-Regular.ttf` | [DotGothic16](https://github.com/fontworks-fonts/DotGothic16), © The DotGothic16 Project Authors. Draws the text the English patch renders through the PS1 BIOS font | SIL OFL 1.1 (`OFL-DotGothic16.txt`) |
| `assets/fonts/PT_Sans-Narrow-Web-*.ttf` | PT Sans Narrow, © ParaType. HD text | SIL OFL 1.1 (`OFL-PTSansNarrow.txt`) |
| `assets/fonts/MPLUS1p-Medium.ttf` | M PLUS 1p, © The M+ Project Authors. HD text | SIL OFL 1.1 (`OFL-MPLUS1p.txt`) |
| `assets/fonts/NotoSans-*.ttf` | Noto Sans, © The Noto Project Authors. Optional HD text font | SIL OFL 1.1 (`OFL-NotoSans.txt`) |
| `assets/fonts/Inter-*.ttf` | Inter, © The Inter Project Authors. Optional HD text font, intro credits | SIL OFL 1.1 (`OFL-Inter.txt`) |
| `assets/fonts/BGFantasy-*.ttf` | BG Fantasy, © The BG Fantasy Project Authors. Made for this port from drawn specimen sheets (`tools/make_bgfantasy_font.py`). Optional HD text font, free for anyone to use | SIL OFL 1.1 (`OFL-BGFantasy.txt`) |

Dear ImGui (MIT) and stb_image (public domain / MIT) are fetched by CMake at build time.

## License

The code in this repository is released under the [MIT License](LICENSE). It covers only this
project's own code and tools, not the game, which you must own.
