/* sv_botmind.c -- how a bot plays: seeing, aiming, weapons, moving
 *
 * Story 11.5, deathmatch only (in co-op a bot still stands where it
 * spawned). sv_bot.c calls BotMind_Think once a server frame for a living
 * bot; it writes what a person's client would send, nothing else.
 *
 *  - Seeing: an enemy counts once it has been in the field of view with a
 *    clear line for the skill's reaction delay. A bot reads nothing a
 *    person could not see: no health, no position behind a wall. Being
 *    hurt shows it where the blow came from, as the screen does a person.
 *  - Aiming: at where the enemy was a reaction delay ago plus its movement
 *    since (skill 1 up: and during the missile's flight), off by an error
 *    that drifts, turning no faster than the skill allows.
 *  - Weapons: a preference list per class and distance (weapon_order).
 *  - Moving: straight lines only, tested with the player's box so that a
 *    bot doesn't walk off ledges or into lava. Routes are a later story.
 *
 * Decisions are taken DECIDE_TIME apart, view and buttons every frame. All
 * times are sv.time: the length of a frame varies.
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
#include "sv_botmind.h"

#define	DECIDE_TIME	0.1
#define	REMEMBER_TIME	3.0	/* an enemy out of sight is looked for this long */
#define	UNSEEN_DIST	150	/* an invisible player is noticed this near */

#define	SHOT_HEIGHT(v)	((v)->view_ofs[2] - 6)	/* proj_ofs: 44 of a player standing, 18 crouched */
#define	BODY_HEIGHT	28	/* the middle of a standing player */

#define	STEP_HEIGHT	18
#define	WALK_STEP	24	/* the walk test's step, less than the player's width */
#define	MAX_DROP	96	/* deeper is a ledge */
#define	ROAM_DROP	150	/* down from a place that has no other way; from 156 it hurts */

/* cl_forwardspeed, cl_sidespeed and cl_movespeedkey of a running client */
#define	RUN_FORWARD	400
#define	RUN_SIDE	450

#define	IT_WEAPON1	4096	/* items, weapon (constant.hc) */
#define	IT_WEAPON2	1
#define	IT_WEAPON3	2
#define	IT_WEAPON4	4
#define	IT_WEAPON4_HEAD	16
#define	IT_WEAPON4_STAFF 32

#define	CLAMP(lo, x, hi)	(((x) < (lo)) ? (lo) : ((x) > (hi)) ? (hi) : (x))

extern cvar_t	sv_gravity;	/* sv_phys.c */

static cvar_t	bot_skill = {"bot_skill", "1", CVAR_ARCHIVE};

/*
===============================================================================

TABLES

===============================================================================
*/

typedef struct
{
	float	reaction;	/* seconds until something seen is acted on */
	float	turn;		/* degrees a second */
	float	error;		/* degrees */
	float	lead;		/* share of the enemy's movement during a missile's flight */
	qboolean feet;		/* aims splash at the ground */
	float	fov;		/* degrees */
	float	sidestep;	/* chance that it sidesteps, drawn anew every second or so */
	float	respawn;	/* seconds it lies dead */
} botskill_t;

static const botskill_t skills[NUM_BOT_SKILLS] =
{
	{ 0.8f, 150, 8, 0,    false, 90,  0.25f, 3.0f },
	{ 0.5f, 250, 4, 0.5f, false, 100, 0.6f,  2.0f },
	{ 0.3f, 400, 2, 1,    true,  110, 0.85f, 1.5f },
	{ 0.2f, 600, 1, 1,    true,  120, 1,     1.0f }
};

#define	WF_MELEE	1
#define	WF_SPLASH	2	/* hurts the shooter too: not at SPLASH_DIST or nearer */
#define	WF_LOB		4	/* thrown in an arc, one tap each */
#define	WF_CHARGE	8	/* grows while the button is held, fires at its release */
#define	WF_RECOIL	16	/* throws the shooter back */

#define	SPLASH_DIST	150
#define	MELEE_DIST	72	/* 64 units from the shot's origin to the box, less than the
				 * distance of two origins at which the boxes meet on a diagonal */
#define	CHARGE_TIME	1.0
#define	LOB_SPEED	500
#define	LOB_UP		200

typedef struct
{
	int	flags;
	float	speed;		/* units a second, 0 = at once */
	float	range;		/* 0 = any */
	float	blue, green;	/* mana needed for a shot (W_CheckNoAmmo) */
} botweapon_t;

/* the scripts' weapons without the Tome of Power, by class and slot */
static const botweapon_t weapons[MAX_PLAYER_CLASS][4] =
{
	{	/* paladin: gauntlets, vorpal sword, axe, purifier */
		{ WF_MELEE, 0, 0, 0, 0 },
		{ WF_MELEE, 0, 0, 0, 0 },
		{ 0, 900, 0, 0, 2 },
		{ 0, 1000, 0, 2, 2 }
	},
	{	/* crusader: hammer, ice mace, meteor staff, sunstaff */
		{ WF_MELEE, 0, 0, 0, 0 },
		{ 0, 1200, 0, 1, 0 },
		{ WF_SPLASH|WF_RECOIL, 1000, 0, 0, 8 },
		{ 0, 0, 1000, 2, 2 }
	},
	{	/* necromancer: sickle, magic missile, bone shards, raven staff.
		 * T_RadiusDamage spares it its own splash */
		{ WF_MELEE, 0, 0, 0, 0 },
		{ 0, 1000, 0, 2, 0 },
		{ 0, 1000, 0, 0, 1 },
		{ 0, 800, 0, 8, 8 }
	},
	{	/* assassin: katar, crossbow, grenades, set staff */
		{ WF_MELEE, 0, 0, 0, 0 },
		{ 0, 950, 0, 3, 0 },
		{ WF_SPLASH|WF_LOB, LOB_SPEED, 600, 0, 3 },
		{ WF_CHARGE, 900, 0, 6, 6 }
	},
	{	/* demoness: only her first weapon until the story that adds her */
		{ 0, 800, 0, 0, 0 },
		{ 0, 850, 0, 3, 0 },
		{ 0, 1500, 0, 0, 4 },
		{ 0, 1000, 0, 6, 6 }
	}
};

/* Slots by distance, the best first; "1" is always possible. Ordered by the
 * damage a second that bots did to a player who stood or ran to and fro
 * (TESTING.md "Bots that fight (11.5)"), not by the damage of a hit: a weapon's
 * animation often takes longer than its attack_finished. A sword or hammer
 * counts from where the bot has to run up. */
