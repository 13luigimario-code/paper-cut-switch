#!/usr/bin/env python3
"""Goombella's every one of Mario's 196 animations, for Play as (docs/PLAY_AS.md, Goombella): a recipe of our own
(tools/port/anim_recipe.py) over her disc animations (c_pkr), written to port/assets/luigi/goombella_recipe.json
and, as C tables for the game's maker, port/src/common/goombella_recipe.inc. The game makes them from the
player's disc at startup (port/src/common/anim_recipe_pc.c); nothing of the disc is here.

  goombella_motions.py [--check]      write both (or check they are current)

Her model (c_pkr): two groups at the top, |group1 (her feet and her ponytail) and |locator6, which holds
locator5, her head-and-body over her feet (her face, locator2; her helmet and its lamp, locator3; her hair tuft,
locator4). She faces left (-x): a positive rz tips her forward, a negative one back; both groups turned or moved
together move all of her about her feet. Her own poses bend her by vertex morphs; ours ride on them: each of
Mario's is made from the disc pose closest to it (her walk, run, hop, talk, Tattle, hurt, dizzy, sleep, victory,
the Appeal, item use, guard...), retimed to Mario's length and loop, with offsets of ours on top (a lean, a hop,
a squash, a headbutt in the hammer's place: she has no hands, so where Mario swings his hammer she butts with her
head, her Headbonk's lean and spring).

Mario's timing comes from tools/port/anim_parity_set.py: every animation of ours loops and ends as his does, so
the stand-in shares his clock (luigi_pc.c standInClock). She is never shown from behind (play_as_picks_pc.c
frontOnly): Mario's back-facing animations play her front ones.
"""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

OUT_JSON = os.path.join(REPO, "port", "assets", "luigi", "goombella_recipe.json")
OUT_INC = os.path.join(REPO, "port", "src", "common", "goombella_recipe.inc")

BODY = ("|group1", "|locator6")  # all of her, about her feet
UP = "locator5"                  # her head-and-body over her feet
FACE = "locator2"
HAIR = "locator4"


def pts(*p):
    return [list(x) for x in p]


def body(**chans):
    """the same tracks on both top groups: all of her moves"""
    return {g: {c: pts(*v) for c, v in chans.items()} for g in BODY}


def on(group, **chans):
    return {group: {c: pts(*v) for c, v in chans.items()}}


def add(*parts):
    out = {}
    for p in parts:
        for g, ch in p.items():
            out.setdefault(g, {}).update(ch)
    return out


def hold(src, at, *tracks):
    """a disc pose held (its frame `at`), with our offsets"""
    s = {"from": src, "range": [at, at]}
    if tracks:
        s["add"] = add(*tracks)
    return s


def part(src, a, b, *tracks, turns=None):
    s = {"from": src, "range": [a, b]}
    if turns:
        s["turns"] = turns
    if tracks:
        s["add"] = add(*tracks)
    return s


def whole(src, *tracks, turns=None):
    s = {"from": src}
    if turns:
        s["turns"] = turns
    if tracks:
        s["add"] = add(*tracks)
    return s


# ------------------------------------------------------------------ pieces
# (frames are Mario's: each motion's own length)

def lean(*p):
    """whole-body lean about her feet (degrees; + forward)"""
    return body(rz=p)


def hop(*p):
    return body(ty=p)


def squash(sy, sx=None):
    """squash and stretch about her feet: [(frame, sy)], sx the other way unless given"""
    sx = sx or [(t, round(2.0 - v, 3)) for t, v in sy]
    return body(sy=sy, sx=sx)


def nod(*p):
    """her head-and-body tipped (+ down/forward)"""
    return on(UP, rz=p)


def lunge(*p):
    """her head-and-body pushed forward (-x) or back (+x)"""
    return on(UP, tx=p)


def look(*p):
    """her face slid across her head (a glance: - ahead, + back)"""
    return on(FACE, tx=p)


def headbutt(end, wind, hit, held=None, strength=1.0):
    """the hammer's place: drawn back, then butting forward with her head (her Headbonk's lean and spring)"""
    k = strength
    hold_to = held if held is not None else end
    lt = [(0, 0), (wind, -14 * k), (hit, 26 * k), (hold_to, 22 * k)]
    tx = [(0, 0), (wind, 1.2 * k), (hit, -2.6 * k), (hold_to, -2.2 * k)]
    sq = [(0, 1.0), (wind, 0.9), (hit, 1.08), (hold_to, 1.0)]
    return add(on(UP, rz=lt, tx=tx), body(sy=sq, sx=[(t, round(2 - v, 3)) for t, v in sq]))


