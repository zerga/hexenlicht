/* nav_cmds.c -- a bot's routes in the game: console commands
 *
 * Story 11.3 (E11, a prototype). nav_gen.c finds the routes; this hands it
 * the running server's map: traces by SV_RecursiveHullCheck through hull 1,
 * the standing player's, contents by SV_PointContents, the entity text the
 * server spawned from. On the machine that runs the server only:
 *	nav_build			make the graph again (else made by the
 *					first command that needs it on a map)
 *	nav_check			its size, the doors and lifts, and what
 *					can't be reached from the spawn points
 *	nav_route <from> <to>		the way, leg by leg
 *	nav_show <from> <to>		the same, drawn with particles: green
 *					walk, yellow fall, red jump, blue swim
 *					and climb, white teleport and ride
 *	nav_hide			the drawn routes away
 * A place is here (the first player), x,y,z, spawn#2 or an entity's class
 * name, wp_weapon2#1. nav_check and nav_route also work with -dedicated;
 * nav_show needs the game's window.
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

#define MAX_LEGS	4096

extern cvar_t		sv_gravity;		/* sv_phys.c */

static char		built_map[MAX_QPATH];
static int		built_flags;
static int		built_count;		/* graphs made: a new one has other points */
static nav_leg_t	legs[MAX_LEGS];


/* ==========================================================================
 * The map, for nav_gen.c
 * ========================================================================== */

static void HostTrace (int model, const float *start, const float *end, nav_trace_t *out)
{
	hull_t	*hull = &sv.models[model + 1]->hulls[1];	/* sv.models[1] is the world */
	trace_t	tr;
	vec3_t	a, b;

	memset (&tr, 0, sizeof(tr));
	tr.fraction = 1;
	tr.allsolid = true;
	VectorCopy (start, a);
	VectorCopy (end, b);
	a[2] -= hull->clip_mins[2];	/* SV_HullForEntity's offset, the player's mins being 0 there */
	b[2] -= hull->clip_mins[2];
	VectorCopy (b, tr.endpos);
	SV_RecursiveHullCheck (hull, hull->firstclipnode, 0, 1, a, b, &tr);
	out->fraction = tr.fraction;
	out->startsolid = tr.startsolid;
	VectorCopy (tr.plane.normal, out->normal);
	VectorCopy (tr.endpos, out->endpos);
	out->endpos[2] += hull->clip_mins[2];
}

static int HostContents (const float *p)
{
	vec3_t	v;

	VectorCopy (p, v);
	return SV_PointContents (v);
}

static int HostLeaf (int i, float *mins, float *maxs)
{
#if defined(SERVERONLY)		/* sv_model.c keeps no boxes: liquids may be anywhere */
	VectorSet (mins, -4096, -4096, -4096);
	VectorSet (maxs, 4096, 4096, 4096);
	return i == 0;
#else
	const mleaf_t	*leaf;

	if (i >= sv.worldmodel->numleafs)
		return 0;
	leaf = &sv.worldmodel->leafs[i + 1];		/* 0 is the solid one */
	if (leaf->contents > CONTENTS_WATER || leaf->contents == CONTENTS_SKY)
		return -1;
	VectorCopy (leaf->minmaxs, mins);
	VectorCopy (leaf->minmaxs + 3, maxs);
	return 1;
#endif
}

static void HostBounds (int model, float *mins, float *maxs)
{
	VectorCopy (sv.models[model + 1]->mins, mins);
	VectorCopy (sv.models[model + 1]->maxs, maxs);
}

/* the entities that stand in the way for good: no players, no monsters, no
 * missiles (they have an owner) */
static int HostSolid (int i, float *mins, float *maxs)
{
	int	n;

	for (n = svs.maxclients + 1; n < sv.num_edicts; n++)
	{
		const edict_t	*e = EDICT_NUM(n);

		if (e->free || (e->v.solid != SOLID_BBOX && e->v.solid != SOLID_SLIDEBOX) || ((int) e->v.flags & (FL_MONSTER|FL_CLIENT)) || e->v.owner)
			continue;
		if (i--)
			continue;
		VectorAdd (e->v.origin, e->v.mins, mins);
		VectorAdd (e->v.origin, e->v.maxs, maxs);
		return 1;
	}
	return 0;
}