#define	NUM_BANDS	4
static const float band_dist[NUM_BANDS - 1] = { 80, 300, 800 };
static const char *weapon_order[MAX_PLAYER_CLASS][NUM_BANDS] =
{
	{ "4213", "4231", "4321", "4321" },
	{ "421",  "4321", "4321", "4321" },
	{ "3421", "2431", "2431", "2431" },
	{ "12",   "3421", "3421", "4321" },
	{ "1",    "1",    "1",    "1"    }
};

static const int weapon_bits[4] = { IT_WEAPON1, IT_WEAPON2, IT_WEAPON3, IT_WEAPON4 };

typedef enum
{
	need_weapon2, need_weapon3, need_weapon4_head, need_weapon4_staff,
	need_health, need_blue, need_green, need_mana, need_kratermana,
	need_amulet, need_bracer, need_breastplate, need_helmet,
	need_urn, need_always
} botneed_t;

static const struct
{
	const char	*classname;
	botneed_t	need;
	float		value;
} items[] =
{
	{ "wp_weapon2",			need_weapon2,		100 },
	{ "wp_weapon3",			need_weapon3,		100 },
	{ "wp_weapon4_head",		need_weapon4_head,	60 },
	{ "wp_weapon4_staff",		need_weapon4_staff,	60 },
	{ "item_health",		need_health,		40 },
	{ "item_mana_blue",		need_blue,		40 },
	{ "item_mana_green",		need_green,		40 },
	{ "item_mana_both",		need_mana,		40 },
	{ "item_armor_amulet",		need_amulet,		200 },
	{ "item_armor_bracer",		need_bracer,		200 },
	{ "item_armor_breastplate",	need_breastplate,	200 },
	{ "item_armor_helmet",		need_helmet,		200 },
	{ "art_HealthBoost",		need_always,		60 },
	{ "art_SuperHBoost",		need_urn,		100 },
	{ "art_manaboost",		need_kratermana,	60 },
	{ "art_tomeofpower",		need_always,		90 },
	{ "art_haste",			need_always,		50 },
	{ "art_invisibility",		need_always,		60 },
	{ "art_invincibility",		need_always,		150 }
};
#define	NUM_ITEMS	((int)(sizeof(items) / sizeof(items[0])))
#define	BACKPACK_VALUE	80

/* What an armor piece takes off the damage: amulet, bracer, breastplate, helmet */
static const float armor_share[MAX_PLAYER_CLASS][4] =
{
	{ 0.05f, 0.10f, 0.25f, 0.15f },
	{ 0.15f, 0.05f, 0.10f, 0.25f },
	{ 0.25f, 0.15f, 0.05f, 0.10f },
	{ 0.10f, 0.15f, 0.25f, 0.05f },
	{ 0.10f, 0.15f, 0.25f, 0.05f }
};

/*
===============================================================================

THE MIND

===============================================================================
*/

typedef enum { bot_roam, bot_collect, bot_search, bot_fight, bot_escape } botstate_t;
static const char *state_names[] = { "roams", "collects", "searches", "fights", "escapes" };

typedef struct
{
	int		skill;		/* 0-3, -1 = bot_skill */
	botstate_t	state;
	double		decide_time;

	/* seeing, by client slot */
	double		seen_since[MAX_CLIENTS];	/* 0 = not in sight */
	double		seen_last[MAX_CLIENTS];
	int		enemy;		/* client slot, -1 = none */
	qboolean	enemy_visible;
	vec3_t		enemy_spot;	/* its feet where it was last seen */
	double		hurt_time;	/* 0 = nothing to look at */
	float		hurt_yaw;

	/* aiming */
	float		error[2], error_from[2], error_to[2];	/* pitch, yaw */
	double		error_time;

	/* weapon */
	int		want;		/* slot 0-3 */
	int		better;		/* a slot that has been better since better_time */
	double		better_time;
	double		switch_time;	/* the wanted weapon has been asked for since, 0 = held */
	double		refused[4];	/* not wanted again before */
	double		press_time;	/* the button is down since, 0 = up */
	double		tap_time;	/* the next tap not before */

	/* moving */
	qboolean	move;
	float		move_yaw;
	float		roam_yaw;
	double		roam_time;
	float		roam_drop;
	int		side;		/* the way it sidesteps and goes around things: 1 or -1 */
	double		side_time;
	qboolean	sidestep;
	qboolean	ledge_behind;
	double		jump_time;	/* jumps until */
	vec3_t		stuck_origin;
	double		stuck_time;

	/* the item it goes for */
	int		item;		/* edict number, 0 = none */
	double		item_look_time;
	double		item_give_up;
	int		item_avoid;
	double		item_avoid_time;
} botmind_t;

static botmind_t	minds[MAX_CLIENTS];

/* Where every player was: a bot aims at a moment ago */
#define	NUM_TRACKS	32
#define	TRACK_TIME	0.04	/* apart: together longer than the longest reaction */
typedef struct
{
	double		time;
	vec3_t		origin;
	vec3_t		velocity;
	qboolean	onground;
} track_t;
static track_t		tracks[MAX_CLIENTS][NUM_TRACKS];
static int		track_num;	/* the newest is track_num - 1 */
static double		track_time;

/* fields the engine's entvars_t doesn't have, as offsets; -1 = none */
static int	ofs_attack_finished, ofs_sheep_time, ofs_pausetime;

static const botskill_t *Bot_Skill (const botmind_t *mind)
{
	int	skill = (mind->skill >= 0) ? mind->skill : bot_skill.integer;

	return &skills[CLAMP(0, skill, NUM_BOT_SKILLS - 1)];
}

static float Bot_Random (void)	/* 0 to 1 */
{
	return (rand () & 0x7fff) / (float)0x7fff;
}

static float Bot_AngleDelta (float to, float from)
{
	float	d = anglemod (to - from);

	return (d > 180) ? d - 360 : d;
}

static int Bot_FieldOffset (const char *name)
{
	eval_t	*val = GetEdictFieldValue (sv.edicts, name);

	return val ? (int)((byte *)val - (byte *)&sv.edicts->v) : -1;
}

static float Bot_Field (const edict_t *ent, int ofs)
{
	return (ofs < 0) ? 0 : *(const float *)((const byte *)&ent->v + ofs);
}

/* A line, not a box: a player's "hull" would be used for the walls, as
 * PF_traceline knows */
