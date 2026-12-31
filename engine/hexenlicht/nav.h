/* nav.h -- routes a bot can take through a map (nav_gen.c)
 *
 * Story 11.3 (E11). nav_gen.c doesn't know the engine: a host hands it the
 * collision traces, the point contents, the brush models' boxes and the
 * map's entity text. In the game that is nav_cmds.c with the server's own
 * SV_RecursiveHullCheck, outside it tools/hexenlicht/navcheck/navcheck.c,
 * which reads a .bsp file. Positions are a standing player's origin: its box
 * is -16 -16 0 to 16 16 56 (client.hc).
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

#ifndef HL_NAV_H
#define HL_NAV_H

typedef struct
{
	float	fraction;	/* 1 = nothing hit */
	float	endpos[3];
	float	normal[3];	/* of the plane hit */
	int	startsolid;
} nav_trace_t;

typedef struct
{
	/* the standing player's box through one brush model (0 = the world),
	 * in the model's own space */
	void	(*trace) (int model, const float *start, const float *end, nav_trace_t *tr);
	int	(*contents) (const float *p);	/* of the world: CONTENTS_*, currents as water */
	/* the box of the world's leaf i if it holds a liquid (1), else -1; 0
	 * after the last */
	int	(*leaf) (int i, float *mins, float *maxs);
	void	(*bounds) (int model, float *mins, float *maxs);	/* as the engine loads them (a unit wider) */
	/* the solid thing i that isn't a brush model (statues, barrels); 0 after
	 * the last. May be NULL: a .bsp file doesn't have their sizes */
	int	(*solid) (int i, float *mins, float *maxs);
	void	(*print) (const char *text);
	int	num_models;
	const char *entities;		/* the map's entity text */
	int	coop;			/* start at the co-op spawn points, not deathmatch's */
	int	skip_flags;		/* entities with one of these spawnflags aren't in this game */
	float	gravity;		/* sv_gravity */
} nav_host_t;

typedef enum
{
	NAV_WALK, NAV_FALL, NAV_JUMP, NAV_SWIM, NAV_CLIMB, NAV_TELEPORT, NAV_RIDE, NAV_NUM_LINKTYPES
} nav_linktype_t;

/* a jump leg starts at the speed it names: units to run up behind it, in
 * line with the jump */
#define NAV_RUNUP(speed)	((speed) * 0.1f)
#define NAV_HASTE_SPEED		520.0f	/* what every class reaches with the boots of speed: 200 * 2.9 * 0.9 */

typedef struct
{
	float		pos[3];		/* where this leg ends */
	nav_linktype_t	type;		/* how to get there */
	float		speed;		/* a jump's or fall's horizontal speed; a walk's if it has to be slow, else 0 */
	int		press;		/* >= 0: touch or shoot this entity first, from where the leg before ended */
	int		mover;		/* >= 0: the entity (door, breakable, lift) passed or ridden */
	nav_linktype_t	enter;		/* teleport: how the teleporter is entered, at via; speed is that move's */
	float		via[3];
	int		boards;		/* the mover is a lift to step onto, once it is here */
} nav_leg_t;

/* builds the graph; 0 if it can't (it says why). Frees the one before. */
int	Nav_Build (const nav_host_t *host);
void	Nav_Free (void);
int	Nav_Ready (void);

/* a place by text: "x,y,z", "spawn", "spawn#3" (deathmatch starts, else the
 * others) or a class name of the map's entities, "wp_weapon2#2" */
int	Nav_FindPlace (const char *text, float *pos);

/* the legs from one position to another, at most max; their number, 0 = none
 * found. *seconds: the time it should take */
int	Nav_Route (const float *from, const float *to, nav_leg_t *legs, int max, float *seconds);

/* The same in steps, for who has many places to choose from. A point is a
 * number of the graph, good until the next Nav_Build. */
/* the nearest one that a walk joins to a position; leaving: from where a player
 * stands or swims, maybe on a lift. -1 = none */
int	Nav_Point (const float *pos, int leaving);
int	Nav_PointIn (const float *mins, const float *maxs);	/* one where a player touches that box; -1 = none */
/* the same for a box in the air: where to jump from, and the jump: a leg to
 * put behind a route to that point. Speed 0: straight up. haste: 0, or
 * NAV_HASTE_SPEED for a jump at that speed only */
int	Nav_LeapIn (const float *mins, const float *maxs, float haste, nav_leg_t *leap);
/* the seconds from one point to each of the others, < 0 = not reached */
void	Nav_Times (int from, const int *to, int num, float *seconds);
int	Nav_RoutePoints (int from, int to, nav_leg_t *legs, int max, float *seconds);
int	Nav_Straight (const float *from, const float *to);	/* can that be walked, at a run, without a door or anything to be careful of? */

typedef struct
{
	int	model;		/* *model of the map */
	int	shoot;		/* a button or trigger that wants a hit, not a touch */
	int	button;		/* else a trigger: standing in it is enough */
	float	mins[3], maxs[3];	/* where it is on the map */
	float	travel;		/* a door or lift: seconds to its other end */
} nav_entity_t;

/* what a leg's press or mover is */
void	Nav_Entity (int ent, nav_entity_t *out);

void	Nav_PrintSummary (void);
/* a route's legs, those of one kind in a row as one line */
void	Nav_PrintRoute (const nav_leg_t *legs, int num, float seconds);
/* every spawn to every spawn and item, and back; the number of problems */
int	Nav_Check (void);

/* nav_cmds.c: makes the running map's graph if there is none yet (0.4 to 2 s
 * on the deathmatch maps, up to 19 s on the largest others).
 * A number that changes with every graph, 0 = this map has none */
int	HL_NavGraph (void);

const char *Nav_LinkName (nav_linktype_t type);

#endif	/* HL_NAV_H */