static void HostPrint (const char *text)
{
	Con_Printf ("%s", text);
}

/* the spawnflags ED_LoadFromFile leaves out; single player leaves things out
 * by class too, which bots don't play in */
static int SkipFlags (void)
{
	int	flags = current_skill <= 0 ? SPAWNFLAG_NOT_EASY : current_skill == 1 ? SPAWNFLAG_NOT_MEDIUM : SPAWNFLAG_NOT_HARD;

	if (deathmatch.integer)
		return flags | SPAWNFLAG_NOT_DEATHMATCH;
	return flags | (coop.integer ? SPAWNFLAG_NOT_COOP : SPAWNFLAG_NOT_SINGLE);
}

static qboolean Build (void)
{
	nav_host_t	host;
	double		start;

	memset (&host, 0, sizeof(host));
	host.trace = HostTrace;
	host.contents = HostContents;
	host.leaf = HostLeaf;
	host.bounds = HostBounds;
	host.solid = HostSolid;
	host.print = HostPrint;
	host.num_models = sv.worldmodel->numsubmodels;
	host.entities = sv.worldmodel->entities;
	host.coop = !deathmatch.integer;
	host.skip_flags = SkipFlags ();
	host.gravity = sv_gravity.value;

	built_map[0] = 0;
	start = Sys_DoubleTime ();
	if (!Nav_Build (&host))
		return false;
	q_strlcpy (built_map, sv.name, sizeof(built_map));
	built_flags = host.skip_flags;
	built_count++;
	Con_Printf ("nav: %s's routes made in %.2f seconds\n", sv.name, Sys_DoubleTime () - start);
	return true;
}

static qboolean IsBuilt (void)
{
	return Nav_Ready () && !strcmp (built_map, sv.name) && built_flags == SkipFlags ();
}

/* the graph of the map being played, made now if there is none */
static qboolean Ready (void)
{
	if (cmd_source != src_command)
		return false;
	if (!sv.active)
	{
		Con_Printf ("Only while this machine runs a map\n");
		return false;
	}
	return IsBuilt () || Build ();
}

/* for the bots: a number that changes with the graph, 0 = this map has none.
 * One that can't be made is tried once a map, not once a frame */
int HL_NavGraph (void)
{
	static char	failed_map[MAX_QPATH];

	if (IsBuilt ())
		return built_count;
	if (!strcmp (failed_map, sv.name))
		return 0;
	if (Build ())
	{
		failed_map[0] = 0;
		return built_count;
	}
	q_strlcpy (failed_map, sv.name, sizeof(failed_map));
	return 0;
}


/* ==========================================================================
 * Commands
 * ========================================================================== */

static qboolean Place (const char *text, float *pos)
{
	if (!q_strcasecmp (text, "here"))
	{
		if (!svs.clients[0].active || !svs.clients[0].spawned)
		{
			Con_Printf ("No player in the map\n");
			return false;
		}
		VectorCopy (svs.clients[0].edict->v.origin, pos);
		return true;
	}
	if (Nav_FindPlace (text, pos))
		return true;
	Con_Printf ("No place \"%s\" in this map\n", text);
	return false;
}

/* the route the command asks for; its number of legs, 0 = none */
static int Route (float *seconds)
{
	vec3_t	from, to;
	int	num;

	if (Cmd_Argc () != 3)
	{
		Con_Printf ("%s <from> <to>: here, x,y,z, spawn#2 or a class name as wp_weapon2#1\n", Cmd_Argv (0));
		return 0;
	}
	if (!Ready () || !Place (Cmd_Argv (1), from) || !Place (Cmd_Argv (2), to))
		return 0;
	num = Nav_Route (from, to, legs, MAX_LEGS, seconds);
	if (!num)
		Con_Printf ("No route found\n");
	return num;
}

