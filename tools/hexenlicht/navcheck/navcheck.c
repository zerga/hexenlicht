/* navcheck.c -- the bot's routes through a .bsp file, without the game
 *
 * Story 11.3. Runs engine/hexenlicht/nav_gen.c, the code the game runs, on a
 * map file (Hexen II's version 29):
 *	navcheck map.bsp [-coop] [-skill 0-3] [-ent file.ent] check
 *	navcheck map.bsp [-coop] [-skill 0-3] [-ent file.ent] route <from> <to> [must contain ...]
 * The skill is 1 without -skill, as the game's. Places as the game's nav_route: "x,y,z", spawn#2, wp_weapon2. "must
 * contain" are kinds of legs (jump, ride, swim, "climb out", teleport, use,
 * or part of a line); the exit code is 1 if one is missing, if there is no
 * route, or if check finds problems. The hull trace is world.c's
 * SV_RecursiveHullCheck.
 *
 * Copyright (C) 1996-1997  Id Software, Inc.
 * Copyright (C) 1997-1998  Raven Software Corp.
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
#include "nav.h"

#define DIST_EPSILON	0.03125f
#define SOLID		-2
#define MAX_LEGS	4096

/* common/bspfile.h's layouts */
typedef struct { int ofs, len; } lump_t;
typedef struct { float normal[3], dist; int type; } dplane_t;
typedef struct { int planenum; short children[2]; } dclipnode_t;
typedef struct { int planenum; short children[2]; short mins[3], maxs[3]; unsigned short firstface, numfaces; } dnode_t;
typedef struct { int contents, visofs; short mins[3], maxs[3]; unsigned short firstmark, nummark; unsigned char ambient[4]; } dleaf_t;
typedef struct { float mins[3], maxs[3], origin[3]; int headnode[8]; int visleafs, firstface, numfaces; } dmodel_t;

enum { LUMP_ENTITIES = 0, LUMP_PLANES = 1, LUMP_NODES = 5, LUMP_CLIPNODES = 9, LUMP_LEAFS = 10, LUMP_MODELS = 14 };

static dplane_t		*planes;
static dclipnode_t	*clipnodes;
static dnode_t		*nodes;
static dleaf_t		*leafs;
static dmodel_t		*models;
static int		num_planes, num_clipnodes, num_nodes, num_leafs;
static char		output[65536];		/* the route's text, for "must contain" */

static float PlaneDist (int num, const float *p)
{
	const dplane_t	*pl;

	if (num < 0 || num >= num_planes)
	{
		fprintf (stderr, "navcheck: bad plane number\n");
		exit (2);
	}
	pl = &planes[num];
	return (float) ((double) p[0] * pl->normal[0] + (double) p[1] * pl->normal[1] + (double) p[2] * pl->normal[2] - pl->dist);
}

static const dclipnode_t *ClipNode (int num)
{
	if (num >= num_clipnodes)
	{
		fprintf (stderr, "navcheck: bad clip node number\n");
		exit (2);
	}
	return &clipnodes[num];
}

static int HullContents (int num, const float *p)
{
	while (num >= 0)
		num = ClipNode (num)->children[PlaneDist (ClipNode (num)->planenum, p) < 0];
	return num;
}

