/* nav_gen.c -- finds the routes a bot can take through a map
 *
 * Story 11.3 (E11, a prototype). The maps have no navigation data, so the
 * graph is made from the map itself: starting at the spawn points, every
 * point tries to walk 32 units in 8 directions with the player's own box and
 * step height, and where that ends a new point is made. Where walking is
 * blocked or runs out of floor, a jump and a fall are simulated with the
 * game's numbers. In detail:
 *  - walk: 8 units at a time, straight or up a step (18 units), floor under
 *    it not steeper than the engine lets a player stand on (normal 0.7);
 *    beside a drop it is marked to be walked slowly, and costs more;
 *  - fall, jump: the engine's order (gravity, then the move) at 50 frames a
 *    second, which falls a little short of the game's 72; a jump also has to
 *    have room for a run-up. Both have to land in the same place 8 % slower
 *    and 6 units to either side, or they aren't kept;
 *  - swim: in water to the waist, straight in 8 directions, up and down;
 *    climb: CheckWaterJump's leap out (client.hc) at a ledge;
 *  - lava, slime, trigger_hurt, trigger_push and trigger_changelevel are
 *    never entered; a trigger_teleport links to its destination;
 *  - doors and breakables don't block: a link through one says which, and
 *    how it opens (touch, shot, or a button or trigger that has to be used
 *    first). A door that needs a puzzle piece stays shut;
 *  - lifts (func_plat, func_newplat, and func_door that moves a floor up or
 *    down) are solid where they rest; points on top at both ends are joined
 *    by a ride, boarded away from its rest only while its button holds it.
 * The route is a Dijkstra search by time over (point, last button used). It
 * remembers one button, so a route that needs two held at once, or the same
 * one again later on, isn't found.
 * Not looked at: crouching, trains, crushers, rotating doors' way of
 * swinging, monsters and other players in the way.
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include "nav.h"

#define MAX_NODES	32768
#define MAX_ENTS	2048
#define MAX_MOVERS	256
#define MAX_ACTS	64
#define MAX_PAIRS	8
#define HASH_SIZE	4096
#define MAX_KEY		64
#define MAX_BLOCKS	512
#define LIQUID_COLUMNS	128		/* 64 units each, wrapping around */

#define SPACING		32.0f
#define MERGE		20.0f		/* a point this near is the same */
#define STEP		18.0f		/* STEPSIZE, sv_phys.c */
#define SUBSTEP		8.0f
#define MARGIN		10.0f		/* to a drop beside the way */
#define TALL		56.0f
#define HALF		16.0f
#define WAIST		28.0f		/* SV_CheckWater's points */
#define EYES		50.0f		/* the player's view_ofs */
#define JUMP_SPEED	270.0f		/* PlayerJump, client.hc */
#define CLIMB_SPEED	225.0f		/* CheckWaterJump */
#define WALK_SPEED	200.0f
#define RUN_SPEED	320.0f		/* always run is 400 times the class's 0.9-1 */
#define CAREFUL_SPEED	100.0f		/* beside a drop */
#define SWIM_SPEED	140.0f		/* 0.7 of walking */
#define FRAME		0.02f
#define SHEET_FRAMES	6		/* to fall through a thin sheet of lava: it burns every 0.5 s */
#define FOREVER		1e9f

#define CONTENTS_EMPTY_	-1
#define CONTENTS_SOLID_	-2
#define CONTENTS_WATER_	-3
#define CONTENTS_SLIME_	-4
#define CONTENTS_LAVA_	-5

typedef struct
{
	char	classname[MAX_KEY], target[MAX_KEY], targetname[MAX_KEY], netname[MAX_KEY];
	float	origin[3], mins[3], maxs[3];	/* a brush entity's box at its map position */
	float	angle, speed, wait, lip, height, level, health;
	float	delay, t_width, t_length;
	int	flags, model;		/* model 0: a point entity */
	int	puzzle, has_angles;
	float	angles[3];
} ent_t;

typedef enum { MOVER_SOLID, MOVER_DOOR, MOVER_BREAK, MOVER_LIFT } moverkind_t;
typedef enum { OPEN_TOUCH, OPEN_SHOOT, OPEN_ACT, OPEN_NEVER } opens_t;

typedef struct
{
	moverkind_t	kind;
	int		ent, model;
	float		ofs[2][3];	/* the model's place at rest and at the other end */
	float		mins[3], maxs[3];	/* in the model's space */
	opens_t		opens;
	float		travel, back, wait;	/* seconds to the other end, back, and there; wait FOREVER: stays */
	int		group;		/* doors that touch open together */
	int		returns;	/* a lift goes back to its rest by itself */
	int		comes;		/* a lift that moves all the time */
	int		up;		/* the other end is the higher one */
	int		gives_way;	/* a door that opens under whoever steps on it */
} mover_t;

typedef struct
{
	int	ent;
	int	shoot;
	int	last;		/* the point nearest to what it opens */
} act_t;

typedef struct
{
	float	pos[3];
	int	wet;			/* water to the waist */
	int	ground;
	int	rest_on;		/* the lift, door or breakable under it at its rest, -1 = none */
	int	mover;			/* on this lift away from its rest, -1 = no */
	int	links, next_hash;
	int	expanded;
	int	acts;			/* list of buttons in reach */
} node_t;

typedef struct
{
	int		to, next;
	nav_linktype_t	type;
	nav_linktype_t	enter;		/* a teleporter: how, and where */
	float		via[3];
	float		speed, seconds;
	int		mover;
} link_t_;

typedef struct { int act, next; } actuse_t;

/* a door that is only held open for a while, and a trapdoor behind it: two
 * buttons, one after the other */
typedef struct { int first, then; } actpair_t;

#define ALL_OPEN	-2

/* the lift that isn't at its rest for a trace: -1 = all at rest */
typedef struct { int mover; } config_t;

typedef enum { END_BLOCKED, END_REACHED, END_LEDGE, END_TELEPORT, END_BAD } endkind_t;

typedef struct
{
	endkind_t	kind;
	float		pos[3];
	int		door;		/* mover passed, -1 = none */
	int		floor;		/* mover stood on, -1 = none */
	int		tele;		/* the entity */
	int		wet;
	int		passed;		/* nav.aim */
	float		seconds;
} move_t;

static struct
{
	nav_host_t	h;
	int		ready;
	ent_t		*ents;
	int		num_ents;
	mover_t		movers[MAX_MOVERS];
	int		num_movers;
	act_t		acts[MAX_ACTS];
	int		num_acts;
	actpair_t	pairs[MAX_PAIRS];
	int		num_pairs;
	unsigned char	opens[MAX_ACTS][MAX_MOVERS];
	float		delay[MAX_ACTS][MAX_MOVERS];	/* from the button to the mover starting */
	node_t		*nodes;
	int		num_nodes;
	link_t_		*links;
	int		num_links, max_links;
	actuse_t	*uses;
	int		num_uses, max_uses;
	int		hash[HASH_SIZE];
	float		blocks[MAX_BLOCKS][2][3];	/* mins, maxs of what else is solid */
	int		num_blocks;
	int		danger[MAX_ENTS], num_danger;	/* entities: volumes to stay out of */
	int		teleports[MAX_ENTS], num_teleports;
	unsigned char	liquid[LIQUID_COLUMNS][LIQUID_COLUMNS];	/* columns with a liquid in them */
	int		through;	/* a trapdoor that is open for the traces, -1 = none, or ALL_OPEN */
	const float	*aim;		/* Fly notes whether it passes this place, NULL = none */
	int		full;		/* ran out of points */
	int		ignored;	/* trains, crushers, pushes: not looked at */
} nav;


/* ==========================================================================
 * Small things
 * ========================================================================== */

static void Print (const char *fmt, ...)
{
	char	buf[1024];
	va_list	ap;

	va_start (ap, fmt);
	vsnprintf (buf, sizeof(buf), fmt, ap);
	va_end (ap);
	buf[sizeof(buf) - 1] = 0;
	nav.h.print (buf);
}

static void Copy (const float *a, float *b)
{
	b[0] = a[0];
	b[1] = a[1];
	b[2] = a[2];
}

static void Set (float *v, float x, float y, float z)
{
	v[0] = x;
	v[1] = y;
	v[2] = z;
}

static float Dist2D (const float *a, const float *b)
{
	return sqrtf ((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]));
}

static float Dist (const float *a, const float *b)
{
	float	d = Dist2D (a, b), z = a[2] - b[2];

	return sqrtf (d * d + z * z);
}

static int Is (const ent_t *e, const char *classname)
{
	return !strcmp (e->classname, classname);
}

static int Starts (const ent_t *e, const char *prefix)
{
	return !strncmp (e->classname, prefix, strlen (prefix));
}

/* does the player's box at p overlap a box, widened by reach? */
static int Overlaps (const float *p, const float *mins, const float *maxs, float reach)
{
	return p[0] + HALF + reach > mins[0] && p[0] - HALF - reach < maxs[0]
		&& p[1] + HALF + reach > mins[1] && p[1] - HALF - reach < maxs[1]
		&& p[2] + TALL + reach > mins[2] && p[2] - reach < maxs[2];
}

/* room for one more of an array; 0 if there is no memory */
static int Grow (void **array, int num, int *max, size_t size)
{
	void	*p;
	int	n;

	if (num < *max)
		return 1;
	n = *max ? *max * 2 : 4096;
	p = realloc (*array, n * size);
	if (!p)
		return 0;
	*array = p;
	*max = n;
	return 1;
}


/* ==========================================================================
 * The entities
 * ========================================================================== */

/* the next quoted string or brace; NULL at the end */
static const char *Token (const char *s, char *out, size_t size)
{
	size_t	n = 0;

	while (*s && *s != '"' && *s != '{' && *s != '}')
		s++;
	if (!*s)
		return NULL;
	if (*s != '"')
	{
		out[0] = *s;
		out[1] = 0;
		return s + 1;
	}
	for (s++; *s && *s != '"'; s++)
	{
		if (n + 1 < size)
			out[n++] = *s;
	}
	out[n] = 0;
	return *s ? s + 1 : s;
}

static void SetString (char *dst, const char *src)
{
	size_t	len = strlen (src);

	if (len >= MAX_KEY)
		len = MAX_KEY - 1;
	memcpy (dst, src, len);
	dst[len] = 0;
}

static void SetKey (ent_t *e, const char *key, const char *value)
{
	if (!strcmp (key, "classname")) SetString (e->classname, value);
	else if (!strcmp (key, "target")) SetString (e->target, value);
	else if (!strcmp (key, "targetname")) SetString (e->targetname, value);
	else if (!strcmp (key, "netname")) SetString (e->netname, value);
	else if (!strcmp (key, "delay")) e->delay = (float) atof (value);
	else if (!strcmp (key, "t_width")) e->t_width = (float) atof (value);
	else if (!strcmp (key, "t_length")) e->t_length = (float) atof (value);
	else if (!strcmp (key, "model") && value[0] == '*') e->model = atoi (value + 1);
	else if (!strcmp (key, "origin")) sscanf (value, "%f %f %f", &e->origin[0], &e->origin[1], &e->origin[2]);
	else if (!strcmp (key, "angles"))
	{
		sscanf (value, "%f %f %f", &e->angles[0], &e->angles[1], &e->angles[2]);
		e->has_angles = 1;
	}
	else if (!strcmp (key, "angle")) e->angle = (float) atof (value);
	else if (!strcmp (key, "speed")) e->speed = (float) atof (value);
	else if (!strcmp (key, "wait")) e->wait = (float) atof (value);
	else if (!strcmp (key, "lip")) e->lip = (float) atof (value);
	else if (!strcmp (key, "height")) e->height = (float) atof (value);
	else if (!strcmp (key, "level")) e->level = (float) atof (value);
	else if (!strcmp (key, "health")) e->health = (float) atof (value);
	else if (!strcmp (key, "spawnflags")) e->flags = atoi (value);
	else if (!strncmp (key, "puzzle_piece_", 13) && value[0]) e->puzzle = 1;
}

static int ReadEntities (void)
{
	const char	*s = nav.h.entities;
	char		key[MAX_KEY], value[1024];
	ent_t		*e = NULL;
	int		i;

	nav.ents = (ent_t *) calloc (MAX_ENTS, sizeof(ent_t));
	if (!nav.ents)
		return 0;
	while (s && (s = Token (s, key, sizeof(key))) != NULL)
	{
		if (key[0] == '{' && !key[1])
		{
			if (nav.num_ents == MAX_ENTS)
			{
				Print ("nav: more than %d entities, the rest left out\n", MAX_ENTS);
				break;
			}
			e = &nav.ents[nav.num_ents];
			memset (e, 0, sizeof(*e));
		}
		else if (key[0] == '}' && !key[1])
		{
			if (e && !(e->flags & nav.h.skip_flags) && e->model < nav.h.num_models && e->model >= 0)
			{
				if (e->model)
				{
					nav.h.bounds (e->model, e->mins, e->maxs);
					for (i = 0; i < 3; i++)
					{
						e->mins[i] += e->origin[i];
						e->maxs[i] += e->origin[i];
					}
				}
				nav.num_ents++;
			}
			e = NULL;
		}
		else
		{
			s = Token (s, value, sizeof(value));
			if (s && e)
				SetKey (e, key, value);
		}
	}
	return 1;
}