# ------------------------------------------------------------------ the motions

S, Z, W, W2, R, R2, T_ = "PKR_S_1", "PKR_Z_1", "PKR_W_1", "PKR_W_2", "PKR_R_1", "PKR_R_2", "PKR_T_1"
JA, JB = "PKR_J_1A", "PKR_J_1B"
M = {}

# --- standing, walking, running, jumping (her own)
M["M_Z_1"] = hold(Z, 0)
M["M_S_1"] = whole(S)
M["M_W_1"] = whole(W)
M["M_R_1"] = whole(R)
M["M_J_1A"] = part(JA, 0, 10, on("locator5", ty=[(0, 0), (3, 1.5), (6, 2.5)], sy=[(0, 0.9), (3, 1.12), (6, 1.04)],
                                  sx=[(0, 1.08), (3, 0.94), (6, 0.98)]))
M["M_J_1B"] = hold(JA, 10, on(UP, ty=[(0, 2.5), (2, 2.5)]))
M["M_J_1C"] = whole(JB)
# low HP (a tired sway: her peril pose), shading her eyes to look far (up on her toes, leaning in)
M["M_S_3"] = whole("PKR_D_2")
M["M_Z_9"] = hold(S, 0, hop((0, 0), (2, 0.8)), nod((0, 0), (2, 8)), look((0, 0), (2, -0.8)))

# --- the field hammer: a headbutt (wooden, Super, Ultra: the same, harder), and hitting a wall
for name, k in (("M_H_1", 1.0), ("M_H_4", 1.15), ("M_H_7", 1.3)):
    M[name] = hold("PKR_A_2A", 0, headbutt(10, 4, 7, strength=k))
for name in ("M_H_2", "M_H_5", "M_H_8"):
    M[name] = hold("PKR_A_2A", 0, on(UP, rz=[(0, 24), (1, 26), (2, -8), (4, -4)], tx=[(0, -2.4), (2, 1.0), (4, 0.6)]),
                   squash([(0, 1.0), (1, 0.86), (4, 1.0)]))
# the spin hammer: wound up (crouched, drawn back), braced (holding it), whirled (pitched forward, stretched)
for base in ("M_H_3", "M_H_6", "M_H_9"):
    M[base] = hold(S, 0, nod((0, -14), (2, -16)), lunge((0, 1.2), (2, 1.4)), squash([(0, 0.86), (2, 0.84)]))
    M[base + "A"] = hold(S, 0, nod((0, -18), (2, -20)), lunge((0, 1.6), (2, 1.8)), squash([(0, 0.82), (2, 0.82)]))
    M[base + "B"] = hold("PKR_A_2A", 46, nod((0, 30), (2, 32)), lunge((0, -2.8), (2, -3.0)),
                         squash([(0, 1.06), (2, 1.08)]))

# --- pushing (a shoulder, then her head down), ducking, startled
M["M_O_1"] = whole(W, lean((0, 14), (32, 14)), lunge((0, -1.0), (32, -1.0)))
M["M_O_2"] = whole(W, lean((0, 20), (32, 20)), nod((0, 6), (32, 6)))
M["M_B_1"] = hold(S, 0, squash([(0, 1.0), (3, 0.72), (6, 0.76)]), nod((0, 0), (6, 10)))
M["M_B_2"] = hold(S, 0, squash([(0, 0.76), (2, 0.76)]), nod((0, 10), (2, 10)))
M["M_B_3"] = hold("PKR_D_1", 0, lean((0, -8), (2, -10)), hop((0, 0.6), (2, 0.4)))

# --- hurt: knocked back (the proof), knocked flat and up again, hurt and worried
M["M_D_1"] = part("PKR_D_3", 0, 7, on(UP, rz=[(0, 0), (2, -14), (6, -9)], tx=[(0, 0), (2, 1.2), (6, 1.0)]))
M["M_D_2"] = hold("PKR_D_5", 0, lean((0, 0), (3, -70), (5, -84), (8, -80)), hop((0, 0), (3, 2), (5, 0), (8, 0)))
M["M_U_3"] = hold(S, 0, lean((0, -80), (5, -30), (9, 6), (12, 0)), squash([(0, 1.0), (5, 0.84), (9, 1.08), (12, 1.0)]))
M["M_D_6"] = whole("PKR_D_1")
M["M_D_8"] = hold("PKR_D_5", 0, lean((0, 0), (10, -60), (16, -84)), hop((0, 0), (8, 1.0), (16, 0)))

