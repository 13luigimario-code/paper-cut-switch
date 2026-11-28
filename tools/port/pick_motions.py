#!/usr/bin/env python3
"""A partner pick's every one of Mario's animations, from Goombella's (tools/port/goombella_motions.py): the shared
part of yoshi_motions.py and vivian_motions.py (docs/PLAY_AS.md, the partner picks).

Goombella's recipe says, for each of Mario's 196, which of her disc poses it comes from, the part of it, and our
offsets on top (a lean, a hop, a squash, a nod, a headbutt). Another partner's is made from it: each of her poses
named for the partner's own of the same sense (`SOURCES`: her walk his walk, her Tattle his thinking...), the part
of it scaled to his pose's length, her offsets put on his groups (her whole body on his whole body, her
head-and-body on his, her face on his head), her sizes scaled to his; then the motions that are his own kind
(Yoshi's tongue where Mario swings his hammer, Vivian's fire) replace hers (`OVERRIDES`). Our numbers only: the
game makes the animations from the player's disc at startup (anim_recipe_pc.c), nothing of the disc is here.

A model whose body is more than one top group (Yoshi's tail pieces, Vivian's hat tip) is leaned and squashed as
one: the other top groups turn and scale with the main one about its feet, their places moved to stay on it
(`Rig.body`, frame by frame where the body turns or scales).
"""
import json
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import goombella_motions as G  # noqa: E402

# Goombella's groups (goombella_motions.py): her whole body (two top groups, the same tracks), her head-and-body,
# her face, her hair
G_BODY, G_BODY2, G_UP, G_FACE, G_HAIR = "|locator6", "|group1", "locator5", "locator2", "locator4"


class Rig:
    """a model's groups for our offsets: roots {top group: its place (x, y)}, the main one first; up: its
    head-and-body (turned about its hips); face: its head (a glance); size: its height over Goombella's"""

    def __init__(self, model, roots, up, face, size, up_pivot=None, up_riders=(), whole_only=False, turns=()):
        """up_pivot: where the head-and-body turns (model units); up_riders: the other top groups that are part of
        it (Vivian's hat tip), turned with it too"""
        self.model, self.roots, self.up, self.face, self.size = model, roots, up, face, size
        self.up_pivot, self.up_riders = up_pivot, tuple(up_riders)
        self.whole_only, self.turns = whole_only, set(turns)  # (whole_only: see translate; turns: where it may turn)
        self.main = next(iter(roots))

    def body(self, chans, up=None):
        """whole-body tracks {channel: [[t, v, ease?]]} (the main root's) on every top group; up: the
        head-and-body's (its riders follow those too)"""
        out = {self.main: {c: [list(p) for p in v] for c, v in chans.items()}} if chans else {}
        for r, (x0, y0) in self.roots.items():
            if r == self.main:
                continue
            u = (up or {}) if r in self.up_riders else {}
            turns = any(c in chans for c in ("rz", "sx", "sy")) or any(c in u for c in ("rz", "sx", "sy", "tx", "ty"))
            if not turns:
                tr = {c: [list(p) for p in v] for c, v in chans.items() if c in ("tx", "ty", "tz")}
                if tr:
                    out[r] = tr
                continue
            # frame by frame: the head-and-body's turn about its pivot, then the main root's (T R S about its
            # feet), on this one's place
            fs = {c: G_track(v) for c, v in chans.items()}
            us = {c: G_track(v) for c, v in u.items()}
            times = sorted({float(p[0]) for v in list(chans.values()) + list(u.values()) for p in v})
            t0, t1 = times[0], times[-1]
            steps = sorted(set(times) | {float(t) for t in range(int(math.ceil(t0)), int(t1) + 1)})
            px, py = self.up_pivot or (0.0, 0.0)
            tr = {"tx": [], "ty": [], "rz": [], "sx": [], "sy": []}

            def val(d, c, dflt):
                return d[c](t) if c in d else dflt
            for t in steps:
                # the head-and-body's
                ua = math.radians(val(us, "rz", 0.0))
                usx, usy = val(us, "sx", 1.0), val(us, "sy", 1.0)
                x, y = (x0 - px) * usx, (y0 - py) * usy
                x, y = x * math.cos(ua) - y * math.sin(ua) + px + val(us, "tx", 0.0), \
                    x * math.sin(ua) + y * math.cos(ua) + py + val(us, "ty", 0.0)
                # the body's
                th = math.radians(val(fs, "rz", 0.0))
                bsx, bsy = val(fs, "sx", 1.0), val(fs, "sy", 1.0)
                x, y = x * bsx, y * bsy
                x, y = x * math.cos(th) - y * math.sin(th), x * math.sin(th) + y * math.cos(th)
                tr["tx"].append([t, round(x - x0 + val(fs, "tx", 0.0), 4), "linear"])
                tr["ty"].append([t, round(y - y0 + val(fs, "ty", 0.0), 4), "linear"])
                tr["rz"].append([t, round(val(fs, "rz", 0.0) + val(us, "rz", 0.0), 4), "linear"])
                tr["sx"].append([t, round(bsx * usx, 4), "linear"])
                tr["sy"].append([t, round(bsy * usy, 4), "linear"])
            out[r] = {c: v for c, v in tr.items() if any(abs(p[1] - (1.0 if c[0] == "s" else 0.0)) > 1e-6 for p in v)}
            if "tz" in chans:
                out[r]["tz"] = [list(p) for p in chans["tz"]]
            if not out[r]:
                del out[r]
        return out


def G_track(pts):
    import anim_recipe
    f = anim_recipe._track(pts)
    return lambda t: f(t)[0]