/* SetMovedir, subs.hc */
static void MoveDir (const ent_t *e, float *dir)
{
	float	yaw = e->has_angles ? e->angles[1] : e->angle;
	float	pitch = e->has_angles ? e->angles[0] : 0;
	const float	rad = 3.14159265f / 180.0f;

	if (!pitch && yaw == -1)
		Set (dir, 0, 0, 1);
	else if (!pitch && yaw == -2)
		Set (dir, 0, 0, -1);
	else
		Set (dir, cosf (yaw * rad) * cosf (pitch * rad), sinf (yaw * rad) * cosf (pitch * rad), -sinf (pitch * rad));
}


/* ==========================================================================
 * Traces and the world's volumes
 * ========================================================================== */

/* one mover's model, at rest (0) or at its other end (1) */
static void TraceMover (const mover_t *m, int state, const float *a, const float *b, nav_trace_t *tr)
{
	float	p[3], q[3];
	int	i;

	tr->fraction = 1;
	tr->startsolid = 0;
	Copy (b, tr->endpos);
	for (i = 0; i < 3; i++)
	{
		float	lo = (i == 2) ? TALL : HALF, hi = (i == 2) ? 0 : HALF;

		p[i] = a[i] - m->ofs[state][i];
		q[i] = b[i] - m->ofs[state][i];
		if ((p[i] + lo < m->mins[i] - 2 && q[i] + lo < m->mins[i] - 2) || (p[i] - hi > m->maxs[i] + 2 && q[i] - hi > m->maxs[i] + 2))
			return;
	}
	nav.h.trace (m->model, p, q, tr);
	for (i = 0; i < 3; i++)
		tr->endpos[i] += m->ofs[state][i];
}

/* the player's box from a to b against a box, as SV_HullForBox's planes */
static void TraceBlock (const float *mins, const float *maxs, const float *a, const float *b, nav_trace_t *tr)
{
	float	enter = -1, leave = 1, side = 0;
	int	i, axis = -1;

	tr->fraction = 1;
	tr->startsolid = 0;
	Copy (b, tr->endpos);
	for (i = 0; i < 3; i++)
	{
		float	lo = mins[i] - (i == 2 ? TALL : HALF), hi = maxs[i] + (i == 2 ? 0 : HALF), d = b[i] - a[i];
		float	near_side, far_side;

		if (fabsf (d) < 0.0001f)
		{
			if (a[i] <= lo || a[i] >= hi)
				return;
			continue;
		}
		near_side = ((d > 0 ? lo : hi) - a[i]) / d;
		far_side = ((d > 0 ? hi : lo) - a[i]) / d;
		if (near_side > enter)
		{
			enter = near_side;
			axis = i;
			side = d > 0 ? -1.0f : 1.0f;
		}
		if (far_side < leave)
			leave = far_side;
	}
	if (enter >= leave || leave <= 0)
		return;
	if (axis < 0 || enter < 0)
	{
		tr->startsolid = 1;
		return;
	}
	/* stop a little before it, as the engine's DIST_EPSILON */
	enter -= 0.03125f / fabsf (b[axis] - a[axis]);
	tr->fraction = enter > 0 ? enter : 0;
	Set (tr->normal, 0, 0, 0);
	tr->normal[axis] = side;
	for (i = 0; i < 3; i++)
		tr->endpos[i] = a[i] + (b[i] - a[i]) * tr->fraction;
}

/* the player's box from a to b; *hit: the mover it stopped at, -1 = the world */
static void Trace (const config_t *cfg, const float *a, const float *b, nav_trace_t *tr, int *hit)
{
	nav_trace_t	t;
	int		i, solid = 0;

	nav.h.trace (0, a, b, tr);
	*hit = -1;
	solid = tr->startsolid;
	for (i = 0; i < nav.num_movers; i++)
	{
		const mover_t	*m = &nav.movers[i];

		if (m->kind == MOVER_DOOR || m->kind == MOVER_BREAK)
		{	/* never in the way, a link names it; but shut it is a floor:
			 * a trapdoor. Not in water, which has none */
			if (a[2] <= b[2] || m->gives_way || nav.through == ALL_OPEN || (nav.through >= 0 && m->group == nav.movers[nav.through].group))
				continue;
			TraceMover (m, 0, a, b, &t);
			if (!t.startsolid && t.fraction < tr->fraction && t.normal[2] > 0.7f)
			{
				*tr = t;
				*hit = i;
			}
			continue;
		}
		TraceMover (m, i == cfg->mover, a, b, &t);
		solid |= t.startsolid;
		if (t.fraction < tr->fraction)
		{
			*tr = t;
			*hit = i;
		}
	}
	for (i = 0; i < nav.num_blocks; i++)
	{
		TraceBlock (nav.blocks[i][0], nav.blocks[i][1], a, b, &t);
		solid |= t.startsolid;
		if (t.fraction < tr->fraction)
		{
			*tr = t;
			*hit = -1;
		}
	}
	tr->startsolid = solid;
}

/* the door or breakable between a and b, when shut; -1 = none */
static int DoorBetween (const float *a, const float *b)
{
	nav_trace_t	t;
	int		i;

	for (i = 0; i < nav.num_movers; i++)
	{
		if (nav.movers[i].kind != MOVER_DOOR && nav.movers[i].kind != MOVER_BREAK)
			continue;
		TraceMover (&nav.movers[i], 0, a, b, &t);
		if (t.fraction < 1 || t.startsolid)
			return i;
	}
	return -1;
}

static int InSolid (const config_t *cfg, const float *p)
{
	nav_trace_t	t;
	int		hit;

	Trace (cfg, p, p, &t, &hit);
	return t.startsolid;
}

/* the liquid there; CONTENTS_EMPTY (or solid) without one. Walking the BSP is
 * most of the work, so not where the map has no liquid */
static int ContentsAt (const float *p, float up)
{
	float	q[3];

	if (!nav.liquid[(int) floorf (p[0] / 64) & (LIQUID_COLUMNS - 1)][(int) floorf (p[1] / 64) & (LIQUID_COLUMNS - 1)])
		return CONTENTS_EMPTY_;
	Set (q, p[0], p[1], p[2] + up);
	return nav.h.contents (q);
}

static int SolidAt (const float *p, float up)
{
	float	q[3];

	Set (q, p[0], p[1], p[2] + up);
	return nav.h.contents (q) == CONTENTS_SOLID_;
}

static void FindVolumes (void)
{
	int	i;

	for (i = 0; i < nav.num_ents; i++)
	{
		const ent_t	*e = &nav.ents[i];

		if (!e->model)
			continue;
		if (Is (e, "trigger_hurt") || Is (e, "trigger_push") || Is (e, "trigger_changelevel"))
			nav.danger[nav.num_danger++] = i;
		/* one with a targetname works only when fired; 4, 8: switched off */
		else if (Is (e, "trigger_teleport") && !e->targetname[0] && !(e->flags & 12))
			nav.teleports[nav.num_teleports++] = i;
	}
}

static void FindLiquids (void)
{
	float	mins[3], maxs[3];
	int	i, x, y, r;

	for (i = 0; (r = nav.h.leaf (i, mins, maxs)) != 0; i++)
	{
		if (r < 0)
			continue;
		for (x = (int) floorf (mins[0] / 64) - 1; x <= (int) floorf (maxs[0] / 64) + 1; x++)
		{
			for (y = (int) floorf (mins[1] / 64) - 1; y <= (int) floorf (maxs[1] / 64) + 1; y++)
				nav.liquid[x & (LIQUID_COLUMNS - 1)][y & (LIQUID_COLUMNS - 1)] = 1;
		}
	}
}

static int Wet (const float *p)
{
	return ContentsAt (p, WAIST) == CONTENTS_WATER_;
}

/* burning liquids and the volumes a bot must stay out of; feet and waist:
 * the contents there */
static int DeadlyIn (const float *p, int feet, int waist)
{
	int	i;

	if (feet == CONTENTS_SLIME_ || feet == CONTENTS_LAVA_ || waist == CONTENTS_SLIME_ || waist == CONTENTS_LAVA_)
		return 1;
	for (i = 0; i < nav.num_danger; i++)
	{
		if (Overlaps (p, nav.ents[nav.danger[i]].mins, nav.ents[nav.danger[i]].maxs, 0))
			return 1;
	}
	return 0;
}

static int Deadly (const float *p)
{
	return DeadlyIn (p, ContentsAt (p, 1), ContentsAt (p, WAIST));
}

/* the teleporter the player touches there, -1 = none */
static int TeleportAt (const float *p)
{
	int	i;

	for (i = 0; i < nav.num_teleports; i++)
	{
		if (Overlaps (p, nav.ents[nav.teleports[i]].mins, nav.ents[nav.teleports[i]].maxs, 0))
			return nav.teleports[i];
	}
	return -1;
}

static int FindTarget (const char *name, const char *classname)
{
	int	i;

	for (i = 0; name[0] && i < nav.num_ents; i++)
	{
		if (!strcmp (nav.ents[i].targetname, name) && (!classname || Is (&nav.ents[i], classname)))
			return i;
	}
	return -1;
}

/* down to the floor; 0 if there is none within depth */
static int DropToFloor (const config_t *cfg, const float *p, float depth, float *out, int *floor)
{
	nav_trace_t	t;
	float		q[3];

	Set (q, p[0], p[1], p[2] - depth);
	Trace (cfg, p, q, &t, floor);
	if (t.startsolid || t.fraction == 1 || t.normal[2] <= 0.7f)
		return 0;
	Copy (t.endpos, out);
	return 1;
}

/* the floor under a spawn point or another place, however high it is. With a
 * low ceiling the box may start a little in it; the game's players come down
 * there all the same */
static int FloorUnder (const config_t *cfg, const float *pos, float *out)
{
	float	p[3];
	int	floor, i;

	for (i = 0; i <= 4; i++)
	{
		Set (p, pos[0], pos[1], pos[2] - i);
		if (DropToFloor (cfg, p, 4096, out, &floor))
			return 1;
	}
	return 0;
}


/* ==========================================================================
 * Moves
 * ========================================================================== */

/* doors on the way: one group of them is fine, two different ones are two
 * links' business */
static int PassDoor (move_t *m, const float *a, const float *b)
{
	int	d = DoorBetween (a, b);

	if (d < 0)
		return 1;
	if (m->door >= 0 && nav.movers[m->door].group != nav.movers[d].group)
		return 0;
	if (m->door < 0)
		m->door = d;
	return 1;
}

static void StartMove (move_t *m, const float *from)
{
	memset (m, 0, sizeof(*m));
	m->door = m->floor = m->tele = -1;
	Copy (from, m->pos);
}

/* is the mover a floor that goes away when it opens? */
static int Trapdoor (int mover)
{
	return mover >= 0 && (nav.movers[mover].kind == MOVER_DOOR || nav.movers[mover].kind == MOVER_BREAK) && nav.movers[mover].opens != OPEN_NEVER;
}

/* walking from a point toward another, at most to it. END_LEDGE: pos is the
 * first place without a floor */
static void Walk (const config_t *cfg, const float *from, const float *to, move_t *m)
{
	float		dir[3], up[3], next[3], down[3], best[3], left;
	nav_trace_t	t;
	int		hit;

	StartMove (m, from);
	left = Dist2D (from, to);
	if (left < 0.01f)
	{
		m->kind = END_REACHED;
		return;
	}
	Set (dir, (to[0] - from[0]) / left, (to[1] - from[1]) / left, 0);
	m->seconds = left / RUN_SPEED;
	while (left > 0.01f)
	{
		float	d = left < SUBSTEP ? left : SUBSTEP;

		Set (next, m->pos[0] + dir[0] * d, m->pos[1] + dir[1] * d, m->pos[2]);
		Trace (cfg, m->pos, next, &t, &hit);
		if (t.startsolid)
			return;
		if (t.fraction == 1)
			Copy (next, best);
		else
		{	/* up a step */
			Set (up, m->pos[0], m->pos[1], m->pos[2] + STEP);
			Trace (cfg, m->pos, up, &t, &hit);
			Copy (t.endpos, up);
			Set (next, up[0] + dir[0] * d, up[1] + dir[1] * d, up[2]);
			Trace (cfg, up, next, &t, &hit);
			if (t.startsolid || t.fraction < 1)
				return;
			Copy (next, best);
		}
		if (DoorBetween (m->pos, best) >= 0)
		{	/* up onto a raised trapdoor or a low crate? */
			Set (up, m->pos[0], m->pos[1], m->pos[2] + STEP);
			Trace (cfg, m->pos, up, &t, &hit);
			if (t.fraction == 1)
			{
				Set (next, up[0] + dir[0] * d, up[1] + dir[1] * d, up[2]);
				Trace (cfg, up, next, &t, &hit);
				if (t.fraction == 1 && DropToFloor (cfg, next, STEP, down, &hit) && Trapdoor (hit) && !Deadly (down))
				{
					Copy (down, m->pos);
					m->floor = hit;
					left -= d;
					continue;
				}
			}
		}
		if (!PassDoor (m, m->pos, best))
			return;
		if (!DropToFloor (cfg, best, best[2] - m->pos[2] + STEP, down, &hit))
		{
			Set (down, best[0], best[1], best[2] - (best[2] - m->pos[2] + STEP));
			Trace (cfg, best, down, &t, &hit);
			if (t.fraction < 1)
				return;		/* too steep */
			Set (m->pos, best[0], best[1], best[2]);
			m->kind = END_LEDGE;
			return;
		}
		if (Deadly (down))
		{
			m->kind = END_BAD;
			return;
		}
		Copy (down, m->pos);
		m->floor = hit;
		left -= d;
		m->tele = TeleportAt (m->pos);
		if (m->tele >= 0)
		{
			m->kind = END_TELEPORT;
			return;
		}
	}
	m->wet = Wet (m->pos);
	m->kind = END_REACHED;
}