static int HullCheck (int head, int num, float p1f, float p2f, const float *p1, const float *p2, nav_trace_t *tr, int *allsolid)
{
	const dclipnode_t	*node;
	float			t1, t2, frac, mid[3], midf;
	int			i, side;

	if (num < 0)
	{
		if (num != SOLID)
			*allsolid = 0;
		else
			tr->startsolid = 1;
		return 1;
	}
	node = ClipNode (num);
	t1 = PlaneDist (node->planenum, p1);
	t2 = PlaneDist (node->planenum, p2);
	if (t1 >= 0 && t2 >= 0)
		return HullCheck (head, node->children[0], p1f, p2f, p1, p2, tr, allsolid);
	if (t1 < 0 && t2 < 0)
		return HullCheck (head, node->children[1], p1f, p2f, p1, p2, tr, allsolid);

	side = t1 < 0;
	frac = side ? (t1 + DIST_EPSILON) / (t1 - t2) : (t1 - DIST_EPSILON) / (t1 - t2);
	if (frac < 0)
		frac = 0;
	else if (frac > 1)
		frac = 1;
	midf = p1f + (p2f - p1f) * frac;
	for (i = 0; i < 3; i++)
		mid[i] = p1[i] + frac * (p2[i] - p1[i]);
	if (!HullCheck (head, node->children[side], p1f, midf, p1, mid, tr, allsolid))
		return 0;
	if (HullContents (node->children[side ^ 1], mid) != SOLID)
		return HullCheck (head, node->children[side ^ 1], midf, p2f, mid, p2, tr, allsolid);
	if (*allsolid)
		return 0;
	for (i = 0; i < 3; i++)
		tr->normal[i] = side ? -planes[node->planenum].normal[i] : planes[node->planenum].normal[i];
	while (HullContents (head, mid) == SOLID)
	{
		frac -= 0.1f;
		if (frac < 0)
			break;
		midf = p1f + (p2f - p1f) * frac;
		for (i = 0; i < 3; i++)
			mid[i] = p1[i] + frac * (p2[i] - p1[i]);
	}
	tr->fraction = midf;
	memcpy (tr->endpos, mid, sizeof(mid));
	return 0;
}

static void HostTrace (int model, const float *start, const float *end, nav_trace_t *tr)
{
	float	a[3], b[3];
	int	allsolid = 1, head = models[model].headnode[1];

	memset (tr, 0, sizeof(*tr));
	tr->fraction = 1;
	memcpy (tr->endpos, end, sizeof(tr->endpos));
	memcpy (a, start, sizeof(a));
	memcpy (b, end, sizeof(b));
	a[2] += 24;		/* hull 1's clip_mins, SV_HullForEntity's offset */
	b[2] += 24;
	HullCheck (head, head, 0, 1, a, b, tr, &allsolid);
	if (tr->fraction != 1)
		tr->endpos[2] -= 24;
}

static int HostContents (const float *p)
{
	int	num = models[0].headnode[0], c;

	while (num >= 0)
	{
		if (num >= num_nodes)
		{
			fprintf (stderr, "navcheck: bad node number\n");
			exit (2);
		}
		num = nodes[num].children[PlaneDist (nodes[num].planenum, p) < 0];
	}
	if (-1 - num >= num_leafs)
	{
		fprintf (stderr, "navcheck: bad leaf number\n");
		exit (2);
	}
	c = leafs[-1 - num].contents;
	return (c <= -9 && c >= -14) ? -3 : c;		/* currents */
}

static int HostLeaf (int i, float *mins, float *maxs)
{
	int	j;

	if (i >= num_leafs)
		return 0;
	if (leafs[i].contents > -3 || leafs[i].contents == -6)		/* sky */
		return -1;
	for (j = 0; j < 3; j++)
	{
		mins[j] = leafs[i].mins[j];
		maxs[j] = leafs[i].maxs[j];
	}
	return 1;
}

static void HostBounds (int model, float *mins, float *maxs)
{
	int	i;

	for (i = 0; i < 3; i++)
	{
		mins[i] = models[model].mins[i] - 1;	/* Mod_LoadSubmodels */
		maxs[i] = models[model].maxs[i] + 1;
	}
}

static void HostPrint (const char *text)
{
	fputs (text, stdout);
	strncat (output, text, sizeof(output) - strlen (output) - 1);
}

static char *ReadFile_ (const char *path, long *size)
{
	FILE	*f = fopen (path, "rb");
	char	*data;

	if (!f)
	{
		fprintf (stderr, "navcheck: can't open %s\n", path);
		exit (2);
	}
	fseek (f, 0, SEEK_END);
	*size = ftell (f);
	fseek (f, 0, SEEK_SET);
	data = (char *) calloc (1, *size + 1);
	if (!data || fread (data, 1, *size, f) != (size_t) *size)
	{
		fprintf (stderr, "navcheck: can't read %s\n", path);
		exit (2);
	}
	fclose (f);
	return data;
}