def scale_pts(pts, k):
    return [[p[0], round(p[1] * k, 4)] + list(p[2:]) for p in pts]


def translate(spec, rig, sources, lens, glens, name=""):
    """Goombella's recipe entry as the rig's: her pose to its (sources), the part scaled to its pose's length,
    her offsets on its groups"""
    g_from = spec["from"]
    to = sources[g_from]
    out = {"from": to}
    (ga, gb), (ta, tb) = glens[g_from], lens[to]
    if "range" in spec:
        def at(f):
            if gb - ga <= 0 or tb - ta <= 0:
                return ta
            return round(ta + (f - ga) * (tb - ta) / (gb - ga), 3)
        a, b = spec["range"]
        out["range"] = [at(a), at(b)]
    elif tb - ta <= 0:
        out["range"] = [ta, ta]
    if "turns" in spec:
        out["turns"] = spec["turns"]
    add = spec.get("add") or {}
    new = {}
    k = rig.size

    def sized(chans):
        return {c: (scale_pts(v, k) if c in ("tx", "ty", "tz") else [list(p) for p in v]) for c, v in chans.items()}
    body = sized(add[G_BODY]) if G_BODY in add else {}
    up = sized(add[G_UP]) if G_UP in add else {}
    if rig.whole_only:
        # (a body that comes apart when a part of it turns: Vivian's. Her offsets are whole-body squashes and
        # hops alone, and a turn only where she falls or lies hurt; her head-and-body's squash and lift are the
        # whole body's, its turns and leans dropped, her face's glance too)
        up = {c: v for c, v in up.items() if c in ("ty", "sx", "sy")}
        for c, v in up.items():
            body.setdefault(c, v)
        up = {}
        if "rz" in body and name not in rig.turns:
            del body["rz"]
            body.pop("ty", None)  # (a hop that only lifted a turned body clear of the floor)
        add = {G_BODY: body} if body else {}
    if body or (up and rig.up_riders):
        new.update(rig.body(body, up))
    if up:
        new.setdefault(rig.up, {}).update(up)
    if G_FACE in add and rig.face:
        new.setdefault(rig.face, {}).update(sized(add[G_FACE]))
    if new:
        out["add"] = new
    return out


def lengths(model, starts=None):
    """{animation: (start, end)} of the model's disc animations, from the committed copy (anim_parity_set.py: the
    ends); starts: those that don't start at 0 (the disc's, by hand)"""
    import anim_parity_set as S
    starts = starts or {}
    return {n: (starts.get(n, 0.0), e) for n, _lp, e in S.FILES[model]}


def motions(rig, sources, overrides_m, overrides_b, starts=None):
    """(M, B): every field and battle motion of Goombella's, as the rig's, with its own on top"""
    glens = lengths("c_pkr")
    lens = lengths(rig.model, starts)
    M = {n: translate(s, rig, sources, lens, glens, n) for n, s in G.M.items()}
    B = {n: translate(s, rig, sources, lens, glens, n + "@b") for n, s in G.B.items()}
    M.update(overrides_m)
    B.update(overrides_b)
    return M, B


def recipe(model, M, B, who, script):
    import anim_parity as AP
    sib = set(AP.same_in_battle(AP._c_text(AP.LUIGI_PC)))
    anims = {}
    for ctx, name, loop, end in G.mario_set():
        if AP.is_back(name) or (ctx == "battle" and name in sib) or name in AP.DELIBERATE:
            continue
        key = name if ctx == "field" else name + "@b"
        src = (M if ctx == "field" else B).get(name)
        if src is None:
            raise SystemExit("%s: no motion for %s's %s" % (script, ctx, name))
        spec = json.loads(json.dumps(src))
        spec["end"] = end
        spec["loop"] = loop
        anims[key] = spec
    return {"_help": "%s's version of each of Mario's animations (Play as, docs/PLAY_AS.md), made from his or her own "
                     "disc animations by tools/port/anim_recipe.py at startup. Our numbers only. Made by "
                     "tools/port/%s: don't edit." % (who, script),
            "model": model, "anims": anims}


def write(r, symbol, key, script):
    import anim_recipe
    out_json = os.path.join(REPO, "port", "assets", "luigi", "%s_recipe.json" % key)
    out_inc = os.path.join(REPO, "port", "src", "common", "%s_recipe.inc" % key)
    check = "--check" in sys.argv
    text = json.dumps(r, indent=1) + "\n"
    inc = anim_recipe.cinc_text(r, symbol, "port/assets/luigi/%s_recipe.json" % key)
    bad = 0
    for path, new in ((out_json, text), (out_inc, inc)):
        try:
            old = open(path, encoding="utf-8").read()
        except OSError:
            old = None
        if old == new:
            continue
        if check:
            print("%s is out of date: run %s" % (os.path.relpath(path, REPO), script))
            bad = 1
        else:
            open(path, "w", encoding="utf-8", newline="\n").write(new)
    print("%s: %d animations of ours" % (key, len(r["anims"])))
    return bad


# helpers for the overrides (the rig's own groups)
def hold(src, at, add=None):
    s = {"from": src, "range": [at, at]}
    if add:
        s["add"] = add
    return s


def part(src, a, b, add=None, turns=None):
    s = {"from": src, "range": [a, b]}
    if turns:
        s["turns"] = turns
    if add:
        s["add"] = add
    return s


def whole(src, add=None, turns=None):
    s = {"from": src}
    if turns:
        s["turns"] = turns
    if add:
        s["add"] = add
    return s