/* does the player's box at p take an item that hangs there, with something to spare? */
static int Passes (const float *p, const float *item)
{
	return fabsf (p[0] - item[0]) <= HALF + 4 && fabsf (p[1] - item[1]) <= HALF + 4
		&& p[2] + TALL >= item[2] + 6 && p[2] <= item[2] - 6;
}

/* through the air, or out of the water (climb) */
static void Fly (const config_t *cfg, const float *from, const float *dir, float speed, float rise, int climb, move_t *m)
{
	float		vel[3], next[3];
	nav_trace_t	t;
	int		hit, i, feet, waist, burnt = 0;

	StartMove (m, from);
	feet = ContentsAt (from, 1);
	Set (vel, dir[0] * speed, dir[1] * speed, rise);
	for (i = 0; i < 200; i++)
	{
		m->seconds += FRAME;
		if (climb && feet <= CONTENTS_WATER_)
			;	/* FL_WATERJUMP: no gravity until out of the water */
		else
		{
			climb = 0;
			vel[2] -= nav.h.gravity * FRAME;
		}
		Set (next, m->pos[0] + vel[0] * FRAME, m->pos[1] + vel[1] * FRAME, m->pos[2] + vel[2] * FRAME);
		Trace (cfg, m->pos, next, &t, &hit);
		if (t.startsolid)
			return;
		if (!PassDoor (m, m->pos, t.endpos))
			return;
		Copy (t.endpos, m->pos);
		feet = ContentsAt (m->pos, 1);
		/* nothing at the feet: nothing above them either (a liquid's
		 * surface is up) */
		waist = feet <= CONTENTS_WATER_ ? ContentsAt (m->pos, WAIST) : feet;
		if ((feet == CONTENTS_LAVA_ || feet == CONTENTS_SLIME_) && waist != CONTENTS_LAVA_ && waist != CONTENTS_SLIME_ && vel[2] < 0 && t.fraction == 1 && ++burnt <= SHEET_FRAMES)
			feet = waist = CONTENTS_EMPTY_;	/* maybe only a sheet with a room below it: that burns once */
		if (DeadlyIn (m->pos, feet, waist))
		{
			m->kind = END_BAD;
			return;
		}
		if (nav.aim && Passes (m->pos, nav.aim))
			m->passed = 1;
		m->tele = TeleportAt (m->pos);
		if (m->tele >= 0)
		{
			m->kind = END_TELEPORT;
			return;
		}
		if (t.fraction < 1)
		{
			float	into = vel[0] * t.normal[0] + vel[1] * t.normal[1] + vel[2] * t.normal[2];

			if (t.normal[2] > 0.7f)
			{
				m->floor = hit;
				m->wet = Wet (m->pos);
				if (burnt)
					m->seconds += 3;	/* not without a reason */
				m->kind = END_REACHED;
				return;
			}
			if (climb && fabsf (t.normal[2]) < 0.1f)	/* pressed on against the wall */
			{
				Set (next, m->pos[0], m->pos[1], m->pos[2] + vel[2] * FRAME);
				Trace (cfg, m->pos, next, &t, &hit);
				if (t.fraction < 1)
					return;
				Copy (next, m->pos);
				continue;
			}
			if (fabsf (t.normal[2]) < 0.1f && rise == CLIMB_SPEED)
			{	/* against the ledge still, with the leap's push */
				Set (next, m->pos[0], m->pos[1], m->pos[2] + vel[2] * FRAME);
				Trace (cfg, m->pos, next, &t, &hit);
				Copy (t.endpos, m->pos);
				continue;
			}
			vel[0] -= into * t.normal[0];
			vel[1] -= into * t.normal[1];
			vel[2] -= into * t.normal[2];
		}
		if (!climb && vel[2] < 0 && waist == CONTENTS_WATER_)
		{
			m->wet = 1;
			m->kind = END_REACHED;
			return;
		}
	}
}

/* straight through water; ends where the waist would leave it */
static void Swim (const config_t *cfg, const float *from, const float *to, move_t *m)
{
	nav_trace_t	t;
	float		mid[3], next[3];
	int		hit, i, steps;

	StartMove (m, from);
	i = nav.through;
	nav.through = ALL_OPEN;
	Trace (cfg, from, to, &t, &hit);
	nav.through = i;
	if (t.startsolid)
		return;
	steps = (int) (Dist (from, t.endpos) / 4.0f) + 1;
	for (i = 1; i <= steps; i++)
	{
		float	f = (float) i / steps;

		Set (mid, from[0] + (t.endpos[0] - from[0]) * f, from[1] + (t.endpos[1] - from[1]) * f, from[2] + (t.endpos[2] - from[2]) * f);
		if (!Wet (mid))
			break;
		if (Deadly (mid))
		{
			m->kind = END_BAD;
			return;
		}
		Copy (m->pos, next);
		if (!PassDoor (m, next, mid))
			return;
		Copy (mid, m->pos);
		m->tele = TeleportAt (m->pos);
		if (m->tele >= 0)
		{
			m->kind = END_TELEPORT;
			break;
		}
	}
	m->wet = 1;
	m->seconds = Dist (from, m->pos) / SWIM_SPEED;
	if (m->kind != END_TELEPORT)
		m->kind = Dist (m->pos, to) < 0.5f ? END_REACHED : END_BLOCKED;
}


/* ==========================================================================
 * Points and links
 * ========================================================================== */

static int HashOf (float x, float y)
{
	int	a = (int) floorf (x / 32.0f), b = (int) floorf (y / 32.0f);

	return (int) (((unsigned) a * 73856093u ^ (unsigned) b * 19349663u) % HASH_SIZE);
}

/* the nearest point within reach (sideways) and high, of the same kind */
static int FindNode (const float *p, int mover, int wet, float reach, float high)
{
	int	x, y, i, best = -1, r = (int) ceilf (reach / 32.0f), seen[81], num = 0, k;
	float	best_dist = 1e9f;

	for (x = -r; x <= r; x++)
	{
		for (y = -r; y <= r; y++)
		{
			int	h = HashOf (p[0] + x * 32.0f, p[1] + y * 32.0f);

			for (k = 0; k < num && seen[k] != h; k++)
				;
			if (k < num)
				continue;
			if (num < 81)
				seen[num++] = h;
			for (i = nav.hash[h]; i >= 0; i = nav.nodes[i].next_hash)
			{
				const node_t	*n = &nav.nodes[i];
				float		d;

				if (n->mover != mover || (wet >= 0 && n->wet != wet) || fabsf (n->pos[2] - p[2]) > high)
					continue;
				if (Dist2D (n->pos, p) > reach)
					continue;
				d = Dist (n->pos, p);
				if (d < best_dist)
				{
					best_dist = d;
					best = i;
				}
			}
		}
	}
	return best;
}

static int AddNode (const float *p, int mover)
{
	config_t	cfg;
	node_t		*n;
	float		down[3];
	int		h, floor;

	if (nav.num_nodes == MAX_NODES)
	{
		nav.full = 1;
		return -1;
	}
	n = &nav.nodes[nav.num_nodes];
	memset (n, 0, sizeof(*n));
	Copy (p, n->pos);
	n->mover = mover;
	n->wet = Wet (p);
	cfg.mover = mover;
	n->ground = DropToFloor (&cfg, p, 2, down, &floor);
	n->rest_on = n->ground && mover < 0 && floor >= 0 && nav.movers[floor].kind != MOVER_SOLID ? floor : -1;
	n->links = n->acts = -1;
	h = HashOf (p[0], p[1]);
	n->next_hash = nav.hash[h];
	nav.hash[h] = nav.num_nodes;
	return nav.num_nodes++;
}

static int AddLink (int from, int to, nav_linktype_t type, float speed, float seconds, int mover)
{
	link_t_	*l;
	int	i;

	if (from < 0 || to < 0 || from == to)
		return 0;
	for (i = nav.nodes[from].links; i >= 0; i = nav.links[i].next)
	{
		l = &nav.links[i];
		if (l->to == to && l->mover == mover && (l->type == type || l->seconds <= seconds))
			return 0;
	}
	if (!Grow ((void **) &nav.links, nav.num_links, &nav.max_links, sizeof(link_t_)))
	{
		nav.full = 1;
		return 0;
	}
	l = &nav.links[nav.num_links];
	l->to = to;
	l->type = type;
	l->speed = speed;
	l->seconds = seconds;
	l->mover = mover;
	l->enter = type;
	Set (l->via, 0, 0, 0);
	l->next = nav.nodes[from].links;
	nav.nodes[from].links = nav.num_links++;
	return 1;
}

/* the point for a move's end: one near it that can be walked (or swum) to
 * from there, else a new one */
static int NodeAt (const config_t *cfg, const move_t *m)
{
	config_t	rest;
	move_t		w;
	int		n, mover = -1;

	rest.mover = -1;
	if (cfg->mover >= 0 && m->floor == cfg->mover)
		mover = cfg->mover;
	else if (cfg->mover >= 0 && InSolid (&rest, m->pos))
		return -1;		/* where the lift comes back to */
	n = FindNode (m->pos, mover, m->wet, MERGE, m->wet ? 16.0f : STEP);
	if (n >= 0)
	{
		if (Dist (nav.nodes[n].pos, m->pos) < 1)
			return n;
		if (m->wet)
			Swim (cfg, m->pos, nav.nodes[n].pos, &w);
		else
			Walk (cfg, m->pos, nav.nodes[n].pos, &w);
		if (w.kind == END_REACHED && w.door < 0 && fabsf (w.pos[2] - nav.nodes[n].pos[2]) < 2)
			return n;
		if (Dist (nav.nodes[n].pos, m->pos) < 6)
			return -1;		/* no crowds in tight corners */
	}
	return AddNode (m->pos, mover);
}

static int IsItem (const ent_t *e);

/* does a player's box at p take a hanging item? */
static int HangingAt (const float *p)
{
	int	i;

	for (i = 0; i < nav.num_ents; i++)
	{
		float	at[3];

		if (!(nav.ents[i].flags & 1) || !IsItem (&nav.ents[i]))
			continue;
		Set (at, nav.ents[i].origin[0], nav.ents[i].origin[1], nav.ents[i].origin[2] + 6);
		if (Passes (p, at))
			return 1;
	}
	return 0;
}

/* where a teleporter puts the player, as a point; -1 = nowhere to stand */
static int TeleportNode (int tele)
{
	config_t	rest;
	move_t		m;
	float		p[3];
	int		dest = FindTarget (nav.ents[tele].target, NULL), floor, n, to;

	if (dest < 0)
		return -1;
	rest.mover = -1;
	Set (p, nav.ents[dest].origin[0], nav.ents[dest].origin[1], nav.ents[dest].origin[2]);
	if (Is (&nav.ents[dest], "info_teleport_destination"))
		p[2] += 27;		/* triggers.hc */
	if ((nav.ents[dest].flags & 1) && !Wet (p) && HangingAt (p))
	{	/* past an item in the air: a point of its own there, and down from it */
		n = FindNode (p, -1, 0, 1, 1);
		if (n >= 0)
			return n;
		if (DropToFloor (&rest, p, 4096, m.pos, &floor) && !Deadly (m.pos))
		{
			StartMove (&m, p);
			DropToFloor (&rest, p, 4096, m.pos, &floor);
			m.kind = END_REACHED;
			to = NodeAt (&rest, &m);
			n = (to >= 0) ? AddNode (p, -1) : -1;
			if (n >= 0)
			{
				nav.nodes[n].ground = 0;
				nav.nodes[n].expanded = 1;
				AddLink (n, to, NAV_FALL, 0, 1, -1);
				return n;
			}
		}
	}
	StartMove (&m, p);
	if (Wet (p))
		m.wet = 1;
	else if (nav.ents[dest].flags & 1)
	{	/* NO_THROW */
		if (!DropToFloor (&rest, p, 4096, m.pos, &floor) || Deadly (m.pos))
			return -1;
		m.kind = END_REACHED;
	}
	else
	{	/* pushed out the way it faces */
		float	yaw = (nav.ents[dest].has_angles ? nav.ents[dest].angles[1] : nav.ents[dest].angle) * 3.14159265f / 180.0f;
		float	dir[3];

		Set (dir, cosf (yaw), sinf (yaw), 0);
		Fly (&rest, p, dir, 300, 0, 0, &m);
		if (m.kind != END_REACHED)
			return -1;
	}
	return NodeAt (&rest, &m);
}