static trace_t Bot_TraceLine (vec3_t start, vec3_t end, int type, edict_t *pass)
{
	float	hull = pass->v.hull;
	trace_t	trace;

	pass->v.hull = 0;
	trace = SV_Move (start, vec3_origin, vec3_origin, end, type, pass);
	pass->v.hull = hull;
	return trace;
}

static float Bot_YawTo (const vec3_t from, const vec3_t to)
{
	return atan2 (to[1] - from[1], to[0] - from[0]) * (180 / M_PI);
}

static float Bot_FlatDist (const vec3_t a, const vec3_t b)
{
	float	x = b[0] - a[0], y = b[1] - a[1];

	return sqrt (x * x + y * y);
}

/*
===============================================================================

SEEING

===============================================================================
*/

static void Bot_TrackPlayers (void)
{
	int	i;
	track_t	*track;

	if (sv.time < track_time)
	{	/* another level */
		memset (tracks, 0, sizeof(tracks));
		track_num = 0;
	}
	else if (track_num && sv.time - track_time < TRACK_TIME)
		return;

	for (i = 0; i < svs.maxclients; i++)
	{
		const entvars_t	*v = &svs.clients[i].edict->v;

		track = &tracks[i][track_num % NUM_TRACKS];
		track->time = sv.time;
		VectorCopy (v->origin, track->origin);
		VectorCopy (v->velocity, track->velocity);
		track->onground = ((int)v->flags & FL_ONGROUND) != 0;
	}
	track_num++;
	track_time = sv.time;
}

/* The newest track at least "ago" old, else the oldest */
static const track_t *Bot_Track (int slot, float ago)
{
	int	i, first = q_max(0, track_num - NUM_TRACKS);

	for (i = track_num - 1; i > first; i--)
	{
		if (tracks[slot][i % NUM_TRACKS].time <= sv.time - ago)
			break;
	}
	return &tracks[slot][i % NUM_TRACKS];
}

static qboolean Bot_IsEnemy (int slot)
{
	const client_t	*client = &svs.clients[slot];

	if (client == host_client || !client->active || !client->spawned)
		return false;
	if (client->edict->v.health <= 0 || client->edict->v.deadflag)
		return false;
	if (teamplay.integer && client->edict->v.team == sv_player->v.team)
		return false;
	return true;
}

/* A screen is wider than high */
static qboolean Bot_InView (const vec3_t spot, float fov)
{
	const entvars_t	*v = &sv_player->v;
	float	yaw = Bot_YawTo (v->origin, spot);
	float	pitch = -atan2 (spot[2] - v->origin[2], q_max(Bot_FlatDist (v->origin, spot), 1)) * (180 / M_PI);

	return fabs (Bot_AngleDelta (yaw, v->v_angle[YAW])) <= fov / 2 &&
		fabs (pitch - v->v_angle[PITCH]) <= fov * 0.4f;
}

static qboolean Bot_CanSee (const botskill_t *skill, edict_t *ent)
{
	vec3_t	eye, spot;
	float	top = ent->v.maxs[2] - 6;

	VectorCopy (ent->v.origin, spot);
	if (!Bot_InView (spot, skill->fov))
		return false;
	if ((sv_player->v.waterlevel > 2) != (ent->v.waterlevel > 2))
		return false;		/* a water surface hides what is behind it */
	if ((((int)ent->v.effects & EF_NODRAW) ||
			(((int)ent->v.drawflags & DRF_TRANSLUCENT) &&	/* a hidden assassin or a block of ice */
				!((int)ent->v.artifact_active & ARTFLAG_FROZEN))) &&
		Bot_FlatDist (sv_player->v.origin, spot) > UNSEEN_DIST && !ent->v.button0)
		return false;

	VectorAdd (sv_player->v.origin, sv_player->v.view_ofs, eye);
	spot[2] = ent->v.origin[2] + ent->v.maxs[2] / 2;
	if (Bot_TraceLine (eye, spot, MOVE_NOMONSTERS, sv_player).fraction == 1)
		return true;
	spot[2] = ent->v.origin[2] + top;
	return Bot_TraceLine (eye, spot, MOVE_NOMONSTERS, sv_player).fraction == 1;
}

/* Picks the enemy: the nearest that has been in sight for the reaction delay */
static void Bot_Look (botmind_t *mind, const botskill_t *skill)
{
	int	i, best = -1;
	float	dist, best_dist = 0;

	for (i = 0; i < svs.maxclients; i++)
	{
		edict_t	*ent = svs.clients[i].edict;

		if (!Bot_IsEnemy (i))
		{
			mind->seen_since[i] = 0;
			if (mind->enemy == i)
				mind->enemy = -1;
			continue;
		}
		if (!Bot_CanSee (skill, ent))
		{	/* behind a pillar for a moment is no surprise */
			if (sv.time - mind->seen_last[i] > 0.5)
				mind->seen_since[i] = 0;
			continue;
		}
		if (!mind->seen_since[i])
			mind->seen_since[i] = sv.time;
		mind->seen_last[i] = sv.time;
		if (sv.time - mind->seen_since[i] < skill->reaction)
			continue;

		dist = Bot_FlatDist (sv_player->v.origin, ent->v.origin);
		if (i == mind->enemy)
			dist *= 0.6f;		/* not from one to the other and back */
		if (best < 0 || dist < best_dist)
		{
			best = i;
			best_dist = dist;
		}
	}

	mind->enemy_visible = (best >= 0);
	if (best >= 0)
	{
		mind->enemy = best;
		mind->hurt_time = 0;
		VectorCopy (Bot_Track (best, 0)->origin, mind->enemy_spot);
	}
	else if (mind->enemy >= 0 && sv.time - mind->seen_last[mind->enemy] > REMEMBER_TIME)
		mind->enemy = -1;
}

void BotMind_Hurt (int slot)
{
	botmind_t	*mind = &minds[slot];
	const entvars_t	*v = &svs.clients[slot].edict->v;
	edict_t		*from;
	int		num;

	if (!v->dmg_take || v->health <= 0 || !v->dmg_inflictor)
		return;
	from = PROG_TO_EDICT(v->dmg_inflictor);
	if (from->free)
	{	/* most missiles are gone when they have hit: from where their owner stands */
		num = v->enemy ? NUM_FOR_EDICT(PROG_TO_EDICT(v->enemy)) : 0;
		if (num < 1 || num > svs.maxclients)
			return;
		from = PROG_TO_EDICT(v->enemy);
	}
	if (from->free || from == svs.clients[slot].edict || Bot_FlatDist (v->origin, from->v.origin) < 1)
		return;
	mind->hurt_yaw = Bot_YawTo (v->origin, from->v.origin);
	if (!mind->hurt_time)
		mind->hurt_time = sv.time;
}

