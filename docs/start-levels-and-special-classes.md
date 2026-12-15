# Rulers start at level 1 and Special classes change class

Notes on two F2 > System options of the PC port: what they do, the game rules behind them, and where the code is. As of 2026-12-15.

## Overview

Both options are off by default, change only the player's side, and leave computer kingdoms exactly as in the original game. Both are merged into main.

| Option | What it does | When it acts | Commits on main |
| --- | --- | --- | --- |
| Rulers start at level 1 | The player's ruler and that ruler's lieutenant start at level 1, EXP 0 | Only when a new game starts (after SELECT RULER) | a44115d, f448860, 2405152 |
| Special classes change class | 9 knights with a special class may take a base class, train it, and return to their own class | Any time, in the CLASS menu | 2451687, b5e508d |

The two options work together. Example: Dryst starts at level 1, changes to Fighter to train, then returns to Mad Monarch.

Each option has a "?" button in F2 that opens an explanation popup.

## Rulers start at level 1

In a new game, the chosen ruler and that ruler's lieutenant go to level 1, EXP 0. Later level-ups follow the game's own rules.

**Who is affected.** Each ruler comes with one lieutenant: Lance–Gereint, Vaynard–Guinglain, Lyonesse–Kiloph, Cai–Dinadan, Dryst–Iria, Zemeckis–Cador. Only the player's pair is changed.

**How the level-1 values are computed** (a fixed rule, the same in every game):

- **HP / MP:** walk back one level at a time to level 1, taking off the average gain of the base class the game "built" the knight with. Tier 1 class for levels 1–9, tier 2 for 10–19, tier 3 from 20. The knight's own special class is not used, because special classes grow faster and would take off too much.
- **STR + INT + AGI = 192:** this is Lance's total at level 1, used as the anchor. The 192 is split in the knight's own original STR/INT/AGI proportions. Lyonesse and Kiloph gain a little, because their original totals are below 192.
- **Rune Power** (bounds the total Cost of the monsters a knight leads): each level takes off the average gain. That gain is 1 plus 7, 6, 5 or 3 depending on the knight type, so 8, 7, 6 or 4 per level.
- **Class:** a lieutenant with a normal (base) class goes back down the class tree to the tier-1 class of its line, like any level-1 knight, with no stars in that line. Gereint goes from Samurai to Fighter, Guinglain from Knight to Fighter, and Kiloph stays Barbarian (already tier 1; his 2 stars go). As after any class change in the game, an item the new class cannot wear goes back to the kingdom's stock: Gereint's Kotetsu (katana) and Guinglain's Fragnarach (sword), since a Fighter wears great swords, not swords or katanas. Rulers and the special lieutenants (Cador, Iria, Dinadan) keep their special class.

**Class lines used to walk HP/MP back:**

| Knight | Tier 1 → 2 → 3 |
| --- | --- |
| Lance | Prince (already level 1, unchanged) |
| Lyonesse | Cleric → Lector → Saint |
| Vaynard, Gereint | Fighter → Samurai → Shogun |
| Cai | Pyromancer → Elementist → Rune Caster |
| Zemeckis, Cador | Fighter → Berserker → Black Knight |
| Dryst | Fighter → Knight → Black Knight (kept by choice: more HP) |
| Iria | Scout → Lancer → Valkyrie |
| Kiloph | Barbarian → Berserker |
| Guinglain, Dinadan | Fighter → Knight → Paladin |

**Results.** HP/MP are the knight's base values, without the class bonus. For example, Mad Monarch adds 150 HP / 50 MP, so Dryst shows 488/152 on screen.

| Knight | Original level | HP | MP | STR/INT/AGI | Rune Power |
| --- | --- | --- | --- | --- | --- |
| Lance | 1 | 326 → 326 | 111 → 111 | 64/63/65 → 64/63/65 | 220 → 220 |
| Lyonesse | 3 | 358 → 342 | 202 → 195 | 33/81/58 → 37/90/65 | 262 → 254 |
| Vaynard | 18 | 497 → 361 | 224 → 198 | 93/82/79 → 70/62/60 | 332 → 213 |
| Cai | 22 | 430 → 289 | 353 → 257 | 59/96/62 → 52/85/55 | 319 → 172 |
| Zemeckis | 27 | 582 → 306 | 156 → 127 | 98/74/78 → 75/57/60 | 351 → 169 |
| Dryst | 21 | 502 → 338 | 152 → 102 | 91/65/89 → 71/51/70 | 322 → 182 |
| Cador | 29 | 538 → 238 | 224 → 192 | 101/78/81 → 74/58/60 | 275 → 79 |
| Iria | 20 | 443 → 291 | 140 → 111 | 83/62/96 → 66/49/77 | 248 → 115 |
| Gereint | 19 | 521 → 377 | 132 → 105 | 90/64/82 → 73/52/67 | 284 → 212 |
| Kiloph | 3 | 381 → 357 | 83 → 82 | 72/51/63 → 74/53/65 | 203 → 187 |
| Guinglain | 17 | 491 → 363 | 133 → 95 | 86/80/77 → 68/63/61 | 294 → 198 |
| Dinadan | 25 | 525 → 313 | 164 → 98 | 100/69/90 → 74/51/67 | 307 → 163 |

