/* Starred monsters (stars.c): the best 1% summon rolls, marked in the monster record. */
#pragma once
#include "rt.h"

#define STAR_BIT 0x04          /* monster record +0x15: unused by the game */

int star_of(u32 rec);          /* 1 when the monster record at rec has the star */