# --- springs and crouches
M["M_P_1"] = hold(S, 0, squash([(0, 1.0), (8, 0.72)]), nod((0, 0), (8, 6)))
M["M_P_2"] = hold(JA, 10, squash([(0, 1.14)]))
M["M_S_4"] = hold(S, 0, squash([(0, 0.84), (2, 0.84)]))
M["M_J_5A"] = part(JA, 0, 10, squash([(0, 0.8), (2, 1.12)]))
M["M_J_5B"] = part(JB, 0, 10, squash([(0, 1.1), (10, 1.0), (12, 0.82), (14, 1.0)]))

# --- items, talk, peril, thinking
M["M_I_1"] = part("PKR_I_1", 0, 10, hop((0, 0), (2, 1.2), (4, 1.0)), squash([(0, 0.92), (2, 1.08), (4, 1.04)]))
M["M_I_2"] = whole(T_, turns=4)
M["M_I_3"] = whole(T_, turns=4)
M["M_I_S"] = whole("PKR_D_2", nod((0, 8), (96, 8)))
M["M_X_1"] = whole("PKR_2A_2", nod((0, 4), (32, 6), (64, 4)), look((0, 0.5), (32, 0.7), (64, 0.5)))
M["M_I_U"] = hold("PKR_Y_1", 6, nod((0, 6)))
M["M_I_Y"] = hold(S, 0, hop((0, 0), (2, 0.9), (5, 0.2), (8, 0)), squash([(0, 1.0), (2, 1.1), (8, 1.04)]),
                  look((0, 0), (3, -0.8), (8, -0.8)))

# --- the spin jump: tucked tight, and the landing from it
M["M_A_1A"] = hold(JB, 5, squash([(0, 0.78), (2, 0.78)]), nod((0, 18), (2, 18)))
M["M_A_1B"] = hold(S, 0, squash([(0, 0.74), (2, 1.1), (4, 1.0)]))

# --- Bobbery overhead (her head carries him): lifted, walked with, thrown
M["M_U_2"] = hold(S, 0, squash([(0, 0.86), (5, 1.1), (10, 1.04)]), nod((0, 4), (10, -4)))
M["M_W_7"] = whole(W, squash([(0, 0.96), (40, 0.96)]), nod((0, -4), (40, -4)))
M["M_C_1"] = hold(S, 0, nod((0, -10), (3, -16), (6, 22), (8, 16)), lunge((0, 1.0), (3, 1.4), (6, -2.0), (8, -1.6)))
# a hand to the crowd: her Appeal
M["M_C_2"] = part("PKR_O_1", 0, 56)

# --- riding Yoshi (sat on his saddle, leaning into his neck; his flutter hop) and riding with Flurrie
M["M_Y_1"] = hold(S, 0, squash([(0, 0.9)]), nod((0, 10)))
M["M_Y_2"] = hold(S, 0, squash([(0, 0.9)]), nod((0, 10)))
M["M_Y_3"] = hold(JB, 5, squash([(0, 1.06)]), nod((0, 4)))
M["M_A_2A"] = hold(JB, 5, squash([(0, 1.0), (12, 1.06)]), hop((0, 0), (12, 0.8)))
M["M_A_2B"] = hold(JB, 5, squash([(0, 1.06), (2, 1.02), (4, 1.06)]), hop((0, 0.8), (2, 1.1), (4, 0.8)))
M["M_A_2C"] = part(JB, 0, 10, squash([(0, 1.06), (6, 0.86), (8, 1.0)]))
M["M_W_6"] = whole(W2)

# --- victory
M["M_V_2"] = part("PKR_Y_1", 0, 8)

# --- e_mario: the story's poses
M["M_S_5"] = whole("PKR_S_2", on(UP, ty=[(0, -1.4), (180, -1.4)], sy=[(0, 0.94), (180, 0.94)]))
M["M_N_11"] = hold("PKR_S_2", 0, on(UP, ty=[(0, -1.4), (18, -1.4)], sy=[(0, 0.94), (18, 0.94)]),
                   look((0, 0), (5, -0.9), (11, 0.7), (18, 0)))
