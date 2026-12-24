// SMRPG: the field walk of IL2CPP's liveness search with the fields of each class worked out once (scene_walk.c).
#pragma once
#include "../cpu.h"

void smrpg_walk_init(void);         // (after dispatch_init: before the game runs)
void smrpg_walk_forget(void);       // at the start of each unload: the classes are asked again
int smrpg_walk_fields(Cpu *c);      // from the generated f_7000069634: 1 = done (x0), 0 = the game's code goes on