static int Narrow (const config_t *cfg, const float *from, const float *to);

/* a link for what a move did */
static int LinkMove (int from, const config_t *cfg, const move_t *m, nav_linktype_t type, float speed)
{
	int	to;

	if (m->kind == END_TELEPORT)
	{
		to = TeleportNode (m->tele);
		if (AddLink (from, to, NAV_TELEPORT, speed, m->seconds + 0.8f, m->door))
		{
			nav.links[nav.num_links - 1].enter = type;
			Copy (m->pos, nav.links[nav.num_links - 1].via);
		}
		return to;
	}
	if (m->kind != END_REACHED && m->kind != END_BLOCKED)
		return -1;
	to = NodeAt (cfg, m);
	if (type == NAV_WALK && to >= 0)
	{	/* the straight way to the point, which may lie beside where the walk ended */
		float	start[3], end[3], seconds;
		move_t	w;

		Copy (nav.nodes[from].pos, start);
		Copy (nav.nodes[to].pos, end);
		Walk (cfg, start, end, &w);
		if (w.kind != END_REACHED || fabsf (w.pos[2] - end[2]) > 2)
			return to;
		seconds = w.seconds;
		speed = 0;
		if (Narrow (cfg, start, end))
		{
			speed = CAREFUL_SPEED;
			seconds = seconds * RUN_SPEED / CAREFUL_SPEED + 0.5f;
		}
		AddLink (from, to, type, speed, seconds, w.door);
		return to;
	}
	AddLink (from, to, type, speed, m->seconds, m->door);
	return to;
}

/* is there floor under the middle, not just under a corner of the box? */
static int Supported (const move_t *m)
{
	int	i;

	if (m->wet || m->floor >= 0)
		return 1;
	for (i = 1; i <= (int) STEP; i += 4)
	{
		if (SolidAt (m->pos, (float) -i))
			return 1;
	}
	return 0;
}

/* a walk with a drop close by its side or right behind its end */
static int Narrow (const config_t *cfg, const float *from, const float *to)
{
	float	d = Dist2D (from, to), side[2], a[3], b[3];
	move_t	m;
	int	i;

	if (d < 1)
		return 0;
	side[0] = -(to[1] - from[1]) / d;
	side[1] = (to[0] - from[0]) / d;
	Set (b, to[0] + side[1] * HALF, to[1] - side[0] * HALF, to[2]);
	Walk (cfg, to, b, &m);
	if (m.kind == END_LEDGE || m.kind == END_BAD)
		return 1;
	for (i = -1; i <= 1; i += 2)
	{
		Set (a, from[0] + side[0] * i * MARGIN, from[1] + side[1] * i * MARGIN, from[2]);
		Set (b, to[0] + side[0] * i * MARGIN, to[1] + side[1] * i * MARGIN, to[2]);
		/* onto the line beside it: a wall there is fine, no floor isn't */
		Walk (cfg, from, a, &m);
		if (m.kind == END_REACHED)
			Walk (cfg, a, b, &m);
		if (m.kind == END_LEDGE || m.kind == END_BAD)
			return 1;
	}
	return 0;
}

/* does a jump or a fall aimed from one place at another land there, also a
 * little slower and a little to the side? tele: into that teleporter, -1 =
 * on the floor */
static int LandsAt (const config_t *cfg, const float *from, const float *to, nav_linktype_t type, float speed, int tele)
{
	static const float	tries[4][2] = { {1, 0}, {0.92f, 0}, {1, 6}, {1, -6} };
	float	d = Dist2D (from, to), dir[3], start[3], ahead[3];
	move_t	m;
	int	i;

	if (d < 1)
		return 0;
	Set (dir, (to[0] - from[0]) / d, (to[1] - from[1]) / d, 0);
	for (i = 0; i < 4; i++)
	{
		Set (start, from[0] - dir[1] * tries[i][1], from[1] + dir[0] * tries[i][1], from[2]);
		if (type == NAV_FALL)
		{
			Set (ahead, start[0] + dir[0] * SPACING * 1.5f, start[1] + dir[1] * SPACING * 1.5f, start[2]);
			Walk (cfg, start, ahead, &m);
			if (m.kind != END_LEDGE)
				return 0;
			Copy (m.pos, start);
		}
		Fly (cfg, start, dir, speed * tries[i][0], type == NAV_JUMP ? JUMP_SPEED : 0, 0, &m);
		if (tele >= 0)
		{
			if (m.kind != END_TELEPORT || m.tele != tele)
				return 0;
			continue;
		}
		if (m.kind != END_REACHED || Dist2D (m.pos, to) > 32 || fabsf (m.pos[2] - to[2]) > STEP || !Supported (&m))
			return 0;
	}
	return 1;
}

/* the link for a jump or a fall that ended somewhere */
static void LinkAir (int from, const config_t *cfg, const move_t *m, nav_linktype_t type, float speed)
{
	float	start[3];
	int	to;

	Copy (nav.nodes[from].pos, start);
	if (m->kind == END_TELEPORT)
	{
		if (LandsAt (cfg, start, m->pos, type, speed, m->tele))
			LinkMove (from, cfg, m, type, speed);
		return;
	}
	if (m->kind != END_REACHED || !LandsAt (cfg, start, m->pos, type, speed, -1))
		return;
	to = NodeAt (cfg, m);
	/* the route aims at the point, which may lie beside where this landed */
	if (to >= 0 && (Dist (nav.nodes[to].pos, m->pos) < 1 || LandsAt (cfg, start, nav.nodes[to].pos, type, speed, -1)))
		AddLink (from, to, type, speed, m->seconds, m->door);
}

static void TryJump (int from, const config_t *cfg, const float *dir, float speed)
{
	float	start[3], back[3];
	move_t	m;

	Copy (nav.nodes[from].pos, start);
	/* in the air a player hardly speeds up (SV_AirAccelerate): room to run
	 * up to the speed behind the point */
	Set (back, start[0] - dir[0] * NAV_RUNUP (speed), start[1] - dir[1] * NAV_RUNUP (speed), start[2]);
	Walk (cfg, start, back, &m);
	if (m.kind != END_REACHED || m.door >= 0)
		return;
	Fly (cfg, start, dir, speed, JUMP_SPEED, 0, &m);
	if (m.kind != END_REACHED && m.kind != END_TELEPORT)
		return;
	if (Dist2D (m.pos, start) < 12)
		return;
	/* walking is safer than jumping, and a door has to be open by then */
	m.seconds += m.door >= 0 ? 1.5f : 0.5f;
	LinkAir (from, cfg, &m, NAV_JUMP, speed);
}

/* CheckWaterJump: a wall at the waist, nothing at the eyes */
static void TryClimb (int from, const config_t *cfg, const float *dir)
{
	float		p[3], q[3], push[3];
	nav_trace_t	t;
	move_t		m;
	int		hit, i;

	for (i = 0; i < 6; i++)
	{
		Copy (nav.nodes[from].pos, p);
		p[2] -= i * 4;
		if (ContentsAt (p, EYES) == CONTENTS_WATER_ || InSolid (cfg, p))
			return;
		Set (q, p[0] + dir[0] * 24, p[1] + dir[1] * 24, p[2]);
		if (!SolidAt (q, 36) || SolidAt (q, EYES))
			continue;
		Trace (cfg, p, q, &t, &hit);
		if (t.fraction == 1 || fabsf (t.normal[2]) > 0.1f)
			continue;
		Set (push, -t.normal[0], -t.normal[1], 0);
		Fly (cfg, p, push, 50, CLIMB_SPEED, 1, &m);
		if (m.kind == END_REACHED && !m.wet)
		{
			m.seconds += 0.3f;
			LinkMove (from, cfg, &m, NAV_CLIMB, 50);
			return;
		}
	}
}

/* off the edge a walk came to */
static void FallOff (int from, const config_t *cfg, const float *dir, const move_t *walk, int door)
{
	move_t	f;

	Fly (cfg, walk->pos, dir, WALK_SPEED, 0, 0, &f);
	if (f.door < 0)
		f.door = door;
	f.seconds += Dist2D (nav.nodes[from].pos, walk->pos) / WALK_SPEED + 0.2f;
	LinkAir (from, cfg, &f, NAV_FALL, WALK_SPEED);
}

static void Expand (int from)
{
	static const float	dirs[8][2] = { {1, 0}, {0.70710678f, 0.70710678f}, {0, 1}, {-0.70710678f, 0.70710678f},
						{-1, 0}, {-0.70710678f, -0.70710678f}, {0, -1}, {0.70710678f, -0.70710678f} };
	config_t	cfg;
	float		start[3], to[3], dir[3];
	move_t		m;
	int		i, wet, ground, trap;

	/* the array doesn't move, but keep what is read often */
	Copy (nav.nodes[from].pos, start);
	wet = nav.nodes[from].wet;
	ground = nav.nodes[from].ground;
	cfg.mover = nav.nodes[from].mover;
	nav.nodes[from].expanded = 1;

	for (i = 0; i < 8; i++)
	{
		Set (dir, dirs[i][0], dirs[i][1], 0);
		Set (to, start[0] + dir[0] * SPACING, start[1] + dir[1] * SPACING, start[2]);
		if (wet)
		{
			Swim (&cfg, start, to, &m);
			if (m.kind == END_TELEPORT || Dist (start, m.pos) > 12)
				LinkMove (from, &cfg, &m, NAV_SWIM, 0);
			TryClimb (from, &cfg, dir);
		}
		if (!ground)
			continue;
		Walk (&cfg, start, to, &m);
		if (m.kind == END_REACHED || m.kind == END_TELEPORT || (m.kind == END_BLOCKED && Dist2D (start, m.pos) > 12))
		{
			m.wet = Wet (m.pos);
			LinkMove (from, &cfg, &m, NAV_WALK, 0);
		}
		if (m.kind == END_REACHED && Trapdoor (m.floor) && !Trapdoor (nav.nodes[from].rest_on))
		{	/* and down beside it once it is open */
			trap = m.floor;
			nav.through = trap;
			Walk (&cfg, start, to, &m);
			if (m.kind == END_LEDGE && m.door < 0)
				FallOff (from, &cfg, dir, &m, trap);
			nav.through = -1;
			continue;
		}
		if (m.kind == END_REACHED || m.kind == END_TELEPORT)
			continue;
		if (m.kind == END_LEDGE)
			FallOff (from, &cfg, dir, &m, m.door);
		if (!wet)
		{
			TryJump (from, &cfg, dir, WALK_SPEED);
			TryJump (from, &cfg, dir, RUN_SPEED);
		}
	}
	i = nav.nodes[from].rest_on;
	if (Trapdoor (i) && !wet)
	{	/* down, once the trapdoor under it opens */
		Set (dir, 0, 0, 0);
		nav.through = i;
		Fly (&cfg, start, dir, 0, 0, 0, &m);
		nav.through = -1;
		m.door = i;
		if (m.kind == END_REACHED || m.kind == END_TELEPORT)
			LinkMove (from, &cfg, &m, NAV_FALL, 0);
	}
	if (wet)
	{
		for (i = -1; i <= 1; i += 2)
		{
			Set (to, start[0], start[1], start[2] + i * SPACING);
			Swim (&cfg, start, to, &m);
			if (m.kind == END_TELEPORT || Dist (start, m.pos) > 3)
				LinkMove (from, &cfg, &m, NAV_SWIM, 0);
		}
	}
}

static void ExpandAll (void)
{
	int	i;

	for (i = 0; i < nav.num_nodes; i++)
	{
		if (!nav.nodes[i].expanded)
			Expand (i);
	}
}


/* ==========================================================================
 * Movers
 * ========================================================================== */

/* can a player stand on top, with the model at that end? */
static int StandsOn (int mover, int state, float x, float y, float *pos)
{
	const mover_t	*m = &nav.movers[mover];
	config_t	cfg;
	float		p[3];
	int		floor;

	cfg.mover = state ? mover : -1;
	Set (p, x + m->ofs[state][0], y + m->ofs[state][1], m->maxs[2] + m->ofs[state][2] + 2);
	return DropToFloor (&cfg, p, 24, pos, &floor) && floor == mover && !Deadly (pos);
}

/* a place on the model (its own x, y) that works at both ends */
static int LiftSpot (int mover, int i, int j, float *rest, float *other)
{
	const mover_t	*m = &nav.movers[mover];
	float		x = (m->mins[0] + m->maxs[0]) / 2 + i * SPACING, y = (m->mins[1] + m->maxs[1]) / 2 + j * SPACING;

	if (x < m->mins[0] || x > m->maxs[0] || y < m->mins[1] || y > m->maxs[1])
		return 0;
	return StandsOn (mover, 0, x, y, rest) && StandsOn (mover, 1, x, y, other);
}

static mover_t *NewMover (int ent, moverkind_t kind)
{
	mover_t	*m;

	if (nav.num_movers == MAX_MOVERS)
	{
		Print ("nav: more than %d movers, the rest left out\n", MAX_MOVERS);
		return NULL;
	}
	m = &nav.movers[nav.num_movers++];
	memset (m, 0, sizeof(*m));
	m->kind = kind;
	m->ent = ent;
	m->model = nav.ents[ent].model;
	m->group = nav.num_movers - 1;
	nav.h.bounds (m->model, m->mins, m->maxs);
	Copy (nav.ents[ent].origin, m->ofs[0]);
	Copy (nav.ents[ent].origin, m->ofs[1]);
	return m;
}