A low Rune Power such as Cador's 79 matches the game's design: knights like Esclados (68) or Shred (84) are just as low.

**When it applies.** At SELECT RULER's Yes/No, the port keeps a copy of the 12 knights. On the first frame in the game, it applies the change if the data still matches that copy, which means a new game. A game continued from a save or a loaded state is not touched.

## Stats at level-up

On each level-up, the game adds HP, MP, STR, INT and AGI by **the class the knight wears at that moment**. It does not use the original class or the knight's own special class. Each stat gets a random amount within that class's range, up to 200 per stat. The table gives the average gain per level.

| Class | Tier | HP | MP | STR | INT | AGI | S+I+A |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Fighter | 1 | 8 | 1.5 | 1.5 | 0.5 | 1 | 3 |
| Barbarian | 1 | 12 | 0.5 | 1.5 | 0.5 | 1 | 3 |
| Knight | 2 | 8 | 3.5 | 1.5 | 1 | 1 | 3.5 |
| Samurai | 2 | 8 | 1.5 | 1.5 | 1 | 1.5 | 4 |
| Berserker | 2 | 12 | 0.5 | 2 | 0.5 | 1 | 3.5 |
| Paladin | 3 | 12 | 3.5 | 1.5 | 1 | 1 | 3.5 |
| Shogun | 3 | 8 | 1.5 | 2 | 1 | 1.5 | 4.5 |
| Black Knight | 3 | 12 | 1.5 | 2 | 1 | 1 | 4 |
| Ranger | 1 | 12 | 0.5 | 1.5 | 0.5 | 1.5 | 3.5 |
| Grappler | 2 | 12 | 0.5 | 2 | 0.5 | 1.5 | 4 |
| Champion | 3 | 16 | 0.5 | 2.5 | 0.5 | 1.5 | 4.5 |
| Shadow | 2 | 8 | 0.5 | 1.5 | 1 | 2 | 4.5 |
| Shadow Master | 3 | 8 | 1.5 | 1.5 | 1 | 2 | 4.5 |
| Pyromancer | 1 | 5 | 3.5 | 0.5 | 1.5 | 1 | 3 |
| Elementist | 2 | 8 | 5 | 0.5 | 1.5 | 1 | 3 |
| Rune Caster | 3 | 8 | 7 | 0.5 | 2 | 1 | 3.5 |
| Druid | 2 | 8 | 5 | 0.5 | 1.5 | 1 | 3 |
| Raven | 3 | 8 | 7 | 0.5 | 2 | 1 | 3.5 |
| Priest | 1 | 8 | 3.5 | 1 | 1 | 1 | 3 |
| Bishop | 2 | 8 | 3.5 | 1 | 1.5 | 1 | 3.5 |
| Cardinal | 3 | 8 | 3.5 | 1 | 2 | 1 | 4 |
| Monk | 2 | 12 | 1.5 | 2 | 1 | 1.5 | 4.5 |
| Guardian | 3 | 16 | 1.5 | 2 | 1 | 1.5 | 4.5 |
| Scout | 1 | 8 | 1.5 | 1 | 0.5 | 1.5 | 3 |
| Archer | 2 | 8 | 1.5 | 1 | 0.5 | 2 | 3.5 |
| Artemis | 3 | 8 | 3.5 | 1 | 1 | 2 | 4 |
| Lancer | 2 | 8 | 1.5 | 1.5 | 0.5 | 1.5 | 3.5 |
| Valkyrie | 3 | 12 | 1.5 | 1.5 | 1 | 1.5 | 4 |
| Enchantress | 1 | 5 | 3.5 | 0.5 | 1.5 | 1 | 3 |
| Vixen | 2 | 8 | 5 | 0.5 | 1.5 | 1 | 3 |
| Temptress | 3 | 8 | 7 | 0.5 | 2 | 1 | 3.5 |
| Mystic | 2 | 8 | 5 | 0.5 | 1.5 | 1 | 3 |
| Sage | 3 | 8 | 7 | 0.5 | 2 | 1 | 3.5 |
| Cleric | 1 | 8 | 3.5 | 1 | 1 | 1 | 3 |
| Lector | 2 | 8 | 3.5 | 1 | 1.5 | 1 | 3.5 |
| Saint | 3 | 8 | 3.5 | 1 | 2 | 1 | 4 |
| Prince | special | 12 | 3.5 | 1.5 | 1.5 | 1.5 | 4.5 |
| King | special | 12 | 3.5 | 2 | 1.5 | 1.5 | 5 |
| Lord | special | 12 | 1.5 | 2 | 1.5 | 1.5 | 5 |
| Queen | special | 5 | 5 | 0.5 | 1.5 | 1.5 | 3.5 |
| Runeweaver | special | 5 | 5 | 1 | 2.5 | 1.5 | 5 |
| Mad Monarch | special | 8 | 3.5 | 2 | 1 | 2 | 5 |
| Mad Tyrant | special | 8 | 3.5 | 2 | 1 | 2 | 5 |
| Emperor | special | 12 | 1.5 | 2.5 | 1 | 1.5 | 5 |
| Death Knight | special | 12 | 5 | 2.5 | 1.5 | 2 | 6 |
| Killer Doll | special (game rates it tier 3) | 12 | 1.5 | 1.5 | 1.5 | 1.5 | 4.5 |
| Blade Master | special (game rates it tier 3) | 12 | 1.5 | 2 | 1 | 1.5 | 4.5 |

