/* sv_bot.c -- bots: players of the server without a network connection
 *
 * Story 11.1. A bot is a client slot (svs.clients) with client_t's "bot"
 * set and no netconnection. The game scripts see an ordinary player: the
 * bot signs on with the same commands as a person's client (name,
 * playerclass, spawn, begin), after joining and again on every new level.
 * What it does then is sv_botmind.c's (11.5); killed, it respawns after a
 * moment.
 *
 * What the server does with a person's connection is done here instead:
 *  - SV_BotThink stands for the messages read from the client. It writes
 *    the inputs (view angles, movement, buttons, light level).
 *  - SV_BotDiscardMessages stands for sending. Everything written for the
 *    bot is thrown away every frame, as its buffers would overflow.
 * net_activeconnections counts people only, so that a person is let in
 * while bots fill the server: SV_BotYieldSlot then removes a bot.
 *
 * Commands: bot_add [class] [name] [skill], bot_remove [name|all], bot_info.
 * The first bot_add starts the random numbers anew, see Bot_Seed.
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
#include <time.h>

#define	BOT_LIGHT_LEVEL	128	/* what a client would report; 0 would hide an assassin
				 * anywhere (specials.hc), the scripts use 128 too */
#define	BOT_NAME_LEN	16	/* with the 0: Host_Name_f cuts names to 15 */

typedef struct
{
	double	connect_time;	/* Sys_DoubleTime when it joined */
	double	dead_time;	/* sv.time when it was first seen dead, 0 = alive */
} bot_t;

static bot_t	bots[MAX_CLIENTS];	/* by client slot; valid where client_t's bot is set */

static cvar_t	bot_seed = {"bot_seed", "0", CVAR_NONE};

static const char *bot_names[] =
{
	"Aldric", "Brenna", "Corvin", "Dagmar", "Edric", "Farah", "Gorm", "Hilde",
	"Isolde", "Joric", "Kestrel", "Lothar", "Maren", "Nestor", "Osric", "Petra"
};
#define	NUM_BOT_NAMES	((int)(sizeof(bot_names) / sizeof(bot_names[0])))

extern const char *ClassNames[MAX_PLAYER_CLASS];	/* menu.c */

/*
===============================================================================

THE SERVER'S HOOKS

===============================================================================
*/

int SV_BotCount (void)
{
	int		i, count = 0;

	for (i = 0; i < svs.maxclients; i++)
	{
		if (svs.clients[i].active && svs.clients[i].bot)
			count++;
	}
	return count;
}

double SV_BotConnectTime (const client_t *client)
{
	return bots[client - svs.clients].connect_time;
}

void SV_BotDiscardMessages (client_t *client)
{
	client->message.overflowed = false;
	SZ_Clear (&client->message);
	SZ_Clear (&client->datagram);
	client->last_message = realtime;
	client->sendsignon = false;
	if (client->spawned)
		BotMind_Hurt (client - svs.clients);
/* SV_WriteClientdataToMessage clears these once they are sent */
	client->edict->v.dmg_take = 0;
	client->edict->v.dmg_save = 0;
}

/* Host_Error while a level loads skips Host_ShutdownServer, which leaves the
 * clients in svs.clients. People are dropped later for their dead sockets, a
 * bot would be in the next game. */
void SV_BotForgetAll (void)
{
	int		i;

	for (i = 0; i < svs.maxclientslimit; i++)
	{
		if (svs.clients[i].bot)
			memset (&svs.clients[i], 0, sizeof(svs.clients[i]));
	}
}

/* The scoreboard after a deathmatch level, or a story text: a player's button
 * ends it, and so does a player who joins (ClientConnect). Both are for people. */
static qboolean Bot_Intermission (void)
{
	static const float	*running;
	static int		looked = -1;

	if (looked != host_framecount)
	{	/* a search through all of the scripts' globals: once a frame, not once a bot */
		running = PR_FindGlobalFloat ("intermission_running");
		looked = host_framecount;
	}
	return running && *running;
}

/* Signs host_client on, as a client does after the server's info (CL_SignonReply) */
static void Bot_Signon (void)
{
	char		text[64];
	qboolean	paused = sv.paused;

	bots[host_client - svs.clients].dead_time = 0;

	q_snprintf (text, sizeof(text), "name \"%s\"\n", host_client->name);
	Cmd_ExecuteString (text, src_client);
	q_snprintf (text, sizeof(text), "playerclass %i\n", (int)host_client->playerclass);
	Cmd_ExecuteString (text, src_client);
	Cmd_ExecuteString ("spawn\n", src_client);
	Cmd_ExecuteString ("begin\n", src_client);

	if (host_client->spawned)
		BotMind_Spawn (host_client - svs.clients);

	sv.paused = paused;	/* "spawn" ends a pause without telling the clients */
}