/* how long door_slide_next (doors.hc) takes: it goes a part of the rest every
 * 0.1 s; back: toward pos1 */
static float SlideTime (float dist, float speed, int back)
{
	float	done = 0, seconds = 0, part;
	int	i;

	if (speed <= 0)
		return 0;
	for (i = 0; i < 300 && dist - done >= 0.1f; i++)
	{
		part = (speed - (back ? dist - done : done) / 10) / 20;
		if (part < 2)
			return seconds + (dist - done) / speed;
		done += (dist - done) * (part * 0.1f < 1 ? part * 0.1f : 1);
		seconds += 0.1f;
	}
	return seconds;
}

/* func_door's two ends and times, doors.hc */
static void SlidingDoor (const ent_t *e, mover_t *m)
{
	float	dir[3], size, dist, lip = e->lip ? e->lip : 8, wait = e->wait ? e->wait : 3;
	float	speed = e->speed ? e->speed : 100;
	int	i, open = (e->flags & 1) != 0;

	MoveDir (e, dir);
	if (e->flags & 2)
		Set (dir, -dir[0], -dir[1], -dir[2]);
	size = fabsf (dir[0] * (e->maxs[0] - e->mins[0]) + dir[1] * (e->maxs[1] - e->mins[1]) + dir[2] * (e->maxs[2] - e->mins[2]));
	dist = (e->level ? e->level : size) - lip;
	for (i = 0; i < 3; i++)
		m->ofs[!open][i] = e->origin[i] + dir[i] * dist;
	if (e->flags & 32)		/* NORMAL_MOVE */
		m->travel = m->back = speed > 0 ? fabsf (dist) / speed : 0;
	else
	{
		m->travel = SlideTime (fabsf (dist), speed, 0);
		m->back = SlideTime (fabsf (dist), speed, 1);
	}
	m->wait = (wait < 0 || (e->flags & 8) || e->puzzle) ? FOREVER : wait;
	m->returns = m->wait < FOREVER;
	m->opens = e->puzzle ? OPEN_NEVER : e->health ? OPEN_SHOOT : e->targetname[0] ? OPEN_ACT : OPEN_TOUCH;
}

static void FindMovers (void)
{
	int	i, j, a, b, changed;

	for (i = 0; i < nav.num_ents; i++)
	{
		const ent_t	*e = &nav.ents[i];
		mover_t		*m;

		if (!e->model)
			continue;
		if (Is (e, "func_wall") || Is (e, "func_button") || Is (e, "func_pressure") || Is (e, "func_rotating"))
			NewMover (i, MOVER_SOLID);
		else if (Is (e, "breakable_brush"))
		{
			m = NewMover (i, (e->flags & 64) ? MOVER_SOLID : MOVER_BREAK);	/* 64: invincible */
			if (m)
			{
				m->opens = OPEN_SHOOT;
				m->wait = FOREVER;
			}
		}
		else if (Is (e, "func_door") || Is (e, "func_door_smashing"))
		{
			m = NewMover (i, MOVER_DOOR);
			if (!m)
				break;
			SlidingDoor (e, m);
		}
		else if (Is (e, "func_door_rotating") || Is (e, "func_door_secret"))
		{
			m = NewMover (i, MOVER_DOOR);
			if (!m)
				break;
			if (Is (e, "func_door_secret"))
			{	/* fd_secret_use: two moves at 50, 1 s between them */
				float	rad = (e->has_angles ? e->angles[1] : e->angle) * 3.14159265f / 180.0f;
				float	c = fabsf (cosf (rad)), n = fabsf (sinf (rad)), x = e->maxs[0] - e->mins[0], y = e->maxs[1] - e->mins[1];
				float	width = e->t_width ? e->t_width : (e->flags & 4) ? e->maxs[2] - e->mins[2] : x * n + y * c;

				m->travel = 0.1f + width / 50 + 1 + (e->t_length ? e->t_length : x * c + y * n) / 50;
				m->wait = (e->flags & 1) || e->wait < 0 ? FOREVER : e->wait ? e->wait : 5;
				m->opens = e->puzzle ? OPEN_NEVER : (!e->targetname[0] || (e->flags & 16)) ? OPEN_SHOOT : OPEN_ACT;
				continue;
			}
			m->travel = 1;
			m->wait = e->wait < 0 ? FOREVER : e->wait ? e->wait : 3;
			m->opens = e->puzzle ? OPEN_NEVER : e->health ? OPEN_SHOOT : e->targetname[0] ? OPEN_ACT : OPEN_TOUCH;
			if (e->flags & 1)
				nav.num_movers--;	/* starts open: in nobody's way */
		}
		else if (Is (e, "func_plat"))
		{
			float	drop = e->height ? e->height : e->maxs[2] - e->mins[2] - 8;

			m = NewMover (i, MOVER_LIFT);
			if (!m)
				break;
			/* with a targetname it waits at the top, once used it is as the others */
			m->ofs[e->targetname[0] ? 1 : 0][2] -= drop;
			m->travel = drop / (e->speed ? e->speed : 150);
			m->opens = e->targetname[0] ? OPEN_ACT : OPEN_TOUCH;
			m->wait = e->targetname[0] ? FOREVER : 3;
			m->returns = 1;
		}
		else if (Is (e, "func_newplat"))
		{
			m = NewMover (i, MOVER_LIFT);
			if (!m)
				break;
			m->ofs[1][2] += (e->flags & 1) ? e->height : -e->height;
			m->travel = e->height / (e->speed ? e->speed : 150);
			m->opens = OPEN_TOUCH;
			m->wait = e->wait ? e->wait : 3;
			m->returns = 1;		/* by itself or by standing on it */
			m->comes = (e->flags & 4) != 0;
		}
		else if (Is (e, "func_train") || Is (e, "func_crusher") || Is (e, "trigger_push") || Is (e, "func_train_mp"))
			nav.ignored++;
	}

	for (i = 0; i < nav.num_movers; i++)
	{
		if (!nav.movers[i].back)
			nav.movers[i].back = nav.movers[i].travel;
	}

	/* a door whose top is a floor at both ends is a lift */
	for (i = 0; i < nav.num_movers; i++)
	{
		mover_t	*m = &nav.movers[i];
		float	p[3], q[3];
		int	lift = 0;

		m->up = m->ofs[1][2] > m->ofs[0][2];
		if (m->kind != MOVER_DOOR || fabsf (m->ofs[1][2] - m->ofs[0][2]) <= STEP)
			continue;
		m->kind = MOVER_LIFT;
		for (a = -8; a <= 8 && !lift; a++)
		{
			for (b = -8; b <= 8 && !lift; b++)
				lift = LiftSpot (i, a, b, p, q);
		}
		if (!lift)
			m->kind = MOVER_DOOR;
	}

	/* doors that touch move as one (LinkDoors), breakables break as one */
	do
	{
		changed = 0;
		for (i = 0; i < nav.num_movers; i++)
		{
			const mover_t	*m = &nav.movers[i];
			const ent_t	*e = &nav.ents[m->ent];

			if ((m->kind != MOVER_DOOR && m->kind != MOVER_BREAK) || (e->flags & 4) || Is (e, "func_door_secret"))
				continue;
			for (j = 0; j < i; j++)
			{
				const mover_t	*o = &nav.movers[j];
				const ent_t	*f = &nav.ents[o->ent];

				if (o->kind != m->kind || (f->flags & 4) || o->group == m->group || strcmp (e->classname, f->classname))
					continue;
				if (m->kind == MOVER_BREAK && ((e->flags | f->flags) & 8) && strcmp (e->netname, f->netname))
					continue;	/* CHECKNAME */
				for (a = 0; a < 3 && e->mins[a] <= f->maxs[a] && e->maxs[a] >= f->mins[a]; a++)
					;
				if (a < 3)
					continue;
				b = m->group;
				for (a = 0; a < nav.num_movers; a++)
				{
					if (nav.movers[a].group == b)
						nav.movers[a].group = o->group;
				}
				changed = 1;
			}
		}
	} while (changed);

	/* a group with one door that is triggered is triggered */
	for (i = 0; i < nav.num_movers; i++)
	{
		for (j = 0; j < nav.num_movers; j++)
		{
			if (nav.movers[i].kind == MOVER_DOOR && nav.movers[j].kind == MOVER_DOOR && nav.movers[i].group == nav.movers[j].group
			    && nav.movers[j].opens > nav.movers[i].opens)
				nav.movers[i].opens = nav.movers[j].opens;
		}
	}
}

/* the seconds until using an entity with that target reaches the mover, by
 * way of relays too; -1 = it doesn't */
static float Fires (const char *target, int mover, int depth)
{
	int	i;

	if (!target[0] || depth > 4)
		return -1;
	for (i = 0; i < nav.num_movers; i++)
	{
		if (nav.movers[i].kind == nav.movers[mover].kind && nav.movers[i].group == nav.movers[mover].group && !strcmp (nav.ents[nav.movers[i].ent].targetname, target))
			return 0;
	}
	for (i = 0; i < nav.num_ents; i++)
	{
		if (Is (&nav.ents[i], "trigger_relay") && !strcmp (nav.ents[i].targetname, target))
		{
			float	d = Fires (nav.ents[i].target, mover, depth + 1);

			if (d >= 0)
				return d + nav.ents[i].delay;
		}
	}
	return -1;
}

/* does who stands on the mover, at its rest, touch the trigger? */
static int OnTop (int mover, const ent_t *e)
{
	const mover_t	*m = &nav.movers[mover];
	float		top = m->maxs[2] + m->ofs[0][2];
	int		i;

	for (i = 0; i < 2; i++)
	{
		if (e->mins[i] > m->maxs[i] + m->ofs[0][i] || e->maxs[i] < m->mins[i] + m->ofs[0][i])
			return 0;
	}
	return e->mins[2] <= top + TALL && e->maxs[2] >= top;
}

static void FindActs (void)
{
	int	i, j, k, any;

	for (j = 0; j < nav.num_movers; j++)
		nav.movers[j].gives_way = nav.movers[j].kind == MOVER_DOOR && nav.movers[j].opens == OPEN_TOUCH;
	for (i = 0; i < nav.num_ents; i++)
	{
		const ent_t	*e = &nav.ents[i];
		int		button = Is (e, "func_button");

		if (!e->model || !e->target[0] || e->puzzle)
			continue;
		if (!button && !Is (e, "trigger_multiple") && !Is (e, "trigger_once"))
			continue;
		if (button && (e->flags & 1))
			continue;		/* starts switched off */
		/* NOTOUCH without health, for monsters, for pushed things, switched off */
		if (!button && ((e->flags & (2|4|8)) || ((e->flags & 1) && !e->health)))
			continue;
		if (nav.num_acts == MAX_ACTS)
		{
			Print ("nav: more than %d buttons and triggers, the rest left out\n", MAX_ACTS);
			break;
		}
		any = 0;
		for (j = 0; j < nav.num_movers; j++)
		{
			nav.opens[nav.num_acts][j] = 0;
			if (nav.movers[j].opens == OPEN_ACT)
			{
				float	d = Fires (e->target, j, 0);

				if (d < 0)
					continue;
				nav.delay[nav.num_acts][j] = d + e->delay;
				any = nav.opens[nav.num_acts][j] = 1;
				if (!button && !e->health && OnTop (j, e))
				{	/* a trap: its trigger lies on it */
					for (k = 0; k < nav.num_movers; k++)
					{
						if (nav.movers[k].kind == MOVER_DOOR && nav.movers[k].group == nav.movers[j].group)
							nav.movers[k].gives_way = 1;
					}
				}
			}
		}
		if (!any)
			continue;
		nav.acts[nav.num_acts].ent = i;
		nav.acts[nav.num_acts].last = -1;
		nav.acts[nav.num_acts].shoot = e->health != 0 || (button && (e->flags & 2));
		nav.num_acts++;
	}
}

static int Thin (int mover)
{
	const ent_t	*e = &nav.ents[nav.movers[mover].ent];

	return e->maxs[2] - e->mins[2] <= 32;
}

/* a button for a trapdoor whose way in is a door that another one opens */
static void FindPairs (void)
{
	int	a, b, i, j, k, near_by;

	for (a = 0; a < nav.num_acts; a++)
	{
		for (b = 0; b < nav.num_acts; b++)
		{
			near_by = 0;
			for (i = 0; i < nav.num_movers && !near_by; i++)
			{
				const mover_t	*trap = &nav.movers[i];
				const ent_t	*e = &nav.ents[trap->ent];

				if (a == b || !nav.opens[b][i] || nav.opens[a][i] || trap->kind != MOVER_DOOR || trap->gives_way ||
					trap->wait == FOREVER || !Thin (i))
					continue;
				for (j = 0; j < nav.num_movers && !near_by; j++)
				{
					const ent_t	*f = &nav.ents[nav.movers[j].ent];

					if (!nav.opens[a][j] || nav.opens[b][j] || nav.movers[j].kind != MOVER_DOOR || nav.movers[j].wait == FOREVER)
						continue;
					for (k = 0; k < 3 && e->mins[k] - 64 < f->maxs[k] && e->maxs[k] + 64 > f->mins[k]; k++)
						;
					near_by = (k == 3);
				}
			}
			if (!near_by)
				continue;
			if (nav.num_pairs == MAX_PAIRS)
			{
				Print ("nav: more than %d pairs of buttons, the rest left out\n", MAX_PAIRS);
				return;
			}
			nav.pairs[nav.num_pairs].first = a;
			nav.pairs[nav.num_pairs++].then = b;
		}
	}
}

