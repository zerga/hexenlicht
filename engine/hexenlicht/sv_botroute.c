/* sv_botroute.c -- a bot follows a route of the map's graph (nav.h)
 *
 * Story 11.6. sv_botmind.c decides where to; this says, frame by frame, what
 * a player has to do for the next leg: run, stay slow beside a drop, take a
 * run-up and jump at the leg's speed, swim, climb out, enter a teleporter,
 * use a button, wait for a door or a lift, stand on it.
 *
 * The points of the graph lie on a grid of 32 units in 8 directions, so
 * walking cuts corners: straight to the farthest point ahead that
 * Nav_Straight allows. A leg that takes too long fails the route; being
 * thrown off it (a blow, a teleporter) makes a new one to the same place.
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

#include "quakedef.h"
#include "nav.h"
#include "sv_botroute.h"

#define	CLAMP(lo, x, hi)	(((x) < (lo)) ? (lo) : ((x) > (hi)) ? (hi) : (x))

#define	MAX_LEGS	512
#define	LOOK_AHEAD	10	/* legs: at most this far a corner is cut */
#define	LOOK_TIME	0.1
#define	SLOW_SPEED	100	/* beside a drop, and onto a button */
#define	RUN_SPEED	400
#define	SWIM_SPEED	400	/* the server makes 0.7 of it */
#define	SLIDE_TIME	0.2f	/* how far ahead it looks for an edge */
#define	CARRIED		100	/* moved this far in a frame: a teleporter */
#define	OFF_ROUTE	80	/* from the leg's line */
#define	MAX_REPLANS	5	/* without getting nearer to the goal in between */
#define	REPLAN_WAIT	5	/* seconds: it hangs somewhere, or the lift doesn't stop */
#define	WAIT_LIFT	6	/* seconds for one to come */

typedef struct
{
	nav_leg_t	legs[MAX_LEGS];
	int		num;		/* 0 = no route */
	int		cur;		/* the leg it is on */
	int		goal;		/* point */
	nav_leg_t	leap;		/* from there, at something in the air */
	qboolean	leaps;
	float		seconds;	/* the whole route's */
	double		leg_end;	/* stuck after this */
	vec3_t		leg_from;	/* where it was when the leg began: not the point before, if a corner is cut */
	qboolean	started;	/* the leg's run-up or approach is done */
	qboolean	jumped;		/* the jump button has been pressed ... */
	qboolean	leapt;		/* ... and it is, or was, in the air */
	qboolean	waited;		/* for a lift: it has got more time */
	qboolean	pressed;	/* the leg's button has been used */
	double		look_time;
	vec3_t		last;		/* where it was in the frame before */
	qboolean	replan;		/* once it stands or swims */
	double		replan_time;	/* wanted since */
	int		replans;
	float		least;		/* the fewest seconds left so far */
} botroute_t;

static botroute_t	routes[MAX_CLIENTS];

static float Route_FlatDist (const float *a, const float *b)
{
	float	x = b[0] - a[0], y = b[1] - a[1];

	return sqrt (x * x + y * y);
}

static float Route_YawTo (const float *from, const float *to)
{
	return anglemod (atan2 (to[1] - from[1], to[0] - from[0]) * (180 / M_PI));
}

void BotRoute_Clear (int slot)
{
	routes[slot].num = 0;
}

float BotRoute_SecondsLeft (int slot)
{
	const botroute_t	*r = &routes[slot];

	return r->num ? r->seconds * (r->num - r->cur) / r->num : 0;
}

qboolean BotRoute_Swims (int slot)
{
	const botroute_t	*r = &routes[slot];
	int			i;

	/* the leg it is on or the next: at a pool's edge one begins as the other ends */
	for (i = r->cur; i < r->num && i < r->cur + 2; i++)
	{
		if (r->legs[i].type == NAV_SWIM || r->legs[i].type == NAV_CLIMB ||
			(r->legs[i].type == NAV_TELEPORT && r->legs[i].enter == NAV_SWIM))
			return true;
	}
	return false;
}