/* Called for host_client (sv_player) in place of reading its messages */
void SV_BotThink (void)
{
	int		slot = host_client - svs.clients;
	bot_t		*bot = &bots[slot];
	entvars_t	*v = &sv_player->v;

	if (!host_client->spawned)
	{
		if (Bot_Intermission ())
			return;		/* on the next level */
		Bot_Signon ();
		if (!host_client->spawned)
			return;
	}

	memset (&host_client->cmd, 0, sizeof(host_client->cmd));
	v->button0 = 0;
	v->button2 = 0;
	v->impulse = 0;
	v->light_level = BOT_LIGHT_LEVEL;

/* the scripts turned the player (spawn, teleporter): a client takes the angles over */
	if (v->fixangle)
	{
		VectorCopy (v->angles, v->v_angle);
		v->fixangle = 0;
	}

/* PlayerDeathThink waits for the buttons to be up, then for one to go down */
	if (v->health > 0 || v->deadflag == DEAD_NO)
	{
		if (bot->dead_time)
		{
			bot->dead_time = 0;
			BotMind_Spawn (slot);
		}
		if (!Bot_Intermission ())
			BotMind_Think (slot);
	}
	else if (!bot->dead_time)
		bot->dead_time = sv.time;
	else if (v->deadflag > DEAD_DEAD && sv.time - bot->dead_time >= BotMind_RespawnDelay (slot) && !Bot_Intermission ())
		v->button0 = 1;
}

/* A person joins and no slot is free: removes the bot that joined last.
 * Returns its slot, -1 without bots. */
int SV_BotYieldSlot (void)
{
	int		i, slot = -1;
	client_t	*save;

	for (i = 0; i < svs.maxclients; i++)
	{
		if (!svs.clients[i].active || !svs.clients[i].bot)
			continue;
		if (slot < 0 || bots[i].connect_time > bots[slot].connect_time)
			slot = i;
	}
	if (slot < 0)
		return -1;

	save = host_client;
	host_client = &svs.clients[slot];
	SV_DropClient (false);
	host_client = save;

	return slot;
}

/*
===============================================================================

COMMANDS

===============================================================================
*/

static qboolean Bot_ClassAvailable (int playerclass)
{
/* as Host_Class_f, which would refuse the class when the bot signs on */
#if ENABLE_OLD_DEMO
	if ((gameflags & GAME_OLD_DEMO) && playerclass != CLASS_PALADIN && playerclass != CLASS_THEIF)
		return false;
#endif
	if (playerclass == CLASS_DEMON)
		return (gameflags & GAME_PORTALS) && progs->crc == PROGS_V112_CRC;
	return true;
}

/* The engine never calls srand: without this every start of the program would
 * pick the same bots. Not at startup, so that a game without bots stays as
 * repeatable as it was. bot_seed, set before the first bot_add, repeats the
 * bots added with it; a whole match only at a fixed frame time (host_framerate
 * without the frame cap), as Host_Frame draws a number at every call. */
static void Bot_Seed (void)
{
	static qboolean	seeded;

	if (seeded)
		return;
	seeded = true;
	/* the factor: MSVC's first numbers hardly differ from one second to the next */
	srand (bot_seed.integer ? (unsigned int)bot_seed.integer : (unsigned int)time (NULL) * 2654435761u);
}

static int Bot_RandomClass (void)
{
	int		i, count = 0, pick = CLASS_PALADIN;

	for (i = 1; i <= MAX_PLAYER_CLASS; i++)
	{
		if (Bot_ClassAvailable (i) && rand () % ++count == 0)
			pick = i;
	}
	return pick;
}

/* The class a word names: its number or its name; 0 = none */
static int Bot_ParseClass (const char *word)
{
	int		i;

	if (word[0] >= '1' && word[0] <= '0' + MAX_PLAYER_CLASS && !word[1])
		return word[0] - '0';
	for (i = 0; i < MAX_PLAYER_CLASS; i++)
	{
		if (!q_strcasecmp (word, ClassNames[i]))
			return i + 1;
	}
	return 0;
}

static qboolean Bot_NameTaken (const char *name)
{
	int		i;

	for (i = 0; i < svs.maxclients; i++)
	{
		if (svs.clients[i].active && !q_strcasecmp (svs.clients[i].name, name))
			return true;
	}
	return false;
}

static void Bot_PickName (char *name, size_t size)
{
	int		i, first = rand () % NUM_BOT_NAMES;

	for (i = 0; i < NUM_BOT_NAMES; i++)
	{
		q_strlcpy (name, bot_names[(first + i) % NUM_BOT_NAMES], size);
		if (!Bot_NameTaken (name))
			return;
	}
/* people have taken the rest */
	for (i = 1; i <= MAX_CLIENTS; i++)
	{
		q_snprintf (name, size, "Bot %i", i);
		if (!Bot_NameTaken (name))
			return;
	}
}