/*
===============================================================================

MOVING

===============================================================================
*/

/* Lava or slime around the feet of a player standing there? */
static qboolean Bot_Burns (const vec3_t origin)
{
	vec3_t	feet;
	int	contents;

	VectorCopy (origin, feet);
	feet[2] += 4;
	contents = SV_PointContents (feet);
	return contents == CONTENTS_LAVA || contents == CONTENTS_SLIME;
}

/* How far the player's box can walk that way in a straight line, up to dist,
 * falling max_drop at most.
 * "ledge" (may be NULL): it ends at a deep fall, lava or slime, not a wall. */
static float Bot_WalkDist (float yaw, float dist, float max_drop, qboolean *ledge)
{
	vec3_t		pos, next;
	float		done = 0, step, c, s;
	trace_t		trace;
	entvars_t	*v = &sv_player->v;

	if (ledge)
		*ledge = false;
	c = cos (yaw * (M_PI / 180));
	s = sin (yaw * (M_PI / 180));
	VectorCopy (v->origin, pos);

	while (done < dist)
	{
		step = q_min(WALK_STEP, dist - done);

		VectorCopy (pos, next);
		next[2] += STEP_HEIGHT;
		trace = SV_Move (pos, v->mins, v->maxs, next, MOVE_NOMONSTERS, sv_player);
		if (trace.startsolid)
			break;
		VectorCopy (trace.endpos, pos);

		VectorCopy (pos, next);
		next[0] += c * step;
		next[1] += s * step;
		trace = SV_Move (pos, v->mins, v->maxs, next, MOVE_NOMONSTERS, sv_player);
		step *= trace.fraction;
		VectorCopy (trace.endpos, pos);

		VectorCopy (pos, next);
		next[2] -= STEP_HEIGHT + max_drop;
		if (trace.fraction == 1 || step > 1)
		{
			trace_t	down = SV_Move (pos, v->mins, v->maxs, next, MOVE_NOMONSTERS, sv_player);

			VectorCopy (down.endpos, pos);
			if (Bot_Burns (pos) ||
				(down.fraction == 1 && SV_PointContents (pos) != CONTENTS_WATER))
			{
				if (ledge)
					*ledge = true;
				break;
			}
			if (down.fraction < 1 && down.plane.normal[2] < 0.7)
				break;		/* too steep */
		}
		done += step;
		if (trace.fraction < 1)
			break;
	}
	return done;
}

/* Moves toward yaw, or as near to it as there is room. False = no way */
static qboolean Bot_Steer (botmind_t *mind, float yaw, float dist)
{
	int	i;
	float	need = q_min(dist, 64) * 0.9f;

	mind->move = true;
	for (i = 0; i <= 8; i++)
	{	/* 0, then 30 degrees more each time, first to the side of last time */
		int	side = (i & 1) ? mind->side : -mind->side;

		mind->move_yaw = anglemod (yaw + side * 30 * ((i + 1) / 2));
		if (Bot_WalkDist (mind->move_yaw, need, MAX_DROP, NULL) >= need * 0.95f)
		{
			if (i > 1 && sv.time > mind->side_time)
			{
				mind->side = side;
				mind->side_time = sv.time + 1;
			}
			return true;
		}
	}
	mind->move = false;
	return false;
}

/* Pushed or slid into lava or slime: the shortest way out, jumping */
static void Bot_LeaveLava (botmind_t *mind)
{
	int	i, dist, best = 0;
	float	yaw;
	vec3_t	pos, up, over, down;
	trace_t	trace;
	entvars_t	*v = &sv_player->v;

	mind->move = true;
	mind->jump_time = sv.time + 0.2;
	for (i = 0; i < 12; i++)
	{
		yaw = i * 30;
		for (dist = 32; dist <= 512 && (!best || dist < best); dist += 32)
		{
			VectorCopy (v->origin, pos);
			VectorCopy (pos, up);
			up[2] += 40;		/* what a jump clears */
			trace = SV_Move (pos, v->mins, v->maxs, up, MOVE_NOMONSTERS, sv_player);
			VectorCopy (trace.endpos, up);
			VectorCopy (up, over);
			over[0] += cos (yaw * (M_PI / 180)) * dist;
			over[1] += sin (yaw * (M_PI / 180)) * dist;
			trace = SV_Move (up, v->mins, v->maxs, over, MOVE_NOMONSTERS, sv_player);
			if (trace.fraction < 1)
				break;
			VectorCopy (over, down);
			down[2] -= 40 + STEP_HEIGHT;
			trace = SV_Move (over, v->mins, v->maxs, down, MOVE_NOMONSTERS, sv_player);
			if (trace.fraction < 1 && !Bot_Burns (trace.endpos))
			{
				best = dist;
				mind->move_yaw = yaw;
				break;
			}
		}
	}
}

/* Without a goal: ahead until something is in the way, then where there is most
 * room. A later story gives it routes. */
static void Bot_Roam (botmind_t *mind)
{
	int	i, pass;
	float	yaw, room, best, from = mind->roam_yaw;

	mind->move = true;
	mind->move_yaw = mind->roam_yaw;
	if (sv.time < mind->roam_time && Bot_WalkDist (mind->roam_yaw, 96, mind->roam_drop, NULL) >= 60)
		return;

	for (pass = 0; pass < 2; pass++)
	{
		mind->roam_drop = pass ? ROAM_DROP : MAX_DROP;
		best = 0;
		for (i = 0; i < 8; i++)
		{
			yaw = anglemod (from + i * 45 + (Bot_Random () - 0.5f) * 40);
			room = Bot_WalkDist (yaw, 384, mind->roam_drop, NULL);
			if (room < 60)
				continue;
			room += Bot_Random () * 200;
			if (fabs (Bot_AngleDelta (yaw, from)) > 130)
				room *= 0.5f;	/* it came from there */
			if (room > best)
			{
				best = room;
				mind->roam_yaw = yaw;
			}
		}
		if (best > 0)
		{
			mind->move_yaw = mind->roam_yaw;
			mind->roam_time = sv.time + 2 + 4 * Bot_Random ();
			return;
		}
	}
	mind->move = false;	/* tried again with other angles in a moment */
}