M["M_W_4A"] = whole(W2)
M["M_W_4B"] = hold(S, 0, nod((0, 0), (3, -14), (6, 18), (8, 12)), lunge((0, 0), (3, 1.2), (6, -1.8), (8, -1.4)))
M["M_W_4C"] = hold(S, 0, nod((0, 8), (6, 0)))
M["M_I_5"] = whole("PKR_2A_2", nod((0, 4), (50, 6)), look((0, 0.5), (50, 0.6)), turns=2)
M["M_I_6"] = hold("PKR_N_1", 30, lean((0, -84)), hop((0, 1.6)))
M["M_I_7"] = hold(S, 0)
M["M_I_M"] = hold(S, 0)
M["M_I_G"] = hold("PKR_G_1", 0, nod((0, 0), (3, 10), (6, 8)), squash([(0, 1.0), (3, 0.94), (6, 0.96)]))
M["M_I_N"] = whole(S, nod((0, 10), (120, 10)))
M["M_I_O"] = whole("PKR_Q_1", hop((0, 0), (6, 0.8), (12, 0), (18, 0.8), (24, 0)), turns=3)
M["M_I_Z"] = hold(S, 0, nod((0, 0), (6, 14), (12, 16)), squash([(0, 1.0), (12, 0.94)]))
M["M_D_7"] = whole("PKR_Q_1", lean((0, -78), (8, -78)), hop((0, 1.4), (8, 1.4)))
M["M_D_7B"] = hold("PKR_Q_1", 0, lean((0, -78), (4, -40), (8, 0)), hop((0, 1.4), (4, 1.0), (8, 0)))
M["M_N_1"] = hold(S, 0, nod((0, 0), (12, 10)))
M["M_N_2"] = hold(S, 0, nod((0, 0), (2, 13), (4, 13), (7, -1), (9, 0), (11, 13), (13, 13), (16, -1), (18, 0)))
M["M_N_3"] = hold(S, 0, nod((0, -3), (3, -6), (6, -9), (32, -9)), look((0, 0), (6, -0.4), (32, -0.4)))
M["M_N_5A"] = whole(S, turns=1)
M["M_N_5B"] = hold(S, 0, squash([(0, 1.0), (3, 0.78), (8, 1.16), (16, 1.0), (20, 0.86), (26, 1.04), (32, 1.0)]),
                   hop((0, 0), (8, 3.0), (16, 0), (32, 0)), look((0, 0), (8, -0.6), (32, -0.6)))
M["M_N_7"] = whole(W2, turns=1)
M["M_N_9"] = hold("PKR_A_2A", 46, nod((0, 18), (2, 20)), lunge((0, -2.0), (2, -2.2)))
M["M_N_10"] = hold("PKR_D_1", 0, lean((0, 0), (3, -8), (6, -6)), lunge((0, 0), (3, 0.8), (6, 0.6)))
M["M_N_B"] = whole(T_, nod((0, 0), (4, 2), (10, -1), (16, 2), (22, -1), (28, 2), (34, 0)), turns=2)
M["M_N_C"] = whole(T_, nod((0, 0), (8, 2), (18, -1.5), (28, 2), (38, -1.5), (48, 2), (58, -1.5), (70, 0)), turns=5)
M["M_N_H"] = hold(W, 7)
M["M_L_1"] = hold(S, 0, nod((0, -6)), look((0, -0.8)))
M["M_L_2"] = whole("PKR_2A_5", nod((0, 10), (130, 10)), turns=9)
M["M_L_3"] = whole("PKR_2A_5", nod((0, 10), (130, 10)), turns=9)
M["M_L_4"] = hold("PKR_2A_5", 0, nod((0, 10)))
M["M_F_1"] = whole("PKR_Y_1", turns=1)
M["M_F_2"] = hold("PKR_Y_1", 7)
M["M_C_3"] = hold("PKR_G_1", 0, nod((0, 4), (16, 6)))
M["M_W_5"] = whole(W, nod((0, -4), (40, -4)))