static void Nav_Build_f (void)
{
	if (cmd_source != src_command)
		return;
	built_map[0] = 0;
	if (Ready ())
		Nav_PrintSummary ();
}

static void Nav_Check_f (void)
{
	if (!Ready ())
		return;
	Nav_PrintSummary ();
	Nav_Check ();
}

static void Nav_Route_f (void)
{
	float	seconds;
	int	num = Route (&seconds);

	if (num)
		Nav_PrintRoute (legs, num, seconds);
}


#if !defined(SERVERONLY)

#define NAV_DIE		88888.0f	/* tells our particles from others */
#define DOT_SPACING	8.0f
#define DOT_HEIGHT	24.0f

/* r_part.c's pool, which has no way to add a particle that stays */
extern particle_t	*active_particles, *free_particles;

/* the palette's nearest color */
static int NearestColor (int r, int g, int b)
{
	int	i, best = 0, best_dist = 1 << 30;

	for (i = 0; i < 255; i++)
	{
		const byte	*c = (const byte *) &d_8to24table[i];
		int		d = (c[0] - r) * (c[0] - r) + (c[1] - g) * (c[1] - g) + (c[2] - b) * (c[2] - b);

		if (d < best_dist)
		{
			best_dist = d;
			best = i;
		}
	}
	return best;
}

static qboolean AddDot (const vec3_t org, int color)
{
	particle_t	*p = free_particles;

	if (!p)
		return false;
	free_particles = p->next;
	p->next = active_particles;
	active_particles = p;
	p->die = NAV_DIE;
	p->color = color;
	p->type = pt_static;
	VectorClear (p->vel);
	VectorCopy (org, p->org);
	return true;
}

static void Nav_Hide_f (void)
{
	particle_t	*p;

	for (p = active_particles; p; p = p->next)
	{
		if (p->type == pt_static && p->die == NAV_DIE)
			p->die = -1;		/* freed by the next frame */
	}
}

static void Nav_Show_f (void)
{
	int	colors[NAV_NUM_LINKTYPES];
	float	seconds, len, d;
	int	num, i;
	vec3_t	dir, org;

	if (cls.state != ca_connected)
	{
		Con_Printf ("Not in a game\n");
		return;
	}
	num = Route (&seconds);
	if (!num)
		return;
	Nav_PrintRoute (legs, num, seconds);

	colors[NAV_WALK] = NearestColor (0, 255, 0);
	colors[NAV_FALL] = NearestColor (255, 255, 0);
	colors[NAV_JUMP] = NearestColor (255, 0, 0);
	colors[NAV_SWIM] = colors[NAV_CLIMB] = NearestColor (0, 0, 255);
	colors[NAV_TELEPORT] = colors[NAV_RIDE] = NearestColor (255, 255, 255);
	for (i = 1; i < num; i++)
	{
		VectorSubtract (legs[i].pos, legs[i - 1].pos, dir);
		len = VectorNormalize (dir);
		for (d = 0; d < len; d += legs[i].type == NAV_TELEPORT ? DOT_SPACING * 4 : DOT_SPACING)
		{
			VectorMA (legs[i - 1].pos, d, dir, org);
			org[2] += DOT_HEIGHT;
			if (!AddDot (org, colors[legs[i].type]))
			{
				Con_Printf ("Not enough free particles for all of it (nav_hide, -particles)\n");
				return;
			}
		}
	}
}

#endif	/* !SERVERONLY */

/* from SV_Init, so a dedicated server has the commands too */
void HL_InitNav (void)
{
	Cmd_AddCommand ("nav_build", Nav_Build_f);
	Cmd_AddCommand ("nav_check", Nav_Check_f);
	Cmd_AddCommand ("nav_route", Nav_Route_f);
#if !defined(SERVERONLY)
	Cmd_AddCommand ("nav_show", Nav_Show_f);
	Cmd_AddCommand ("nav_hide", Nav_Hide_f);
#endif
}