qboolean BotRoute_Leaps (int slot)
{
	const botroute_t	*r = &routes[slot];

	if (r->cur >= r->num || r->replan || !r->started)
		return false;
	return r->legs[r->cur].type == NAV_JUMP || r->legs[r->cur].type == NAV_FALL ||
		(r->legs[r->cur].type == NAV_TELEPORT && r->legs[r->cur].enter != NAV_WALK);
}

qboolean BotRoute_Busy (int slot)
{
	const botroute_t	*r = &routes[slot];
	const nav_leg_t		*leg = &r->legs[r->cur];

	return r->cur < r->num && (r->replan || r->waited || leg->type != NAV_WALK || leg->press >= 0);
}

int BotRoute_Goal (int slot)
{
	return routes[slot].num ? routes[slot].goal : -1;
}

/* Does a player who walks there touch the line from a to b (level, at some
 * height over the floor)? */
qboolean Route_Crosses (const float *from, const float *to, const float *a, const float *b)
{
	float	x = to[0] - from[0], y = to[1] - from[1], len = sqrt (x * x + y * y);
	float	dx = b[0] - a[0], dy = b[1] - a[1], across, t, u;

	if (len < 1)
		return false;
	x *= (len + 24) / len;		/* the player's box goes ahead */
	y *= (len + 24) / len;
	across = x * dy - y * dx;
	if (fabs (across) < 1)
		return false;		/* side by side */
	t = ((a[0] - from[0]) * dy - (a[1] - from[1]) * dx) / across;
	u = ((a[0] - from[0]) * y - (a[1] - from[1]) * x) / across;
	if (t < 0 || t > 1 || u < 0 || u > 1)
		return false;
	return fabs (from[2] + q_min(t, 1) * (to[2] - from[2]) + 28 - a[2]) < 60;
}

qboolean BotRoute_Crosses (int slot, const float *a, const float *b)
{
	const botroute_t	*r = &routes[slot];
	const float		*from = sv_player->v.origin;
	int			i;

	for (i = r->cur; i < r->num; i++)
	{
		if (r->legs[i].type == NAV_TELEPORT ? Route_Crosses (from, r->legs[i].via, a, b) :
							Route_Crosses (from, r->legs[i].pos, a, b))
			return true;
		from = r->legs[i].pos;
	}
	return false;
}

/* The next leg begins: how long may it take? */
static void Route_StartLeg (botroute_t *r, int leg)
{
	const nav_leg_t	*l;
	nav_entity_t	mover;
	float		dist, seconds;

	r->cur = leg;
	VectorCopy (sv_player->v.origin, r->leg_from);
	r->started = r->jumped = r->leapt = r->waited = r->pressed = false;
	if (leg >= r->num)
		return;
	l = &r->legs[leg];
	dist = Route_FlatDist (sv_player->v.origin, l->type == NAV_TELEPORT ? l->via : l->pos);
	if (l->type == NAV_SWIM)
		dist += fabs (l->pos[2] - sv_player->v.origin[2]);
	seconds = 1.5 + 2 * dist / ((l->speed > 0) ? l->speed : 200);
	if (l->type != NAV_WALK && l->type != NAV_SWIM)
		seconds += 2;		/* the approach, the fall */
	if (l->press >= 0)
		seconds += 4;
	if (l->mover >= 0)
	{
		Nav_Entity (l->mover, &mover);
		seconds += 3 + mover.travel;
	}
	r->leg_end = sv.time + seconds;
}

static qboolean Route_Make (botroute_t *r, int point)
{
	int	from = Nav_Point (sv_player->v.origin, 1);

	r->num = 0;
	r->replan = false;
	r->look_time = 0;
	r->goal = point;
	if (from < 0 || point < 0)
		return false;
	r->num = Nav_RoutePoints (from, point, r->legs, MAX_LEGS - 1, &r->seconds);
	if (r->num && r->leaps)
	{
		r->legs[r->num++] = r->leap;
		r->seconds += 1;
	}
	VectorCopy (sv_player->v.origin, r->last);
	Route_StartLeg (r, 0);
	return r->num > 0;
}

qboolean BotRoute_To (int slot, int point, const nav_leg_t *leap)
{
	routes[slot].leaps = (leap != NULL);
	if (leap)
		routes[slot].leap = *leap;
	routes[slot].replans = 0;
	routes[slot].least = 1e9f;
	return Route_Make (&routes[slot], point);
}