# --- battle (as "<Mario's name>@b"; those the field's serve for: luigi_pc.c kSameInBattle)
B = {}
B["M_Z_1"] = hold(Z, 0)
B["M_S_1"] = whole(S)
B["M_J_1D"] = part(JB, 0, 10, squash([(0, 0.76), (3, 1.12), (6, 1.0)]))
# the hammer: wound up (drawn back), held (quivering), struck (a headbutt down); Super and Ultra harder
for n, k in (("1", 1.0), ("5", 1.15), ("9", 1.3)):
    B["M_H_%sA" % n] = hold("PKR_A_2A", 0, nod((0, 0), (12, -16 * k), (24, -20 * k)), lunge((0, 0), (24, 1.8 * k)),
                           squash([(0, 1.0), (24, 0.86)]))
    B["M_H_%sB" % n] = hold("PKR_A_2A", 0, nod((0, -20 * k), (3, -18 * k), (6, -20 * k)), lunge((0, 1.8 * k), (6, 1.8 * k)),
                           squash([(0, 0.86), (3, 0.84), (6, 0.86)]))
    B["M_H_%sC" % n] = hold("PKR_A_2A", 0, nod((0, -20 * k), (3, 30 * k), (6, 26 * k), (10, 20 * k)),
                           lunge((0, 1.8 * k), (3, -3.0 * k), (10, -2.4 * k)), squash([(0, 0.86), (3, 1.1), (10, 1.0)]))
# the spin hammer's poses, and the quake: up, hammered down
B["M_H_2"] = hold(S, 0, nod((0, -14), (2, -16)), squash([(0, 0.86), (2, 0.84)]))
B["M_H_2A"] = hold(S, 0, nod((0, -18), (2, -20)), squash([(0, 0.82), (2, 0.82)]))
B["M_H_2B"] = hold("PKR_A_2A", 46, nod((0, 30), (2, 32)), lunge((0, -2.8), (2, -3.0)))
B["M_H_10"] = B["M_H_2"]
B["M_H_10A"] = B["M_H_2A"]
B["M_H_10B"] = B["M_H_2B"]
B["M_H_3"] = hold(S, 0, nod((0, 0), (4, -18), (7, 30), (10, 26)), hop((0, 0), (4, 2.0), (7, 0)),
                  squash([(0, 1.0), (4, 1.1), (7, 0.84), (10, 1.0)]))
B["M_H_4"] = hold(S, 0, nod((0, -12)))
B["M_H_7"] = B["M_H_3"]
B["M_H_8"] = B["M_H_4"]
# overhead slam, over and round behind, a throw, a tumble back up
B["M_H_11"] = hold("PKR_A_2A", 0, nod((0, 0), (4, -22), (7, 34), (10, 28)), lunge((0, 0), (4, 1.6), (7, -3.2), (10, -2.6)))
B["M_H_13"] = hold("PKR_A_2A", 0, nod((0, 0), (5, -24), (10, -12)), squash([(0, 1.0), (5, 0.84), (10, 0.96)]))
B["M_H_14"] = hold("PKR_A_2A", 0, nod((0, -12), (5, 32), (10, 26)), lunge((0, 1.0), (5, -3.0), (10, -2.4)))
B["M_H_15"] = hold("PKR_A_2A", 0, nod((0, 26), (10, 0)), lunge((0, -2.4), (10, 0)))
B["M_H_16"] = hold(S, 0, lean((0, -60), (4, -20), (8, 6), (10, 0)), squash([(0, 0.8), (6, 1.08), (10, 1.0)]))
for n, k in (("17", 1.0), ("18", 1.15), ("19", 1.3)):
    B["M_H_%sA" % n] = hold("PKR_A_2A", 0, nod((0, 0), (6, -18 * k)), squash([(0, 1.0), (6, 0.86)]))
    B["M_H_%sB" % n] = hold("PKR_A_2A", 0, nod((0, -18 * k), (3, -20 * k), (6, -18 * k)), squash([(0, 0.86), (6, 0.86)]))
    B["M_H_%sC" % n] = hold("PKR_A_2A", 0, nod((0, -18 * k), (4, 32 * k), (12, 20 * k)),
                           lunge((0, 1.4), (4, -3.0 * k), (12, -2.0)), hop((0, 0), (4, 1.6), (12, 0)))
