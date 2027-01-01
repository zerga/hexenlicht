/* sv_botmind.c -- how a bot plays: seeing, aiming, weapons, moving
 *
 * Stories 11.5 to 11.8, deathmatch only (in co-op a bot still stands where it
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
 *  - Moving: by routes (sv_botroute.c) to the item with the best value for
 *    the time it takes, and to an enemy that isn't straight ahead. In a
 *    fight, and to what lies in sight, in straight lines, tested with the
 *    player's box so that a bot doesn't walk off ledges or into lava or deep
 *    water. It gets out of those, and out of a place it is shut in.
 *  - Retreating (11.8): with little health and no flask it goes to a place that
 *    it reaches before the enemy does, healing first, and shoots on the way.
 *  - Knowing: where items belong, as a regular player does (11.6). That one
 *    is gone it learns by taking it or seeing the empty spot; the skill says
 *    whether it remembers when it returns.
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
#include "sv_botroute.h"
#include "nav.h"

#define	DECIDE_TIME	0.1
#define	REMEMBER_TIME	3.0	/* an enemy out of sight is looked for this long */
#define	UNSEEN_DIST	150	/* an invisible player is noticed this near */

#define	SHOT_HEIGHT(v)	((v)->view_ofs[2] - 6)	/* proj_ofs: 44 of a player standing, 18 crouched */
#define	BODY_HEIGHT	28	/* the middle of a standing player */

#define	STEP_HEIGHT	18
#define	WALK_STEP	24	/* the walk test's step, less than the player's width */
#define	MAX_DROP	96	/* deeper is a ledge */
#define	ROAM_DROP	150	/* down from a place that has no other way; from 156 it hurts */
#define	EDGE_DIST	120	/* roaming, it turns this far from water and lava */
#define	WADE_HEIGHT	50	/* the eyes: deeper water is swum */
#define	CLIMB_HEIGHT	22	/* over the water: the highest rim that CheckWaterJump climbs */
#define	SHUT_IN_DIST	400	/* no farther than this from a place ... */
#define	SHUT_IN_TIME	5.0	/* ... for this long: shut in */
#define	GLANCE_TURN	1.5	/* looking around is quicker than aiming */
#define	BREAK_DIST	40	/* to something that has to be hit */
#define	BREAK_TIME	6.0	/* then it tries something else */
#define	REACH		64	/* of a first weapon, from the shot's origin */

#define	MAX_PLACES	256	/* items of a map */
#define	SETTLE_TIME	3.0	/* sv.time: the items have dropped to the floor */
#define	CHOOSE_TIME	2.0	/* between two choices of where to go */
#define	SPOT_DIST	1000	/* an empty spot is noticed this near */
#define	WORTH_IT	1.3f	/* another goal has to be this much better */
#define	UNUSED_SHARE	0.25f	/* of the value of an artifact that its skill doesn't use */
#define	ARM_SECONDS	5	/* unarmed, it runs past an enemy for a weapon this near */
#define	CHASE_SECONDS	10	/* the longest way to an enemy */
#define	RETREAT_HEALTH	50	/* counted with the armor: under it, it leaves a fight ... */
#define	RETREAT_HEALED	80	/* ... and with this much it is back (or nearly all it can have) */
#define	RETREAT_TIME	12.0	/* the longest retreat, and the longest way to a place */
#define	RETREAT_PAUSE	5.0	/* then it fights at least this long */
#define	REFUGES		3	/* places it looks for a way to, at once */
#define	RETREAT_LEAD	0.3f	/* seconds that it has to be there before the enemy */
#define	HURT_WORTH	3	/* times what health is worth otherwise, for who is under RETREAT_HEALTH */
#define	PASSAGE_WIDTH	400	/* narrow enough for a tripwire */
#define	WIRE_TIME	20	/* she doesn't walk through her own for so long */
#define	ENOUGH_DISCS	3	/* it doesn't go for more */
#define	MAX_FAILS	3	/* routes, each within ... */
#define	FAIL_TIME	10	/* ... of the last: does without for as long */

/* cl_forwardspeed, cl_sidespeed and cl_movespeedkey of a running client */
#define	RUN_FORWARD	400
#define	RUN_SIDE	450

#define	IT_WEAPON1	4096	/* items, weapon (constant.hc) */
#define	IT_WEAPON2	1
#define	IT_WEAPON3	2
#define	IT_WEAPON4	4
#define	IT_WEAPON4_HEAD	16
#define	IT_WEAPON4_STAFF 32

#define	FL2_CHAINED	2048	/* flags2: on a set staff's hook (constant.hc) */
#define	AFL_CUBES	3	/* artifact_flags: both cubes are out */
#define	MISSED_TIME	5	/* until it thinks of a missed artifact again */
#define	HURT_TIME	1.0	/* "being hit": the last blow is no older */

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
	int	remembers;	/* when taken items return: 0 = no, 1 = weapons, 2 = all */
	qboolean artifacts;	/* uses all kinds, not only the flask and the Tome */
	qboolean retreats;	/* with art_delay and art_chance as well */
	float	art_delay;	/* seconds from the right moment for one to its use */
	float	art_chance;	/* that it thinks of it then */
} botskill_t;

static const botskill_t skills[NUM_BOT_SKILLS] =
{
	{ 0.8f, 150, 8, 0,    false, 90,  0.25f, 3.0f, 0, false, false, 1.5f, 0.6f },
	{ 0.5f, 250, 4, 0.5f, false, 100, 0.6f,  2.0f, 1, true,  true,  0.8f, 0.7f },
	{ 0.3f, 400, 2, 1,    true,  110, 0.85f, 1.5f, 2, true,  true,  0.3f, 0.9f },
	{ 0.2f, 600, 1, 1,    true,  120, 1,     1.0f, 2, true,  true,  0.1f, 1 }
};

#define	WF_MELEE	1
#define	WF_SPLASH	2	/* hurts the shooter too: not at SPLASH_DIST or nearer */
#define	WF_LOB		4	/* thrown in an arc, one tap each */
#define	WF_CHARGE	8	/* grows while the button is held, fires at its release */
#define	WF_RECOIL	16	/* throws the shooter back */
#define	WF_ICE		32	/* freezes */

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
	float	worth;		/* with the Tome: the least mana of its colours to use one for it */
} botweapon_t;

/* the scripts' weapons, by class and slot: first without, then with the Tome of
 * Power, which changes what many of them do and cost */