/* The way has to be found anew */
static void Route_Lost (botroute_t *r)
{
	r->replan = true;
	r->replan_time = sv.time;
}

/* The running map's edict of a brush entity, NULL once it is gone (broken) */
static edict_t *Route_Edict (int model)
{
	int	i;
	char	name[8];

	if (!model)
		return NULL;
	q_snprintf (name, sizeof(name), "*%i", model);
	for (i = svs.maxclients + 1; i < sv.num_edicts; i++)
	{
		edict_t	*ent = EDICT_NUM(i);

		if (!ent->free && ent->v.solid == SOLID_BSP && !strcmp (PR_GetString (ent->v.model), name))
			return ent;
	}
	return NULL;
}

/* A trigger that takes a hit; it has no model any more */
static edict_t *Route_HitTrigger (const nav_entity_t *trigger)
{
	int	i, j;

	for (i = svs.maxclients + 1; i < sv.num_edicts; i++)
	{
		edict_t	*ent = EDICT_NUM(i);

		if (ent->free || !ent->v.takedamage)
			continue;
		for (j = 0; j < 3 && fabs (ent->v.absmin[j] - trigger->mins[j]) < 2.5 && fabs (ent->v.absmax[j] - trigger->maxs[j]) < 2.5; j++)
			;
		if (j == 3)
			return ent;
	}
	return NULL;
}

/* Toward a place, slower near the end if it has to be met exactly */
static void Route_Head (botsteer_t *steer, const float *to, float speed, qboolean exact)
{
	float	dist = Route_FlatDist (sv_player->v.origin, to);

	steer->move = (dist > 1);
	steer->yaw = Route_YawTo (sv_player->v.origin, to);
	steer->speed = speed;
	if (exact)
	{
		const float	*vel = sv_player->v.velocity;
		float		most = q_max(40, dist * 5);

		steer->speed = q_min(speed, most);
		if (Route_FlatDist (vec3_origin, vel) > most + 60)
		{	/* friction alone takes 100 units to stop a run */
			steer->move = true;
			steer->yaw = Route_YawTo (vel, vec3_origin);
			steer->speed = 200;
		}
	}
}

/* Is there a floor to stand on? Not where a lift is away */
static qboolean Route_Floor (const float *pos)
{
	vec3_t	from, to;
	trace_t	trace;

	VectorCopy (pos, from);
	VectorCopy (pos, to);
	from[2] += 4;
	to[2] -= 8;
	trace = SV_Move (from, sv_player->v.mins, sv_player->v.maxs, to, MOVE_NOMONSTERS, sv_player);
	return !trace.startsolid && trace.fraction < 1;
}

/* A shut door or crate in the way that opens by a blow */
static int Route_InTheWay (const float *to)
{
	vec3_t	end;
	trace_t	trace;
	float	dist = Route_FlatDist (sv_player->v.origin, to), part;

	VectorCopy (sv_player->v.origin, end);
	if (dist > 1)
	{
		part = q_min(1, 40 / dist);
		end[0] += (to[0] - end[0]) * part;
		end[1] += (to[1] - end[1]) * part;
	}
	else
		end[2] -= 8;		/* it stands on it */
	trace = SV_Move (sv_player->v.origin, sv_player->v.mins, sv_player->v.maxs, end, MOVE_NOMONSTERS, sv_player);
	if (trace.fraction == 1 || !trace.ent || trace.ent == sv.edicts)
		return 0;
	if (trace.ent->v.solid != SOLID_BSP || !trace.ent->v.takedamage || trace.ent->v.health <= 0)
		return 0;
	return NUM_FOR_EDICT(trace.ent);
}