/* Keeps the weapon's distance and sidesteps */
static void Bot_FightMove (botmind_t *mind, const botskill_t *skill, const botweapon_t *weapon)
{
	float	yaw = Bot_YawTo (sv_player->v.origin, mind->enemy_spot);
	float	dist = Bot_FlatDist (sv_player->v.origin, mind->enemy_spot);
	float	ahead = 0;
	int	i;

	if (weapon->flags & WF_MELEE)
	{
		if (dist > 40)
			Bot_Steer (mind, yaw, dist);
		else
			mind->move = false;
		return;
	}

	if (sv.time > mind->side_time)
	{
		mind->side_time = sv.time + 0.4 + Bot_Random ();
		mind->side = (Bot_Random () < 0.5f) ? 1 : -1;
		mind->sidestep = Bot_Random () < skill->sidestep;
	}
	if (dist < 200)
		ahead = -1;
	else if (dist > ((weapon->range) ? weapon->range * 0.8f : 600))
		ahead = 1;

	mind->move = true;
	for (i = 0; i < 2 && mind->sidestep; i++)
	{
		mind->move_yaw = anglemod (yaw + mind->side * (90 - 45 * ahead));
		if (Bot_WalkDist (mind->move_yaw, 64, MAX_DROP, NULL) >= 60)
			return;
		mind->side = -mind->side;
	}
	if (ahead)
	{
		mind->move_yaw = anglemod ((ahead > 0) ? yaw : yaw + 180);
		if (Bot_WalkDist (mind->move_yaw, 64, MAX_DROP, NULL) >= 60)
			return;
	}
	mind->move = false;
}

/* Wants to move but doesn't: jumps and tries the other side */
static void Bot_CheckStuck (botmind_t *mind)
{
	if (sv.time < mind->stuck_time)
		return;
	if (mind->move && mind->stuck_time && sv.time - mind->stuck_time < 0.5 &&
		Bot_FlatDist (mind->stuck_origin, sv_player->v.origin) < 12)
	{
		mind->jump_time = sv.time + 0.2;
		mind->side = -mind->side;
		mind->side_time = sv.time + 1;
		mind->roam_time = 0;
	}
	VectorCopy (sv_player->v.origin, mind->stuck_origin);
	mind->stuck_time = sv.time + 0.6;
}

/*
===============================================================================

ITEMS

===============================================================================
*/

/* What an item is worth to the bot now, 0 = nothing */
static float Bot_ItemValue (const edict_t *ent)
{
	const entvars_t	*v = &sv_player->v;
	const char	*name;
	int		i, own = v->items, playerclass;
	float		blue, green, again;

	if (ent->free || ent->v.solid != SOLID_TRIGGER || !ent->v.modelindex)
		return 0;	/* a taken item is there without a model until it comes back */

	if (!strcmp (PR_GetString (ent->v.model), "models/bag.mdl"))
		return BACKPACK_VALUE;
	name = PR_GetString (ent->v.classname);
	for (i = 0; i < NUM_ITEMS; i++)
	{
		if (!strcmp (name, items[i].classname))
			break;
	}
	if (i == NUM_ITEMS)
		return 0;

	playerclass = CLAMP(1, (int)v->playerclass, MAX_PLAYER_CLASS) - 1;
	blue = green = 0;
	if (v->max_mana > 0)
	{
		blue = q_max(0, 1 - v->bluemana / v->max_mana);
		green = q_max(0, 1 - v->greenmana / v->max_mana);
	}

	/* a weapon it has already gives mana, but not where weapons stay (weapon_touch) */
	again = (deathmatch.integer == 2) ? 0 : 20;

	switch (items[i].need)
	{
	case need_urn:
		return (v->cnt_sh_boost >= 2) ? 0 : items[i].value;	/* no more in deathmatch */
	case need_weapon2:
		return (own & IT_WEAPON2) ? again * 2 * blue : items[i].value;
	case need_weapon3:
		return (own & IT_WEAPON3) ? again * 2 * green : items[i].value;
	case need_weapon4_head:
	case need_weapon4_staff:
		if (own & ((items[i].need == need_weapon4_head) ? IT_WEAPON4_HEAD : IT_WEAPON4_STAFF))
			return again * (blue + green);
		return (own & (IT_WEAPON4_HEAD | IT_WEAPON4_STAFF)) ? 2 * items[i].value : items[i].value;
	case need_health:
		if (v->health >= v->max_health)
			return 0;
		return items[i].value * (1 - v->health / v->max_health);
	case need_blue:
		return items[i].value * blue;
	case need_green:
		return items[i].value * green;
	case need_mana:
	case need_kratermana:
		return items[i].value * (blue + green) / 2;
	case need_amulet:
		return items[i].value * armor_share[playerclass][0] * (1 - v->armor_amulet / 20);
	case need_bracer:
		return items[i].value * armor_share[playerclass][1] * (1 - v->armor_bracer / 20);
	case need_breastplate:
		return items[i].value * armor_share[playerclass][2] * (1 - v->armor_breastplate / 20);
	case need_helmet:
		return items[i].value * armor_share[playerclass][3] * (1 - v->armor_helmet / 20);
	default:
		return items[i].value;
	}
}

static qboolean Bot_ItemReachable (edict_t *ent)
{
	vec3_t	eye, spot;
	float	dist = Bot_FlatDist (sv_player->v.origin, ent->v.origin);

	/* the bottom of an item floats at most some 40 units over the floor */
	if (fabs (ent->v.origin[2] - sv_player->v.origin[2]) > 100)
		return false;
	VectorAdd (sv_player->v.origin, sv_player->v.view_ofs, eye);
	VectorCopy (ent->v.origin, spot);
	if (Bot_TraceLine (eye, spot, MOVE_NOMONSTERS, sv_player).fraction < 1)
		return false;
	return Bot_WalkDist (Bot_YawTo (sv_player->v.origin, spot), dist, MAX_DROP, NULL) >= dist - 24;
}

/* Picks the best item in sight. enemy_dist > 0: an enemy is there, only a weapon
 * is worth turning away for, near the enemy only one that is nearer */