/* As SV_ConnectClient, without a connection; the bot signs on in SV_BotThink */
static void Bot_Connect (int slot, int playerclass, const char *name, int skill)
{
	client_t	*client = &svs.clients[slot];

	memset (client, 0, sizeof(*client));
	client->bot = true;
	client->active = true;
	client->send_all_v = true;
	client->edict = EDICT_NUM(slot + 1);
	ED_ClearEdict (client->edict);	/* a co-op hub's saved level can have an old player here */
	client->playerclass = playerclass;
	q_strlcpy (client->name, name, sizeof(client->name));

	SZ_Init (&client->message, client->msgbuf, sizeof(client->msgbuf));
	client->message.allowoverflow = true;
	SZ_Init (&client->datagram, client->datagram_buf, sizeof(client->datagram_buf));

	memset (&sv.states[slot], 0, sizeof(client_state2_t));

	bots[slot].connect_time = Sys_DoubleTime ();
	bots[slot].dead_time = 0;
	BotMind_Join (slot, skill);
}

static void Bot_Add_f (void)
{
	int		slot, playerclass, skill = -1;
	char		name[BOT_NAME_LEN];

	if (!sv.active || svs.maxclients < 2)
	{
		Con_Printf ("bot_add needs a multiplayer game on this computer (maxplayers 2 or more)\n");
		return;
	}
	if (Cmd_Argc () > 4)
	{
		Con_Printf ("bot_add [class] [name] [skill]: the class by name or number, or \"random\";\n"
				"the skill 0 (easy) to 3 (expert), without it that of bot_skill\n");
		return;
	}

	Bot_Seed ();
	if (Cmd_Argc () < 2 || !q_strcasecmp (Cmd_Argv(1), "random"))
		playerclass = Bot_RandomClass ();
	else
	{
		playerclass = Bot_ParseClass (Cmd_Argv(1));
		if (!playerclass)
		{
			Con_Printf ("bot_add: no class \"%s\"\n", Cmd_Argv(1));
			return;
		}
		if (!Bot_ClassAvailable (playerclass))
		{
			Con_Printf ("bot_add: this game has no %s\n", ClassNames[playerclass - 1]);
			return;
		}
	}

	if (Cmd_Argc () == 4)
	{
		const char	*word = Cmd_Argv(3);

		if (word[0] < '0' || word[0] >= '0' + NUM_BOT_SKILLS || word[1])
		{
			Con_Printf ("bot_add: the skill is 0 to %i\n", NUM_BOT_SKILLS - 1);
			return;
		}
		skill = word[0] - '0';
	}

	if (Cmd_Argc () >= 3)
	{
		q_strlcpy (name, Cmd_Argv(2), sizeof(name));
		if (!name[0] || strpbrk (name, "{}\"\\"))
		{
			Con_Printf ("bot_add: a name can't be empty or have braces, quotes or backslashes\n");
			return;
		}
		if (Bot_NameTaken (name))
		{
			Con_Printf ("bot_add: there is a player named %s\n", name);
			return;
		}
	}
	else
		Bot_PickName (name, sizeof(name));

/* from the last slot down: the first ones are for people */
	for (slot = svs.maxclients - 1; slot >= 0; slot--)
	{
		if (!svs.clients[slot].active)
			break;
	}
	if (slot < 0)
	{
		Con_Printf ("bot_add: the server is full (%i players)\n", svs.maxclients);
		return;
	}

	Bot_Connect (slot, playerclass, name, skill);
	Con_Printf ("%s the %s joins\n", name, ClassNames[playerclass - 1]);
}

/* Without a name: the bot that joined last */
static void Bot_Remove_f (void)
{
	int		i;
	qboolean	all, found = false;
	client_t	*save;

	if (!sv.active)
	{
		Con_Printf ("bot_remove: no game on this computer\n");
		return;
	}
	if (Cmd_Argc () > 2)
	{
		Con_Printf ("bot_remove [name|all]: without a name, the bot that joined last\n");
		return;
	}

	if (Cmd_Argc () < 2)
	{
		if (SV_BotYieldSlot () < 0)
			Con_Printf ("bot_remove: there are no bots\n");
		return;
	}

	all = !q_strcasecmp (Cmd_Argv(1), "all");
	save = host_client;
	for (i = 0; i < svs.maxclients; i++)
	{
		host_client = &svs.clients[i];
		if (!host_client->active || !host_client->bot)
			continue;
		if (!all && q_strcasecmp (host_client->name, Cmd_Argv(1)))
			continue;
		SV_DropClient (false);
		found = true;
	}
	host_client = save;

	if (!found)
	{
		if (all)
			Con_Printf ("bot_remove: there are no bots\n");
		else
			Con_Printf ("bot_remove: no bot named %s\n", Cmd_Argv(1));
	}
}

static void Bot_Info_f (void)
{
	int		i;

	if (!sv.active || !SV_BotCount ())
	{
		Con_Printf ("bot_info: there are no bots\n");
		return;
	}
	for (i = 0; i < svs.maxclients; i++)
	{
		if (svs.clients[i].active && svs.clients[i].bot && svs.clients[i].spawned)
			BotMind_Print (i);
	}
}

void SV_BotInit (void)
{
	BotMind_Init ();
	Cvar_RegisterVariable (&bot_seed);
	Cmd_AddCommand ("bot_info", Bot_Info_f);
	Cmd_AddCommand ("bot_add", Bot_Add_f);
	Cmd_AddCommand ("bot_remove", Bot_Remove_f);
}