/* Uses the button or trigger that opens this leg. True = done */
static qboolean Route_Press (botroute_t *r, const nav_leg_t *leg, const float *start, botsteer_t *steer)
{
	const entvars_t	*v = &sv_player->v;
	nav_entity_t	button;
	edict_t		*ent;
	vec3_t		spot;
	int		i;

	Nav_Entity (leg->press, &button);
	if (!button.button && button.shoot)
	{
		ent = Route_HitTrigger (&button);
		if (!ent)
			return true;	/* it has been hit */
		steer->hit = NUM_FOR_EDICT(ent);
		return false;
	}
	if (!button.button)
	{	/* a trigger to stand in */
		if (v->absmax[0] > button.mins[0] && v->absmin[0] < button.maxs[0] &&
			v->absmax[1] > button.mins[1] && v->absmin[1] < button.maxs[1] &&
			v->absmax[2] > button.mins[2] && v->absmin[2] < button.maxs[2])
			return true;
		Route_Head (steer, start, SLOW_SPEED * 2, true);
		return false;
	}
	ent = Route_Edict (button.model);
	if (!ent || VectorLength (ent->v.velocity) > 0)
		return true;		/* it goes in, or has gone */
	for (i = 0; i < 3; i++)
	{	/* pushed in already: absmin is a unit wider than the box */
		if (fabs (ent->v.absmin[i] - button.mins[i]) > 2.5)
			return true;
	}
	if (button.shoot)
	{
		if (!ent->v.takedamage)
			return true;
		steer->hit = NUM_FOR_EDICT(ent);
		return false;
	}
	for (i = 0; i < 2; i++)
	{
		spot[i] = (button.mins[i] + button.maxs[i]) / 2;
		if (v->origin[i] > button.mins[i] && v->origin[i] < button.maxs[i])
			spot[i] = v->origin[i];
	}
	spot[2] = v->origin[2];
	Route_Head (steer, spot, SLOW_SPEED * 2, false);
	return false;
}

/* Is that leg nothing but walking on open floor? */
static qboolean Route_Plain (const nav_leg_t *leg)
{
	return leg->type == NAV_WALK && leg->press < 0 && leg->mover < 0 && !leg->boards && !leg->speed;
}

/* Straight to a point farther on, if nothing is in the way */
static void Route_CutCorner (botroute_t *r)
{
	int	last = r->cur, i;

	if (sv.time < r->look_time || !((int)sv_player->v.flags & FL_ONGROUND))
		return;
	r->look_time = sv.time + LOOK_TIME;
	if (r->cur && !Route_Plain (&r->legs[r->cur]))
		return;
	while (last + 1 < r->num && last < r->cur + LOOK_AHEAD && Route_Plain (&r->legs[last + 1]))
		last++;
	for (i = last; i > r->cur; i -= (i - r->cur + 1) / 2)
	{
		if (Nav_Straight (sv_player->v.origin, r->legs[i].pos))
		{
			Route_StartLeg (r, i);
			return;
		}
	}
}

/* Through the air: to the start, a run-up for a jump, then on at the leg's
 * own speed until it lands. True = landed */