static const botweapon_t weapons[2][MAX_PLAYER_CLASS][4] =
{ {
	{	/* paladin: gauntlets, vorpal sword, axe, purifier */
		{ WF_MELEE, 0, 0, 0, 0 },
		{ WF_MELEE, 0, 0, 0, 0 },
		{ 0, 900, 0, 0, 2 },
		{ 0, 1000, 0, 2, 2 }
	},
	{	/* crusader: hammer, ice mace, meteor staff, sunstaff */
		{ WF_MELEE, 0, 0, 0, 0 },
		{ WF_ICE, 1200, 0, 1, 0 },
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
}, {
	{	/* paladin: the sword throws a blade of light, three axes, a seeking ball */
		{ WF_MELEE, 0, 0, 0, 0 },
		{ 0, 1000, 0, 4, 0, 12 },
		{ 0, 900, 0, 0, 8, 24 },
		{ 0, 1000, 0, 8, 8, 24 }
	},
	{	/* crusader: throws the hammer, a blizzard, a tornado, three beams */
		{ 0, 800, 0, 0, 0 },
		{ WF_ICE, 1000, 0, 10, 0, 30 },
		{ 0, 250, 0, 0, 20, 60 },
		{ 0, 0, 1000, 2, 2, 30 }
	},
	{	/* necromancer: three seeking missiles, a bone that bursts, more ravens */
		{ WF_MELEE, 0, 0, 0, 0 },
		{ 0, 1000, 0, 10, 0, 30 },
		{ 0, 1000, 0, 0, 20, 60 },
		{ 0, 800, 0, 16, 16, 48 }
	},
	{	/* assassin: five exploding bolts, a grenade of grenades, a seeking scarab with chains */
		{ WF_MELEE, 0, 0, 0, 0 },
		{ 0, 950, 0, 10, 0, 30 },
		{ WF_SPLASH|WF_LOB, LOB_SPEED, 600, 0, 12, 36 },
		{ 0, 800, 0, 30, 30, 30 }
	},
	{	/* demoness */
		{ 0, 800, 0, 0, 0 },
		{ 0, 850, 0, 8, 0 },
		{ 0, 1500, 0, 0, 10 },
		{ 0, 1000, 0, 2, 2 }
	}
} };

/* Slots by distance, the best first; "1" is always possible. Ordered by the
 * damage a second that bots did to a player who stood or ran to and fro
 * (TESTING.md "Bots that fight (11.5)"), not by the damage of a hit: a weapon's
 * animation often takes longer than its attack_finished. A sword or hammer
 * counts from where the bot has to run up. With the Tome (11.7) only what is
 * better than without: the Crusader's thrown hammer and tornado hit nobody. */
#define	NUM_BANDS	4
static const float band_dist[NUM_BANDS - 1] = { 80, 300, 800 };
static const char *weapon_order[2][MAX_PLAYER_CLASS][NUM_BANDS] =
{ {
	{ "4213", "4231", "4321", "4321" },
	{ "421",  "4321", "4321", "4321" },
	{ "3421", "2431", "2431", "2431" },
	{ "12",   "3421", "3421", "4321" },
	{ "1",    "1",    "1",    "1"    }
}, {
	{ "421",  "423",  "423",  "423"  },
	{ "42",   "42",   "42",   "42"   },
	{ "231",  "234",  "234",  "234"  },
	{ "421",  "423",  "423",  "423"  },
	{ "",     "",     "",     ""     }
} };

static const int weapon_bits[4] = { IT_WEAPON1, IT_WEAPON2, IT_WEAPON3, IT_WEAPON4 };

typedef enum
{
	need_weapon2, need_weapon3, need_weapon4_head, need_weapon4_staff,
	need_health, need_blue, need_green, need_mana,
	need_amulet, need_bracer, need_breastplate, need_helmet,
	need_artifact
} botneed_t;

/* The artifacts' numbers in the inventory (constant.hc), in the order of the
 * counts in entvars_t; impulse 99 + number uses one */
typedef enum
{
	art_none, art_torch, art_flask, art_urn, art_krater, art_chaos, art_tome, art_summon, art_invisibility,
	art_glyph, art_haste, art_disc, art_polymorph, art_flight, art_cube, art_icon, NUM_ARTS
} botart_t;

static const struct
{
	const char	*classname;
	botneed_t	need;
	float		value;
	float		back;		/* seconds until it returns (deathmatch 1) */
	botart_t	art;
} items[] =
{
	{ "wp_weapon2",			need_weapon2,		100, 30 },
	{ "wp_weapon3",			need_weapon3,		100, 30 },
	{ "wp_weapon4_head",		need_weapon4_head,	60, 30 },
	{ "wp_weapon4_staff",		need_weapon4_staff,	60, 30 },
	{ "item_health",		need_health,		40, 30 },
	{ "item_mana_blue",		need_blue,		40, 30 },
	{ "item_mana_green",		need_green,		40, 30 },
	{ "item_mana_both",		need_mana,		40, 30 },
	{ "item_armor_amulet",		need_amulet,		200, 30 },
	{ "item_armor_bracer",		need_bracer,		200, 30 },
	{ "item_armor_breastplate",	need_breastplate,	200, 30 },
	{ "item_armor_helmet",		need_helmet,		200, 30 },
	{ "art_HealthBoost",		need_artifact,		60, 60, art_flask },
	{ "art_SuperHBoost",		need_artifact,		100, 60, art_urn },
	{ "art_manaboost",		need_artifact,		60, 60, art_krater },
	{ "art_tomeofpower",		need_artifact,		90, 60, art_tome },
	{ "art_haste",			need_artifact,		50, 60, art_haste },
	{ "art_invisibility",		need_artifact,		60, 90, art_invisibility },
	{ "art_invincibility",		need_artifact,		150, 120, art_icon },
	{ "art_polymorph",		need_artifact,		70, 60, art_polymorph },
	{ "art_cubeofforce",		need_artifact,		70, 60, art_cube },
	{ "art_teleport",		need_artifact,		40, 60, art_chaos },
	{ "art_blastradius",		need_artifact,		40, 60, art_disc },
	{ "art_glyph",			need_artifact,		40, 60, art_glyph }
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

typedef enum { bot_roam, bot_collect, bot_search, bot_fight, bot_escape, bot_retreat } botstate_t;
static const char *state_names[] = { "roams", "collects", "searches", "fights", "escapes", "retreats from" };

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
	float		enemy_yaw;	/* where it was going then */
	double		hurt_time;	/* the first blow, 0 = nothing to look at */
	double		hurt_last;
	float		hurt_yaw;
	qboolean	noticing;	/* somebody is in view, not acted on yet */
	float		notice_yaw;
	float		look_yaw;	/* the way it goes, or stood last */
	float		glance;		/* the view is this far off that */
	qboolean	glance_side;
	double		glance_time;	/* until, or none before */

	/* aiming */
	float		error[2], error_from[2], error_to[2];	/* pitch, yaw */
	double		error_time;

	/* weapon */
	int		want;		/* slot 0-3 */
	int		better;		/* a slot that has been better since better_time */
	double		better_time;
	double		switch_time;	/* the wanted weapon has been asked for since, 0 = held */
	double		refused[4];	/* not wanted again before */
	double		fire_time;	/* the last shot or blow at an enemy */
	double		press_time;	/* the button is down since, 0 = up */
	double		tap_time;	/* the next tap not before */

	/* moving */
	qboolean	move;
	float		move_yaw;
	float		move_speed;	/* 1 = running */
	float		roam_yaw;
	double		roam_time;
	float		roam_drop;
	qboolean	roam_close;	/* also beside water and lava */
	int		side;		/* the way it sidesteps and goes around things: 1 or -1 */
	double		side_time;
	qboolean	sidestep;
	qboolean	edge_behind;
	double		jump_time;	/* jumps until */
	vec3_t		stuck_origin;
	double		stuck_time;
	double		brake_time;	/* kept from an edge at */
	qboolean	swims;		/* deep water is no edge: it is in it, or shut in */
	qboolean	exit;		/* the way out of lava or water: */
	vec3_t		exit_spot;
	double		exit_time;	/* looked for again then */
	double		burn_start;	/* in lava or slime since, 0 = no */
	double		burn_time;	/* the last time it was */
	double		cross_time;	/* runs there through slime until */
	double		cross_look;	/* looked for a way through not before */
	vec3_t		area_origin;	/* it has been around here ... */
	double		area_time;	/* ... since */
	int		breaks;		/* edict number of the door it hits to get out, 0 = none */
	vec3_t		break_spot;
	int		break_last;	/* the same, kept, and since when */
	double		break_time;
	int		break_avoid;
	double		break_avoid_time;
	vec3_t		open_spot;	/* its middle, gone to when it has been hit ... */
	double		open_time;	/* ... until */

	/* the item it goes for */
	int		item;		/* edict number, 0 = none */
	double		item_look_time;
	double		item_give_up;
	int		item_avoid;
	double		item_avoid_time;
	float		item_score;

	/* where it goes by a route */
	int		goal;		/* place, -1 = none */
	float		goal_score;	/* 0 = only to be somewhere */
	double		goal_time;	/* chosen again then */
	double		no_goal_time;	/* nothing was found: not looked for before */
	double		no_arms_time;	/* the same for a weapon near enough */
	qboolean	routed;		/* the route is followed now */
	qboolean	chases;		/* it leads to the enemy, not to the goal */
	double		chase_time;	/* looked for anew then */
	int		fails;		/* routes that came to nothing, shortly after each other */
	double		fail_time;	/* the last one */
	double		no_route_time;	/* does without until */
	botsteer_t	steer;		/* of this frame */

	/* retreating: routed to the goal as well */
	qboolean	retreats;
	double		retreat_low;	/* it has had reason to since, 0 = it hasn't */
	double		retreat_start;
	double		retreat_next;	/* not before */
	double		retreat_look;	/* a better place is looked for then */
	double		cornered_time;	/* the last time that there was nowhere to go */
	float		trap_yaw;	/* an assassin turns there to throw a tripwire ... */
	double		trap_time;	/* ... until */
	vec3_t		wire[2];	/* the last one, from wall to wall: no way for her ... */
	double		wire_time;	/* ... until */

	/* artifacts, by their number */
	double		art_time;	/* thought about again then */
	double		art_next;	/* the next use not before */
	double		art_since[NUM_ARTS];	/* the right moment began, 0 = it isn't */
	double		art_last[NUM_ARTS];	/* and was still there */
	double		art_missed[NUM_ARTS];	/* it doesn't think of it until, 0 = it does */
} botmind_t;

static botmind_t	minds[MAX_CLIENTS];

/* Where the map's items belong, and what each bot believes. Kept through its
 * deaths */
typedef struct
{
	int	edict;
	int	item;		/* in items[] */
	vec3_t	spot;		/* its middle */
	int	point;		/* of the graph, -1 = no way there */
	qboolean boots;		/* that jump needs the boots of speed */
	qboolean leaps;		/* it hangs in the air: with this jump from the point */
	nav_leg_t leap;
} place_t;

static place_t		places[MAX_PLACES];
static int		num_places;
static int		places_graph;	/* HL_NavGraph's number they were made with */
static int		places_clients;	/* svs.maxclients then: the edicts' numbers depend on it */
static double		places_time;
static double		place_gone[MAX_CLIENTS][MAX_PLACES];	/* not there until, 0 = there */
static double		place_avoid[MAX_CLIENTS][MAX_PLACES];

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
static int	ofs_attack_finished, ofs_sheep_time, ofs_pausetime, ofs_flags2;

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
	float	dist, delay, best_dist = 0;

	mind->noticing = false;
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
		delay = skill->reaction;
		if (i == mind->enemy || (mind->hurt_time && sv.time - mind->hurt_time >= delay && sv.time - mind->hurt_last < 3))
			delay *= 0.3f;		/* expected */
		if (sv.time - mind->seen_since[i] < delay)
		{
			mind->noticing = true;
			mind->notice_yaw = (sv.time - mind->seen_since[i] < delay / 2) ? sv_player->v.v_angle[YAW] :
						Bot_YawTo (sv_player->v.origin, ent->v.origin);
			continue;
		}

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
		if (Bot_FlatDist (vec3_origin, Bot_Track (best, 0)->velocity) > 50)
			mind->enemy_yaw = Bot_YawTo (vec3_origin, Bot_Track (best, 0)->velocity);
		else
			mind->enemy_yaw = Bot_YawTo (sv_player->v.origin, mind->enemy_spot);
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
	mind->hurt_last = sv.time;
	mind->area_time = 0;	/* somebody to fight, no time to break out */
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

/* What a walk ends at: a wall or nothing, a deep fall, deep water, lava or slime */
typedef enum { edge_none, edge_fall, edge_water, edge_burns } botedge_t;

/* Would a player standing there be over its eyes in water? */
static qboolean Bot_Deep (const vec3_t origin)
{
	vec3_t	eyes;

	VectorCopy (origin, eyes);
	eyes[2] += WADE_HEIGHT;
	return SV_PointContents (eyes) == CONTENTS_WATER;
}

/* The worst on the way down: CONTENTS_LAVA, CONTENTS_SLIME or 0. Traces don't
 * stop at it, and it can be a sheet with a room below (ravdm1) */
static int Bot_FallContents (const vec3_t from, const vec3_t to)
{
	vec3_t	feet;
	float	z;
	int	contents, worst = 0;

	VectorCopy (from, feet);
	for (z = from[2]; ; z -= 12)
	{
		feet[2] = q_max(z, to[2]) + 4;
		contents = SV_PointContents (feet);
		if (contents == CONTENTS_LAVA)
			return contents;
		if (contents == CONTENTS_SLIME)
			worst = contents;
		if (z <= to[2])
			return worst;
	}
}

/* Is its own tripwire between the two? */
static qboolean Bot_Trips (const botmind_t *mind, const vec3_t from, const vec3_t to)
{
	return sv.time < mind->wire_time && Route_Crosses (from, to, mind->wire[0], mind->wire[1]);
}

/* How far the player's box can walk that way in a straight line, up to dist,
 * falling max_drop at most. "edge" (may be NULL) is what it ends at. */
static float Bot_WalkDist (const botmind_t *mind, float yaw, float dist, float max_drop, botedge_t *edge)
{
	vec3_t		pos, next;
	float		done = 0, step, c, s;
	trace_t		trace;
	entvars_t	*v = &sv_player->v;

	if (edge)
		*edge = edge_none;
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
		if (Bot_Trips (mind, pos, next))
			break;
		trace = SV_Move (pos, v->mins, v->maxs, next, MOVE_NOMONSTERS, sv_player);
		step *= trace.fraction;
		VectorCopy (trace.endpos, pos);

		VectorCopy (pos, next);
		next[2] -= STEP_HEIGHT + max_drop;
		if (trace.fraction == 1 || step > 1)
		{
			trace_t	down = SV_Move (pos, v->mins, v->maxs, next, MOVE_NOMONSTERS, sv_player);
			botedge_t	found = edge_none;

			if (Bot_FallContents (pos, down.endpos))
				found = edge_burns;
			else if (!mind->swims && Bot_Deep (down.endpos))
				found = edge_water;
			else if (down.fraction == 1 && SV_PointContents (down.endpos) != CONTENTS_WATER)
				found = edge_fall;
			VectorCopy (down.endpos, pos);
			if (found != edge_none)
			{
				if (edge)
					*edge = found;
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
static qboolean Bot_Steer (botmind_t *mind, float yaw, float dist, float max_drop)
{
	int	i;
	float	need = q_min(dist, 64) * 0.9f;

	mind->move = true;
	for (i = 0; i <= 8; i++)
	{	/* 0, then 30 degrees more each time, first to the side of last time */
		int	side = (i & 1) ? mind->side : -mind->side;

		mind->move_yaw = anglemod (yaw + side * 30 * ((i + 1) / 2));
		if (Bot_WalkDist (mind, mind->move_yaw, need, max_drop, NULL) >= need * 0.95f)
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

/* The nearest place to stand, out of lava and deep water: straight ahead with
 * the feet raised by "up", then at most "drop" down. "again": the nearest didn't
 * work, any other will do. "least": not nearer than this, and not through lava or
 * over a hole; 0 = whatever is in between */
static qboolean Bot_FindExit (botmind_t *mind, float up, float drop, qboolean again, float least)
{
	int		i;
	float		dist, step, yaw, weight, best = 1024;
	vec3_t		start, pos, next;
	trace_t		trace;
	entvars_t	*v = &sv_player->v;

	mind->exit = false;
	VectorCopy (v->origin, next);
	next[2] += up;
	trace = SV_Move (v->origin, v->mins, v->maxs, next, MOVE_NOMONSTERS, sv_player);
	VectorCopy (trace.endpos, start);

	for (i = 0; i < 16; i++)
	{
		yaw = i * 22.5f * (M_PI / 180);
		VectorCopy (start, pos);
		weight = again ? 1 + 3 * Bot_Random () : 1;
		step = 24;
		for (dist = 0; (dist + step) * weight < best; dist += step)
		{
			VectorCopy (pos, next);
			next[0] += cos (yaw) * step;
			next[1] += sin (yaw) * step;
			trace = SV_Move (pos, v->mins, v->maxs, next, MOVE_NOMONSTERS, sv_player);
			if (trace.fraction < 1)
				break;
			VectorCopy (next, pos);
			next[2] -= drop;
			trace = SV_Move (pos, v->mins, v->maxs, next, MOVE_NOMONSTERS, sv_player);
			if (least)
			{
				if (trace.fraction == 1 || Bot_FallContents (pos, trace.endpos) == CONTENTS_LAVA)
					break;
				if (dist + step < least)
					continue;
			}
			if (trace.fraction < 1 && trace.plane.normal[2] >= 0.7 &&
				!Bot_FallContents (pos, trace.endpos) && !Bot_Deep (trace.endpos))
			{
				best = (dist + step) * weight;
				VectorCopy (trace.endpos, mind->exit_spot);
				mind->exit = true;
				break;
			}
		}
	}
	return mind->exit;
}

/* In lava, slime or deep water: the shortest way out. It keeps to it, looking
 * where it goes: the scripts only climb a rim that a player faces. */
static void Bot_Leave (botmind_t *mind, qboolean burns)
{
	entvars_t	*v = &sv_player->v;
	vec3_t		pos;
	float		up = 40;	/* what a jump clears */

	if (sv.time >= mind->exit_time)
	{
		qboolean	again = (mind->exit_time > 0);

		mind->exit_time = sv.time + 3;
		if (!burns)
		{
			VectorCopy (v->origin, pos);
			while (pos[2] < v->origin[2] + 1024 && SV_PointContents (pos) == CONTENTS_WATER)
				pos[2] += 4;
			up = pos[2] - v->origin[2] + CLIMB_HEIGHT;
		}
		if (!Bot_FindExit (mind, up, burns ? up + STEP_HEIGHT : CLIMB_HEIGHT + WADE_HEIGHT, again && !burns, 0))
		{	/* swims on, another way each time */
			mind->move_yaw = anglemod (mind->move_yaw + 90 + 180 * Bot_Random ());
			if (burns)
				mind->exit_time = sv.time + 0.5;
		}
		else if (burns)
			mind->exit_time = sv.time + 0.7 + Bot_FlatDist (v->origin, mind->exit_spot) / 250;
	}
	if (mind->exit)
		mind->move_yaw = anglemod (Bot_YawTo (v->origin, mind->exit_spot));
	mind->move = true;
	/* wading, it runs first: a jump from a standstill goes nowhere */
	if (!burns || v->waterlevel >= 2 || Bot_FlatDist (vec3_origin, v->velocity) > 200 || sv.time - mind->burn_start > 0.6)
		mind->jump_time = sv.time + 0.2;
}

/* Shut in by slime (ravdm5): runs through it. It burns, but less than waiting
 * for somebody costs. True while it does. */
static qboolean Bot_Cross (botmind_t *mind)
{
	const entvars_t	*v = &sv_player->v;
	float		dist;

	if (sv.time >= mind->cross_time)
	{
		if (sv.time - mind->area_time < 2 * SHUT_IN_TIME || sv.time < mind->cross_look)
			return false;
		mind->cross_look = sv.time + 1;
		if (!Bot_FindExit (mind, 40, 40 + MAX_DROP, true, 200))
			return false;
		mind->cross_time = sv.time + 1 + Bot_FlatDist (v->origin, mind->exit_spot) / 300;
		mind->cross_look = mind->cross_time + SHUT_IN_TIME;
	}
	dist = Bot_FlatDist (v->origin, mind->exit_spot);
	if (dist < 24)
	{
		mind->cross_time = 0;
		return false;
	}
	mind->move = true;
	mind->move_yaw = anglemod (Bot_YawTo (v->origin, mind->exit_spot));
	return true;
}

/* Shut in, as in ravdm1's pit: is there a door or wall in sight that opens or
 * breaks when it is hit? */
static qboolean Bot_FindBreakable (botmind_t *mind)
{
	int	i, j;
	vec3_t	eye, spot;
	edict_t	*ent;
	trace_t	trace;
	float	dist, best_dist = 1024;

	mind->breaks = 0;
	VectorAdd (sv_player->v.origin, sv_player->v.view_ofs, eye);
	for (i = svs.maxclients + 1; i < sv.num_edicts; i++)
	{
		ent = EDICT_NUM(i);
		if (ent->free || ent->v.solid != SOLID_BSP || !ent->v.takedamage || ent->v.health <= 0)
			continue;
		if (i == mind->break_avoid && sv.time < mind->break_avoid_time)
			continue;
		for (j = 0; j < 3; j++)		/* its nearest point, a little inside */
		{
			float	in = q_min(8, (ent->v.absmax[j] - ent->v.absmin[j]) / 2);

			spot[j] = CLAMP(ent->v.absmin[j] + in, eye[j], ent->v.absmax[j] - in);
		}
		dist = Bot_FlatDist (eye, spot);
		if (dist >= best_dist)
			continue;
		trace = Bot_TraceLine (eye, spot, MOVE_NOMONSTERS, sv_player);
		if (trace.fraction < 1 && trace.ent != ent)
		{	/* behind the edge of a hole? Its middle */
			for (j = 0; j < 3; j++)
				spot[j] = (ent->v.absmin[j] + ent->v.absmax[j]) / 2;
			trace = Bot_TraceLine (eye, spot, MOVE_NOMONSTERS, sv_player);
			if (trace.fraction < 1 && trace.ent != ent)
				continue;
		}
		best_dist = dist;
		mind->breaks = i;
		VectorCopy (spot, mind->break_spot);
	}
	if (mind->breaks && (mind->breaks != mind->break_last || sv.time - mind->break_time > 10))
	{
		mind->break_last = mind->breaks;
		mind->break_time = sv.time;
	}
	return mind->breaks != 0;
}

/* Goes to it, onto it if it is in the floor: it may open the way down */
static void Bot_BreakOut (botmind_t *mind)
{
	const edict_t	*ent = EDICT_NUM(mind->breaks);
	vec3_t		goal;
	float		dist, near_dist = BREAK_DIST;
	int		i;

	for (i = 0; i < 3; i++)
		mind->open_spot[i] = (ent->v.absmin[i] + ent->v.absmax[i]) / 2;
	VectorCopy (mind->break_spot, goal);
	if (ent->v.absmax[2] <= sv_player->v.origin[2] + STEP_HEIGHT)
	{
		VectorCopy (mind->open_spot, goal);
		near_dist = 24;
	}
	if (sv.time - mind->break_time > BREAK_TIME)
	{	/* out of reach, or it opens something else */
		mind->break_avoid = mind->breaks;
		mind->break_avoid_time = sv.time + 20;
		mind->break_last = 0;
	}
	mind->want = 0;		/* no splash, no mana; every first weapon reaches BREAK_DIST */
	dist = Bot_FlatDist (sv_player->v.origin, goal);
	mind->move = false;
	if (dist > near_dist)
	{
		Bot_Steer (mind, Bot_YawTo (sv_player->v.origin, goal), dist, ROAM_DROP);
		mind->move_speed = q_min(1, dist / 150);	/* not past it */
	}
}

/* It opens: into the way, or down the hole */
static void Bot_GoThrough (botmind_t *mind)
{
	float		dist = Bot_FlatDist (sv_player->v.origin, mind->open_spot);
	botedge_t	edge;

	mind->move_yaw = anglemod (Bot_YawTo (sv_player->v.origin, mind->open_spot));
	Bot_WalkDist (mind, mind->move_yaw, dist, ROAM_DROP, &edge);
	mind->move = (dist > 8 && edge != edge_burns);
	mind->move_speed = CLAMP(0.2f, dist / 150, 1);
}

/* The room for roaming that way: it keeps away from water and lava, unless there
 * is no other way on */
static float Bot_Room (const botmind_t *mind, float yaw, float dist)
{
	botedge_t	edge;
	float		room = Bot_WalkDist (mind, yaw, dist, mind->roam_drop, &edge);

	return (edge >= edge_water && !mind->roam_close) ? room - EDGE_DIST : room;
}

/* Running or sliding into water or lava, or along its edge? Then against it or
 * away from it, whatever else it wants: down a stair it is in the air half the
 * time and hardly turns. */
static void Bot_Brake (botmind_t *mind)
{
	const entvars_t	*v = &sv_player->v;
	float		speed = Bot_FlatDist (vec3_origin, v->velocity);
	float		yaw, dist, away = 0;
	botedge_t	edge;

	if (speed < 60)
		return;
	yaw = Bot_YawTo (vec3_origin, v->velocity);
	dist = 24 + speed * 0.3f;
	Bot_WalkDist (mind, yaw, dist, MAX_DROP, &edge);
	if (edge >= edge_water)
		away = 180;
	else
	{
		Bot_WalkDist (mind, yaw + 40, dist * 0.7f, MAX_DROP, &edge);
		if (edge >= edge_water)
			away = -60;
		Bot_WalkDist (mind, yaw - 40, dist * 0.7f, MAX_DROP, &edge);
		if (edge >= edge_water)
			away = away ? 180 : 60;
	}
	if (!away)
		return;
	mind->move = true;
	mind->move_yaw = anglemod (yaw + away);
	mind->roam_time = 0;
	mind->brake_time = sv.time;
}

/* Room for a step in a fight, not toward water or lava */
static qboolean Bot_CanStep (const botmind_t *mind, float yaw)
{
	botedge_t	edge;

	return Bot_WalkDist (mind, yaw, EDGE_DIST, MAX_DROP, &edge) >= 60 && edge < edge_water;
}

/* Without a goal: ahead until something is in the way, then where there is most
 * room. Only where the routes don't lead anywhere (sv_botroute.c) */
static void Bot_Roam (botmind_t *mind)
{
	int	i, pass;
	float	yaw, room, best, from = mind->roam_yaw;

	mind->move = true;
	mind->move_yaw = mind->roam_yaw;
	if (sv.time < mind->roam_time && Bot_Room (mind, mind->roam_yaw, 60 + EDGE_DIST) >= 60)
		return;

	for (pass = (sv.time - mind->area_time > SHUT_IN_TIME) ? 1 : 0; pass < 3; pass++)
	{
		mind->roam_drop = pass ? ROAM_DROP : MAX_DROP;
		mind->roam_close = (pass == 2);
		best = 0;
		for (i = 0; i < 8; i++)
		{
			yaw = anglemod (from + i * 45 + (Bot_Random () - 0.5f) * 40);
			room = Bot_Room (mind, yaw, 384);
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
			Bot_Steer (mind, yaw, dist, MAX_DROP);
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
		if (Bot_CanStep (mind, mind->move_yaw))
			return;
		mind->side = -mind->side;
	}
	if (ahead)
	{
		mind->move_yaw = anglemod ((ahead > 0) ? yaw : yaw + 180);
		if (Bot_CanStep (mind, mind->move_yaw))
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
		if (sv.time - mind->brake_time > 1)
			mind->jump_time = sv.time + 0.2;	/* not over the edge */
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

static int Bot_ItemKind (const edict_t *ent)	/* in items[], -1 = none */
{
	const char	*name = PR_GetString (ent->v.classname);
	int		i;

	for (i = 0; i < NUM_ITEMS; i++)
	{
		if (!strcmp (name, items[i].classname))
			return i;
	}
	return -1;
}

/* A taken item is there without a model until it comes back */
static qboolean Bot_ItemThere (const edict_t *ent)
{
	return !ent->free && ent->v.solid == SOLID_TRIGGER && ent->v.modelindex;
}

static int Bot_Carries (botart_t art)
{
	return (int)(&sv_player->v.cnt_torch)[art - art_torch];
}

/* Does a bot of that skill and class know what to do with it? The Urn needs no hand */
static qboolean Bot_KnowsArtifact (const botskill_t *skill, botart_t art)
{
	switch (art)
	{
	case art_flask:
	case art_tome:
	case art_urn:
		return true;
	case art_glyph:
		return skill->artifacts && (int)sv_player->v.playerclass != CLASS_DEMON;
	case art_cube:
		return skill->artifacts && deathmatch.integer == 1 && !teamplay.integer;	/* cube_find_target: no other mode, any player */
	case art_torch:
	case art_summon:
	case art_flight:
		return false;
	default:
		return skill->artifacts;
	}
}

static float Bot_ArtifactValue (botart_t art, float value)
{
	const entvars_t	*v = &sv_player->v;
	int		have = Bot_Carries (art), most = (art == art_urn) ? 2 : 15;	/* artifact_touch */

	if (have >= most || (art == art_disc && have >= ENOUGH_DISCS))
		return 0;
	if (!Bot_KnowsArtifact (Bot_Skill (&minds[host_client - svs.clients]), art))
		return value * UNUSED_SHARE / (1 + have);
	if (!((int)v->items & (IT_WEAPON2 | IT_WEAPON3 | IT_WEAPON4)))
		value *= 0.5f;		/* a weapon first */
	if (art == art_flask || art == art_urn)
		return value;
	if (art == art_krater && v->max_mana > 0)	/* as good as mana, and to keep */
		value *= q_max(0.3f, 1 - (v->bluemana + v->greenmana) / (2 * v->max_mana));
	return value / (1 + have);
}

/* What its health is worth with its armor */
static float Bot_Toughness (void)
{
	const entvars_t	*v = &sv_player->v;
	int		playerclass = CLAMP(1, (int)v->playerclass, MAX_PLAYER_CLASS) - 1;
	float		share = 0;

	if (v->armor_amulet > 0)
		share += armor_share[playerclass][0];
	if (v->armor_bracer > 0)
		share += armor_share[playerclass][1];
	if (v->armor_breastplate > 0)
		share += armor_share[playerclass][2];
	if (v->armor_helmet > 0)
		share += armor_share[playerclass][3];
	return v->health / (1 - share);
}

/* What an item of that kind is worth to the bot now, 0 = nothing */
static float Bot_KindValue (int i)
{
	const entvars_t	*v = &sv_player->v;
	int		own = v->items, playerclass;
	float		blue, green, again;
	qboolean	hurt;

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
		/* who would leave the next fight needs it first */
		hurt = Bot_Skill (&minds[host_client - svs.clients])->retreats && !v->cnt_h_boost && Bot_Toughness () < RETREAT_HEALTH;
		return items[i].value * (1 - v->health / v->max_health) * (hurt ? HURT_WORTH : 1);
	case need_blue:
		return items[i].value * blue;
	case need_green:
		return items[i].value * green;
	case need_mana:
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
		return Bot_ArtifactValue (items[i].art, items[i].value);
	}
}

static float Bot_ItemValue (const edict_t *ent)
{
	int	kind;

	if (!Bot_ItemThere (ent))
		return 0;
	if (!strcmp (PR_GetString (ent->v.model), "models/bag.mdl"))
		return BACKPACK_VALUE;
	kind = Bot_ItemKind (ent);
	return (kind < 0) ? 0 : Bot_KindValue (kind);
}

static qboolean Bot_ItemReachable (const botmind_t *mind, edict_t *ent)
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
	return Bot_WalkDist (mind, Bot_YawTo (sv_player->v.origin, spot), dist, MAX_DROP, NULL) >= dist - 24;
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
		if (!Bot_ItemReachable (mind, ent))
			continue;
		best = i;
		best_value = value;
	}
	if (best)
		mind->item_score = best_value;
	if (best && best != mind->item)
	{
		mind->item = best;
		mind->item_give_up = sv.time + 2 +
			Bot_FlatDist (sv_player->v.origin, EDICT_NUM(best)->v.origin) / 200;
	}
}

/*
===============================================================================

WHERE TO GO

===============================================================================
*/

/* Once a level, and again if somebody makes the graph anew */
static void Bot_FindPlaces (void)
{
	int	i, graph;

	if (sv.time < places_time || places_clients != svs.maxclients)
	{	/* another level */
		places_clients = svs.maxclients;
		num_places = 0;
		places_graph = 0;
	}
	places_time = sv.time;
	graph = HL_NavGraph ();		/* it takes a moment: while the level starts */
	if (sv.time < SETTLE_TIME)
		return;
	if (graph == places_graph)
		return;
	places_graph = graph;
	num_places = 0;
	memset (place_gone, 0, sizeof(place_gone));
	memset (place_avoid, 0, sizeof(place_avoid));
	for (i = 0; i < svs.maxclients; i++)
	{	/* its points were the old graph's */
		BotRoute_Clear (i);
		minds[i].goal = -1;
		minds[i].routed = minds[i].chases = false;
	}

	for (i = svs.maxclients + 1; graph && i < sv.num_edicts && num_places < MAX_PLACES; i++)
	{
		const edict_t	*ent = EDICT_NUM(i);
		place_t		*place = &places[num_places];
		int		j;

		if (ent->free || ent->v.owner)
			continue;	/* thrown away by a player */
		place->item = Bot_ItemKind (ent);
		if (place->item < 0)
			continue;
		place->edict = i;
		for (j = 0; j < 3; j++)
			place->spot[j] = (ent->v.absmin[j] + ent->v.absmax[j]) / 2;
		place->point = Nav_PointIn (ent->v.absmin, ent->v.absmax);
		place->leaps = place->boots = false;
		if (place->point < 0)
		{	/* it hangs in the air */
			place->point = Nav_LeapIn (ent->v.absmin, ent->v.absmax, 0, &place->leap);
			if (place->point < 0)
			{	/* with the boots of speed? */
				place->point = Nav_LeapIn (ent->v.absmin, ent->v.absmax, NAV_HASTE_SPEED, &place->leap);
				place->boots = (place->point >= 0);
			}
			place->leaps = (place->point >= 0);
		}
		num_places++;
	}
}

static qboolean Bot_PlaceFilled (const place_t *place)
{
	const edict_t	*ent = EDICT_NUM(place->edict);

	return Bot_ItemThere (ent) && Bot_ItemKind (ent) == place->item;
}

/* Is that spot in plain view? */
static qboolean Bot_SeesSpot (const botskill_t *skill, vec3_t spot)
{
	vec3_t	eye;
	float	dist = Bot_FlatDist (sv_player->v.origin, spot);

	if (dist > SPOT_DIST || (dist > 100 && !Bot_InView (spot, skill->fov)))
		return false;
	VectorAdd (sv_player->v.origin, sv_player->v.view_ofs, eye);
	return Bot_TraceLine (eye, spot, MOVE_NOMONSTERS, sv_player).fraction == 1;
}

/* It finds nothing there */
static void Bot_NoteEmpty (int slot, int i, const botskill_t *skill)
{
	double	*gone = &place_gone[slot][i];
	int	kind = places[i].item;

	if (deathmatch.integer != 1 && strncmp (items[kind].classname, "art_", 4))
		*gone = sv.time + 3600;		/* only artifacts come back then */
	else if (skill->remembers == 2 || (skill->remembers && items[kind].need <= need_weapon4_staff))
		*gone = sv.time + items[kind].back;
	else
		*gone = sv.time + 15 + 45 * Bot_Random ();	/* it guesses */
}

/* What it sees against what it believes */
static void Bot_Observe (int slot, const botskill_t *skill)
{
	int	i;
	double	*gone = place_gone[slot];

	for (i = 0; i < num_places; i++)
	{
		place_t		*place = &places[i];
		qboolean	filled = Bot_PlaceFilled (place);

		if (filled == (gone[i] <= sv.time) || !Bot_SeesSpot (skill, place->spot))
			continue;
		if (filled)
			gone[i] = 0;
		else
			Bot_NoteEmpty (slot, i, skill);
	}
}

/* The boots of speed, for a jump that many seconds from here */
static qboolean Bot_HasBoots (const botmind_t *mind, float seconds)
{
	const entvars_t	*v = &sv_player->v;

	if (((int)v->artifact_active & ART_HASTE) && v->haste_time > sv.time + 1.5 * seconds + 4)
		return true;
	return v->cnt_haste > 0 && Bot_KnowsArtifact (Bot_Skill (mind), art_haste);
}

/* A way to a point of the graph, but not through its own tripwire */
static qboolean Bot_RouteTo (int slot, int point, const nav_leg_t *leap)
{
	if (!BotRoute_To (slot, point, leap))
		return false;
	if (sv.time < minds[slot].wire_time && BotRoute_Crosses (slot, minds[slot].wire[0], minds[slot].wire[1]))
	{
		BotRoute_Clear (slot);
		return false;
	}
	return true;
}

static int	choose_frame;	/* a bot has looked through the places in this one */

/* The place with the best value for the time it takes, and the way there. Only
 * weapons: for who has none, with an enemy near. False = nothing */
static qboolean Bot_ChooseGoal (botmind_t *mind, qboolean only_weapons)
{
	int		slot = mind - minds, i, best = -1, count = 0, from;
	float		score, best_score = 0;
	qboolean	kept;
	static int	points[MAX_PLACES];
	static float	seconds[MAX_PLACES];

	if (choose_frame == host_framecount)
		return mind->goal >= 0 && mind->routed && !mind->chases && !only_weapons;	/* one bot a frame: it can take some ms */
	choose_frame = host_framecount;

	mind->goal_time = sv.time + CHOOSE_TIME * (0.8 + 0.4 * Bot_Random ());
	from = -1;
	if (num_places && (((int)sv_player->v.flags & FL_ONGROUND) || sv_player->v.waterlevel >= 2))
		from = Nav_Point (sv_player->v.origin, 1);
	if (from < 0)
	{	/* in the air, or on the edge of something: from the next step */
		mind->goal_time = mind->no_goal_time = mind->no_arms_time = sv.time + 0.3;
		return mind->goal >= 0 && mind->routed && !mind->chases && !only_weapons;
	}
	for (i = 0; i < num_places; i++)
		points[i] = places[i].point;
	Nav_Times (from, points, num_places, seconds);

	for (i = 0; i < num_places; i++)
	{
		if (seconds[i] < 0 || sv.time < place_avoid[slot][i] || place_gone[slot][i] > sv.time + seconds[i])
			continue;
		if (only_weapons && (items[places[i].item].need > need_weapon4_staff || seconds[i] > ARM_SECONDS))
			continue;
		if (places[i].boots && !Bot_HasBoots (mind, seconds[i]))
			continue;
		score = Bot_KindValue (places[i].item);
		score /= seconds[i] + 2;
		if (i == mind->goal)
			score *= WORTH_IT;
		if (score > best_score)
		{
			best = i;
			best_score = score;
		}
	}
	if (best < 0 && !only_weapons)
	{	/* it needs nothing: on to some place, where the others may be */
		if (mind->goal >= 0 && !mind->goal_score && mind->routed && !mind->chases)
			return true;
		for (i = 0; i < num_places; i++)
		{
			if (seconds[i] > 2 && !places[i].boots && sv.time >= place_avoid[slot][i] && Bot_Random () * ++count < 1)
				best = i;
		}
	}
	if (best < 0)
	{
		if (only_weapons)
			mind->no_arms_time = sv.time + 1;
		else
			mind->no_goal_time = sv.time + 1;
		return false;
	}

	kept = (best == mind->goal && mind->routed && !mind->chases);
	mind->goal = best;
	mind->goal_score = best_score;
	if (kept)
		return true;
	mind->chases = false;
	mind->routed = Bot_RouteTo (slot, places[best].point, places[best].leaps ? &places[best].leap : NULL);
	if (!mind->routed)
	{
		place_avoid[slot][best] = sv.time + 20;
		mind->goal = -1;
		if (sv.time < mind->wire_time)
			mind->no_goal_time = sv.time + 0.5;	/* not all that lie behind it, one after the other */
	}
	return mind->routed;
}

typedef enum { refuge_none, refuge_later, refuge_found } botrefuge_t;

/* The best place that it reaches before the enemy, as far as it knows where that
 * one is: with something that heals, out of its sight. Later: it can't look now,
 * and isn't on the way to one */
static botrefuge_t Bot_FindRefuge (botmind_t *mind)
{
	int		slot = mind - minds, i, tries, best, from, enemy;
	float		value, other, best_score;
	qboolean	goes = mind->goal >= 0 && mind->routed && !mind->chases;
	vec3_t		eye;
	static int	points[MAX_PLACES];
	static float	own[MAX_PLACES], others[MAX_PLACES], score[MAX_PLACES];

	if (goes && mind->state == bot_retreat && (sv.time < mind->retreat_look || BotRoute_Busy (slot)))
		return refuge_found;
	if (choose_frame == host_framecount || (!((int)sv_player->v.flags & FL_ONGROUND) && sv_player->v.waterlevel < 2))
		return goes ? refuge_found : refuge_later;
	from = Nav_Point (sv_player->v.origin, 1);
	if (from < 0)
		return goes ? refuge_found : refuge_later;
	choose_frame = host_framecount;
	mind->retreat_look = sv.time + 1;

	enemy = Nav_Point (mind->enemy_spot, 0);
	for (i = 0; i < num_places; i++)
		points[i] = places[i].point;
	Nav_Times (from, points, num_places, own);
	Nav_Times (enemy, points, num_places, others);
	VectorCopy (mind->enemy_spot, eye);
	eye[2] += BODY_HEIGHT;

	for (i = 0; i < num_places; i++)
	{
		score[i] = 0;
		if (own[i] < 0 || own[i] > RETREAT_TIME || places[i].leaps || sv.time < place_avoid[slot][i])
			continue;
		/* somewhere off the graph: as if it could go straight there */
		other = (enemy < 0) ? Bot_FlatDist (mind->enemy_spot, places[i].spot) / RUN_FORWARD : others[i];
		if (other >= 0 && other < own[i] + RETREAT_LEAD)
			continue;
		value = (place_gone[slot][i] > sv.time + own[i]) ? 0 : Bot_KindValue (places[i].item);
		if (!value && own[i] < 1)
			continue;	/* it is there */
		if (items[places[i].item].need == need_health || items[places[i].item].art == art_flask ||
				items[places[i].item].art == art_urn || items[places[i].item].art == art_icon)
			value *= 1.5f;
		score[i] = 10 + value;
		if (Bot_TraceLine (eye, places[i].spot, MOVE_NOMONSTERS, sv_player).fraction < 1)
			score[i] += 20;
		score[i] /= own[i] + 2;
		if (goes && i == mind->goal)
			score[i] *= WORTH_IT;
	}
	for (tries = 0; tries < REFUGES; tries++)
	{
		best = -1;
		best_score = 0;
		for (i = 0; i < num_places; i++)
		{
			if (score[i] > best_score)
			{
				best = i;
				best_score = score[i];
			}
		}
		if (best < 0)
			return refuge_none;
		if (goes && !tries && best == mind->goal)
			return refuge_found;
		mind->goal = best;
		mind->goal_score = best_score;
		mind->chases = false;
		mind->routed = Bot_RouteTo (slot, places[best].point, NULL);
		if (mind->routed)
			return refuge_found;
		place_avoid[slot][best] = sv.time + 20;
		mind->goal = -1;
		score[best] = 0;
	}
	return refuge_later;	/* there are more */
}

static void Bot_EndRetreat (botmind_t *mind, float pause)
{
	mind->retreats = false;
	mind->retreat_low = 0;
	mind->retreat_next = sv.time + pause;
	mind->goal_time = 0;		/* what is worth going for now? */
	if (!mind->enemy_visible)
		mind->enemy = -1;	/* it got away: not back to look for it */
}

/* Leaves a fight that it can't take much more of. What it goes by is its own
 * health: the enemy's it can't see */
static qboolean Bot_Retreat (botmind_t *mind, const botskill_t *skill)
{
	const entvars_t	*v = &sv_player->v;
	float		tough = Bot_Toughness ();

	if (!skill->retreats || mind->enemy < 0 || v->cnt_h_boost > 0 || ((int)v->artifact_active & ART_INVINCIBILITY) ||
			tough >= (mind->retreats ? q_min(RETREAT_HEALED, 0.9f * v->max_health) : RETREAT_HEALTH))
	{
		if (mind->retreats)
			Bot_EndRetreat (mind, 0);
		mind->retreat_low = 0;
		return false;
	}
	if (!mind->retreats)
	{
		if (sv.time < mind->retreat_next || sv.time < mind->no_route_time || !num_places)
			return false;
		if (!mind->enemy_visible && (!mind->hurt_last || sv.time - mind->hurt_last > HURT_TIME))
			return false;
		if (!mind->retreat_low)
		{
			mind->retreat_low = sv.time;
			if (Bot_Random () > skill->art_chance)
			{	/* it doesn't think of it */
				mind->retreat_low = 0;
				mind->retreat_next = sv.time + MISSED_TIME;
				return false;
			}
		}
		if (sv.time - mind->retreat_low < skill->art_delay)
			return false;
		mind->retreats = true;
		mind->retreat_start = sv.time;
	}
	else if (sv.time - mind->retreat_start > RETREAT_TIME)
	{
		Bot_EndRetreat (mind, RETREAT_PAUSE);
		return false;
	}
	switch (Bot_FindRefuge (mind))
	{
	case refuge_found:
		return true;
	case refuge_none:
		if (mind->enemy_visible)
			mind->cornered_time = sv.time;
		Bot_EndRetreat (mind, 2);
		return false;
	default:
		return false;	/* fights on for a moment */
	}
}

static void Bot_LeaveRoute (botmind_t *mind)
{
	mind->routed = mind->chases = false;
}

/* On the way to the best item. False = there is no way to anything */
static qboolean Bot_GoCollect (botmind_t *mind, qboolean only_weapons)
{
	int	slot = mind - minds;

	if (sv.time < mind->no_route_time)
		return false;
	if (mind->goal >= 0 && only_weapons && items[places[mind->goal].item].need > need_weapon4_staff)
		mind->goal = -1;
	if (mind->goal >= 0 && place_gone[slot][mind->goal] > sv.time + BotRoute_SecondsLeft (slot) + 1)
		mind->goal = -1;	/* somebody was quicker */
	if (mind->goal >= 0 && mind->goal_score && Bot_KindValue (places[mind->goal].item) <= 0)
		mind->goal = -1;	/* it has that now */
	if (mind->goal >= 0 && mind->routed && !mind->chases && sv.time < mind->goal_time &&
			(!only_weapons || BotRoute_SecondsLeft (slot) <= ARM_SECONDS))
		return true;
	if (sv.time < (only_weapons ? mind->no_arms_time : mind->no_goal_time))
		return false;
	return Bot_ChooseGoal (mind, only_weapons);
}

/* On the way to where the enemy is, or was last seen */
static qboolean Bot_Chase (botmind_t *mind)
{
	int	slot = mind - minds, point;

	if (sv.time < mind->no_route_time || !num_places)
		return false;
	if (sv.time < mind->chase_time)
		return mind->routed && mind->chases;
	if (!((int)sv_player->v.flags & FL_ONGROUND) && sv_player->v.waterlevel < 2)
		return mind->routed && mind->chases;
	mind->chase_time = sv.time + 0.7;
	if (mind->routed && mind->chases && BotRoute_Busy (slot))
		return true;		/* that first */
	point = Nav_Point (mind->enemy_spot, 0);
	if (point < 0 || (mind->routed && mind->chases && point == BotRoute_Goal (slot)))
		return mind->routed && mind->chases;	/* it is in the air, or stands still */
	if (!Bot_RouteTo (slot, point, NULL) || BotRoute_SecondsLeft (slot) > CHASE_SECONDS)
	{
		BotRoute_Clear (slot);
		mind->routed = mind->chases = false;
		mind->chase_time = sv.time + 3;
		return false;
	}
	return mind->routed = mind->chases = true;
}

/* The frame's step on the way */
static void Bot_FollowRoute (botmind_t *mind, const botskill_t *skill)
{
	const entvars_t	*v = &sv_player->v;
	int		slot = mind - minds, i;
	/* as CL_BaseMove: no running on top of Haste */
	float		run = (v->hasted > 1) ? 0.5f * RUN_FORWARD * v->hasted : RUN_FORWARD * ((v->hasted > 0) ? v->hasted : 1);

	mind->breaks = 0;
	switch (BotRoute_Follow (slot, run, &mind->steer))
	{
	case route_arrived:
		mind->fails = 0;
		if (!mind->chases && mind->goal >= 0)
		{
			if (Bot_PlaceFilled (&places[mind->goal]))
			{	/* it stands in it and doesn't get it, or doesn't need it now */
				place_avoid[slot][mind->goal] = sv.time + 10;
			}
			else if (place_gone[slot][mind->goal] <= sv.time)
				Bot_NoteEmpty (slot, mind->goal, skill);
			mind->goal = -1;
		}
		Bot_LeaveRoute (mind);
		break;
	case route_failed:
		if (mind->chases)
			mind->chase_time = sv.time + 3;
		else if (mind->goal >= 0)
			place_avoid[slot][mind->goal] = sv.time + 30;
		mind->goal = -1;
		if (sv.time - mind->fail_time > FAIL_TIME)
			mind->fails = 0;
		mind->fail_time = sv.time;
		if (++mind->fails >= MAX_FAILS)
		{
			mind->no_route_time = sv.time + FAIL_TIME;
			mind->fails = 0;
		}
		Bot_LeaveRoute (mind);
		break;
	case route_none:
		Bot_LeaveRoute (mind);
		break;
	case route_follows:
		if (sv.time < mind->wire_time && BotRoute_Crosses (slot, mind->wire[0], mind->wire[1]))
		{	/* made anew since it was chosen */
			if (!mind->chases && mind->goal >= 0)
				place_avoid[slot][mind->goal] = sv.time + 20;
			mind->goal = -1;
			BotRoute_Clear (slot);
			Bot_LeaveRoute (mind);
			mind->move = false;
			break;
		}
		mind->move = mind->steer.move;
		if (mind->move)
			mind->move_yaw = mind->steer.yaw;
		if (mind->steer.hit)
		{
			const edict_t	*ent = EDICT_NUM(mind->steer.hit);
			vec3_t		shot;

			VectorCopy (v->origin, shot);
			shot[2] += SHOT_HEIGHT(v);
			mind->breaks = mind->steer.hit;
			mind->want = 0;
			for (i = 0; i < 3; i++)
			{
				float	in = q_min(8, (ent->v.absmax[i] - ent->v.absmin[i]) / 2);

				mind->break_spot[i] = CLAMP(ent->v.absmin[i] + in, shot[i], ent->v.absmax[i] - in);
			}
			if (Bot_FlatDist (shot, mind->break_spot) < BREAK_DIST)
				mind->move = false;
			else if (!mind->move)
			{
				mind->move = true;
				mind->move_yaw = Bot_YawTo (shot, mind->break_spot);
				mind->steer.speed = 200;
			}
		}
		break;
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

static qboolean Bot_HasTome (void)
{
	return ((int)sv_player->v.artifact_active & ART_TOMEOFPOWER) != 0;
}

static const botweapon_t *Bot_Weapon (int slot)
{
	int	playerclass = CLAMP(1, (int)sv_player->v.playerclass, MAX_PLAYER_CLASS);

	return &weapons[Bot_HasTome ()][playerclass - 1][slot];
}

/* A block of ice: the ice mace does nothing to it, any other hit breaks it */
static qboolean Bot_IsFrozen (const edict_t *ent)
{
	return ((int)ent->v.artifact_active & ARTFLAG_FROZEN) && Bot_Field (ent, ofs_pausetime) > sv.time;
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
	if ((weapon->flags & WF_ICE) && mind->enemy >= 0 && mind->enemy_visible && Bot_IsFrozen (svs.clients[mind->enemy].edict))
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
	for (order = weapon_order[Bot_HasTome ()][playerclass - 1][band]; *order; order++)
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

static void Bot_Turn (float turn, float pitch, float yaw)
{
	float	*view = sv_player->v.v_angle;
	float	most = turn * host_frametime;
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
	if ((weapon->flags & WF_RECOIL) && mind->edge_behind)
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

ARTIFACTS

===============================================================================
*/

/* A Tome is worth its use if a weapon that gains by it can shoot for a while */
static qboolean Bot_TomeWorth (float dist)
{
	const entvars_t	*v = &sv_player->v;
	int		band, slot, playerclass = CLAMP(1, (int)v->playerclass, MAX_PLAYER_CLASS) - 1;
	const char	*order;

	for (band = 0; band < NUM_BANDS - 1 && dist > band_dist[band]; band++)
		;
	for (order = weapon_order[1][playerclass][band]; *order; order++)
	{
		const botweapon_t	*weapon;

		slot = *order - '1';
		weapon = &weapons[1][playerclass][slot];
		if (!((int)v->items & weapon_bits[slot]) || (weapon->range && dist > weapon->range))
			continue;
		if ((weapon->flags & WF_SPLASH) && dist <= SPLASH_DIST)
			continue;
		if ((!weapon->blue || v->bluemana >= weapon->worth) && (!weapon->green || v->greenmana >= weapon->worth))
			return true;
	}
	return false;
}

/* An enemy's missile that it has had the time to see coming is close */
static qboolean Bot_MissileComes (const botskill_t *skill)
{
	const entvars_t	*v = &sv_player->v;
	vec3_t		body, eye, way;
	int		i, owner;
	float		speed, dist;

	VectorCopy (v->origin, body);
	body[2] += BODY_HEIGHT;
	VectorAdd (v->origin, v->view_ofs, eye);
	for (i = svs.maxclients + 1; i < sv.num_edicts; i++)
	{
		edict_t	*ent = EDICT_NUM(i);

		if (ent->free || (ent->v.movetype != MOVETYPE_FLYMISSILE && ent->v.movetype != MOVETYPE_BOUNCEMISSILE))
			continue;
		if (!strcmp (PR_GetString (ent->v.classname), "hook"))
			continue;	/* a set staff's chain: UseBlast leaves it alone */
		owner = NUM_FOR_EDICT(PROG_TO_EDICT(ent->v.owner));
		if (owner < 1 || owner > svs.maxclients || !Bot_IsEnemy (owner - 1))
			continue;
		VectorSubtract (body, ent->v.origin, way);
		dist = VectorNormalize (way);
		speed = VectorLength (ent->v.velocity);
		if (dist > 180 || speed < 100 || DotProduct (way, ent->v.velocity) < 0.9 * speed)
			continue;
		if (Bot_FlatDist (ent->v.origin, svs.clients[owner - 1].edict->v.origin) < skill->reaction * speed)
			continue;
		if (Bot_InView (ent->v.origin, skill->fov) && Bot_TraceLine (eye, ent->v.origin, MOVE_NOMONSTERS, sv_player).fraction == 1)
			return true;
	}
	return false;
}

/* Does it look at the enemy, to throw something at it? */
static qboolean Bot_OnTarget (const botmind_t *mind)
{
	const float	*view = sv_player->v.v_angle;
	vec3_t		shot, spot;
	float		pitch;

	VectorCopy (sv_player->v.origin, shot);
	shot[2] += SHOT_HEIGHT(&sv_player->v);
	VectorCopy (mind->enemy_spot, spot);
	spot[2] += BODY_HEIGHT;
	pitch = -atan2 (spot[2] - shot[2], q_max(Bot_FlatDist (shot, spot), 1)) * (180 / M_PI);
	return fabs (Bot_AngleDelta (Bot_YawTo (shot, spot), view[YAW])) < 6 && fabs (pitch - view[PITCH]) < 6 &&
		Bot_TraceLine (shot, spot, MOVE_NOMONSTERS, sv_player).fraction == 1;
}

/* Walls that way and on the other side, near enough to throw a tripwire at the
 * one and have its chain shot to the other? Where they are */
static qboolean Bot_Walls (float yaw, vec3_t wall, vec3_t opposite)
{
	vec3_t	shot, end;
	float	x = cos (yaw * (M_PI / 180)) * PASSAGE_WIDTH, y = sin (yaw * (M_PI / 180)) * PASSAGE_WIDTH;
	trace_t	trace;

	VectorCopy (sv_player->v.origin, shot);
	shot[2] += SHOT_HEIGHT(&sv_player->v);
	VectorCopy (shot, end);
	end[0] += x;
	end[1] += y;
	trace = Bot_TraceLine (shot, end, MOVE_NOMONSTERS, sv_player);
	if (trace.fraction == 1 || trace.startsolid)
		return false;
	VectorCopy (trace.endpos, wall);
	end[0] = shot[0] - x;
	end[1] = shot[1] - y;
	trace = Bot_TraceLine (shot, end, MOVE_NOMONSTERS, sv_player);
	VectorCopy (trace.endpos, opposite);
	return trace.fraction < 1 && Bot_FlatDist (wall, opposite) <= PASSAGE_WIDTH;
}

/* In a passage, as the enemy comes along it: the yaw of the nearer wall */
static qboolean Bot_InPassage (const botmind_t *mind, float *yaw)
{
	const entvars_t	*v = &sv_player->v;
	float		across = Bot_YawTo (mind->enemy_spot, v->origin) + 90;
	vec3_t		wall, opposite;

	if (!Bot_Walls (across, wall, opposite))
		return false;
	*yaw = anglemod ((Bot_FlatDist (v->origin, wall) <= Bot_FlatDist (v->origin, opposite)) ? across : across + 180);
	return true;
}

/* Runs away from the enemy's side: what it leaves behind doesn't hit it */
static qboolean Bot_GetsAway (const botmind_t *mind)
{
	const entvars_t	*v = &sv_player->v;
	float		yaw = Bot_YawTo (mind->enemy_spot, v->origin) * (M_PI / 180);

	return v->velocity[0] * cos (yaw) + v->velocity[1] * sin (yaw) > 150;
}

/* Is this the moment for it? Only from what a player knows: its own state, and
 * the enemy as far as it is seen. moment_now: it has had its time to react */
typedef enum { moment_no, moment_yes, moment_now } botmoment_t;

static botmoment_t Bot_WantsArtifact (const botmind_t *mind, const botskill_t *skill, botart_t art)
{
	const entvars_t	*v = &sv_player->v;
	const edict_t	*enemy = (mind->enemy >= 0 && mind->enemy_visible) ? svs.clients[mind->enemy].edict : NULL;
	qboolean	hit = sv.time - mind->hurt_last < HURT_TIME && mind->hurt_last, melee, armed;
	qboolean	flees = mind->state == bot_retreat;
	qboolean	unseen = enemy && ((int)enemy->v.effects & EF_NODRAW);	/* the scripts' seekers can't find it */
	float		dist = enemy ? Bot_FlatDist (v->origin, mind->enemy_spot) : 0;

	if ((int)Bot_Field (sv_player, ofs_flags2) & FL2_CHAINED)
		return art == art_disc || art == art_chaos;	/* nothing else works then */
	if (Bot_Field (sv_player, ofs_sheep_time) > sv.time)
		return art == art_tome && Bot_Field (sv_player, ofs_sheep_time) > sv.time + 3;
	if (enemy && ((int)enemy->v.artifact_active & ART_INVINCIBILITY) && art != art_flask && art != art_chaos)
		enemy = NULL;		/* nothing hurts it now: a waste */
	melee = (Bot_Weapon (mind->want)->flags & WF_MELEE) != 0;
	armed = ((int)v->items & (IT_WEAPON2 | IT_WEAPON3 | IT_WEAPON4)) != 0;

	switch (art)
	{
	case art_flask:
		return v->health <= v->max_health - 25 && (enemy || (mind->hurt_last && sv.time - mind->hurt_last < 3));
	case art_krater:
		return armed && v->max_mana > 0 && v->bluemana < v->max_mana / 4 && v->greenmana < v->max_mana / 4;
	case art_tome:
		return enemy && !((int)v->artifact_active & ART_TOMEOFPOWER) && Bot_TomeWorth (dist);
	case art_icon:
		return enemy && hit && v->health < v->max_health * 0.8f && !((int)v->artifact_active & ART_INVINCIBILITY);
	case art_chaos:
		return hit && (v->health < 25 || (mind->cornered_time && sv.time - mind->cornered_time < 2)) &&
			!v->cnt_h_boost && !v->cnt_sh_boost &&
			!((int)v->artifact_active & ART_INVINCIBILITY);
	case art_disc:
		if (Bot_MissileComes (skill))
			return moment_now;
		return enemy && dist < (flees ? 180 : 150) && fabs (mind->enemy_spot[2] - v->origin[2]) < 100 && (flees || !melee);
	case art_polymorph:
		return enemy && dist > 60 && dist < 400 && strcmp (PR_GetString (enemy->v.model), "models/sheep.mdl") &&
			Bot_OnTarget (mind);
	case art_invisibility:
		return enemy && (flees || dist > 400) && !((int)v->artifact_active & ART_INVISIBILITY);
	case art_haste:
		return enemy && (flees || (melee && dist > 200 && dist < 800)) && !((int)v->artifact_active & ART_HASTE);
	case art_glyph:
		if ((int)v->playerclass == CLASS_CRUSADER)	/* stays where it is, goes off after 0.75 s, hurts within 90 units (Portals: 140) */
			return enemy && flees && dist > 150 && dist < 330 && Bot_GetsAway (mind);
		if ((int)v->playerclass == CLASS_ASSASSIN)	/* ready after about a second */
		{
			float	yaw;

			return enemy && flees && dist > 250 && dist < 700 && ((int)v->flags & FL_ONGROUND) &&
				!mind->steer.face && Bot_GetsAway (mind) && Bot_InPassage (mind, &yaw);
		}
		if ((int)v->playerclass == CLASS_PALADIN)	/* 700 ahead and 200 up: comes down to the same height at 350 */
			return enemy && dist > 200 && dist < 420 && Bot_OnTarget (mind);
		return enemy && !unseen && dist > 200 && dist < 800;	/* goes off within 100 units of a target */
	case art_cube:
		return enemy && !unseen && dist < 500 && ((int)v->artifact_flags & AFL_CUBES) != AFL_CUBES;
	default:
		return false;
	}
}

/* Uses one, by the impulse of a person's key */
static void Bot_UseArtifact (botmind_t *mind, const botskill_t *skill, botart_t art)
{
	entvars_t	*v = &sv_player->v;

	if (art == art_glyph && (int)v->playerclass == CLASS_ASSASSIN)
	{	/* turns to the wall first, see Bot_ThrowTripwire */
		if (Bot_InPassage (mind, &mind->trap_yaw))
			mind->trap_time = sv.time + 1;
	}
	else if ((int)Bot_Field (sv_player, ofs_flags2) & FL2_CHAINED)
	{	/* only this one gets through (ImpulseCommands) */
		v->inventory = art;
		v->impulse = 23;
	}
	else
		v->impulse = 99 + art;
	mind->art_next = sv.time + 0.3 + skill->art_delay;
	if (art == art_glyph)
		mind->art_missed[art] = sv.time + MISSED_TIME;	/* not all of them at one enemy */
	else if (art == art_polymorph || art == art_chaos)
		mind->art_missed[art] = sv.time + 1;		/* until this one has worked */
	mind->art_since[art] = 0;
	if (art == art_chaos)
	{	/* somewhere else in a moment */
		BotRoute_Clear (mind - minds);
		mind->routed = mind->chases = false;
		mind->goal = mind->enemy = -1;
		mind->enemy_visible = false;
		mind->hurt_time = mind->hurt_last = 0;
		mind->trap_time = 0;
	}
}

/* Once it looks at the wall, if everything is still as it was */
static void Bot_ThrowTripwire (botmind_t *mind)
{
	entvars_t	*v = &sv_player->v;
	vec3_t		wall, opposite;

	if (!mind->trap_time)
		return;
	if (sv.time >= mind->trap_time || mind->state != bot_retreat || !Bot_Carries (art_glyph) ||
		((int)Bot_Field (sv_player, ofs_flags2) & FL2_CHAINED) || Bot_Field (sv_player, ofs_sheep_time) > sv.time)
	{
		mind->trap_time = 0;
		return;
	}
	if (v->impulse >= 100 || (mind->routed && mind->steer.haste))
		return;		/* something else first */
	if (fabs (Bot_AngleDelta (mind->trap_yaw, v->v_angle[YAW])) > 8 || fabs (v->v_angle[PITCH]) > 8 ||
			!Bot_Walls (v->v_angle[YAW], wall, opposite))
		return;
	v->impulse = 99 + art_glyph;
	mind->trap_time = 0;
	VectorCopy (wall, mind->wire[0]);
	VectorCopy (opposite, mind->wire[1]);
	mind->wire_time = sv.time + WIRE_TIME;
}

static void Bot_Artifacts (botmind_t *mind, const botskill_t *skill)
{
	/* the most urgent first */
	static const botart_t	order[] = { art_disc, art_chaos, art_icon, art_flask, art_polymorph, art_tome,
						art_krater, art_cube, art_glyph, art_haste, art_invisibility };
	int	i;

	if (sv.time < mind->art_time)
		return;
	mind->art_time = sv.time + DECIDE_TIME;

	for (i = 0; i < (int)(sizeof(order) / sizeof(order[0])); i++)
	{
		botart_t	art = order[i];
		botmoment_t	moment;

		if (!Bot_Carries (art) || !Bot_KnowsArtifact (skill, art))
			continue;
		if (mind->art_missed[art] && sv.time >= mind->art_missed[art])
			mind->art_missed[art] = mind->art_since[art] = 0;
		moment = Bot_WantsArtifact (mind, skill, art);
		if (moment == moment_no)
		{	/* gone for an instant doesn't count */
			if (sv.time - mind->art_last[art] > 0.5)
				mind->art_since[art] = 0;
			continue;
		}
		mind->art_last[art] = sv.time;
		if (mind->art_missed[art])
			continue;
		if (!mind->art_since[art])
		{
			mind->art_since[art] = sv.time;
			if (Bot_Random () > skill->art_chance)
			{
				mind->art_missed[art] = sv.time + MISSED_TIME;
				continue;
			}
		}
		if (sv.time < mind->art_next || (moment != moment_now && sv.time - mind->art_since[art] < skill->art_delay))
			continue;
		Bot_UseArtifact (mind, skill, art);
		return;
	}
}

/*
===============================================================================

THINKING

===============================================================================
*/

/* Too far for the weapon it wants, or no way to hit from here for a while (a
 * grating, a ledge): it has to go nearer */
static qboolean Bot_OutOfRange (const botmind_t *mind, float dist)
{
	const botweapon_t	*weapon = Bot_Weapon (mind->want);

	if (sv.time - q_max(mind->fire_time, mind->seen_since[mind->enemy]) > 2)
		return true;
	if (weapon->flags & WF_MELEE)
		return dist > MELEE_DIST;
	return weapon->range && dist > weapon->range;
}

static void Bot_Decide (botmind_t *mind, const botskill_t *skill)
{
	const entvars_t	*v = &sv_player->v;
	float		dist = 0;
	qboolean	unarmed;
	botedge_t	edge;
	qboolean	burns = Bot_Burns (v->origin), deep, shut_in, breakable, fights;
	qboolean	followed = mind->routed, walkable = true;
	int		slot = mind - minds;
	vec3_t		floor_spot;
	trace_t		trace;

	Bot_Look (mind, skill);
	Bot_Observe (slot, skill);

	if (burns)
	{
		if (!mind->burn_start)
			mind->burn_start = sv.time;
		mind->burn_time = sv.time;
	}
	else if (!((int)v->flags & FL_ONGROUND) && sv.time - mind->burn_time < 1.5 && mind->burn_time)
		burns = true;		/* jumping out of it */
	else
		mind->burn_start = 0;
	if (mind->routed && BotRoute_Leaps (slot) && !((int)v->flags & FL_ONGROUND) && v->waterlevel < 2)
	{	/* its way falls through a sheet of it */
		burns = false;
		mind->burn_time = mind->burn_start = 0;
	}

	deep = Bot_Deep (v->origin);
	if (!deep && v->waterlevel >= 2 && v->watertype == CONTENTS_WATER && !((int)v->flags & FL_ONGROUND))
	{	/* with its eyes over the water: can it stand? */
		VectorCopy (v->origin, floor_spot);
		floor_spot[2] -= WADE_HEIGHT;
		trace = SV_Move (sv_player->v.origin, sv_player->v.mins, sv_player->v.maxs, floor_spot,
					MOVE_NOMONSTERS, sv_player);
		deep = (trace.fraction == 1 || Bot_Deep (trace.endpos));
	}
	if (mind->routed && !burns && BotRoute_Swims (slot))
		deep = false;		/* the way leads through it */
	if (mind->routed)
		mind->area_time = 0;	/* it knows a way */
	/* an enemy it can't get at doesn't keep it where it is shut in */
	fights = (mind->enemy_visible &&
			(sv.time - mind->fire_time < 2 || sv.time - mind->area_time < 2 * SHUT_IN_TIME));
	if (!mind->area_time || (mind->enemy_visible && sv.time - mind->fire_time < 2) ||
		Bot_FlatDist (v->origin, mind->area_origin) > SHUT_IN_DIST ||
		fabs (v->origin[2] - mind->area_origin[2]) > 100)
	{
		VectorCopy (v->origin, mind->area_origin);
		mind->area_time = sv.time;
		mind->open_time = 0;
	}
	shut_in = (sv.time - mind->area_time > SHUT_IN_TIME);
	mind->breaks = 0;
	mind->move_speed = 1;
	mind->swims = deep || sv.time - mind->area_time > 4 * SHUT_IN_TIME;
	if (!burns && !deep)
		mind->exit_time = 0;

	if (mind->enemy >= 0)
	{
		dist = Bot_FlatDist (v->origin, mind->enemy_spot);
		Bot_ChooseWeapon (mind, dist);
		if (Bot_Weapon (mind->want)->flags & WF_RECOIL)
		{
			Bot_WalkDist (mind, v->v_angle[YAW] + 180, 72, MAX_DROP, &edge);
			mind->edge_behind = (edge != edge_none);
		}
	}
	else if (mind->want == 0)
		Bot_ChooseWeapon (mind, 400);	/* ready for the next one */

	if (mind->enemy >= 0 && dist > 48)
		walkable = fabs (mind->enemy_spot[2] - v->origin[2]) < 100 &&
				Bot_WalkDist (mind, Bot_YawTo (v->origin, mind->enemy_spot), dist, MAX_DROP, NULL) >= dist - 40;

	unarmed = !((int)v->items & (IT_WEAPON2 | IT_WEAPON3 | IT_WEAPON4));
	if (mind->enemy_visible && !unarmed)
		mind->item = 0;
	else
		Bot_FindItem (mind, skill, mind->enemy_visible ? dist : 0);

	if (mind->routed && !burns && BotRoute_Leaps (slot))
		return;		/* lands first; it can shoot meanwhile */

	breakable = (shut_in && !fights && !burns && !deep && Bot_FindBreakable (mind));
	if (!deep && !breakable && !fights && sv.time >= mind->open_time && Bot_Cross (mind))
		mind->state = bot_escape;
	else if (burns || deep)
	{
		mind->state = bot_escape;
		Bot_Leave (mind, burns);
	}
	else if (breakable)
	{
		mind->state = bot_escape;
		Bot_BreakOut (mind);
	}
	else if (sv.time < mind->open_time && !fights)
	{
		mind->state = bot_escape;
		Bot_GoThrough (mind);
	}
	else if (Bot_Retreat (mind, skill))
	{
		mind->state = bot_retreat;
		mind->item = 0;
	}
	else if (mind->item && (!mind->routed || mind->chases || mind->goal < 0 || mind->item_score > mind->goal_score ||
			Bot_KindValue (places[mind->goal].item) <= 0))
	{
		edict_t	*ent = EDICT_NUM(mind->item);

		mind->state = bot_collect;
		mind->routed = false;
		if (!Bot_Steer (mind, Bot_YawTo (v->origin, ent->v.origin),
				Bot_FlatDist (v->origin, ent->v.origin), MAX_DROP))
			mind->item_give_up = 0;
	}
	else if (mind->enemy_visible && unarmed && (dist > 300 || !walkable) && Bot_GoCollect (mind, true))
	{
		mind->state = bot_collect;
		mind->item = 0;
	}
	else if (mind->enemy_visible && !walkable && Bot_OutOfRange (mind, dist) && (Bot_Chase (mind) || Bot_GoCollect (mind, false)))
		mind->state = mind->chases ? bot_fight : bot_collect;
	else if (mind->enemy_visible)
	{
		mind->state = bot_fight;
		mind->routed = false;
		Bot_FightMove (mind, skill, Bot_Weapon (mind->want));
	}
	else if (mind->enemy >= 0)
	{
		mind->state = bot_search;
		if (!walkable && Bot_Chase (mind))
			;
		else if (dist < 48 || !Bot_Steer (mind, Bot_YawTo (v->origin, mind->enemy_spot), dist, MAX_DROP))
		{	/* on, the way it went */
			mind->enemy = -1;
			mind->roam_yaw = mind->enemy_yaw;
			mind->roam_time = sv.time + 2;
			mind->routed = false;
		}
		else
			mind->routed = false;
	}
	else if (Bot_GoCollect (mind, false))
	{
		mind->state = bot_collect;
		mind->item = 0;
	}
	else
	{
		mind->state = bot_roam;
		mind->routed = false;
		Bot_Roam (mind);
	}

	if (mind->state == bot_escape)
		mind->routed = false;
	if (mind->routed)
	{
		mind->open_time = 0;
		if (mind->steer.plain && followed)
			Bot_CheckStuck (mind);
		return;		/* the rest frame by frame */
	}
	mind->breaks = (mind->state == bot_escape) ? mind->breaks : 0;
	if (mind->state != bot_escape)
		Bot_Brake (mind);
	Bot_CheckStuck (mind);
}

static void Bot_Move (const botmind_t *mind)
{
	entvars_t	*v = &sv_player->v;
	float		angle, scale;

	if (mind->routed)
	{	/* exact speeds: jumps and ledges depend on them */
		if (mind->move)
		{
			angle = Bot_AngleDelta (mind->move_yaw, v->v_angle[YAW]) * (M_PI / 180);
			host_client->cmd.forwardmove = mind->steer.speed * cos (angle);
			host_client->cmd.sidemove = -mind->steer.speed * sin (angle);
		}
		host_client->cmd.upmove = mind->steer.up;
		if (mind->steer.jump || (mind->steer.plain && sv.time < mind->jump_time))
			v->button2 = 1;
		return;
	}
	/* the client puts the player's speed into its movement (CL_BaseMove): no
	 * running on top of Haste */
	scale = (v->hasted > 0) ? v->hasted : 1;
	if (scale > 1)
		scale *= 0.5f;
	scale *= mind->move_speed;
	if (mind->move)
	{
		angle = Bot_AngleDelta (mind->move_yaw, v->v_angle[YAW]) * (M_PI / 180);
		host_client->cmd.forwardmove = RUN_FORWARD * scale * cos (angle);
		host_client->cmd.sidemove = -RUN_SIDE * scale * sin (angle);
	}

	if (sv.time < mind->jump_time)
		v->button2 = 1;		/* in water: up */
}

/* Where it looks with no enemy in sight: at where one was, at where a blow came
 * from, else the way it goes, with a look over one shoulder and the other in turn */
static float Bot_LookAround (botmind_t *mind, const botskill_t *skill)
{
	const entvars_t	*v = &sv_player->v;
	float		yaw = v->v_angle[YAW];

	if (mind->noticing)
		return mind->notice_yaw;	/* what is that? */
	if (mind->enemy >= 0)
		return mind->look_yaw = Bot_YawTo (v->origin, mind->enemy_spot);
	if (mind->hurt_time)
	{
		if (sv.time - mind->hurt_time < skill->reaction)
			return yaw;
		if (sv.time - mind->hurt_last < skill->reaction + 180 / skill->turn + 1.5)
			return mind->look_yaw = mind->hurt_yaw;
		mind->hurt_time = 0;
	}

	if (mind->move)
		mind->look_yaw = mind->move_yaw;
	if (sv.time >= mind->glance_time)
	{
		if (mind->glance)
		{
			mind->glance = 0;
			mind->glance_time = sv.time + skill->reaction * (1.5 + 2 * Bot_Random ());
		}
		else
		{
			mind->glance_side = !mind->glance_side;
			mind->glance = (120 + 50 * Bot_Random ()) * (mind->glance_side ? 1 : -1);
			mind->glance_time = sv.time + fabs (mind->glance) / (GLANCE_TURN * skill->turn) + 0.2;
		}
	}
	return anglemod (mind->look_yaw + mind->glance);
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
	Bot_FindPlaces ();

	if (sv.time >= mind->decide_time)
	{
		mind->decide_time = sv.time + DECIDE_TIME;
		Bot_Decide (mind, skill);
	}
	if (mind->routed)
		Bot_FollowRoute (mind, skill);
	Bot_DriftError (mind, skill);

	/* a sheep keeps its weapon but can't use it */
	held = Bot_Field (sv_player, ofs_sheep_time) <= sv.time && Bot_HoldWeapon (mind);
	weapon = Bot_Weapon (Bot_HeldSlot ());

	if (mind->state == bot_escape && mind->move && !mind->breaks)
	{	/* out of the water first */
		mind->press_time = 0;
		Bot_Turn (skill->turn, 0, mind->move_yaw);
	}
	else if (mind->routed && mind->steer.face)
	{
		mind->press_time = 0;
		Bot_Turn (GLANCE_TURN * skill->turn, 0, mind->move_yaw);
	}
	else if (sv.time < mind->trap_time && !mind->breaks)
	{
		mind->press_time = 0;
		Bot_Turn (GLANCE_TURN * skill->turn, 0, mind->trap_yaw);
	}
	else if (mind->enemy >= 0 && mind->enemy_visible && !mind->breaks)
	{
		Bot_Aim (mind, skill, weapon, spot, &pitch, &yaw);
		pitch += mind->error[0];
		yaw += mind->error[1];
		Bot_Turn (skill->turn, pitch, yaw);
		if (held)
		{
			Bot_Fire (mind, weapon, Bot_WantsFire (mind, weapon, spot, pitch, yaw));
			if (v->button0)
				mind->fire_time = sv.time;
		}
	}
	else if (mind->breaks)
	{
		vec3_t	shot;
		float	flat;

		VectorCopy (v->origin, shot);
		shot[2] += SHOT_HEIGHT(v);
		flat = Bot_FlatDist (shot, mind->break_spot);
		yaw = (flat > 4) ? Bot_YawTo (shot, mind->break_spot) : v->v_angle[YAW];
		pitch = -atan2 (mind->break_spot[2] - shot[2], q_max(flat, 1)) * (180 / M_PI);
		Bot_Turn (skill->turn, pitch, yaw);
		if (held && !mind->move && flat * flat + (mind->break_spot[2] - shot[2]) * (mind->break_spot[2] - shot[2]) < REACH * REACH)
		{
			v->button0 = 1;
			mind->open_time = sv.time + 3;
		}
	}
	else
	{
		mind->press_time = 0;
		Bot_Turn (GLANCE_TURN * skill->turn, 0, Bot_LookAround (mind, skill));
	}

	Bot_Artifacts (mind, skill);
	Bot_ThrowTripwire (mind);
	if (mind->routed && mind->steer.haste)
		v->impulse = 99 + art_haste;	/* it stands where the jump begins */
	Bot_Move (mind);
}

void BotMind_Join (int slot, int skill)
{
	minds[slot].skill = skill;
	memset (place_gone[slot], 0, sizeof(place_gone[slot]));
	memset (place_avoid[slot], 0, sizeof(place_avoid[slot]));
	BotMind_Spawn (slot);
}

void BotMind_Spawn (int slot)
{
	botmind_t	*mind = &minds[slot];
	int		skill = mind->skill;

	memset (mind, 0, sizeof(*mind));
	mind->skill = skill;
	mind->enemy = -1;
	mind->goal = -1;
	BotRoute_Clear (slot);
	mind->side = 1;
	mind->roam_yaw = mind->look_yaw = svs.clients[slot].edict->v.angles[YAW];
	mind->decide_time = sv.time + DECIDE_TIME * Bot_Random ();	/* not all in one frame */

	/* the scripts of another game may have come */
	ofs_attack_finished = Bot_FieldOffset ("attack_finished");
	ofs_pausetime = Bot_FieldOffset ("pausetime");
	ofs_sheep_time = Bot_FieldOffset ("sheep_time");
	ofs_flags2 = Bot_FieldOffset ("flags2");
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
		(mind->enemy >= 0 || (mind->routed && mind->goal >= 0)) ? " " : "",
		(mind->enemy >= 0) ? svs.clients[mind->enemy].name :
			(mind->routed && mind->goal >= 0) ? items[places[mind->goal].item].classname : "",
		i + 1, (int)v->health, (int)v->bluemana, (int)v->greenmana);
}

void BotMind_Init (void)
{
	Cvar_RegisterVariable (&bot_skill);
}