# guard stance (the action menu), cheering, the bow and wave, a cheer for the crowd
B["M_C_3"] = whole("PKR_C_1", turns=4)
B["M_N_5"] = whole(S)
B["M_N_7"] = whole(W2, turns=1)
B["M_N_8"] = part("PKR_Y_1", 0, 14, turns=4)
B["M_N_C"] = M["M_N_C"]
B["M_N_2"] = M["M_N_2"]
B["M_V_1"] = part("PKR_O_1", 0, 56)
B["M_I_S"] = M["M_I_S"]
B["M_I_O"] = M["M_I_O"]
B["M_I_Y"] = M["M_I_Y"]
B["M_P_1"] = M["M_P_1"]
B["M_P_2"] = M["M_P_2"]
B["M_C_1"] = M["M_C_1"]
# the Appeal: hands to her chest, holding it, a hand to the crowd
B["M_C_2A"] = part("PKR_O_1", 0, 14)
B["M_C_2B"] = hold("PKR_O_1", 14, nod((0, 0), (3, 2), (6, 0)))
B["M_C_2C"] = part("PKR_O_1", 14, 56)
B["M_C_4"] = part("PKR_I_1", 0, 10)
# stunned, laid out, knocked flat, getting up, hurt and worried, dazed
B["M_Z_10"] = hold("PKR_Q_1", 0, lean((0, -10)))
B["M_Z_11"] = hold("PKR_D_5", 0, lean((0, 84)), hop((0, 1.2)))
B["M_U_3"] = M["M_U_3"]
B["M_D_6"] = M["M_D_6"]
B["M_D_7"] = M["M_D_7"]
B["M_A_1A"] = M["M_A_1A"]
B["M_A_1B"] = M["M_A_1B"]
# jump attack in the air: going up, a stamp; tucked, upside down, knocked flying
B["M_A_3A"] = hold(JA, 10, squash([(0, 1.12)]))
B["M_A_3B"] = part(JB, 0, 10, squash([(0, 1.0), (2, 0.78), (4, 0.9)]), nod((0, 0), (2, 12), (4, 8)))
B["M_A_4"] = hold(JB, 5, squash([(0, 1.0), (4, 0.78)]), nod((0, 0), (4, 18)))
B["M_A_5"] = hold(JB, 5, lean((0, 180), (2, 180)), hop((0, 15), (2, 15)))
B["M_A_6"] = hold("PKR_D_5", 0, lean((0, -60)))


def mario_set():
    """[(context, name, loop, end)] from the committed copy of the disc's set"""
    import anim_parity as AP
    files, _only = AP.disc_set()
    return [(c, n, lp, e) for c, n, (lp, e), _f in AP.mario_set(files, AP.a_mario_group())]


def recipe():
    import anim_parity as AP
    sib = set(AP.same_in_battle(AP._c_text(AP.LUIGI_PC)))
    anims = {}
    for ctx, name, loop, end in mario_set():
        if AP.is_back(name):
            continue  # (never from behind: the front's play)
        if ctx == "battle" and name in sib:
            continue  # (the field's)
        if name in AP.DELIBERATE:
            continue
        key = name if ctx == "field" else name + "@b"
        src = (M if ctx == "field" else B).get(name)
        if src is None:
            raise SystemExit("goombella_motions: no motion for %s's %s" % (ctx, name))
        spec = json.loads(json.dumps(src))
        spec["end"] = end
        spec["loop"] = loop
        anims[key] = spec
    return {"_help": "Goombella's version of each of Mario's animations (Play as, docs/PLAY_AS.md), made from her own "
                     "disc animations by tools/port/anim_recipe.py at startup. Our numbers only. Made by "
                     "tools/port/goombella_motions.py: don't edit.",
            "model": "c_pkr", "anims": anims}


def main():
    import anim_recipe
    check = "--check" in sys.argv
    r = recipe()
    text = json.dumps(r, indent=1) + "\n"
    inc = anim_recipe.cinc_text(r, "kGoombellaRecipe", "port/assets/luigi/goombella_recipe.json")
    bad = 0
    for path, new in ((OUT_JSON, text), (OUT_INC, inc)):
        try:
            old = open(path, encoding="utf-8").read()
        except OSError:
            old = None
        if old == new:
            continue
        if check:
            print("%s is out of date: run goombella_motions.py" % os.path.relpath(path, REPO))
            bad = 1
        else:
            open(path, "w", encoding="utf-8", newline="\n").write(new)
    print("goombella: %d animations of ours" % len(r["anims"]))
    return bad


if __name__ == "__main__":
    sys.exit(main())
