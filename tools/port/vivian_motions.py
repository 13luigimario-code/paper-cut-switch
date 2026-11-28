#!/usr/bin/env python3
"""Vivian's every one of Mario's 196 animations, for Play as (docs/PLAY_AS.md, the partner picks): a recipe of our
own (tools/port/anim_recipe.py) over her disc animations (c_vivian), written to port/assets/luigi/vivian_recipe.json
and port/src/common/vivian_recipe.inc. The game makes her model from the player's disc at startup.

  vivian_motions.py [--check]      write both (or check they are current)

Her own disc animations, each of Mario's from hers of the same sense (her float for his walk, her talk, her
thinking, hurt, dizzy, asleep, guard, victory; Shade Fist gathered and thrown wherever Mario's hammer is), with
Goombella's timing (pick_motions.py) where Vivian has no pose of that length. Her parts come apart when one of
them turns on its own (her tail and hat tip are top groups apart from her head-and-body), so nothing of hers turns
but her whole body, and that only where she falls or lies hurt (TURNS); her other offsets are whole-body squashes
and hops. tools/port/anim_attach.py checks every frame for a part come apart. She faces left (-x) and has no feet:
her jumps are her stand, stretched and lifted. Knocked flat, she falls flat as she does in battle (PTR_D_3).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import pick_motions as P  # noqa: E402

# where she may turn: falls, lying hurt or dizzy, getting up
TURNS = ("M_U_3", "M_D_7", "M_D_7B", "M_A_6@b", "M_H_16@b", "M_Z_11@b", "M_U_3@b", "M_D_7@b")

RIG = P.Rig("c_vivian", {"|locator5": (0.0, 0.0), "|pPlane20": (0.42, 16.54)}, up="locator4", face="locator2",
            size=1.4, up_pivot=(0.0, 4.67), up_riders=("|pPlane20",), whole_only=True, turns=TURNS)

# her disc animations that don't start at frame 0 (their loop range's start)
STARTS = {"PTR_A4_1": 2.0, "PTR_A4_2": 2.0, "PTR_D_1": 2.0, "PTR_D_4": 2.0, "PTR_Q_1": 2.0, "PTR_O_2": 10.0,
          "PTR_I_1": 2.0, "PTR_G_1": 2.0, "PTR_G_2": 2.0, "PTR_H_1": 2.0, "PTR_T_2": 2.0, "PTR_T_4": 20.0,
          "PTR_S_5": 16.0, "PTR_T_6": 16.0}

# Goombella's poses to hers
SOURCES = {
    "PKR_Z_1": "PTR_Z_1", "PKR_S_1": "PTR_S_1", "PKR_S_2": "PTR_S_2", "PKR_W_1": "PTR_W_1", "PKR_W_2": "PTR_W_2",
    "PKR_R_1": "PTR_R_1", "PKR_R_2": "PTR_R_2", "PKR_J_1A": "PTR_S_2", "PKR_J_1B": "PTR_S_2", "PKR_T_1": "PTR_T_1",
    "PKR_A_1": "PTR_A1_1", "PKR_A_2A": "PTR_B_1", "PKR_A_2B": "PTR_A3_1", "PKR_2A_1": "PTR_S_2", "PKR_2A_2": "PTR_X_1",
    "PKR_2A_3": "PTR_T_1", "PKR_2A_4": "PTR_T_1", "PKR_2A_5": "PTR_T_1", "PKR_D_1": "PTR_D_1", "PKR_D_5": "PTR_D_4",
    "PKR_Q_1": "PTR_Q_1", "PKR_C_1": "PTR_C_1", "PKR_O_1": "PTR_Y_1", "PKR_Y_1": "PTR_Y_1", "PKR_D_2": "PTR_D_2",
    "PKR_D_3": "PTR_D_1", "PKR_I_1": "PTR_I_1", "PKR_G_1": "PTR_G_1", "PKR_G_2": "PTR_G_2", "PKR_X_1": "PTR_X_1",
    "PKR_N_1": "PTR_N_1", "PKR_D_4": "PTR_D_3",
}

FIRE, CHARGE, FLAT = "PTR_A1_2", "PTR_A1_1", "PTR_D_3"

M = {}
B = {}
THROWN = P.hold(FIRE, 10)  # (her arm out, the fire gone)
# the field hammer: her Shade Fist's fire, thrown (Super and Ultra the same); hitting a wall, her fist out
for n in ("M_H_1", "M_H_4", "M_H_7"):
    M[n] = P.whole(FIRE)
for n in ("M_H_2", "M_H_5", "M_H_8"):
    M[n] = THROWN
# the spin hammer: the fire gathered (wound up, braced), then thrown
for n in ("M_H_3", "M_H_6", "M_H_9"):
    M[n] = P.whole(CHARGE)
    M[n + "A"] = P.whole(CHARGE)
    M[n + "B"] = THROWN
M["M_N_9"] = THROWN
# knocked flat, and lying there
M["M_D_2"] = P.whole(FLAT)
M["M_D_8"] = P.whole(FLAT)
M["M_I_6"] = P.hold(FLAT, 14)
M["M_D_7"] = P.hold(FLAT, 14)  # (dizzy, lying as she falls in battle, not on her back)
B["M_D_7"] = M["M_D_7"]
B["M_A_6"] = P.part(FLAT, 0, 6)  # (knocked flying: her battle fall)
# battle: every hammer move is her fire, gathered as it winds up and thrown as it strikes; Super and Ultra too
for n in ("1", "5", "9", "17", "18", "19"):
    B["M_H_%sA" % n] = P.whole(CHARGE)
    B["M_H_%sB" % n] = P.whole(CHARGE)
    B["M_H_%sC" % n] = P.whole(FIRE)
for n in ("2", "10"):
    B["M_H_%s" % n] = P.whole(CHARGE)
    B["M_H_%sA" % n] = P.whole(CHARGE)
    B["M_H_%sB" % n] = THROWN
for n in ("3", "7", "11", "14"):
    B["M_H_%s" % n] = P.whole(FIRE)
for n in ("4", "8", "13"):
    B["M_H_%s" % n] = P.whole(CHARGE)
B["M_H_15"] = THROWN
B["M_Z_11"] = P.hold(FLAT, 14)
# victory: her own
B["M_V_1"] = P.whole("PTR_Y_1")


def main():
    m, b = P.motions(RIG, SOURCES, M, B, STARTS)
    r = P.recipe(RIG.model, m, b, "Vivian", "vivian_motions.py")
    return P.write(r, "kVivianRecipe", "vivian", "vivian_motions.py")


if __name__ == "__main__":
    sys.exit(main())