static void Bot_FindItem (botmind_t *mind, const botskill_t *skill, float enemy_dist)
{
	int	i, best = 0;
	float	value, dist, best_value = 1;
	edict_t	*ent;

	if (mind->item)
	{
		ent = EDICT_NUM(mind->item);
		if (Bot_ItemValue (ent) <= 0)
			mind->item = 0;		/* taken, by the bot or by another */
		else if (sv.time > mind->item_give_up)
		{
			mind->item_avoid = mind->item;
			mind->item_avoid_time = sv.time + 20;
			mind->item = 0;
		}
	}
	if (sv.time < mind->item_look_time)
		return;
	mind->item_look_time = sv.time + 0.4 + 0.2 * Bot_Random ();

	for (i = svs.maxclients + 1; i < sv.num_edicts; i++)
	{
		ent = EDICT_NUM(i);
		if (i == mind->item_avoid && sv.time < mind->item_avoid_time)
			continue;
		value = Bot_ItemValue (ent);
		if (value <= 0)
			continue;
		dist = Bot_FlatDist (sv_player->v.origin, ent->v.origin);
		if (enemy_dist > 0 && (value < 60 || (enemy_dist < 300 && dist > enemy_dist) ||
				strncmp (PR_GetString (ent->v.classname), "wp_", 3)))
			continue;
		value /= dist / 320 + 2;
		if (i == mind->item)
			value *= 1.3f;
		if (value <= best_value)
			continue;
		if (i != mind->item && !Bot_InView (ent->v.origin, skill->fov))
			continue;
		if (!Bot_ItemReachable (ent))
			continue;
		best = i;
		best_value = value;
	}
	if (best && best != mind->item)
	{
		mind->item = best;
		mind->item_give_up = sv.time + 2 +
			Bot_FlatDist (sv_player->v.origin, EDICT_NUM(best)->v.origin) / 200;
	}
}

/*
===============================================================================

WEAPONS

===============================================================================
*/

static int Bot_HeldSlot (void)
{
	int	i;

	for (i = 0; i < 4; i++)
	{
		if ((int)sv_player->v.weapon == weapon_bits[i])
			return i;
	}
	return 0;
}

static const botweapon_t *Bot_Weapon (int slot)
{
	int	playerclass = CLAMP(1, (int)sv_player->v.playerclass, MAX_PLAYER_CLASS);

	return &weapons[playerclass - 1][slot];
}

static qboolean Bot_CanUse (const botmind_t *mind, int slot, float dist)
{
	const botweapon_t	*weapon = Bot_Weapon (slot);
	const entvars_t		*v = &sv_player->v;

	if (!((int)v->items & weapon_bits[slot]) || sv.time < mind->refused[slot])
		return false;
	if (v->bluemana < weapon->blue || v->greenmana < weapon->green)
		return false;
	if ((weapon->flags & WF_SPLASH) && dist <= SPLASH_DIST)
		return false;
	return !weapon->range || dist <= weapon->range;
}

static void Bot_ChooseWeapon (botmind_t *mind, float dist)
{
	int		band, slot = 0;
	int		playerclass = CLAMP(1, (int)sv_player->v.playerclass, MAX_PLAYER_CLASS);
	const char	*order;

	for (band = 0; band < NUM_BANDS - 1 && dist > band_dist[band]; band++)
		;
	for (order = weapon_order[playerclass - 1][band]; *order; order++)
	{
		slot = *order - '1';
		if (Bot_CanUse (mind, slot, dist))
			break;
	}
	if (!*order)
		slot = 0;

	if (slot == mind->want)
		mind->better = slot;
	else if (slot != mind->better)
	{
		mind->better = slot;
		mind->better_time = sv.time;
	}
	/* a change costs an animation: only for what stays better, or at once if
	 * the weapon in hand is of no use */
	if (slot != mind->want && (sv.time - mind->better_time >= 0.5 || !Bot_CanUse (mind, mind->want, dist)))
		mind->want = slot;
}

/* True once the wanted weapon is in hand. W_ChangeWeapon ignores the impulse
 * while an attack or another change is going on: asked for again and again,
 * with the fire button up. */
static qboolean Bot_HoldWeapon (botmind_t *mind)
{
	int	held = Bot_HeldSlot ();

	if (held == mind->want)
	{
		mind->switch_time = 0;
		return true;
	}
	if (!mind->switch_time)
		mind->switch_time = sv.time;
	else if (sv.time - mind->switch_time > 3)
	{	/* the scripts don't give it */
		mind->refused[mind->want] = sv.time + 5;
		mind->want = held;
		mind->switch_time = 0;
		return true;
	}
	if (Bot_Field (sv_player, ofs_attack_finished) <= sv.time)
		sv_player->v.impulse = mind->want + 1;
	return false;
}

/*
===============================================================================

AIMING

===============================================================================
*/

/* The pitch (down is positive) that throws a grenade to a place flat units
 * away and up units higher; it starts with LOB_SPEED ahead and LOB_UP upward
 * from the view, which turns both */
static float Bot_LobPitch (float flat, float up)
{
	float	pitch, best = -20, miss, best_miss = 1e9, vx, vz, t, a;

	for (pitch = -45; pitch <= 60; pitch += 1)
	{
		a = -pitch * (M_PI / 180);
		vx = LOB_SPEED * cos (a) - LOB_UP * sin (a);
		vz = LOB_SPEED * sin (a) + LOB_UP * cos (a);
		if (vx < 50)
			continue;
		t = flat / vx;
		miss = fabs (vz * t - 0.5f * sv_gravity.value * t * t - up);
		if (miss < best_miss)
		{
			best_miss = miss;
			best = pitch;
		}
	}
	return best ? best : 0.1f;	/* at 0 the scripts aim by themselves */
}

