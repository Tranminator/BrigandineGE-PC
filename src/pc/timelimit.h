#pragma once
/* No time limit (F2 > Cheats): the campaign runs as in Squirrel mode (timelimit.c) */
void timelimit_vblank(void);   /* each frame */
void timelimit_forget(void);   /* a game starts or a card save is unpacked: its own count counts */