**Stars and expert:**

- Each level-up in a base class gives 1 star to the line of the class worn. Stars stop at the expert mark of the tier worn: 5 stars at tier 1, 10 at tier 2, 15 at tier 3.
- A level-up while wearing a special class gives no star. Special classes have no expert either.
- Tier 2 needs level 10 and 5 stars in the line. Tier 3 needs level 20 and 10 stars. Entering tier 1 of a line only needs enough stats.
- Each line keeps its stars when the knight changes to another class.

## Special classes change class

In the original game, a knight with a special class cannot change class: the CLASS menu shows only the current class. With this option on, 9 of the player's knights may take base classes by the game's own rules, train them to expert, move up tiers, and return to their own class at any time.

| Knight | Own class |
| --- | --- |
| Lance | Prince, King after the crowning event |
| Lyonesse | Queen |
| Vaynard | Lord |
| Cai | Runeweaver |
| Zemeckis | Emperor |
| Dryst | Mad Monarch, Mad Tyrant from level 30 |
| Cador | Death Knight |
| Iria | Killer Doll |
| Dinadan | Blade Master |

**Rules:**

- Only the player's knights. Computer kingdoms are blocked entirely (the game never changes class for these knights on the computer side anyway).
- The class list is built as for any knight: a line's tier 1 opens with enough stats; tiers 2 and 3 follow level and stars.
- The own class is always at the end of the list, to go back. Going back keeps every line's stars.
- Spells and skills of expert lines are still merged while wearing the own class, because the game merges them for every knight. This was read in the code but not yet checked in battle.

**The UP! mark** shows when the CLASS list holds a class of a higher tier than the one worn, as for any knight.

- The game rates Killer Doll and Blade Master as tier 3. While Iria or Dinadan train a tier 1 or tier 2 class, UP! shows; it goes away at tier 3.
- The game rates the own classes of the 6 rulers and Cador as tier 1. Having the own class in the list does not show UP!. UP! shows only when a higher tier really opens.

**Story events that overwrite the class:**

- **Lance becomes King:** the crowning event sets a story flag and writes King straight into Lance's class, whatever he wears. If Lance is training Fighter when the event comes, he still becomes King.
- **Dryst becomes Mad Tyrant:** the condition is level 30 or more. The check runs on the strategy map, not in battle. If Dryst reaches 30 in battle, his class does not change right away; it becomes Mad Tyrant at the next event check on the map, whatever he wears.
- Both events run exactly as in the original game. Being forced into King or Mad Tyrant loses nothing: stars stay, and the trained class can be picked again in CLASS. From then on, the own class to return to is King or Mad Tyrant.

**Wyvern bug (fixed, b5e508d):** opening CLASS on Iria showed a Wyvern. The function that opens the window tells knights from monsters by "class below 44". King, Mad Tyrant, Killer Doll and Blade Master are classes 103–106, so they were taken for monsters. The fix sends a knight down the knight path.

