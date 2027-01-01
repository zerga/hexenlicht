/* sv_botroute.h -- a bot on its way along a route (sv_botroute.c)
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

#ifndef SV_BOTROUTE_H
#define SV_BOTROUTE_H

#include "nav.h"

/* What to do in this frame to get on */
typedef struct
{
	qboolean	move;
	float		yaw;
	float		speed;		/* units a second */
	float		up;		/* the same, swimming */
	qboolean	jump;
	qboolean	face;		/* only works looking that way: a rim to climb */
	qboolean	haste;		/* waits for the boots of speed to be used: a jump needs them */
	qboolean	plain;		/* walking on open floor, no waiting and no care needed */
	int		hit;		/* edict number of a door or button to hit first, 0 = none */
} botsteer_t;

typedef enum { route_none, route_follows, route_arrived, route_failed } botroute_state_t;

void BotRoute_Clear (int slot);
/* From where host_client (sv_player) is to a point of the graph (nav.h);
 * false = no way. leap: a jump to end it with (Nav_LeapIn), or NULL */
qboolean BotRoute_To (int slot, int point, const nav_leg_t *leap);
/* Once a frame while on the way. route_failed: it is stuck, or was carried off
 * too often */
botroute_state_t BotRoute_Follow (int slot, float run_speed, botsteer_t *steer);
qboolean BotRoute_Swims (int slot);	/* the water it is in is part of the way */
qboolean BotRoute_Leaps (int slot);	/* in the middle of a jump or fall: not to be left now */
qboolean BotRoute_Busy (int slot);	/* more than walking: a run-up, a lift, a button, water */
qboolean Route_Crosses (const float *from, const float *to, const float *a, const float *b);	/* a walk, the line from a to b */
qboolean BotRoute_Crosses (int slot, const float *a, const float *b);	/* the rest of the route */
int BotRoute_Goal (int slot);		/* the point it leads to, -1 = no route */
float BotRoute_SecondsLeft (int slot);

#endif	/* SV_BOTROUTE_H */