/* which points a button can be used from */
static void LinkActs (void)
{
	int	a, i, j;

	for (a = 0; a < nav.num_acts; a++)
	{
		const ent_t	*e = &nav.ents[nav.acts[a].ent];
		int		button = Is (e, "func_button"), mover = -1;
		float		best = 1e9f;

		for (j = 0; j < nav.num_movers; j++)
		{
			if (nav.movers[j].ent == nav.acts[a].ent)
				mover = j;
		}
		for (i = 0; i < nav.num_nodes; i++)
		{
			node_t	*n = &nav.nodes[i];

			if (!Overlaps (n->pos, e->mins, e->maxs, button ? 32.0f : 0.0f))
				continue;
			if (button)
			{	/* walking at its middle must run into it first */
				config_t	cfg;
				nav_trace_t	t;
				float		q[3];
				int		hit;

				cfg.mover = n->mover;
				Set (q, (e->mins[0] + e->maxs[0]) / 2, (e->mins[1] + e->maxs[1]) / 2, n->pos[2]);
				for (j = 0; j < 2; j++)	/* a wide button: also the nearest place on it */
				{
					if (n->pos[j] > e->mins[j] && n->pos[j] < e->maxs[j])
						q[j] = n->pos[j];
				}
				Trace (&cfg, n->pos, q, &t, &hit);
				if (hit != mover || mover < 0)
					continue;
			}
			if (!Grow ((void **) &nav.uses, nav.num_uses, &nav.max_uses, sizeof(actuse_t)))
				return;
			for (j = 0; j < nav.num_movers; j++)
			{
				const ent_t	*o = &nav.ents[nav.movers[j].ent];
				float		mid[3], d;

				if (!nav.opens[a][j] || Overlaps (n->pos, o->mins, o->maxs, 0))
					continue;	/* in the doorway: not before it opens */
				Set (mid, (o->mins[0] + o->maxs[0]) / 2, (o->mins[1] + o->maxs[1]) / 2, (o->mins[2] + o->maxs[2]) / 2);
				d = Dist (n->pos, mid);
				if (d < best)
				{
					best = d;
					nav.acts[a].last = i;
				}
			}
			nav.uses[nav.num_uses].act = a;
			nav.uses[nav.num_uses].next = n->acts;
			n->acts = nav.num_uses++;
		}
	}
}

/* points on the lifts at both ends, and the rides */
static void LiftNodes (void)
{
	int	i, a, b;

	for (i = 0; i < nav.num_movers; i++)
	{
		mover_t	*m = &nav.movers[i];

		if (m->kind != MOVER_LIFT)
			continue;
		for (a = -8; a <= 8; a++)
		{
			for (b = -8; b <= 8; b++)
			{
				float		p[2][3];
				config_t	cfg;
				move_t		mv;
				int		n0, n1;

				if (!LiftSpot (i, a, b, p[0], p[1]))
					continue;
				cfg.mover = -1;
				StartMove (&mv, p[0]);
				mv.wet = Wet (p[0]);
				n0 = NodeAt (&cfg, &mv);
				cfg.mover = i;
				StartMove (&mv, p[1]);
				mv.wet = Wet (p[1]);
				mv.floor = i;
				n1 = NodeAt (&cfg, &mv);
				if (n0 < 0 || n1 < 0 || m->opens == OPEN_NEVER)
					continue;
				AddLink (n0, n1, NAV_RIDE, 0, m->travel + (m->comes ? m->wait : 0.5f), i);
				if (m->returns)
					AddLink (n1, n0, NAV_RIDE, 0, m->back + (m->wait < FOREVER ? m->wait : 0.5f), i);
			}
		}
	}
}

/* onto a lift that is away from its rest: called there, or always moving */
static void BoardLifts (void)
{
	int	i, j;

	for (i = 0; i < nav.num_nodes; i++)
	{
		node_t		*n = &nav.nodes[i];
		config_t	cfg;
		move_t		m;

		if (n->mover < 0 || (nav.movers[n->mover].opens != OPEN_ACT && !nav.movers[n->mover].comes))
			continue;
		cfg.mover = n->mover;
		for (j = 0; j < nav.num_nodes; j++)
		{
			const node_t	*o = &nav.nodes[j];

			if (o->mover >= 0 || !o->ground || fabsf (o->pos[2] - n->pos[2]) > 40 || Dist2D (o->pos, n->pos) > 72)
				continue;
			Walk (&cfg, o->pos, n->pos, &m);
			if (m.kind == END_REACHED && m.floor == n->mover && m.door < 0)
				AddLink (j, i, NAV_WALK, 0, m.seconds, n->mover);
		}
	}
}


/* ==========================================================================
 * Places
 * ========================================================================== */

static int IsItem (const ent_t *e)
{
	return !e->model && (Starts (e, "item_") || Starts (e, "art_") || Starts (e, "wp_") || Starts (e, "Ring_") || Starts (e, "puzzle_piece"));
}

static int IsSpawn (const ent_t *e)
{
	return Is (e, nav.h.coop ? "info_player_coop" : "info_player_deathmatch");
}

static int AnySpawn (void)
{
	int	i;

	for (i = 0; i < nav.num_ents; i++)
	{
		if (IsSpawn (&nav.ents[i]))
			return 1;
	}
	return 0;
}

static int SpawnHere (const ent_t *e, int any)
{
	return any ? IsSpawn (e) : Is (e, "info_player_start");
}

/* an item's box once it has dropped to the floor. One with the spawnflag
 * FLOATING hangs where it is, without a size (PlaceItem, items.hc) */
static void ItemBox (const ent_t *e, float *mins, float *maxs)
{
	float	p[3];
	int	i;

	Copy (e->origin, p);
	if (e->flags & 1)
	{
		Set (mins, p[0] - 8, p[1] - 8, p[2] + 6);
		Set (maxs, p[0] + 8, p[1] + 8, p[2] + 6);
		return;
	}
	for (i = 0; i < 128 && nav.h.contents (p) != CONTENTS_SOLID_; i++)
		p[2] -= 4;
	if (i == 0 || i == 128)
		Copy (e->origin, p);
	for (i = 0; i < nav.num_movers; i++)
	{	/* or on a trapdoor, a lift */
		const mover_t	*m = &nav.movers[i];
		float		top = m->maxs[2] + m->ofs[0][2];

		if (m->gives_way)
			continue;
		if (e->origin[0] > m->mins[0] + m->ofs[0][0] && e->origin[0] < m->maxs[0] + m->ofs[0][0]
			&& e->origin[1] > m->mins[1] + m->ofs[0][1] && e->origin[1] < m->maxs[1] + m->ofs[0][1]
			&& top > p[2] && top <= e->origin[2] + 1)
			p[2] = top;
	}
	Set (mins, p[0] - 8, p[1] - 8, p[2]);
	Set (maxs, p[0] + 8, p[1] + 8, p[2] + 32);
}

static int NodeNear (const float *pos, int leaving);

/* how well a player's box that jumps from a, dir times speed, passes through a
 * box: the distance of the middles, < 0 = not, or only just. dir NULL: straight up */
static float LeapPast (const float *a, const float *dir, float speed, float rise, float end, const float *mid)
{
	float	p[3], t, d, best = -1;

	for (t = 0; ; t += FRAME)
	{
		p[0] = a[0] + (dir ? dir[0] * speed * t : 0);
		p[1] = a[1] + (dir ? dir[1] * speed * t : 0);
		p[2] = a[2] + rise * t - nav.h.gravity * t * t / 2;
		if (rise - nav.h.gravity * t < 0 && p[2] <= end)
			return best;
		if (!Passes (p, mid))
			continue;
		d = Dist2D (p, mid);
		if (best < 0 || d < best)
			best = d;
	}
}

/* For a box in the air: the point to jump from, and the jump: straight up, or
 * else toward it and on to a floor behind it. -1 = none */
int Nav_LeapIn (const float *mins, const float *maxs, float haste, nav_leg_t *leap)
{
	float	mid[3], top[3], d, best_dist = 1e9f, most = haste ? haste : RUN_SPEED;
	int	i, hit, best = -1;
	config_t	cfg;
	nav_trace_t	tr;

	if (!nav.ready || nav.h.gravity <= 0)
		return -1;
	cfg.mover = -1;
	memset (leap, 0, sizeof(*leap));
	leap->type = NAV_JUMP;
	leap->press = leap->mover = -1;
	Set (mid, (mins[0] + maxs[0]) / 2, (mins[1] + maxs[1]) / 2, (mins[2] + maxs[2]) / 2);
	for (i = 0; !haste && i < nav.num_nodes; i++)
	{
		const node_t	*n = &nav.nodes[i];

		if (n->mover >= 0 || !n->ground || n->wet)
			continue;
		d = LeapPast (n->pos, NULL, 0, JUMP_SPEED, n->pos[2], mid);
		if (d < 0 || d >= best_dist)
			continue;
		Set (top, n->pos[0], n->pos[1], mid[2] + 6 - TALL);
		if (top[2] < n->pos[2])
			top[2] = n->pos[2];
		Trace (&cfg, n->pos, top, &tr, &hit);
		if (tr.startsolid || tr.fraction < 1)
			continue;
		best_dist = d;
		best = i;
		Copy (n->pos, leap->pos);
	}
	if (best >= 0)
		return best;
	for (i = 0; i < nav.num_nodes; i++)
	{
		const node_t	*n = &nav.nodes[i];
		float		dir[3], back[3], speed, dist = Dist2D (n->pos, mid);

		if (n->mover >= 0 || !n->ground || n->wet || dist < 1 || dist > (haste ? 500 : 300) || dist >= best_dist)
			continue;
		Set (dir, (mid[0] - n->pos[0]) / dist, (mid[1] - n->pos[1]) / dist, 0);
		for (speed = haste ? haste : WALK_SPEED; speed <= most; speed += RUN_SPEED - WALK_SPEED)
		{
			move_t	m;

			if (LeapPast (n->pos, dir, speed, JUMP_SPEED, n->pos[2] - 100, mid) < 0)
				continue;
			Set (back, n->pos[0] - dir[0] * NAV_RUNUP (speed), n->pos[1] - dir[1] * NAV_RUNUP (speed), n->pos[2]);
			Walk (&cfg, n->pos, back, &m);
			if (m.kind != END_REACHED || m.door >= 0)
				continue;
			nav.aim = mid;
			Fly (&cfg, n->pos, dir, speed, JUMP_SPEED, 0, &m);
			nav.aim = NULL;
			if (m.kind != END_REACHED || m.door >= 0 || !m.passed ||
				!LandsAt (&cfg, n->pos, m.pos, NAV_JUMP, speed, -1) || NodeNear (m.pos, 1) < 0)
				continue;
			best_dist = dist;
			best = i;
			leap->speed = speed;
			Copy (m.pos, leap->pos);
			break;
		}
	}
	return best;
}

/* a point that touches the item, or to jump at it from; -1 = none */
static int ItemNode (const ent_t *e)
{
	float	mins[3], maxs[3], best_dist = 1e9f, d;
	int	i, best = -1;
	nav_leg_t	leap;

	ItemBox (e, mins, maxs);
	for (i = 0; i < nav.num_nodes; i++)
	{
		if (nav.nodes[i].mover >= 0 || !Overlaps (nav.nodes[i].pos, mins, maxs, 0))
			continue;
		d = Dist2D (nav.nodes[i].pos, e->origin) + (nav.nodes[i].ground || nav.nodes[i].wet ? 0 : 1000);	/* in the air only if it has to be */
		if (d < best_dist)
		{
			best_dist = d;
			best = i;
		}
	}
	return (best < 0 && nav.ready && (e->flags & 1)) ? Nav_LeapIn (mins, maxs, 0, &leap) : best;
}

/* a point at each item no point touches yet, from the ones around it */
static void ItemNodes (void)
{
	int	e, i, num;

	for (e = 0; e < nav.num_ents; e++)
	{
		float		mins[3], maxs[3];
		config_t	cfg;
		move_t		m;

		if (!IsItem (&nav.ents[e]) || ItemNode (&nav.ents[e]) >= 0)
			continue;
		ItemBox (&nav.ents[e], mins, maxs);
		cfg.mover = -1;
		num = nav.num_nodes;
		for (i = 0; i < num; i++)
		{
			const node_t	*n = &nav.nodes[i];

			if (n->mover >= 0 || !n->ground || Dist2D (n->pos, nav.ents[e].origin) > 64 || fabsf (n->pos[2] - mins[2]) > 48)
				continue;
			Walk (&cfg, n->pos, nav.ents[e].origin, &m);
			if ((m.kind == END_REACHED || m.kind == END_BLOCKED) && Overlaps (m.pos, mins, maxs, 0) && Dist2D (m.pos, n->pos) > 1)
			{
				int	to = AddNode (m.pos, -1);

				AddLink (i, to, NAV_WALK, 0, Dist2D (m.pos, n->pos) / RUN_SPEED, m.door);
				break;
			}
		}
	}
}