static void *Lump (char *data, long size, int num, size_t elem, int *count)
{
	lump_t	l;

	memcpy (&l, data + 4 + num * sizeof(lump_t), sizeof(l));
	if (l.ofs < 0 || l.len < 0 || l.ofs > size || l.len > size - l.ofs || l.len % elem)
	{
		fprintf (stderr, "navcheck: bad lump %d\n", num);
		exit (2);
	}
	*count = (int) (l.len / elem);
	return data + l.ofs;
}

static int Usage (void)
{
	fprintf (stderr, "navcheck map.bsp [-coop] [-skill 0-3] [-ent file.ent] check\n"
			 "navcheck map.bsp [-coop] [-skill 0-3] [-ent file.ent] route <from> <to> [must contain ...]\n");
	return 2;
}

int main (int argc, char **argv)
{
	static nav_leg_t	legs[MAX_LEGS];
	nav_host_t		host;
	char			*data, *text;
	const char		*entfile = NULL;
	long			size, entsize;
	int			i, num, bad = 0, len, skill = 1;
	float			from[3], to[3], seconds;

	if (argc < 3)
		return Usage ();
	memset (&host, 0, sizeof(host));
	for (i = 2; i < argc && argv[i][0] == '-'; i++)
	{
		if (!strcmp (argv[i], "-coop"))
			host.coop = 1;
		else if (!strcmp (argv[i], "-skill") && i + 1 < argc)
			skill = atoi (argv[++i]);
		else if (!strcmp (argv[i], "-ent") && i + 1 < argc)
			entfile = argv[++i];
		else
			return Usage ();
	}
	data = ReadFile_ (argv[1], &size);
	if (size < 4 + 15 * (long) sizeof(lump_t) || *(int *) data != 29)
	{
		fprintf (stderr, "navcheck: %s is not a version 29 .bsp file\n", argv[1]);
		return 2;
	}
	planes = (dplane_t *) Lump (data, size, LUMP_PLANES, sizeof(dplane_t), &num_planes);
	clipnodes = (dclipnode_t *) Lump (data, size, LUMP_CLIPNODES, sizeof(dclipnode_t), &num_clipnodes);
	nodes = (dnode_t *) Lump (data, size, LUMP_NODES, sizeof(dnode_t), &num_nodes);
	leafs = (dleaf_t *) Lump (data, size, LUMP_LEAFS, sizeof(dleaf_t), &num_leafs);
	models = (dmodel_t *) Lump (data, size, LUMP_MODELS, sizeof(dmodel_t), &host.num_models);
	text = (char *) Lump (data, size, LUMP_ENTITIES, 1, &len);
	if (entfile)
		host.entities = ReadFile_ (entfile, &entsize);
	else
	{
		char	*copy = (char *) calloc (1, len + 1);

		if (!copy)
			return 2;
		memcpy (copy, text, len);
		host.entities = copy;
	}
	host.trace = HostTrace;
	host.contents = HostContents;
	host.leaf = HostLeaf;
	host.bounds = HostBounds;
	host.print = HostPrint;
	/* server.h's SPAWNFLAG_NOT_COOP, _DEATHMATCH, _EASY, _MEDIUM, _HARD */
	host.skip_flags = (host.coop ? 0x10000 : 0x8000) | (skill <= 0 ? 0x1000 : skill == 1 ? 0x2000 : 0x4000);
	host.gravity = 800;
	if (!host.num_models || !Nav_Build (&host))
		return 2;

	if (i < argc && !strcmp (argv[i], "check"))
	{
		Nav_PrintSummary ();
		return Nav_Check () ? 1 : 0;
	}
	if (i + 2 >= argc || strcmp (argv[i], "route"))
		return Usage ();
	if (!Nav_FindPlace (argv[i + 1], from) || !Nav_FindPlace (argv[i + 2], to))
	{
		fprintf (stderr, "navcheck: no such place\n");
		return 1;
	}
	num = Nav_Route (from, to, legs, MAX_LEGS, &seconds);
	if (!num)
	{
		printf ("no route\n");
		return 1;
	}
	Nav_PrintRoute (legs, num, seconds);
	for (i += 3; i < argc; i++)
	{
		if (!strstr (output, argv[i]))
		{
			printf ("MISSING: %s\n", argv[i]);
			bad = 1;
		}
	}
	return bad;
}
