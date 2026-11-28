"""Stashed Play as picks (0.6.0 ships no new Play as characters; port/include/port/labs.h,
PORT_NEW_PLAY_AS_PICKS): Goombella, Yoshi and Vivian as picks and Super Paper Mario's heroes stay in the code but are
off for everyone, so no test row plays them. The generators leave such rows out (and drop the files they made), and
testpass.py skips any that are still about, so a regeneration or a stray file brings none back.

ON mirrors PORT_NEW_PLAY_AS_PICKS: set both to 1 to bring the four and their rows back."""
import re

ON = False
LABS = ("goombella", "yoshi_pick", "vivian_pick", "spm_heroes")
PICKS = {4: "goombella", 5: "yoshi", 6: "vivian"}  # (the setting playable_luigi's values)


def stashed_name(name):
    """1: a row named for a stashed pick or Lab (a generator's base row that may be retired already)"""
    return not ON and re.search(r"goombella|yoshi|vivian|spm_hero", name) is not None


def stashed(spec):
    """why the scenario `spec` (a row's dict) plays a stashed pick or Lab, or None: playable_luigi set to 4..6
    (settings, on_settings, $TTYD_SET_playable_luigi, a "set playable_luigi" step), or a stashed Lab turned on
    ($TTYD_LABS naming it, $TTYD_SET_lab_<id>=1)"""
    if ON or (isinstance(spec, dict) and "stash" in (spec.get("groups") or [])):
        return None  # (group "stash": a row of the stash itself, a saved pick of one played as Mario)
    why = []

    def walk(o):
        if isinstance(o, dict):
            for k, v in o.items():
                if k in ("playable_luigi", "TTYD_SET_playable_luigi") and str(v) in ("4", "5", "6"):
                    why.append("plays as %s" % PICKS[int(v)])
                elif k == "TTYD_LABS" and isinstance(v, str):
                    why.extend("Lab %s on" % x for x in v.split(",") if x in LABS)
                elif k.startswith("TTYD_SET_lab_") and k[13:] in LABS and str(v) != "0":
                    why.append("Lab %s on" % k[13:])
                walk(v)
        elif isinstance(o, list):
            for v in o:
                walk(v)
        elif isinstance(o, str):
            m = re.search(r"\bplayable_luigi[ =]+([456])\b", o)
            if m:
                why.append("plays as %s" % PICKS[int(m.group(1))])

    walk(spec)
    return ", ".join(sorted(set(why))) or None


# Remake rooms (owner 2026-11-27: out of 0.6.0, to revisit after; labs.h PORT_REMAKE_ROOMS): the code stays, but the
# rooms are off for everyone, so a row that needs them can't pass. Unlike the picks' rows these are kept (never
# dropped by a generator): testpass.py runs each as skipped-for-0.6.0, said so in its result. ROOMS_ON mirrors
# PORT_REMAKE_ROOMS: set both to 1 to run them again.
ROOMS_ON = False
_ROOM_KEYS = ("remake_rooms", "TTYD_SET_remake_rooms", "TTYD_SET_remake_maps")
# (matched on a log_must line with its regex escapes taken out)
_ROOM_LOG = (r"\[remake3d\] ([a-z]{3}_\d\w*\.bfres|probes: )|\[remake look\] rooms (on|lighter|custom)|\[room light"
             # (a room's own lines: its backdrop, decals, hidden rests, see-through walls, doors and lifts that follow a
             # part, its light, the words on its signs)
             r"|\[remake3d\] (stage: [a-z]{3}\[|stage: \S+ as the remake|placement: [a-z]{3}_|restvis [a-z]{3}_|decal cover: |translucent [a-z]{3}_|door follow [a-z]{3}_"
             r"|lift [a-z]{3}_|light \S.*: state|\S+\.bfres\.zst: words in |record #h)"
             # (the credits on the remake's curtained stage)
             r"|\[credits\] (remake credits read|staff roll|frame \d+: picture)")


def needs_rooms(spec):
    """why the scenario `spec` needs Remake rooms on, or None: remake_rooms (or its $TTYD_SET_, or _remake_maps) set
    above 0, $TTYD_REMAKE_MAPS=1, a step setting remake_rooms, a row that drives the Remake rooms row itself (its name
    in the pause row, an input or a log line), one of the Lab's own group (lab_remake_maps), or the old keys' rooms
    alone (remake_maps_on 1 with remake_models_on 0). (The old keys' both on, or $TTYD_LABS naming remake_maps, are
    the whole look of before the split: those rows run, the characters drawn on the GameCube's rooms.)"""
    if ROOMS_ON or not isinstance(spec, dict) or "stash" in (spec.get("groups") or []):
        return None  # (group "stash": a row of the stash itself, the rooms asked for and kept off)
    why = []
    if "lab_remake_maps" in (spec.get("groups") or []):
        why.append("group lab_remake_maps")
    own = spec.get("settings") or {}
    if str(own.get("remake_maps_on", "0")) == "1" and str(own.get("remake_models_on", "1")) == "0":
        why.append("remake_maps_on 1 alone")
    # (or a line it must log that only a remake room logs: its model read, its objects placed, its light, its fit)
    for line in spec.get("log_must") or []:
        if isinstance(line, str) and re.search(_ROOM_LOG, line.replace("\\", "")):
            why.append("logs a remake room's lines")
            break

    def num(v):
        try:
            return int(str(v).strip())
        except ValueError:
            return 0

    def walk(o, key=None):
        if isinstance(o, dict):
            for k, v in o.items():
                if k in _ROOM_KEYS and not isinstance(v, (dict, list)) and v is not None and num(v) > 0:
                    why.append("%s %s" % (k, v))
                elif k == "TTYD_REMAKE_MAPS" and str(v).startswith("1"):
                    why.append("TTYD_REMAKE_MAPS=1")
                elif k == "TTYD_REMAKE_LANGTEX":
                    why.append("TTYD_REMAKE_LANGTEX (the rooms' signs)")
                if k not in ("desc", "why", "note", "notes"):
                    walk(v, k)
        elif isinstance(o, list):
            for v in o:
                walk(v, key)
        elif isinstance(o, str):
            if re.search(r"\bremake_rooms[ =]+[1-4]\b", o):
                why.append("a step sets remake_rooms")
            elif "Remake rooms" in o:
                why.append("drives the Remake rooms row")

    walk(spec)
    return ", ".join(sorted(set(why))) or None