/* the point to start from or go to for a position: the nearest one that a
 * walk (or a swim) joins to it */
static int NodeNear (const float *pos, int leaving)
{
	config_t	cfg;
	float		p[3];
	int		i, best = -1;
	float		best_dist = 1e9f;
	move_t		m;

	for (i = 0; !leaving && i < nav.num_nodes; i++)
	{	/* one in the air, at a teleporter's exit */
		if (nav.nodes[i].mover < 0 && !nav.nodes[i].ground && !nav.nodes[i].wet && Dist (nav.nodes[i].pos, pos) < 1)
			return i;
	}
	cfg.mover = -1;
	Copy (pos, p);
	if (!Wet (p))
		FloorUnder (&cfg, pos, p);
	for (i = 0; i < nav.num_nodes; i++)
	{
		const node_t	*n = &nav.nodes[i];
		float		d = Dist (n->pos, p);

		if (n->mover >= 0 || d >= best_dist || d > 96)
			continue;
		if (d > 1)
		{
			const float	*a = leaving ? p : n->pos, *b = leaving ? n->pos : p;

			if (Wet (p) && n->wet)
				Swim (&cfg, a, b, &m);
			else
				Walk (&cfg, a, b, &m);
			if (m.kind != END_REACHED || m.door >= 0 || fabsf (m.pos[2] - b[2]) > STEP)
				continue;
		}
		best_dist = d;
		best = i;
	}
	return best;
}

int Nav_FindPlace (const char *text, float *pos)
{
	char	name[MAX_KEY], *hash;
	int	want = 1, i, any, item;

	if (!nav.ready)
		return 0;
	if (sscanf (text, "%f,%f,%f", &pos[0], &pos[1], &pos[2]) == 3)
		return 1;
	SetString (name, text);
	hash = strchr (name, '#');
	if (hash)
	{
		*hash = 0;
		want = atoi (hash + 1);
	}
	any = AnySpawn ();
	for (i = 0; i < nav.num_ents; i++)
	{
		const ent_t	*e = &nav.ents[i];

		if (!strcmp (name, "spawn") ? !SpawnHere (e, any) : (!Is (e, name) || e->model))
			continue;
		if (--want)
			continue;
		item = IsItem (e) ? ItemNode (e) : -1;
		Copy (item >= 0 ? nav.nodes[item].pos : e->origin, pos);
		return 1;
	}
	return 0;
}


/* ==========================================================================
 * The search
 * ========================================================================== */

typedef struct
{
	float	seconds;
	float	pressed;	/* when the button of this state was used */
	float	before;		/* and the one before it, for a pair */
	int	from;		/* state before, -1 = start */
	int	link;		/* -1: used the button */
	int	heap;		/* its place in the heap, -1 = not in it */
} state_t;

static struct
{
	state_t	*st;
	int	*heap;
	int	num, size;
} search;

static void HeapSwap (int a, int b)
{
	int	s = search.heap[a];

	search.heap[a] = search.heap[b];
	search.heap[b] = s;
	search.st[search.heap[a]].heap = a;
	search.st[search.heap[b]].heap = b;
}

static void HeapUp (int i)
{
	while (i > 0 && search.st[search.heap[i]].seconds < search.st[search.heap[(i - 1) / 2]].seconds)
	{
		HeapSwap (i, (i - 1) / 2);
		i = (i - 1) / 2;
	}
}

static int HeapPop (void)
{
	int	top = search.heap[0], i = 0, c;

	HeapSwap (0, search.num - 1);
	search.num--;
	search.st[top].heap = -1;
	for (;;)
	{
		c = i * 2 + 1;
		if (c >= search.num)
			break;
		if (c + 1 < search.num && search.st[search.heap[c + 1]].seconds < search.st[search.heap[c]].seconds)
			c++;
		if (search.st[search.heap[i]].seconds <= search.st[search.heap[c]].seconds)
			break;
		HeapSwap (i, c);
		i = c;
	}
	return top;
}

static void Reach (int s, float seconds, float pressed, float before, int from, int link)
{
	state_t	*st = &search.st[s];

	if (seconds >= st->seconds)
		return;
	st->seconds = seconds;
	st->pressed = pressed;
	st->before = before;
	st->from = from;
	st->link = link;
	if (st->heap < 0)
	{
		st->heap = search.num;
		search.heap[search.num++] = s;
	}
	HeapUp (st->heap);
}

/* no button; each, twice (see Search); the pairs */
static int NumLayers (void)
{
	return nav.num_acts * 2 + 1 + nav.num_pairs;
}

/* the pair of a layer, NULL = none */
static const actpair_t *LayerPair (int layer)
{
	return layer > nav.num_acts * 2 ? &nav.pairs[layer - nav.num_acts * 2 - 1] : NULL;
}

/* the button of a layer of the search, the last one used, -1 = none */
static int LayerAct (int layer)
{
	if (LayerPair (layer))
		return LayerPair (layer)->then;
	return layer ? (layer - 1) % nav.num_acts : -1;
}

/* when a link that starts at time now is done, with the button last used
 * (act, -1 = none) at pressed; FOREVER if it can't be taken */
static float Arrive (const link_t_ *l, int from, float now, int act, float pressed)
{
	const mover_t	*m;
	float		since = now - pressed, open, window, through;
	int		on, top = nav.nodes[l->to].rest_on;

	/* a lift resting up, or a trapdoor: gone once it was called, and a lift
	 * that goes by touch goes under the player, so it can't be walked across */
	if (nav.nodes[from].rest_on >= 0 && l->type != NAV_RIDE && l->mover != nav.nodes[from].rest_on)
	{
		on = nav.nodes[from].rest_on;
		m = &nav.movers[on];
		if (m->kind == MOVER_LIFT && !m->up && m->opens == OPEN_TOUCH)
			return FOREVER;
		if (act >= 0 && nav.opens[act][on] && since > nav.delay[act][on] + 0.2f && (m->wait == FOREVER || since < nav.delay[act][on] + m->travel + m->wait + m->back))
			return FOREVER;
	}
	if (top >= 0 && l->type != NAV_RIDE && act >= 0 && nav.opens[act][top])
	{
		m = &nav.movers[top];
		if (since + l->seconds > nav.delay[act][top] &&		/* else it is there before it opens */
			(m->wait == FOREVER || since < nav.delay[act][top] + m->travel + m->wait + m->back))
			return FOREVER;
	}
	if (l->mover < 0)
		return now + l->seconds;
	m = &nav.movers[l->mover];
	if (m->opens == OPEN_NEVER)
		return FOREVER;
	on = act >= 0 && nav.opens[act][l->mover];
	if (m->kind == MOVER_LIFT && l->type == NAV_RIDE)
	{
		if (nav.nodes[from].mover >= 0 || m->opens != OPEN_ACT)
			return now + l->seconds;
		/* used from on the lift, or just before getting on */
		return (on && since < nav.delay[act][l->mover] + 0.2f) ? now + l->seconds : FOREVER;
	}
	if (m->kind == MOVER_LIFT && m->comes)
		return now + l->seconds + m->travel + m->wait;
	if (m->kind == MOVER_LIFT || m->opens == OPEN_ACT)
	{	/* through the door, or onto the lift, while it is held there */
		if (!on)
			return FOREVER;
		open = nav.delay[act][l->mover] + m->travel;
		window = m->wait == FOREVER ? FOREVER : open + m->wait;
		if (since < open)
			since = open;
		/* a trapdoor has to be open only until it is through, not until it lands */
		through = l->seconds;
		if ((l->type == NAV_FALL || (l->type == NAV_TELEPORT && l->enter == NAV_FALL)) && through > 0.6f && Thin (l->mover))
			through = 0.6f;
		return since + through <= window ? pressed + since + l->seconds : FOREVER;
	}
	return now + l->seconds + (m->kind == MOVER_BREAK ? 1.0f : m->travel);
}

static void SearchFree (void)
{
	free (search.st);
	free (search.heap);
	memset (&search, 0, sizeof(search));
}

/* from a point to everywhere, or until to is reached (-1: everywhere); the
 * end state, -1 = not reached. SearchFree afterwards. The states are points
 * times layers: no button used, each button used where that is soonest, and
 * each used at its point nearest to what it opens, for a long trigger that
 * would have shut the door again by the time the first way gets there */
static int Search (int from, int to)
{
	int	states = nav.num_nodes * NumLayers (), i;

	if (search.size < states)
	{
		free (search.st);
		free (search.heap);
		search.st = (state_t *) malloc (states * sizeof(state_t));
		search.heap = (int *) malloc (states * sizeof(int));
		search.size = states;
		if (!search.st || !search.heap)
		{
			SearchFree ();
			return -1;
		}
	}
	for (i = 0; i < states; i++)
	{
		search.st[i].seconds = FOREVER;
		search.st[i].heap = -1;
	}
	search.num = 0;
	Reach (from, 0, 0, 0, -1, -1);
	while (search.num)
	{
		int	s = HeapPop (), n = s % nav.num_nodes, layer = s / nav.num_nodes, act = LayerAct (layer), l, i;
		float	now = search.st[s].seconds, pressed = search.st[s].pressed, before = search.st[s].before;
		const actpair_t	*pair = LayerPair (layer);

		if (n == to)
			return s;
		for (l = nav.nodes[n].acts; l >= 0; l = nav.uses[l].next)
		{
			int	a = nav.uses[l].act;

			if (a != act)
				Reach (n + (a + 1) * nav.num_nodes, now + 0.3f, now + 0.3f, 0, s, -1);
			/* not both from one point: a leg has one button */
			for (i = 0; !pair && search.st[s].link >= 0 && i < nav.num_pairs; i++)
			{
				if (nav.pairs[i].first == act && nav.pairs[i].then == a)
					Reach (n + (nav.num_acts * 2 + 1 + i) * nav.num_nodes, now + 0.3f, now + 0.3f, pressed, s, -1);
			}
			if (nav.acts[a].last == n && layer != nav.num_acts + a + 1)
				Reach (n + (nav.num_acts + a + 1) * nav.num_nodes, now + 0.3f, now + 0.3f, 0, s, -1);
		}
		for (l = nav.nodes[n].links; l >= 0; l = nav.links[l].next)
		{
			const link_t_	*k = &nav.links[l];
			float		t;

			/* a pair: the door the first one opened, if the second doesn't */
			if (pair && k->mover >= 0 && !nav.opens[act][k->mover] && nav.opens[pair->first][k->mover])
				t = Arrive (k, n, now, pair->first, before);
			else
				t = Arrive (k, n, now, act, pressed);
			if (t < FOREVER)
				Reach (k->to + layer * nav.num_nodes, t, pressed, before, s, l);
		}
	}
	return -1;
}

static int Reached (int node)
{
	int	a;

	for (a = 0; node >= 0 && a < NumLayers (); a++)
	{
		if (search.st[node + a * nav.num_nodes].seconds < FOREVER)
			return 1;
	}
	return 0;
}

/* a place, or the floor below the crate it is on */
static int ReachedSpawn (int node)
{
	int	l;

	if (Reached (node))
		return 1;
	if (node < 0 || nav.nodes[node].rest_on < 0 || nav.movers[nav.nodes[node].rest_on].kind != MOVER_BREAK)
		return 0;
	for (l = nav.nodes[node].links; l >= 0; l = nav.links[l].next)
	{
		if (nav.links[l].type == NAV_FALL && nav.links[l].mover == nav.nodes[node].rest_on && Reached (nav.links[l].to))
			return 1;
	}
	return 0;
}

int Nav_Point (const float *pos, int leaving)
{
	config_t	cfg;
	float		floor[3], best_dist = 40, d;
	int		i, best = -1;

	if (!nav.ready)
		return -1;
	cfg.mover = -1;
	if (!leaving || Wet (pos) || (FloorUnder (&cfg, pos, floor) && pos[2] - floor[2] <= STEP))
		return NodeNear (pos, leaving);
	/* it stands on a lift that isn't at its rest */
	for (i = 0; i < nav.num_nodes; i++)
	{
		if (nav.nodes[i].mover < 0 || (d = Dist (nav.nodes[i].pos, pos)) >= best_dist)
			continue;
		best_dist = d;
		best = i;
	}
	return best;
}

int Nav_PointIn (const float *mins, const float *maxs)
{
	float	mid[3], best_dist = 1e9f, d;
	int	i, best = -1;

	if (!nav.ready)
		return -1;
	Set (mid, (mins[0] + maxs[0]) / 2, (mins[1] + maxs[1]) / 2, mins[2]);
	for (i = 0; i < nav.num_nodes; i++)
	{
		if (nav.nodes[i].mover >= 0 || !Overlaps (nav.nodes[i].pos, mins, maxs, 0))
			continue;
		d = Dist2D (nav.nodes[i].pos, mid) + (nav.nodes[i].ground || nav.nodes[i].wet ? 0 : 1000);
		if (d < best_dist)
		{
			best_dist = d;
			best = i;
		}
	}
	return best;
}