/* Where to shoot, as angles; "spot" is that place */
static void Bot_Aim (const botmind_t *mind, const botskill_t *skill, const botweapon_t *weapon,
			vec3_t spot, float *pitch, float *yaw)
{
	const track_t	*track = Bot_Track (mind->enemy, skill->reaction);
	vec3_t		shot, from;
	float		t, flat, flight = 0;
	int		i;
	trace_t		trace;

	VectorCopy (sv_player->v.origin, shot);
	shot[2] += SHOT_HEIGHT(&sv_player->v);

	for (i = 0; i < 2; i++)
	{
		t = (sv.time - track->time) + flight * skill->lead;
		spot[0] = track->origin[0] + track->velocity[0] * t;
		spot[1] = track->origin[1] + track->velocity[1] * t;
		spot[2] = track->origin[2] + BODY_HEIGHT;
		if (!track->onground)
			spot[2] += track->velocity[2] * t - 0.5f * sv_gravity.value * t * t;
		if (weapon->speed)
			flight = Bot_FlatDist (shot, spot) / weapon->speed;
	}
	/* it won't go through a wall or the floor */
	VectorCopy (track->origin, from);
	from[2] += BODY_HEIGHT;
	trace = Bot_TraceLine (from, spot, MOVE_NOMONSTERS, sv_player);
	if (!trace.startsolid)
		VectorCopy (trace.endpos, spot);

	if (skill->feet && track->onground && (weapon->flags & WF_SPLASH))
	{
		spot[2] -= BODY_HEIGHT - 6;
		if (!(weapon->flags & WF_LOB) &&
			Bot_TraceLine (shot, spot, MOVE_NOMONSTERS, sv_player).fraction < 1)
			spot[2] += BODY_HEIGHT - 6;	/* behind an edge */
	}

	flat = Bot_FlatDist (shot, spot);
	*yaw = Bot_YawTo (shot, spot);
	if (weapon->flags & WF_LOB)
		*pitch = Bot_LobPitch (flat, spot[2] - shot[2]);
	else
		*pitch = -atan2 (spot[2] - shot[2], q_max(flat, 1)) * (180 / M_PI);
}

static void Bot_DriftError (botmind_t *mind, const botskill_t *skill)
{
	int	i;
	float	frac = (sv.time - mind->error_time) / 0.5, size = skill->error;

	if (frac >= 1 || frac < 0)
	{
		if (mind->enemy >= 0)
		{	/* harder to follow: across the view, up to twice the error */
			const track_t	*track = Bot_Track (mind->enemy, 0);
			float	yaw = Bot_YawTo (sv_player->v.origin, track->origin) * (M_PI / 180);
			float	across = fabs (track->velocity[1] * cos (yaw) - track->velocity[0] * sin (yaw));

			size *= 1 + q_min(across / 400, 1);
		}
		for (i = 0; i < 2; i++)
		{
			mind->error_from[i] = mind->error_to[i];
			mind->error_to[i] = (2 * Bot_Random () - 1) * size;
		}
		mind->error_to[0] *= 0.5f;	/* up and down is easier */
		mind->error_time = sv.time;
		frac = 0;
	}
	for (i = 0; i < 2; i++)
		mind->error[i] = mind->error_from[i] + (mind->error_to[i] - mind->error_from[i]) * frac;
}

static void Bot_Turn (const botskill_t *skill, float pitch, float yaw)
{
	float	*view = sv_player->v.v_angle;
	float	most = skill->turn * host_frametime;
	float	delta;

	pitch = CLAMP(-70, pitch, 80);		/* CL_AdjustAngles */
	delta = pitch - view[PITCH];
	view[PITCH] += CLAMP(-most, delta, most);
	delta = Bot_AngleDelta (yaw, view[YAW]);
	view[YAW] = anglemod (view[YAW] + CLAMP(-most, delta, most));
	view[ROLL] = 0;
}

/* Something solid before the enemy, or a player who isn't one? */
static qboolean Bot_ShotClear (const botweapon_t *weapon, vec3_t spot)
{
	vec3_t	shot;
	trace_t	trace;
	int	num;

	if (weapon->flags & WF_LOB)
		return true;	/* over things */
	VectorCopy (sv_player->v.origin, shot);
	shot[2] += SHOT_HEIGHT(&sv_player->v);
	trace = Bot_TraceLine (shot, spot, MOVE_NORMAL, sv_player);
	if (trace.fraction == 1)
		return true;
	num = trace.ent ? NUM_FOR_EDICT(trace.ent) : 0;
	if (num >= 1 && num <= svs.maxclients)
		return Bot_IsEnemy (num - 1);
	return Bot_FlatDist (trace.endpos, spot) < 40;
}

static qboolean Bot_WantsFire (const botmind_t *mind, const botweapon_t *weapon, vec3_t spot,
				float pitch, float yaw)
{
	const edict_t	*enemy = svs.clients[mind->enemy].edict;
	const float	*view = sv_player->v.v_angle;
	float		dist = Bot_FlatDist (sv_player->v.origin, enemy->v.origin);
	float		off = 3 + atan2 (20, q_max(dist, 1)) * (180 / M_PI);

	if ((int)enemy->v.artifact_active & ART_INVINCIBILITY)
		return false;	/* it glows: mana for nothing, a fresh spawn has it for 3 s */
	if (fabs (Bot_AngleDelta (yaw, view[YAW])) > off || fabs (pitch - view[PITCH]) > off)
		return false;
	if (weapon->flags & WF_MELEE)
		return dist <= MELEE_DIST && fabs (enemy->v.origin[2] - sv_player->v.origin[2]) < 64;
	if ((weapon->flags & WF_SPLASH) && dist <= SPLASH_DIST)
		return false;
	if ((weapon->flags & WF_RECOIL) && mind->ledge_behind)
		return false;
	return Bot_ShotClear (weapon, spot);
}

static void Bot_Fire (botmind_t *mind, const botweapon_t *weapon, qboolean fire)
{
	entvars_t	*v = &sv_player->v;

	if (weapon->flags & WF_CHARGE)
	{	/* pressed as soon as there is an enemy, let go on target */
		if (!mind->press_time)
			mind->press_time = sv.time;
		else if ((fire && sv.time - mind->press_time >= CHARGE_TIME) ||
				sv.time - mind->press_time >= 2.5 * CHARGE_TIME)
		{
			mind->press_time = 0;
			return;
		}
		v->button0 = 1;
	}
	else if (weapon->flags & WF_LOB)
	{	/* held, the throw would wait and go farther */
		if (mind->press_time && sv.time - mind->press_time < 0.1)
			v->button0 = 1;
		else if (fire && sv.time >= mind->tap_time && Bot_Field (sv_player, ofs_attack_finished) <= sv.time)
		{
			mind->press_time = sv.time;
			mind->tap_time = sv.time + 0.7;
			v->button0 = 1;
		}
	}
	else if (fire)
		v->button0 = 1;
}

/*
===============================================================================

THINKING

===============================================================================
*/

