#!/usr/bin/env python3
"""Writes navtest.map, a map of our own with one case per room for navcheck:
a row of rooms along x, each entered from the one before.

    0 start | 1 door by touch | 2 door by button | 3 func_plat | 4 lava gap
    | 5 pool | 6 breakable | 7 lift by button | 8 trapdoor by
    button, teleporters | 9 out of reach

    python3 make_navtest.py navtest.map
"""
import sys

W, H, T = 384, 320, 16          # room length and height, wall thickness
Y0, Y1 = -128, 128
brushes, ents = [], []


def box(x0, y0, z0, x1, y1, z1, tex="stone"):
    p = [((x0, y0, z0), (x0, y0 + 1, z0), (x0, y0, z0 + 1)),    # each facing out
         ((x1, y0, z0), (x1, y0, z0 + 1), (x1, y0 + 1, z0)),
         ((x0, y0, z0), (x0, y0, z0 + 1), (x0 + 1, y0, z0)),
         ((x0, y1, z0), (x0 + 1, y1, z0), (x0, y1, z0 + 1)),
         ((x0, y0, z0), (x0 + 1, y0, z0), (x0, y0 + 1, z0)),
         ((x0, y0, z1), (x0, y0 + 1, z1), (x0 + 1, y0, z1))]
    return "{\n" + "".join(" ".join("( %d %d %d )" % v for v in f) + f" {tex} 0 0 0 1.0 1.0 0\n" for f in p) + "}\n"


def ent(classname, brush="", **keys):
    ents.append("{\n" + "".join(f'"{k}" "{v}"\n' for k, v in dict(classname=classname, **keys).items()) + brush + "}\n")


def wall(x, z0=0, z1=96):
    """a wall at x with an opening 64 wide from z0 to z1"""
    brushes.append(box(x, Y0, -256, x + T, -32, H))
    brushes.append(box(x, 32, -256, x + T, Y1, H))
    brushes.append(box(x, -32, z1, x + T, 32, H))
    brushes.append(box(x, -32, -256, x + T, 32, z0))


def floor(x0, x1, z=0, z0=-256):
    brushes.append(box(x0, Y0, z0, x1, Y1, z))


N = 10
X = [i * W for i in range(N + 1)]
END = X[N] + T
brushes += [box(-T, Y0 - T, -272, END, Y0, H + T), box(-T, Y1, -272, END, Y1 + T, H + T),
            box(-T, Y0, H, END, Y1, H + T), box(-T, Y0, -272, END, Y1, -256),
            box(-T, Y0, -256, 0, Y1, H), box(X[N], Y0, -256, END, Y1, H)]
def door(x, z=0, **keys):
    ent("func_door", box(x + 4, -32, z, x + 12, 32, z + 96), angle=-1, **keys)


for i in range(4):
    floor(X[i], X[i + 1])
ent("info_player_start", origin="64 0 8")
ent("info_player_deathmatch", origin="64 0 8")
ent("item_health", origin="64 96 16")
wall(X[1])                                      # 1: opens when touched
door(X[1])
ent("item_mana_blue", origin=f"{X[1] + 200} 0 16")
wall(X[2])                                      # 2: opened by the button in room 1
door(X[2], targetname="d2", wait=4)
ent("func_button", box(X[1] + 100, Y1 - 8, 16, X[1] + 132, Y1, 48), target="d2", angle=90)
ent("item_mana_green", origin=f"{X[2] + 200} 0 16")
wall(X[3])                                      # 3: up 128 on a plat, its top at the ledge
brushes.append(box(X[3] + 256, Y0, 0, X[4], Y1, 128))
ent("func_plat", box(X[3] + 160, -48, 0, X[3] + 256, 48, 128), height=120)
ent("wp_weapon2", origin=f"{X[3] + 320} 0 144")
wall(X[4], 128, 224)                            # 4: a gap of 112 over lava, run and jump
floor(X[4], X[4] + 128, 128)
floor(X[4] + 240, X[5], 128)
brushes.append(box(X[4] + 128, Y0, -256, X[4] + 240, Y1, 0))
brushes.append(box(X[4] + 128, Y0, 0, X[4] + 240, Y1, 32, "*lava"))
ent("wp_weapon3", origin=f"{X[4] + 320} 0 144")
wall(X[5], 128, 224)                            # 5: a pool, its edges 16 above the water
floor(X[5], X[5] + 96, 128)
floor(X[5] + 288, X[6], 128)
brushes.append(box(X[5] + 96, Y0, -256, X[5] + 288, Y1, -64))
brushes.append(box(X[5] + 96, Y0, -64, X[5] + 288, Y1, 112, "*water"))
ent("item_armor_amulet", origin=f"{X[5] + 192} 0 -48")
ent("item_armor_bracer", origin=f"{X[5] + 340} 0 144")
wall(X[6], 128, 224)                            # 6: a breakable in the opening
floor(X[6], X[7], 128)
ent("breakable_brush", box(X[6] + 4, -32, 128, X[6] + 12, 32, 224), health=20)
ent("item_armor_helmet", origin=f"{X[6] + 200} 0 144")
wall(X[7], 128, 224)                            # 7: worldmix's lift: rests up, a button calls it
floor(X[7], X[7] + 256, 0)
brushes.append(box(X[7], Y0, 0, X[7] + 160, Y1, 128))
floor(X[7] + 256, X[8], 192)
ent("func_door", box(X[7] + 160, -48, 176, X[7] + 256, 48, 192), angle=-2, lip=-48, targetname="lift7", speed=50, wait=3)
ent("func_button", box(X[7] + 60, Y1 - 8, 144, X[7] + 92, Y1, 176), target="lift7", angle=90)
ent("item_armor_breastplate", origin=f"{X[7] + 330} 0 208")
wall(X[8], 192, 288)                            # 8: a pit under a trapdoor, teleporters back to the start
floor(X[8], X[8] + 60, 192)
floor(X[8] + 220, X[9], 192)
brushes += [box(X[8] + 60, Y0, -256, X[8] + 220, -48, 192), box(X[8] + 60, 48, -256, X[8] + 220, Y1, 192),
            box(X[8] + 60, -48, -256, X[8] + 220, 48, 64)]
ent("func_door", box(X[8] + 60, -48, 180, X[8] + 220, 48, 192), angle=0, targetname="d8", wait=3)
ent("func_button", box(X[8] + 124, Y1 - 8, 208, X[8] + 156, Y1, 240), target="d8", angle=90)
ent("art_haste", origin=f"{X[8] + 140} 0 208")
ent("art_fly", origin=f"{X[8] + 90} 0 80")
ent("trigger_teleport", box(X[8] + 180, -48, 64, X[8] + 220, 48, 128), target="t8")
ent("trigger_teleport", box(X[8] + 300, Y1 - 48, 192, X[8] + 348, Y1, 288), target="t8")
ent("info_teleport_destination", origin="200 0 8", targetname="t8")
brushes.append(box(X[9], Y0, -256, X[9] + T, Y1, H))    # 9: walled off
floor(X[9] + T, X[10])
ent("art_torch", origin=f"{X[9] + 200} 0 16")

with open(sys.argv[1], "w", newline="\n") as f:
    f.write('{\n"classname" "worldspawn"\n"wad" "empty.wad"\n' + "".join(brushes) + "}\n" + "".join(ents))