static qboolean Route_Air (botroute_t *r, const nav_leg_t *leg, nav_linktype_t type, const float *start, const float *to, botsteer_t *steer)
{
	const entvars_t	*v = &sv_player->v;
	qboolean	onground = ((int)v->flags & FL_ONGROUND) != 0;
	float		len = Route_FlatDist (start, to), dir[2], along, aside, runup;
	vec3_t		back;

	if (len < 1 && type == NAV_JUMP)
	{	/* straight up, at something in the air */
		if (r->leapt && onground)
			return true;
		Route_Head (steer, start, SLOW_SPEED, true);
		if (!onground && r->jumped)
			r->leapt = true;
		else if (onground && Route_FlatDist (v->origin, start) < 8 && Route_FlatDist (vec3_origin, v->velocity) < 60)
			steer->jump = r->jumped = r->started = true;
		return false;
	}
	if (len < 1)
	{	/* straight down, through a trapdoor */
		if (onground && fabs (v->origin[2] - to[2]) < 24)
			return true;
		Route_Head (steer, start, SLOW_SPEED, true);
		if (onground && leg->mover >= 0)
			steer->hit = Route_InTheWay (v->origin);
		return false;
	}
	dir[0] = (to[0] - start[0]) / len;
	dir[1] = (to[1] - start[1]) / len;
	along = (v->origin[0] - start[0]) * dir[0] + (v->origin[1] - start[1]) * dir[1];
	aside = (v->origin[1] - start[1]) * dir[0] - (v->origin[0] - start[0]) * dir[1];
	runup = (type == NAV_JUMP) ? NAV_RUNUP(leg->speed) : 0;

	if (!r->started)
	{
		VectorCopy (start, back);
		back[0] -= dir[0] * runup;
		back[1] -= dir[1] * runup;
		if (Route_FlatDist (v->origin, back) > 5 || Route_FlatDist (vec3_origin, v->velocity) > 60)
		{
			Route_Head (steer, back, SLOW_SPEED * 2, true);
			return false;
		}
		if (leg->speed >= NAV_HASTE_SPEED && (v->hasted <= 1 || v->haste_time < sv.time + 2))
		{	/* not before: they last 30 s */
			steer->haste = true;
			return false;
		}
		r->started = true;
	}
	if (onground && v->origin[2] > to[2] + 24 && Route_FlatDist (v->origin, to) < 32 &&
		v->groundentity && PROG_TO_EDICT(v->groundentity) != sv.edicts)
	{	/* onto a lift that is still up: it goes down with it */
		if (!r->waited)
			r->leg_end += WAIT_LIFT;
		r->waited = true;
		return false;
	}
	if (r->waited && onground)
		return true;
	if (r->leapt && (onground || v->waterlevel >= 2))
		return true;
	if (type == NAV_JUMP && !r->leapt && onground && along >= -leg->speed * host_frametime / 2)
		steer->jump = r->jumped = true;
	if (!onground && (r->jumped || v->origin[2] < start[2] - 4))
		r->leapt = true;
	/* back onto the line, not just at the end of it */
	back[0] = start[0] + dir[0] * (along + 48) - dir[1] * aside * 0.2f;
	back[1] = start[1] + dir[1] * (along + 48) + dir[0] * aside * 0.2f;
	if (along + 48 > len)
	{
		back[0] = to[0];
		back[1] = to[1];
	}
	Route_Head (steer, back, leg->speed, false);
	if (onground && leg->mover >= 0)
		steer->hit = Route_InTheWay (back);
	return false;
}

/* A run slides on for up to 100 units: in a turn it steers against that, and
 * stops when it would slide over an edge */
static void Route_Turn (const botroute_t *r, botsteer_t *steer)
{
	const entvars_t	*v = &sv_player->v;
	float		speed = Route_FlatDist (vec3_origin, v->velocity), low = v->origin[2], yaw = steer->yaw * (M_PI / 180);
	vec3_t		ahead, end, feet, want;
	trace_t		trace;
	int		i;

	if (speed < 120 || !((int)v->flags & FL_ONGROUND))
		return;
	for (i = r->cur; i < r->num && i < r->cur + 4; i++)
		low = q_min(low, r->legs[i].pos[2]);

	VectorCopy (v->origin, ahead);
	ahead[2] += 18;
	VectorMA (ahead, SLIDE_TIME, v->velocity, end);
	end[2] = ahead[2];
	trace = SV_Move (ahead, sv_player->v.mins, sv_player->v.maxs, end, MOVE_NOMONSTERS, sv_player);
	if (trace.fraction == 1)
	{
		VectorCopy (end, ahead);
		end[2] = low - 30;
		trace = SV_Move (ahead, sv_player->v.mins, sv_player->v.maxs, end, MOVE_NOMONSTERS, sv_player);
		VectorCopy (trace.endpos, feet);
		feet[2] += 4;
		i = SV_PointContents (feet);
		if (trace.fraction == 1 || i == CONTENTS_LAVA || i == CONTENTS_SLIME)
		{
			steer->yaw = Route_YawTo (v->velocity, vec3_origin);
			steer->speed = 300;
			steer->move = true;
			return;
		}
	}

	want[0] = 2 * steer->speed * cos (yaw) - v->velocity[0];
	want[1] = 2 * steer->speed * sin (yaw) - v->velocity[1];
	if (steer->move && Route_FlatDist (vec3_origin, want) > 20)
		steer->yaw = Route_YawTo (vec3_origin, want);
}