## Balance

A special knight can have everything a base knight has, plus the own class. In exchange, the knight loses stat growth while training. Decision: keep it as it is, no extra balancing.

**Compared with a base knight.** Take knight A, a level 1 Fighter: train Fighter to expert, move to Mage and keep training, repeat up to level 30. In the end A has one tier 3 line at expert and one tier 3 line with 4 stars.

- Dryst starts at level 1, changes to Fighter, and trains exactly like A. He gets the same two lines, because stars are only gained in base classes, over the same number of level-ups as A.
- On top of that, Dryst has Mad Tyrant. He can wear any of A's tier 3 classes, while A can never have Mad Tyrant.

**The price is stats.** Training in base classes means levelling up with base-class growth.

- Dryst from level 1 to 30, staying Mad Monarch: about +145 points of S+I+A and +100 MP.
- Training two lines like A: about +100 points, about 45 points short for good.
- Training a mage line also changes the growth: more INT and MP, less STR and AGI.

| Knight | Own class, S+I+A per level | Loss while training (base classes give 3–4.5) |
| --- | --- | --- |
| Cador | Death Knight, 6 | Largest |
| Lance, Vaynard, Cai, Zemeckis, Dryst | 4.5–5 | Noticeable |
| Iria, Dinadan | 4.5 | Almost none, same as tier 3 classes |
| Lyonesse | Queen, 3.5 | Almost none, same as base classes |

Lyonesse, Iria and Dinadan gain almost without losing anything. This was left as it is by choice.

## Technical notes

The code is in src/pc/startlv.c and src/pc/classchg.c. The hooks are listed in src/pc/hook_list.txt.

**Settings and debug:**

| Option | Config key | Environment variable | Trace |
| --- | --- | --- | --- |
| Rulers start at level 1 | start_level1 | BRIG_START_LEVEL1 | BRIG_STARTLV_TRACE=1 |
| Special classes change class | special_class_change | BRIG_SPECIAL_CLASS | BRIG_CLASSCHG_TRACE=1 |

**RAM addresses:**

| Address | Contents |
| --- | --- |
| 0x800973B0 | Knight table, 40 bytes per knight: +4 class, +5 level, +6 EXP, +8 HP, +10 MP, +12/13/14 STR/INT/AGI, +16 Rune Power, +0x18..0x1B stars of 4 lines (high nibble = place in the line, low nibble = stars), +32 kingdom |
| 0x800999EC | Class table, 48 bytes per class: +0 name pointer, +0x14/0x15 HP/MP bonus, +0x17 tier, +0x2D bit 8 = special class |
| 0x8009C5B4 | Level-up growth, 5 bytes per class (HP, MP, STR, INT, AGI) |
| 0x8009D93C / 0x8009D948 | HP / MP random ranges (min, span) |
| 0x800ADD38 | Kingdoms, 158 bytes each; +7 bit 0 = player |
| 0x800ADB30 | Story flags (0x3F = Lance crowned, 0x55 = Dryst becomes Mad Tyrant) |
| 0x800ADC48 | Unit open in the CLASS window: +4 = 0 for a knight, +6 knight number, +7 class |

**Related game functions:**

- main 800358A4: level-up (stats by the class worn). main 80035EB8: adds a star, only for classes below 36.
- ov1 800CBED8: builds the CLASS list (hooked). ov1 800CC55C: adds one class to the list.
- ov1 800CBCBC: puts a class on a knight (hooked for special classes, so the star lines are not touched).
- ov1 800CAED0: opens the CLASS window. ov1 800CBDB0: a monster's list (hooked to fix the Wyvern bug).
- ov1 800BD620: event check on the strategy map (King, Mad Tyrant).

**Tested:**

- The level-1 results table was recomputed from the game's original data. It matches the logs of earlier new-game tests (Lyonesse, Kiloph, Vaynard, Guinglain, Cai, Dinadan, Zemeckis, Cador) and Dryst and Iria in a real save.
- Dryst changed to Fighter; with 5 stars, EXPERT! showed and Knight/Samurai/Berserker opened; back to Mad Monarch with the stars kept.
- Iria changed Killer Doll ↔ Scout after the Wyvern fix.
- With the option off, the CLASS menu behaves as in the original game.

**Not tested yet:**

- Real level-ups giving stars while training.
- Spells and skills of expert lines while wearing the own class in battle.
- Lance's King event happening while Lance is training.
- The CLASS window for Dinadan, King Lance and Mad Tyrant Dryst after the Wyvern fix (same code path as Iria).