void Nav_Times (int from, const int *to, int num, float *seconds)
{
	int	i, a;

	for (i = 0; i < num; i++)
		seconds[i] = -1;
	if (!nav.ready || from < 0 || from >= nav.num_nodes)
		return;
	Search (from, -1);
	for (i = 0; search.st && i < num; i++)
	{
		if (to[i] < 0 || to[i] >= nav.num_nodes)
			continue;
		for (a = 0; a < NumLayers (); a++)
		{
			float	t = search.st[to[i] + a * nav.num_nodes].seconds;

			if (t < FOREVER && (seconds[i] < 0 || t < seconds[i]))
				seconds[i] = t;
		}
	}
	SearchFree ();
}

int Nav_Straight (const float *from, const float *to)
{
	config_t	rest;
	move_t		m;
	float		end[3];

	if (!nav.ready)
		return 0;
	rest.mover = -1;
	Walk (&rest, from, to, &m);
	if (m.kind != END_REACHED || m.door >= 0 || m.floor >= 0 || fabsf (m.pos[2] - to[2]) > STEP)
		return 0;
	Copy (to, end);
	return !Narrow (&rest, from, end);
}

void Nav_Entity (int ent, nav_entity_t *out)
{
	const ent_t	*e;
	int		i;

	memset (out, 0, sizeof(*out));
	if (!nav.ready || ent < 0 || ent >= nav.num_ents)
		return;
	e = &nav.ents[ent];
	out->model = e->model;
	out->button = Is (e, "func_button");
	Copy (e->mins, out->mins);
	Copy (e->maxs, out->maxs);
	for (i = 0; i < nav.num_acts; i++)
	{
		if (nav.acts[i].ent == ent)
			out->shoot = nav.acts[i].shoot;
	}
	for (i = 0; i < nav.num_movers; i++)
	{
		if (nav.movers[i].ent == ent)
			out->travel = nav.movers[i].travel;
	}
}

int Nav_Route (const float *from, const float *to, nav_leg_t *legs, int max, float *seconds)
{
	return nav.ready ? Nav_RoutePoints (NodeNear (from, 1), NodeNear (to, 0), legs, max, seconds) : 0;
}

int Nav_RoutePoints (int a, int b, nav_leg_t *legs, int max, float *seconds)
{
	int	s, t, num = 0, total = 0, press = -1;

	if (!nav.ready || a < 0 || b < 0 || a >= nav.num_nodes || b >= nav.num_nodes)
		return 0;
	s = Search (a, b);
	if (s < 0)
	{
		SearchFree ();
		return 0;
	}
	*seconds = search.st[s].seconds;
	for (t = s; t >= 0; t = search.st[t].from)
	{
		if (search.st[t].from < 0 || search.st[t].link >= 0)
			total++;
	}
	if (total > max)
	{
		SearchFree ();
		return 0;
	}
	/* backwards from the end */
	num = total;
	for (t = s; t >= 0; t = search.st[t].from)
	{
		nav_leg_t	*leg;

		if (search.st[t].from >= 0 && search.st[t].link < 0)
		{	/* the leg after it carries the button */
			press = LayerAct (t / nav.num_nodes);
			if (num < total)
				legs[num].press = nav.acts[press].ent;
			continue;
		}
		leg = &legs[--num];
		memset (leg, 0, sizeof(*leg));
		Copy (nav.nodes[t % nav.num_nodes].pos, leg->pos);
		leg->press = leg->mover = -1;
		if (search.st[t].from >= 0)
		{
			const link_t_	*l = &nav.links[search.st[t].link];

			leg->type = l->type;
			leg->speed = l->speed;
			leg->enter = l->enter;
			Copy (l->via, leg->via);
			leg->mover = l->mover >= 0 ? nav.movers[l->mover].ent : -1;
			leg->boards = l->mover >= 0 && l->type != NAV_RIDE && nav.movers[l->mover].kind == MOVER_LIFT;
		}
	}
	SearchFree ();
	return total;
}


/* ==========================================================================
 * Building and reporting
 * ========================================================================== */

const char *Nav_LinkName (nav_linktype_t type)
{
	static const char *names[NAV_NUM_LINKTYPES] = { "walk", "fall", "jump", "swim", "climb out", "teleport", "ride" };

	return names[type];
}

void Nav_Free (void)
{
	free (nav.ents);
	free (nav.nodes);
	free (nav.links);
	free (nav.uses);
	memset (&nav, 0, sizeof(nav));
}

int Nav_Ready (void)
{
	return nav.ready;
}

int Nav_Build (const nav_host_t *host)
{
	config_t	rest;
	int		i, any;

	Nav_Free ();
	nav.h = *host;
	nav.through = -1;
	for (i = 0; i < HASH_SIZE; i++)
		nav.hash[i] = -1;
	nav.nodes = (node_t *) malloc (MAX_NODES * sizeof(node_t));
	if (!nav.nodes || !ReadEntities ())
	{
		Print ("nav: out of memory\n");
		Nav_Free ();
		return 0;
	}
	while (nav.h.solid && nav.num_blocks < MAX_BLOCKS && nav.h.solid (nav.num_blocks, nav.blocks[nav.num_blocks][0], nav.blocks[nav.num_blocks][1]))
		nav.num_blocks++;
	FindVolumes ();
	FindLiquids ();
	FindMovers ();
	FindActs ();

	rest.mover = -1;
	any = AnySpawn ();
	for (i = 0; i < nav.num_ents; i++)
	{
		move_t	m;

		if (!SpawnHere (&nav.ents[i], any))
			continue;
		StartMove (&m, nav.ents[i].origin);
		m.wet = Wet (m.pos);
		if (m.wet || FloorUnder (&rest, nav.ents[i].origin, m.pos))
			NodeAt (&rest, &m);
	}
	if (!nav.num_nodes)
	{
		Print ("nav: no spawn point to start from\n");
		Nav_Free ();
		return 0;
	}
	LiftNodes ();
	ExpandAll ();
	ItemNodes ();
	ExpandAll ();
	BoardLifts ();
	FindPairs ();
	LinkActs ();
	nav.ready = 1;
	return 1;
}

void Nav_PrintSummary (void)
{
	static const char	*kinds[] = { "solid", "door", "breakable", "lift" };
	static const char	*opens[] = { "touch", "shoot", "button or trigger", "locked (puzzle piece)" };
	int	count[NAV_NUM_LINKTYPES], i, a;

	if (!nav.ready)
		return;
	memset (count, 0, sizeof(count));
	for (i = 0; i < nav.num_links; i++)
		count[nav.links[i].type]++;
	Print ("%d points, %d links:", nav.num_nodes, nav.num_links);
	for (i = 0; i < NAV_NUM_LINKTYPES; i++)
		Print (" %s %d%s", Nav_LinkName ((nav_linktype_t) i), count[i], i + 1 < NAV_NUM_LINKTYPES ? "," : "\n");
	for (i = 0; i < nav.num_movers; i++)
	{
		const mover_t	*m = &nav.movers[i];
		int		by = 0;

		if (m->kind == MOVER_SOLID)
			continue;
		for (a = 0; a < nav.num_acts; a++)
			by += nav.opens[a][i];
		Print ("%s *%d (%s): opens by %s", kinds[m->kind], m->model, nav.ents[m->ent].classname, opens[m->opens]);
		if (m->opens == OPEN_ACT)
			Print (", %d found", by);
		Print ("\n");
	}
	if (nav.num_blocks)
		Print ("%d solid objects in the way (statues, barrels)\n", nav.num_blocks);
	if (nav.ignored)
		Print ("%d trains, crushers and trigger_push not looked at\n", nav.ignored);
	if (nav.full)
		Print ("WARNING: out of room, the graph is not complete\n");
}

void Nav_PrintRoute (const nav_leg_t *legs, int num, float seconds)
{
	int	i, j;

	Print ("start at %.0f %.0f %.0f\n", legs[0].pos[0], legs[0].pos[1], legs[0].pos[2]);
	for (i = 1; i < num; i = j)
	{
		float	len = Dist (legs[i - 1].pos, legs[i].pos);

		if (legs[i].press >= 0)
			Print ("use %s *%d\n", nav.ents[legs[i].press].classname, nav.ents[legs[i].press].model);
		for (j = i + 1; j < num && legs[j].type == legs[i].type && legs[j].speed == legs[i].speed && (legs[i].type == NAV_WALK || legs[i].type == NAV_SWIM) && legs[j].mover == legs[i].mover && legs[j].press < 0; j++)
			len += Dist (legs[j - 1].pos, legs[j].pos);
		Print ("%s", Nav_LinkName (legs[i].type));
		if (legs[i].mover >= 0)
			Print (legs[i].type == NAV_RIDE ? " %s *%d" : legs[i].boards ? " onto %s *%d" : " by way of %s *%d", nav.ents[legs[i].mover].classname, nav.ents[legs[i].mover].model);
		if (legs[i].type == NAV_WALK && legs[i].speed)
			Print (" slowly, a drop close by,");
		if (legs[i].type == NAV_JUMP)
			Print (" at %.0f units/s", legs[i].speed);
		if (legs[i].type == NAV_TELEPORT)
			Print (" (%s in at %.0f %.0f %.0f)", Nav_LinkName (legs[i].enter), legs[i].via[0], legs[i].via[1], legs[i].via[2]);
		Print (" to %.0f %.0f %.0f", legs[j - 1].pos[0], legs[j - 1].pos[1], legs[j - 1].pos[2]);
		if (legs[i].type != NAV_TELEPORT)
			Print (" (%.0f units)", len);
		Print ("\n");
	}
	Print ("%d points, about %.1f seconds\n", num, seconds);
}

/* Can that item, in the air, be had with the boots, and are there any? */
static int WithBoots (const ent_t *e, const float *from)
{
	float		mins[3], maxs[3];
	nav_leg_t	leap;
	int		i, n;

	for (i = 0; i < nav.num_ents && !Is (&nav.ents[i], "art_haste"); i++)
		;
	if (i == nav.num_ents || !(e->flags & 1))
		return 0;
	ItemBox (e, mins, maxs);
	n = Nav_LeapIn (mins, maxs, NAV_HASTE_SPEED, &leap);
	i = NodeNear (from, 1);
	if (n < 0 || i < 0)
		return 0;
	Search (i, -1);
	return search.st && Reached (n);
}

int Nav_Check (void)
{
	int		spawns[256], num_spawns = 0, num_items = 0, bad = 0, any, i, j;
	int		*items, *seen;

	if (!nav.ready)
		return 1;
	any = AnySpawn ();
	items = (int *) malloc (MAX_ENTS * sizeof(int));
	seen = (int *) calloc (MAX_ENTS, sizeof(int));
	if (!items || !seen)
	{
		free (items);
		free (seen);
		return 1;
	}
	for (i = 0; i < nav.num_ents; i++)
	{
		if (SpawnHere (&nav.ents[i], any) && num_spawns < 256)
			spawns[num_spawns++] = i;
		else if (IsItem (&nav.ents[i]))
			items[num_items++] = i;
	}
	for (i = 0; i < num_spawns; i++)
	{
		int	from = NodeNear (nav.ents[spawns[i]].origin, 1);

		if (from < 0)
		{
			Print ("spawn#%d: no floor found\n", i + 1);
			bad++;
			continue;
		}
		Search (from, -1);
		if (!search.st)
			break;
		for (j = 0; j < num_spawns; j++)
		{
			if (!ReachedSpawn (NodeNear (nav.ents[spawns[j]].origin, 0)))
			{
				Print ("no route from spawn#%d to spawn#%d\n", i + 1, j + 1);
				bad++;
			}
		}
		for (j = 0; j < num_items; j++)
			seen[j] += Reached (ItemNode (&nav.ents[items[j]]));
	}
	for (j = 0; j < num_items; j++)
	{
		const ent_t	*e = &nav.ents[items[j]];
		int		n = ItemNode (e), back = 0;

		if (n < 0 && num_spawns && WithBoots (e, nav.ents[spawns[0]].origin))
		{
			Print ("%s at %.0f %.0f %.0f: only with the boots of speed\n", e->classname, e->origin[0], e->origin[1], e->origin[2]);
			continue;
		}
		if (seen[j] < num_spawns)
		{
			Print ("%s at %.0f %.0f %.0f: reached from %d of %d spawns\n", e->classname, e->origin[0], e->origin[1], e->origin[2], seen[j], num_spawns);
			bad++;
		}
		if (n < 0 || !seen[j])
			continue;
		Search (n, -1);
		if (!search.st)
			break;
		for (i = 0; i < num_spawns; i++)
			back += ReachedSpawn (NodeNear (nav.ents[spawns[i]].origin, 0));
		if (!back)
		{
			Print ("%s at %.0f %.0f %.0f: no way back\n", e->classname, e->origin[0], e->origin[1], e->origin[2]);
			bad++;
		}
	}
	SearchFree ();
	Print ("%d spawns, %d items checked: %d problems\n", num_spawns, num_items, bad);
	free (items);
	free (seen);
	return bad;
}