/* One frame of the leg. True = it is done */
static qboolean Route_Leg (botroute_t *r, float run_speed, botsteer_t *steer)
{
	const entvars_t	*v = &sv_player->v;
	const nav_leg_t	*leg = &r->legs[r->cur];
	const float	*start = r->cur ? r->legs[r->cur - 1].pos : v->origin;
	nav_linktype_t	type = (leg->type == NAV_TELEPORT) ? leg->enter : leg->type;
	const float	*to = (leg->type == NAV_TELEPORT) ? leg->via : leg->pos;
	float		dist = Route_FlatDist (v->origin, to), high = to[2] - v->origin[2];
	qboolean	last = (r->cur + 1 == r->num), exact;

	if (leg->press >= 0 && !r->pressed)
	{
		if (!Route_Press (r, leg, start, steer))
			return false;
		r->pressed = true;
	}

	if (type == NAV_WALK && !r->cur && v->waterlevel >= 2 && !((int)v->flags & FL_ONGROUND))
		type = NAV_SWIM;	/* it is in the water already */

	switch (type)
	{
	case NAV_FALL:
	case NAV_JUMP:
		return Route_Air (r, leg, type, start, to, steer) && leg->type != NAV_TELEPORT;

	case NAV_SWIM:
		if (leg->type != NAV_TELEPORT && dist < 16 && fabs (high) < 16)
			return true;
		Route_Head (steer, to, SWIM_SPEED, false);
		{
			float	all = sqrt (dist * dist + high * high);

			steer->speed = SWIM_SPEED * dist / q_max(all, 1);
			steer->up = SWIM_SPEED * high / q_max(all, 1);
			if (all < 40)
			{
				steer->speed *= 0.5f;
				steer->up *= 0.5f;
			}
		}
		return false;

	case NAV_CLIMB:
		if (((int)v->flags & FL_ONGROUND) && v->waterlevel < 2 && fabs (high) < 24)
			return true;
		steer->move = true;
		steer->yaw = Route_YawTo (start, to);
		steer->speed = 200;
		steer->jump = true;
		steer->face = true;
		return false;

	case NAV_RIDE:
		if (fabs (high) < 4 && ((int)v->flags & FL_ONGROUND))
			return true;
		if (dist > 8)
			Route_Head (steer, to, SLOW_SPEED, true);
		return false;

	default:
		break;
	}

	/* walking */
	exact = !last && !Route_Plain (leg + 1);
	if (exact || dist < 250)
		run_speed = q_min(run_speed, RUN_SPEED);	/* with the boots: only where there is room */
	if (leg->type != NAV_TELEPORT && dist < (exact ? 8 : 24) && fabs (high) < 32)
		return true;
	if (dist < 80 && leg->type != NAV_TELEPORT && (leg->mover < 0 || leg->boards) && !Route_Floor (to))
	{	/* the lift isn't there: beside its way. (A shut door is walked into.) */
		if (!r->waited)
			r->leg_end += WAIT_LIFT;
		r->waited = true;
		if (r->cur && Route_Floor (start))
			Route_Head (steer, start, SLOW_SPEED * 2, true);
		else
		{	/* in its shaft: out, or it can't come down */
			steer->move = true;
			steer->yaw = Route_YawTo (to, v->origin);
			steer->speed = SLOW_SPEED * 2;
		}
		return false;
	}
	Route_Head (steer, to, leg->speed ? leg->speed : run_speed, exact);
	Route_Turn (r, steer);
	if (leg->mover >= 0)
		steer->hit = Route_InTheWay (to);
	steer->plain = !exact && Route_Plain (leg);
	return false;
}

