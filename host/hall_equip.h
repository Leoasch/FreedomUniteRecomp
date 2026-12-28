/* MHFU-Android -- "Change equipment in the Gathering Hall": the hall's Item Box
 * opens as the house's does, with Change Equipment, offline and online
 * (FUComplete only). hall_equip.c says how. */
#ifndef MHFU_HALL_EQUIP_H
#define MHFU_HALL_EQUIP_H

#include <stdint.h>

/* The port the players' games tell each other their equipment on, in the game's own
 * group; the game's are 10000, 20000 and 20001. Its socket list leaves this one out. */
#define MHFU_HALL_PORT 20117

/* 1 if this build has it. */
int  mhfu_hall_available(void);
/* The player's switch: MHFU_HALL_EQUIP=1 at start, or the settings. Off by
 * default; any time, from any thread: the next opening of the box follows. */
int  mhfu_hall_on(void);
void mhfu_hall_set(int on);
/* Once a game frame, on the game's thread (input.c). */
void mhfu_hall_frame(void);

/* Called by the recompiled hall code (tools/mods_patch.py, HALL). */
unsigned mhfu_hall_box(unsigned farm);
void mhfu_hall_rebuild_begin(unsigned queue);
void mhfu_hall_rebuild_end(void);
void mhfu_hall_depart(unsigned town);
void mhfu_hall_town(unsigned town);

#endif