static void Bot_Decide (botmind_t *mind, const botskill_t *skill)
{
	const entvars_t	*v = &sv_player->v;
	float		dist = 0;
	qboolean	unarmed;

	Bot_Look (mind, skill);

	if (mind->enemy >= 0)
	{
		dist = Bot_FlatDist (v->origin, mind->enemy_spot);
		Bot_ChooseWeapon (mind, dist);
		if (Bot_Weapon (mind->want)->flags & WF_RECOIL)
			Bot_WalkDist (v->v_angle[YAW] + 180, 72, MAX_DROP, &mind->ledge_behind);
	}
	else if (mind->want == 0)
		Bot_ChooseWeapon (mind, 400);	/* ready for the next one */

	unarmed = !((int)v->items & (IT_WEAPON2 | IT_WEAPON3 | IT_WEAPON4));
	if (mind->enemy_visible && !unarmed)
		mind->item = 0;
	else
		Bot_FindItem (mind, skill, mind->enemy_visible ? dist : 0);

	if (Bot_Burns (v->origin))
	{
		mind->state = bot_escape;
		Bot_LeaveLava (mind);
	}
	else if (mind->item)
	{
		edict_t	*ent = EDICT_NUM(mind->item);

		mind->state = bot_collect;
		if (!Bot_Steer (mind, Bot_YawTo (v->origin, ent->v.origin),
				Bot_FlatDist (v->origin, ent->v.origin)))
			mind->item_give_up = 0;
	}
	else if (mind->enemy_visible)
	{
		mind->state = bot_fight;
		Bot_FightMove (mind, skill, Bot_Weapon (mind->want));
	}
	else if (mind->enemy >= 0)
	{
		mind->state = bot_search;
		if (dist < 48 || !Bot_Steer (mind, Bot_YawTo (v->origin, mind->enemy_spot), dist))
			mind->enemy = -1;
	}
	else
	{
		mind->state = bot_roam;
		Bot_Roam (mind);
	}

	Bot_CheckStuck (mind);
}

static void Bot_Move (const botmind_t *mind)
{
	entvars_t	*v = &sv_player->v;
	float		angle, scale;

	/* the client puts the player's speed into its movement (CL_BaseMove): no
	 * running on top of Haste */
	scale = (v->hasted > 0) ? v->hasted : 1;
	if (scale > 1)
		scale *= 0.5f;
	if (mind->move)
	{
		angle = Bot_AngleDelta (mind->move_yaw, v->v_angle[YAW]) * (M_PI / 180);
		host_client->cmd.forwardmove = RUN_FORWARD * scale * cos (angle);
		host_client->cmd.sidemove = -RUN_SIDE * scale * sin (angle);
	}

	if (v->waterlevel >= 2)
		v->button2 = 1;		/* up for air */
	else if (sv.time < mind->jump_time)
		v->button2 = 1;
}

void BotMind_Think (int slot)
{
	botmind_t		*mind = &minds[slot];
	const botskill_t	*skill = Bot_Skill (mind);
	const botweapon_t	*weapon;
	entvars_t		*v = &sv_player->v;
	vec3_t			spot;
	float			pitch, yaw;
	qboolean		held;

	Bot_TrackPlayers ();
	if (!deathmatch.integer || sv.paused || v->movetype == MOVETYPE_NONE)
		return;

	if (Bot_Field (sv_player, ofs_pausetime) > sv.time)
	{	/* frozen, chained: the scripts hold a person's view too */
		mind->press_time = mind->switch_time = 0;
		return;
	}

	if (sv.time >= mind->decide_time)
	{
		mind->decide_time = sv.time + DECIDE_TIME;
		Bot_Decide (mind, skill);
	}
	Bot_DriftError (mind, skill);

	/* a sheep keeps its weapon but can't use it */
	held = Bot_Field (sv_player, ofs_sheep_time) <= sv.time && Bot_HoldWeapon (mind);
	weapon = Bot_Weapon (Bot_HeldSlot ());

	if (mind->enemy >= 0 && mind->enemy_visible)
	{
		Bot_Aim (mind, skill, weapon, spot, &pitch, &yaw);
		pitch += mind->error[0];
		yaw += mind->error[1];
		Bot_Turn (skill, pitch, yaw);
		if (held)
			Bot_Fire (mind, weapon, Bot_WantsFire (mind, weapon, spot, pitch, yaw));
	}
	else
	{
		mind->press_time = 0;
		if (mind->enemy >= 0)
			yaw = Bot_YawTo (v->origin, mind->enemy_spot);
		else if (mind->hurt_time && sv.time - mind->hurt_time < skill->reaction + 1.5)
			yaw = (sv.time - mind->hurt_time < skill->reaction) ? v->v_angle[YAW] : mind->hurt_yaw;
		else
		{
			mind->hurt_time = 0;
			yaw = mind->move ? mind->move_yaw : v->v_angle[YAW];
		}
		Bot_Turn (skill, 0, yaw);
	}

	Bot_Move (mind);
}

void BotMind_Join (int slot, int skill)
{
	minds[slot].skill = skill;
	BotMind_Spawn (slot);
}

void BotMind_Spawn (int slot)
{
	botmind_t	*mind = &minds[slot];
	int		skill = mind->skill;

	memset (mind, 0, sizeof(*mind));
	mind->skill = skill;
	mind->enemy = -1;
	mind->side = 1;
	mind->roam_yaw = svs.clients[slot].edict->v.angles[YAW];
	mind->decide_time = sv.time + DECIDE_TIME * Bot_Random ();	/* not all in one frame */

	/* the scripts of another game may have come */
	ofs_attack_finished = Bot_FieldOffset ("attack_finished");
	ofs_pausetime = Bot_FieldOffset ("pausetime");
	ofs_sheep_time = Bot_FieldOffset ("sheep_time");
}

float BotMind_RespawnDelay (int slot)
{
	return Bot_Skill (&minds[slot])->respawn;
}

void BotMind_Print (int slot)
{
	const botmind_t	*mind = &minds[slot];
	const entvars_t	*v = &svs.clients[slot].edict->v;
	int		i;

	Con_Printf ("%-15s skill %i, ", svs.clients[slot].name, (int)(Bot_Skill (mind) - skills));
	if (v->health <= 0)
	{
		Con_Printf ("dead\n");
		return;
	}
	for (i = 0; i < 3 && (int)v->weapon != weapon_bits[i]; i++)
		;
	Con_Printf ("%s%s%s, weapon %i, health %i, mana %i/%i\n",
		deathmatch.integer ? state_names[mind->state] : "stands",
		(mind->enemy >= 0) ? " " : "", (mind->enemy >= 0) ? svs.clients[mind->enemy].name : "",
		i + 1, (int)v->health, (int)v->bluemana, (int)v->greenmana);
}

void BotMind_Init (void)
{
	Cvar_RegisterVariable (&bot_skill);
}
