/* sv_botmind.h -- what a bot decides (sv_botmind.c), for sv_bot.c
 *
 * Copyright (C) 2026  Hexenlicht contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or (at
 * your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 *
 * See the GNU General Public License for more details.
 */

#ifndef SV_BOTMIND_H
#define SV_BOTMIND_H

#define	NUM_BOT_SKILLS	4	/* 0 easy .. 3 expert */

void BotMind_Init (void);

/* The bot in a client slot joined: skill 0-3, or -1 to follow bot_skill */
void BotMind_Join (int slot, int skill);
/* It is (again) at a spawn point: forgets what it saw and wanted */
void BotMind_Spawn (int slot);
/* It was hurt (dmg_take is set) in the frame that ends */
void BotMind_Hurt (int slot);
/* Writes the inputs of host_client (sv_player), alive: view angles, movement,
 * buttons, impulse. Those must be cleared before. */
void BotMind_Think (int slot);

float BotMind_RespawnDelay (int slot);
void BotMind_Print (int slot);	/* a line for bot_info */

#endif	/* SV_BOTMIND_H */