/* Off the line of the leg it walks? In the air nothing can be done about it */
static qboolean Route_Off (const botroute_t *r)
{
	const entvars_t	*v = &sv_player->v;
	const nav_leg_t	*leg = &r->legs[r->cur];
	const float	*a;
	vec3_t		near_spot;
	float		len, along;

	if (r->cur && v->waterlevel >= 2 && !((int)v->flags & FL_ONGROUND) &&
		(leg->type == NAV_WALK || ((leg->type == NAV_FALL || leg->type == NAV_JUMP) && !r->started)))
		return true;		/* fell in */
	if (!r->cur && ((int)v->flags & FL_ONGROUND) && v->origin[2] < leg->pos[2] - 26)
		return true;
	if (!r->cur || !((int)v->flags & FL_ONGROUND) || (leg->type != NAV_WALK && !(leg->type == NAV_FALL && !r->started)))
		return false;
	a = r->leg_from;
	if (v->origin[2] < q_min(a[2], leg->pos[2]) - 26)
		return true;
	len = Route_FlatDist (a, leg->pos);
	if (len < 1)
		return Route_FlatDist (v->origin, a) > OFF_ROUTE;
	along = ((v->origin[0] - a[0]) * (leg->pos[0] - a[0]) + (v->origin[1] - a[1]) * (leg->pos[1] - a[1])) / len;
	along = CLAMP(0, along, len) / len;
	near_spot[0] = a[0] + (leg->pos[0] - a[0]) * along;
	near_spot[1] = a[1] + (leg->pos[1] - a[1]) * along;
	near_spot[2] = 0;
	return Route_FlatDist (v->origin, near_spot) > OFF_ROUTE;
}

/* A lift can start before the bot is where the ride was to begin: it rides then */
static void Route_Carried (botroute_t *r)
{
	const entvars_t	*v = &sv_player->v;
	edict_t		*ground;
	nav_entity_t	lift;
	int		i;

	if (!((int)v->flags & FL_ONGROUND) || !v->groundentity || fabs (v->origin[2] - r->legs[r->cur].pos[2]) < 6)
		return;
	ground = PROG_TO_EDICT(v->groundentity);
	for (i = r->cur + 1; i < r->num && i < r->cur + LOOK_AHEAD && r->legs[i - 1].type == NAV_WALK; i++)
	{
		if (r->legs[i].type != NAV_RIDE)
			continue;
		Nav_Entity (r->legs[i].mover, &lift);
		if (Route_Edict (lift.model) == ground)
		{
			Route_StartLeg (r, i);
			r->pressed = true;
		}
		return;
	}
}

botroute_state_t BotRoute_Follow (int slot, float run_speed, botsteer_t *steer)
{
	botroute_t	*r = &routes[slot];
	const entvars_t	*v = &sv_player->v;
	vec3_t		moved;

	memset (steer, 0, sizeof(*steer));
	if (!r->num)
		return route_none;

	VectorSubtract (v->origin, r->last, moved);
	VectorCopy (v->origin, r->last);
	if (VectorLength (moved) > CARRIED)
	{
		Route_Lost (r);
		r->replans--;		/* as it should be */
	}
	else if (!r->replan && Route_Off (r))
		Route_Lost (r);

	if (r->replan)
	{
		if (sv.time - r->replan_time > REPLAN_WAIT)
		{
			r->num = 0;
			return route_failed;
		}
		if (!((int)v->flags & FL_ONGROUND) && v->waterlevel < 2)
			return route_follows;	/* lets it fall */
		if (v->groundentity && PROG_TO_EDICT(v->groundentity)->v.velocity[2])
			return route_follows;	/* on a lift: when it stops */
		if (++r->replans > MAX_REPLANS || !Route_Make (r, r->goal))
		{
			r->num = 0;
			return route_failed;
		}
	}

	if (r->cur < r->num)
	{
		Route_CutCorner (r);
		Route_Carried (r);
	}
	while (r->cur < r->num && Route_Leg (r, run_speed, steer))
	{
		if ((r->legs[r->cur].type == NAV_JUMP || r->legs[r->cur].type == NAV_FALL) &&
			(fabs (v->origin[2] - r->legs[r->cur].pos[2]) > 24 || Route_FlatDist (v->origin, r->legs[r->cur].pos) > 64))
		{	/* landed elsewhere */
			Route_Lost (r);
			return route_follows;
		}
		Route_StartLeg (r, r->cur + 1);
		if (BotRoute_SecondsLeft (slot) < r->least - 1)
		{
			r->least = BotRoute_SecondsLeft (slot);
			r->replans = 0;
		}
		memset (steer, 0, sizeof(*steer));
	}
	if (r->cur >= r->num)
	{
		r->num = 0;
		return route_arrived;
	}
	if (sv.time > r->leg_end)
	{
		r->num = 0;
		return route_failed;
	}
	return route_follows;
}
