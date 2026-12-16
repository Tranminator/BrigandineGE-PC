#pragma once
#include "rt.h"
/* the game's text drawn where it was meant to be (layout.c) */
void layout_string_draw(Ctx *c);   /* at the string draw 80020754 (a0 text, a1 x), before it runs */
