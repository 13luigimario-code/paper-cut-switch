#!/usr/bin/env python3
"""Yoshi's every one of Mario's 196 animations, for Play as (docs/PLAY_AS.md, the partner picks): a recipe of our
own (tools/port/anim_recipe.py) over the Yoshi kid's disc animations (c_babyyoshi), written to
port/assets/luigi/yoshi_recipe.json and port/src/common/yoshi_recipe.inc. The game makes his model from the
player's disc at startup for each of his seven colours (c_babyyoshi, c_babyyoshi2 .. 7: the same groups and
animations, his own colours), and plays the one he hatched in.

  yoshi_motions.py [--check]      write both (or check they are current)

Made from Goombella's (pick_motions.py): her poses as his of the same sense, her offsets on his groups. His model:
|locator4 is all of him but his tail's two pieces (|pPlane2, |pPlane13, top groups of their own, turned and moved
with him); locator1 his body and head over his feet (turned about his hips); locator2 his head. He faces left (-x).
His own on top: where Mario swings his hammer, Yoshi lashes his tongue (his Gulp's, PYS_A_2); knocked flat, he
falls flat as he does in battle (PYS_D_3).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import pick_motions as P  # noqa: E402

RIG = P.Rig("c_babyyoshi", {"|locator4": (0.0, 0.0), "|pPlane2": (6.77, 6.28), "|pPlane13": (8.33, 2.01)},
            up="locator1", face="locator2", size=1.0)

# Goombella's poses to his
SOURCES = {
    "PKR_Z_1": "PYS_Z_1", "PKR_S_1": "PYS_S_1", "PKR_S_2": "PYS_S_2", "PKR_W_1": "PYS_W_1", "PKR_W_2": "PYS_W_3",
    "PKR_R_1": "PYS_R_1", "PKR_R_2": "PYS_R_3", "PKR_J_1A": "PYS_J_1A", "PKR_J_1B": "PYS_J_1B", "PKR_T_1": "PYS_T_1",
    "PKR_A_1": "PYS_A_1", "PKR_A_2A": "PYS_A_5", "PKR_A_2B": "PYS_A_7", "PKR_2A_1": "PYS_S_2", "PKR_2A_2": "PYS_X_1",
    "PKR_2A_3": "PYS_T_1", "PKR_2A_4": "PYS_T_1", "PKR_2A_5": "PYS_T_1", "PKR_D_1": "PYS_D_1", "PKR_D_5": "PYS_D_5",
    "PKR_Q_1": "PYS_Q_1", "PKR_C_1": "PYS_C_1", "PKR_O_1": "PYS_O_1", "PKR_Y_1": "PYS_Y_1", "PKR_D_2": "PYS_D_2",
    "PKR_D_3": "PYS_D_1", "PKR_I_1": "PYS_I_1", "PKR_G_1": "PYS_G_1", "PKR_G_2": "PYS_G_2", "PKR_X_1": "PYS_X_1",
    "PKR_N_1": "PYS_N_1", "PKR_D_4": "PYS_D_4",
}

TONGUE, FLAT = "PYS_A_2", "PYS_D_3"


def lean(*p):
    return RIG.body({"rz": [list(x) for x in p]})


M = {}
B = {}
# the field hammer: his tongue lashed out and back (Super and Ultra the same: his tongue is his tongue)
for n in ("M_H_1", "M_H_4", "M_H_7"):
    M[n] = P.whole(TONGUE)
# knocked flat, and lying there
M["M_D_2"] = P.whole(FLAT)
M["M_D_8"] = P.whole(FLAT)
M["M_I_6"] = P.hold(FLAT, 12)
# battle: the hammer struck is his tongue; Super and Ultra too; the overhead slam and the throw
for n in ("1", "5", "9"):
    B["M_H_%sC" % n] = P.whole(TONGUE)
for n in ("17", "18", "19"):
    B["M_H_%sC" % n] = P.whole(TONGUE)
B["M_H_11"] = P.whole(TONGUE)
B["M_H_14"] = P.whole(TONGUE)
B["M_Z_11"] = P.hold(FLAT, 12)
B["M_A_6"] = P.hold(FLAT, 6, lean((0, -20)))
# victory and the crowd: his own hops
B["M_V_1"] = P.whole("PYS_Y_1", turns=1)
B["M_C_2C"] = P.whole("PYS_O_1", turns=2)


def main():
    m, b = P.motions(RIG, SOURCES, M, B)
    r = P.recipe(RIG.model, m, b, "Yoshi", "yoshi_motions.py")
    return P.write(r, "kYoshiRecipe", "yoshi", "yoshi_motions.py")


if __name__ == "__main__":
    sys.exit(main())
