# Hexenlicht — bot routes

How a bot finds its way through a map (story 11.3, a prototype; decisions
B1–B3 in [DECISIONS.md](DECISIONS.md#bot-routes)). Bots follow the
routes since 11.6 ([below](#following-a-route)); they can also be listed, drawn
and checked ([TESTING.md](TESTING.md#bot-routes-113)).

## Files

- `engine/hexenlicht/nav_gen.c`, `nav.h` — the generator and the search.
  They know nothing of the engine; a host (`nav_host_t`) gives them traces of
  the standing player's box, the contents at a point, the entity text and
  the boxes of the other solid things.
- `engine/hexenlicht/nav_cmds.c` — the game as host, and the commands.
- `tools/hexenlicht/navcheck/navcheck.c` — a `.bsp` file as host.

## Commands

On the computer that runs the server. A place is `here` (the first player),
`x,y,z`, `spawn#2`, or an entity's class name, `wp_weapon2#1`.

| Command | What |
|---|---|
| `nav_check` | the graph's size, the doors and lifts found, the spawn points and items that can't be reached |
| `nav_route <from> <to>` | the way, leg by leg |
| `nav_show <from> <to>`, `nav_hide` | the same, drawn: green walk, yellow fall, red jump, blue swim and climb, white teleport and ride |
| `nav_build` | make the graph again (statues or barrels gone) |

## How the graph is made

From the spawn points, every point tries to go 32 units in 8 directions with
the player's own box; where that ends is a new point, or the link goes to one
within 20 units that can be walked to straight.

| Case | How |
|---|---|
| Walk | 8 units at a time, up steps of 18, floors as steep as the engine lets a player stand on. With a drop within 10 units beside it or 16 behind its end it is marked slow (100 units/s) |
| Fall, jump | simulated in the engine's order (gravity, then the move) at 200, for jumps also 320 units/s, with `PlayerJump`'s 270 up; kept if it lands in the same place 8 % slower and 6 units to either side. A jump needs room for a run-up behind it (`NAV_RUNUP`), as players hardly speed up in the air |
| Water | swims in 8 directions, up and down; climbs out as `CheckWaterJump`. Lava and slime are never entered |
| Teleporters | a link to where the player comes to rest after being pushed out of the destination; the leg says how the trigger is entered (walk, jump, fall, swim) and where |
| Doors | don't block; the link names the door and how it opens: by touch, by a shot, or by a button or trigger to be used first, whose `delay` and the door's own sliding time decide when it can be passed. One that needs a puzzle piece stays shut |
| Breakables | as doors, by a shot |
| Trapdoors, breakable floors | floor while shut, and a fall through once open. Not floor: a door that opens by touch, or by a trigger lying on it |
| Lava and slime | not entered, but a sheet that is fallen through in 0.12 s to a safe floor, never deeper than the waist, is (it burns once, 5 points: `ravdm1`'s Tome of Power is below one); 3 s dearer than it is |
| Items that hang (spawnflag 1) | reached by a jump straight up below them, else by one toward them from up to 300 units away that lands safely behind (`Nav_LeapIn`); one at a teleporter's exit by the teleporter |
| Items only the boots of speed reach | the same jump at 520 units/s from up to 500 units away (`NAV_HASTE_SPEED`), if the others fail: `ravdm3`'s Tome of Power at 0 576 316, from the ledge its lift goes to. `nav_check` lists them, not as problems |
| Two buttons | one that holds a door open for a while, then one for a trapdoor behind it (`FindPairs`): `ravdm1`'s Icon of the Defender |
| Lifts | `func_plat`, `func_newplat`, and a `func_door` whose top is a floor at both ends: a ride between the ends; away from its rest it is boarded only while its button holds it there. One that rests up is no floor to walk across once it was called, or if it goes down by touch |
| Statues, barrels | in the way, from the running server's entities. `navcheck` doesn't know their sizes and ignores them |
| `trigger_hurt`, `trigger_push`, `trigger_changelevel` | never entered |

Entities the game leaves out (deathmatch, co-op, skill) are left out here too.

The route is a Dijkstra search by time over (point, last button used), with
each button used where that is soonest or at the point nearest to its door.

## Following a route

`sv_botroute.c` (11.6). `sv_botmind.c` asks for a route to a point of the graph
(`BotRoute_To`) and gets each frame's direction, speed and buttons from
`BotRoute_Follow`.

| Leg | How |
|---|---|
| Walk | to the farthest point up to 10 legs ahead that `Nav_Straight` reaches without a door, a drop or a teleporter; steers against sliding in turns, brakes when it would slide over an edge |
| Fall, jump | to the start (a jump: behind it, `NAV_RUNUP`), then at the leg's exact speed; the button at the start point |
| Jump with the boots of speed | to the start of the run-up, where the bot uses them; then as any jump |
| Water | straight to the point, up and down too; climbs out facing the rim |
| Teleporter | into it as the leg says; the route is made anew where it comes out |
| Button, trigger | walks into it or hits it until it moves |
| Door, crate, trapdoor that takes a hit | hits it when it is in the way |
| Lift | waits beside its way up to 6 s more, rides standing |

A blow that throws the bot off the way makes a new route, at most 5 times
without getting nearer to the goal; a leg that takes too long fails the route.

## Not covered

- Crouching, trains, crushers, `trigger_push`; two buttons that have to hold
  at once (but for a door and a trapdoor behind it), or the same one a second time later on.
- `trigger_counter`, and triggers that want the player to face a way.
- What single player leaves out by class.
- Monsters, other players, and which places are dangerous. A lift whose place
  is taken, a jump another player stands in the way of: the leg fails.
- A class's differences (speed, the Paladin's swimming) and power-ups, but for
  the jump with the boots.
- Things that change during the game: a breakable already broken, a lift
  left at its other end. The search remembers only the last button, so a
  trapdoor opened for good by an earlier one counts as shut again.
- Items on a crate too high to climb: they stay up there when it breaks.
