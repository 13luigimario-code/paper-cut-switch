// Where every setting is shown, in one place: the settings page's tabs in
// order, and in each tab its groups and their settings, most used first
// (port/include/port/settings.h, portSettingsPlace). The full page, the
// launcher's Settings tab, the Start menu's Settings tab and the second
// screen's copy of it all show this order, under the pages' names.
//
// Two levels (0.6.0's regroup, 22 tabs to 13): a TAB, and under it its pages,
// one GROUP line each (shown one at a time, picked on a strip). At most 6 pages
// a Settings tab and 8 rows a page (--settings-layout-check, settings_ui.cpp;
// tools/port/gen_settings_layout3.py wrote this table and checks it without a
// build). The first 13 tabs are the Settings categories: six about the game,
// seven about this device (portSettingsTabKind). Modes, Journal and Wardrobe
// after them are not Settings categories in the Start menu (they are its own
// tabs and pages): their rows keep a place here for the full page, the
// launcher, search and tests.
//
// A feature still names a tab when it adds its control (portSettingsAdd*),
// often one that is gone (Gameplay, Enhancements, Practice...): a row listed
// under another tab says the tab its feature names with FROM. A setting is
// found by that tab and its English label, so its key, which settings.txt,
// presets, codes, replays and online use, never changes with its place. One
// not listed here goes last on General > More (and is named in the log at
// start, and by the build's check, so it gets a place). The old tabs' and
// pages' names still lead somewhere: portSettingsTabAlias, and a row is found
// by its label alone when the tab given is an old one (portSettingsPlaceByLabel).
//
// Experimental (port/include/port/labs.h): a feature not yet played end to
// end is a LAB (or EXPERIMENTAL) line in kLabs, at the end of this file; its
// rows here say so with .lab("<id>"). Its rows stay where they are listed
// here, each with a small "Experimental" tag beside its name. One that changes
// play has a switch of its own (key lab_<id>, off by default) placed with its
// rows; one that just adds a mode or a page just appears. Dropping the tag is
// one line: LAB -> FEATURE in kLabs. A feature with a row of its own that
// does what its switch did (kOwnRow) loses the switch then: its own row is
// its one switch, and a player whose switch was off gets that row off once
// (kOwnRow's keys, portLabsCarryOver). The others keep their switch. A TAG
// line is a feature that shipped plain but isn't tested through yet: the tag
// alone, no switch, never hidden; it graduates the same way (TAG -> FEATURE).
#include "port/gameplus.h"
#include "port/gpu_driver.h" // (PORT_GPU_DRIVERS)
#include "port/labs.h"
#include "port/settings.h"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>

namespace {

enum Kind { kTabRow, kGroupRow, kItemRow, kNewRow };

struct Row {
  Kind kind;
  const char* text; // the tab's or page's name, or the setting's label
  const char* from; // a setting's: the tab its feature names, when not this one
  const char* labId = nullptr; // a Labs feature's row: its id (kLabs)
  bool folded = false;         // folded into another row (its key an alias): placed, never shown (fold())
  int homeRow = 0;             // the Start menu's Settings home shows it itself (home(): 1 its quick row, 2 its actions)
  constexpr Row lab(const char* id) const { return Row{kind, text, from, id, folded, homeRow}; }
  constexpr Row fold() const { return Row{kind, text, from, labId, true, homeRow}; }
  constexpr Row home(int where) const { return Row{kind, text, from, labId, folded, where}; }
};

#define TAB(name) Row{kTabRow, name, nullptr}
// a tab's page: the rows after it, until the next GROUP or TAB
#define GROUP(name) Row{kGroupRow, name, nullptr}
#define ITEM(label) Row{kItemRow, label, nullptr}
// listed under a tab that is not the one its feature names (most rows since the regroup)
#define FROM(label, tab) Row{kItemRow, label, tab}
// new in this version: a "new" marker beside it on the full page
#define NEW(label) Row{kNewRow, label, nullptr}
#define NEW_FROM(label, tab) Row{kNewRow, label, tab}

// The Settings home's two columns first: the game (Adventure, Helpers, Extras, Multiplayer, Games and mods,
// Tools), then this device (Display, Graphics, Audio, Controls, Accessibility, Saves, General). After those 13,
// the Start menu's own Modes tab, Journal and Wardrobe. (Written by tools/port/gen_settings_layout3.py from the
// 22-tab table; edit by hand from here on, and run that script's --check.)
constexpr int kSettingsTabs = 13; // the first tabs that are Settings categories
constexpr int kGameTabs = 6;      // of those, the first that are about the game ("The game"); the rest "This device"
const Row kLayout[] = {
    // --- The game (the Settings home's left column) ---
    // This save file's rules: the hero, the difficulty, the twists, the remake's changes
    TAB("Adventure"),
    GROUP("Style and hero"),
    FROM("Presets", "Enhancements"), // one choice for many settings (enhancement_presets.cpp)
    FROM("Console-accurate mode", "Gameplay"),
    FROM("Play as", "Enhancements").lab("play_as_060"),
    FROM("Luigi's higher jump", "Enhancements"),
    // (a page holds 8 lines and a long name takes two, subtabs_b_dump_max: Helpers had 51 lines for its 6 pages)
    FROM("Spring Jump from standing only", "Enhancements"), // (rules.cpp: beside the other jump rule)
    // (pm64_link.cpp: no ROM needed since 0.6.0, so a move of the hero's beside the jump rules, not Paper Mario 64's)
    FROM("Spin Dash", "Enhancements"),
    GROUP("Difficulty and battle rules"),
    FROM("Difficulty", "Gameplay"),
    FROM("Enemy HP (custom)", "Gameplay"),
    FROM("Enemy attack (custom)", "Gameplay"),
    FROM("Enemies match your level", "Gameplay"),
    FROM("No stage hazards", "Enhancements"),
    FROM("No audience throws", "Enhancements"),
    FROM("Auto-win weak fights", "Enhancements"),
    FROM("Coins from battles", "Enhancements"),
    FROM("Star Points from battles", "Enhancements"),
    NEW_FROM("Stat caps", "Enhancements").lab("stat_caps"), // (gameplus.cpp)
    GROUP("Twists"),
    FROM("New Game+", "Enhancements"),
    FROM("New Game+ from file", "Enhancements"),
    FROM("Mirror mode", "Gameplay"),
    ITEM("Badge draft").lab("remix_parts"), // (play_modes.cpp: a row of its own on any file, outside Remix's panel)
    FROM("Hardcore", "Modes"),
    FROM("Director's Cut", "Modes").lab("directors_cut_after"),
    // (0.6.0: Master Quest's and Remix: enemies' switches are Remix's presets and parts now: remix2.cpp)
    NEW_FROM("Remix", "Modes").lab("remix_v2"),
    NEW_FROM("Remix: fights", "Modes").lab("remix_v2"),
    NEW_FROM("Remix: area traits", "Modes").lab("remix_v2"),
    NEW_FROM("Remix: bosses", "Modes").lab("remix_v2"),
    NEW_FROM("Remix: tell me what changed", "Modes").lab("remix_v2"),
    FROM("Remix seed", "Modes").lab("remix_parts"),
    FROM("Master Quest set", "Modes").lab("remix_parts"),
    FROM("Director's Cut journal", "Modes").lab("directors_cut_after"),
    GROUP("Challenges"),
    FROM("Rule sets", "Challenges"),
    FROM("One-hit KO", "Challenges"),
    FROM("Guarding", "Challenges"),
    FROM("Attack commands", "Challenges"),
    FROM("No items in battle", "Challenges"),
    GROUP("Randomizer"),
    FROM("Built-in randomizer", "Randomizer"),
    FROM("Archipelago", "Archipelago").lab("archipelago_tab"),
    GROUP("Remake rules"),
    // the owner's Remake rules ruling (11-20): one choice, Off / On / Custom, and under Custom a switch a category; every
    // change folds into its category (its key an alias, never a row of its own), but for the few with a reason to
    // stand alone, each inside its category's panel (remake_rules_merge.cpp)
    NEW_FROM("Remake rules", "Remake"),
    NEW_FROM("Field", "Remake"),
    NEW_FROM("Battle", "Remake"),
    FROM("Remake balance", "Enhancements"),
    NEW_FROM("Enemies and bosses", "Remake"),
    NEW_FROM("Maps and places", "Remake"),
    NEW_FROM("Items and coins", "Remake"),
    FROM("Bag size", "Enhancements"),
    NEW_FROM("Quality of life", "Remake"),
    FROM("Jukebox tracks", "Enhancements"),
    NEW_FROM("Scenes and text", "Remake"),
    FROM("Skip scenes", "Enhancements"),
    FROM("Start in Rogueport", "Enhancements"),
    FROM("Partner hint", "Enhancements"),
    FROM("Ask your partner", "Enhancements"),
    // folded (remake_rules_merge.cpp's categories)
    FROM("Play it like the remake", "Remake").fold(), // (enhancement_presets.cpp: Remake rules' On)
    FROM("Shorter enemy notice range", "Enhancements").fold(),
    FROM("Field projectiles hurt", "Enhancements").fold(),
    FROM("Pipes with A", "Enhancements").fold(),
    FROM("Remake field hammer", "Enhancements").fold(),
    FROM("Koops' aim", "Enhancements").fold(),
    FROM("Steadier Paper Plane", "Enhancements").fold(),
    FROM("Remake Yoshi rides", "Enhancements").fold(),
    FROM("Remake: First Strike on spiders", "Enhancements").fold(),
    FROM("Guard stances", "Enhancements").fold(),
    FROM("FP cost preview", "Enhancements").fold(),
    FROM("Grey out Special", "Enhancements").fold(),
    FROM("Immunity crossed out", "Enhancements").fold(),
    FROM("Spring Jump cue", "Enhancements").fold(),
    FROM("Remake: menu waits for throws", "Enhancements").fold(),
    FROM("Remake: wait for Star Power", "Enhancements").fold(),
    FROM("Remake: hazards pierce", "Enhancements").fold(),
    FROM("Remake: deep sleep", "Enhancements").fold(),
    FROM("Remake: stagehands", "Enhancements").fold(),
    FROM("Remake: Bob-omb blasts", "Enhancements").fold(),
    FROM("Remake: Buzzies resist blasts", "Enhancements").fold(),
    FROM("Remake: Flower Fuzzies", "Enhancements").fold(),
    FROM("Remake: Bandit loot", "Enhancements").fold(),
    FROM("Remake: Swoopula Swoop", "Enhancements").fold(),
    FROM("Remake: still Chain Chomps", "Enhancements").fold(),
    FROM("Remake: retattle second fights", "Enhancements").fold(),
    FROM("Remake: Doopliss", "Enhancements").fold(),
    FROM("Remake: Doopliss's surprise attack", "Enhancements").fold(),
    FROM("Remake: Glitz Pit conditions", "Enhancements").fold(),
    FROM("Warp pipes in the sewers", "Enhancements").fold(),
    FROM("The remake's shortcut pipes", "Enhancements").fold(),
    FROM("The remake's pipe room", "Enhancements").fold(),
    FROM("Excess Express skips Riverside", "Enhancements").fold(),
    FROM("Chapter shortcuts", "Enhancements").fold(),
    FROM("Keelhaul Key and the Grotto", "Enhancements").fold(),
    FROM("Jump down the Steeple's stairs", "Enhancements").fold(),
    FROM("A shorter hunt for General White", "Enhancements").fold(),
    FROM("New Save and Heart Blocks", "Enhancements").fold(),
    FROM("New ambush battles", "Enhancements").fold(),
    FROM("Charlieton and a Grotto salesman", "Enhancements").fold(),
    FROM("Use healing items when the bag is full", "Enhancements").fold(),
    FROM("Coins up to 9,999", "Enhancements").fold(),
    FROM("Remake: Sleepy Sheep", "Enhancements").fold(),
    FROM("Remake: Power Lift", "Enhancements").fold(),
    FROM("Remake: Sweet Treat", "Enhancements").fold(),
    FROM("Remake: Mystery", "Enhancements").fold(),
    FROM("Remake: lottery prizes", "Enhancements").fold(),
    FROM("Remake: Pit shop", "Enhancements").fold(),
    FROM("Remake: Trouble rewards", "Enhancements").fold(),
    FROM("Remake: boss coins", "Enhancements").fold(),
    FROM("Remake: keep coins when fleeing", "Enhancements").fold(),
    FROM("Shop improvements", "Enhancements").fold(),
    FROM("Hints for coins", "Enhancements").fold(),
    FROM("Level-ups heal every partner", "Enhancements").fold(),
    FROM("Left and Right page through lists", "Enhancements").fold(),
    FROM("Save-file details", "Enhancements").fold(),
    FROM("Retry in Bowser's stages", "Enhancements").fold(),
    FROM("Mail without stopping", "Enhancements").fold(),
    FROM("Prompts over things to check", "Enhancements").fold(),
    NEW_FROM("Place name on every area entry", "Enhancements").lab("place_names"), // (place_names.cpp, GitHub #84; its own Lab)

    // Paper Cut's helpers: less waiting, less walking, less losing
    TAB("Helpers"),
    GROUP("Speed"),
    FROM("Text speed", "Gameplay"),
    FROM("Fly through text", "Gameplay"), // (scene_skip.cpp)
    FROM("Faster text outside battle", "Enhancements"),
    FROM("Faster battles", "Enhancements"),
    FROM("Faster battle menus", "Enhancements"),
    FROM("Run speed", "Gameplay"),
    GROUP("Skip and rewind"),
    FROM("Skip any scene", "Gameplay"),
    FROM("Fast-forward speed", "Gameplay"),
    FROM("Fast-forward stays on", "Gameplay"),
    FROM("Rewind", "Gameplay"),
    FROM("Rewind length", "Gameplay"),
    FROM("Rewind key", "Gameplay"),
    FROM("Skip Peach's and Bowser's interludes", "Enhancements"),
    FROM("Shorter Glitz Pit and train trips", "Enhancements"),
    GROUP("Travel and maps"),
    FROM("Fast travel", "Enhancements"),
    FROM("Travel to", "Enhancements").lab("ftravel_previews"),
    // (places_merge.cpp: Bowser's places, More places, Peach's rooms and the top bunk, settings merge 9)
    NEW_FROM("More Special places", "Enhancements").lab("special_more"),
    FROM("Area map", "Area map"),
    // (the tracker with the maps: Saving and collecting was 11 lines of 8 with it)
    FROM("Star Piece and Shine Sprite tracker", "Enhancements"),
    FROM("On this map", "Enhancements"),
    FROM("Sprint", "Enhancements"),
    FROM("Boost speed", "Enhancements"),
    FROM("Boost key", "Enhancements"),
    GROUP("Saving and collecting"),
    FROM("Save Blocks save at once", "Enhancements"),
    FROM("Storage at every Save Block", "Enhancements"),
    NEW_FROM("Shared storage", "Enhancements").lab("shared_storage"),
    FROM("Mark duplicates when selling", "Enhancements"),
    FROM("Buy Pianta tokens", "Modes"), // (postgame_extra.cpp)
    GROUP("Battle"),
    FROM("Battle pop-ups", "Enhancements"),
    FROM("Battle grades", "Enhancements"),
    FROM("Battle recap", "Enhancements"),
    FROM("Tattle without a turn", "Enhancements"),
    FROM("Level up with the D-pad", "Enhancements"),
    FROM("Retry on Game Over", "Enhancements"),
    FROM("Glitz Pit kindness", "Enhancements"),
    FROM("Pit of 100 Trials extras", "Enhancements"),
    GROUP("Partners and badges"),
    FROM("Partners never at 0 HP", "Enhancements"),
    FROM("Items heal every partner", "Enhancements"),
    FROM("Shared partner HP", "Enhancements"), // (port/look_hp.h)
    NEW_FROM("Legend rank", "Enhancements").lab("legend_rank"), // (legend_rank.cpp)
    NEW_FROM("Badge presets", "Enhancements").lab("badge_presets"), // (badge_presets.cpp: Original, New badges, New and balanced)
    FROM("Badge loadouts", "Enhancements"),
    NEW_FROM("Co-op players' own badges", "Enhancements").lab("coop_badges"), // (gameplus2.cpp)

    // Added content: what the game cut, new scenes, new badges, toys
    TAB("Extras"),
    GROUP("Restored content"),
    FROM("Restore everything", "Enhancements"), // the one switch for them all first (enhancement_presets.cpp)
    FROM("Rogueport's chalk outline", "Enhancements"),
    FROM("The Parlor Boo's bunny ears", "Enhancements"),
    FROM("Japanese screen flashes", "Enhancements"),
    FROM("Japanese bad ending", "Gameplay"),
    FROM("Hooktail fears frogs", "Gameplay"),
    FROM("Japanese recipes", "Gameplay"),
    GROUP("Extra scenes"),
    FROM("Whacka in the Pit", "Modes"),
    FROM("Pit Mover", "Modes"),
    FROM("Second-fight Tattles", "Modes"),
    FROM("Newsletter Trouble", "Modes"),
    // (a restored scene: Restored content was 10 lines of 8 with it)
    FROM("1000 X-Nauts in the prologue", "Enhancements"),
    // (what waits once the story is over, a page of its own: Extra scenes was 11 lines of 8 with them)
    GROUP("After the story"),
    FROM("Boo quiz in Creepy Steeple", "Modes"),
    // (places_merge.cpp: the Moon cannon, Rawk Hawk in the locker room (#90), Dusk rides (#95), merge 9)
    NEW_FROM("After-the-story touches", "Modes").lab("rawk_hawk_locker"),
    FROM("Crane game prizes", "Modes"),
    NEW_FROM("Hide Toadsworth after the ending", "Modes").lab("hide_toadsworth"), // (postgame_extra.cpp, GitHub #85)
    GROUP("New badges and dishes"),
    FROM("Balanced badges", "Enhancements"), // (rules.cpp: first of the rule wishes, as in 0.5.1)
    FROM("Zess T.'s new dishes", "Enhancements"),
    FROM("Paper Cut badge set", "Enhancements"),
    NEW_FROM("Where new badges come from", "Enhancements").lab("badge_sources"), // (battlex.cpp: each source, the set listed)
    NEW_FROM("The badge folder's stall", "Enhancements"), // (badge_presets.cpp: inside Badge presets under Custom, merge 12)
    FROM("Badge maker", "Enhancements"),
    NEW_FROM("Fuse badges", "Enhancements").lab("badge_builder"), // (badge_builder.cpp)
    GROUP("Just for fun"),
    FROM("Big heads", "Modes"),
    FROM("Cool Mode", "Modes"),
    FROM("Moon gravity", "Modes"),
    FROM("Spinning paper", "Modes"),
    FROM("Chaos mode", "Modes"),

    // Playing together (its party games are on the Modes tab)
    TAB("Multiplayer"),
    GROUP("Co-op"),
    ITEM("Co-op (up to 4 players)").lab("online_core"),
    ITEM("Players").lab("online_core"),
    ITEM("Player colours"),
    ITEM("Co-op camera"), // (coop_camera.cpp)
    NEW("Split screen").lab("split_screen"), // (split_screen.cpp)
    GROUP("Brothers and teams"),
    ITEM("Brothers mode"),
    NEW("Bros. Attacks").lab("bros_attacks"), // (brothers.cpp, bros_attacks_pc.c)
    ITEM("Duo moves"),
    ITEM("Team bonus"),
    ITEM("Idle players in the crowd"),
    GROUP("Notes and echoes"),
    ITEM("Co-op pings"),
    ITEM("Paper notes"),
    NEW("Paper echoes").lab("echoes"), // (echoes.cpp: other players' walks as faint silhouettes)
    GROUP("Online"),
    ITEM("Direct connection"), // (online_direct.cpp; a plain setting, as 0.5.1 shipped it)
    NEW("Show my room on this network").lab("lan_find"), // (lan_find.cpp: find games on your network)
    NEW("Show other players' colours").lab("colour_sync"), // (cosmetics.cpp: their Wardrobe colours on the characters they play)
    ITEM("Connection icon"),   // (online_status.cpp)
    ITEM("Online diagnostics"),
    NEW("About online"),       // (online_privacy.cpp: what the relay keeps, docs/ONLINE_RELAY.md's Privacy)
    GROUP("Online rooms"),
    FROM("Online room", "General").lab("online_core"),          // Leave the room from anywhere (online_leave.cpp)

    // The player's other games (the remake, Paper Mario 64, Super Paper Mario) and mods
    TAB("Games and mods"),
    GROUP("Your games"),
    // Super Paper Mario's and the Switch remake's links here too (their own pages once: Plan 1)
    NEW_FROM("Link your games", "Enhancements").lab("your_games"),
    NEW_FROM("Link Super Paper Mario", "Enhancements").lab("spm_link"), // (spm_link.cpp)
    // (the Pixls, one switch for the three Labs: in the field, as partners, in battle; its row is the
    // page's own, your_games.cpp)
    NEW_FROM("Link the remake", "Enhancements").lab("remake_music"), // (music.cpp, remake_music_pc.c)
    NEW_FROM("A Paper Mario save", "Enhancements").lab("pm64_save"), // (pm64_save.cpp: the Star Rod Veteran plaque)
    NEW_FROM("Remake sound effects", "Audio").lab("remake_music"), // (music.cpp, remake_sfx_pc.c: its sound archive's effects)
    // (every link on this page, and the other games' sounds together: each Paper Mario 64 page was 9 lines of 8)
    FROM("Link Paper Mario 64", "Enhancements"),
    NEW_FROM("PM64 sounds", "Audio"), // (pm64_media.cpp: its characters' and everyday actions', settings merge 3)
    GROUP("Paper Mario 64: link and partners"),
    FROM("Everything Paper Mario 64", "Enhancements"), // the one switch (enhancement_presets.cpp)
    // (pm64_link.cpp: how they join, from the start, won from their bosses and around the world in one choice,
    // settings merge 3)
    FROM("Paper Mario 64 partners", "Enhancements").lab("pm64_extras"),
    // (the Start menu has no Cosmetics tab: the Wardrobe holds the colours; this switch lives with its partners)
    NEW_FROM("TTYD look", "Cosmetics").lab("pm64_paper_look"),
    FROM("Paper Mario 64 Star Spirits", "Cosmetics"),
    FROM("Field abilities", "Enhancements"),
    GROUP("Paper Mario 64: bosses and world"),
    // (pm64_media.cpp: where they wait, from Modes' five rows and the "at home in the story" switch, the owner's
    // merge 3; their music and level matching stay on)
    FROM("Paper Mario 64 bosses", "Enhancements").lab("pm64_extras"),
    FROM("Paper Mario 64 bosses: list", "Enhancements"), // (pm64_media.cpp: each boss on its own; the Star Haven corner's board too)
    NEW_FROM("Paper Mario 64 enemies", "Enhancements").lab("pm64_extras"), // (pm64_media.cpp: the modes' and the story's, merge 3)
    NEW_FROM("Enemies in the modes: how many", "Enhancements").lab("pm64_extras"), // (inside its row's panel)
    FROM("Paper Mario 64 badges", "Enhancements"),
    FROM("Tayce T.'s recipes", "Enhancements"), // (pm64_media.cpp)
    FROM("Tattle Log: Paper Mario 64", "Enhancements"),
    NEW_FROM("Tattle Log: Paper Cut", "Enhancements").lab("tattles_plus"), // (tattles_plus.cpp: Paper Cut's own foes; inside the one above)
    GROUP("Mods"),
    NEW_FROM("Use a character pack", "Enhancements").lab("char_packs"), // (char_packs.cpp)
    NEW_FROM("Character packs", "Enhancements").lab("char_packs"),
    FROM("Mods", "Mods"),
    FROM("Texture packs", "Mods"),
    NEW_FROM("Texture pack list", "Mods").lab("texture_packs"), // (texture_packs.cpp: each pack on or off, dumps, live reload)
    NEW_FROM("Watch the textures folder", "Mods").lab("texture_packs"),
    // (texture_streaming.cpp: the memory and Compress for the GPU one choice, inside Texture packs: merge 10)
    NEW_FROM("Texture pack memory", "Mods"),
    FROM("Lua mods", "Mods"),
    NEW_FROM("Lua dev mode", "Mods").lab("lua_dev"),
    NEW_FROM("Watch the Downloads folder", "Mods").lab("mod_browser"), // (mods_pickup.cpp; Mods > Browse is the manager's own tab)
    FROM("Export characters", "Mods"),

    // Speedrun, practice and streaming tools, the file editor and the makers
    TAB("Tools"),
    GROUP("Timer"),
    FROM("Speedrun timer", "Practice"),
    FROM("Load removal", "Practice"),
    FROM("Start with a new file", "Practice"),
    FROM("Splits", "Practice"),
    FROM("Run", "Practice"),
    FROM("LiveSplit", "Practice"),
    FROM("LiveSplit connection", "Practice"),
    GROUP("Practice states"),
    FROM("Save states", "Practice"),
    FROM("Save warps", "Practice"),
    FROM("Warp to a room", "Practice"), // (practice_more.cpp)
    FROM("Jump to chapter", "Practice"), // (practice.cpp)
    FROM("Replays", "Practice"),
    NEW_FROM("Turn replays", "Practice").lab("stylish_replay"), // (turn_replay.cpp)
    FROM("Trick practice", "Practice"),
    NEW_FROM("Named states", "Practice").lab("practice_states"), // (practice_states.cpp)
    NEW_FROM("Simulated lag", "Practice").lab("practice_lag"), // (practice_lag.cpp)
    GROUP("Frames and RNG"),
    FROM("Frame advance keys", "Practice"),
    FROM("Frame advance", "Practice"),
    FROM("Fixed RNG", "Practice"),
    FROM("RNG", "Practice"),
    FROM("Memory watch corner", "Practice"),
    FROM("Memory watch", "Practice"),
    GROUP("Edit the file"),
    FROM("Stats", "Practice"),
    FROM("Items", "Practice"),
    FROM("Badges in battle", "Practice"), // (practice_more.cpp)
    FROM("Party", "Practice"),
    FROM("Story and flags", "Practice"),
    NEW_FROM("Lottery editor", "Practice").lab("lottery_practice"), // (lottery_practice.cpp, GitHub #93)
    GROUP("Editors"),
    FROM("Map editor", "Modes").lab("map_editor"), // (map_editor.cpp)
    NEW_FROM("Your levels", "Modes").lab("levels"), // (levels.cpp: the level editor)
    FROM("Your challenges", "Challenges"),
    FROM("Master Quest sets", "Challenges"),
    FROM("Use my enemies", "Challenges"),
    FROM("Enemy maker", "Challenges"),
    FROM("Photo mode", "General"), // (photo_mode.cpp: its row here starts it; off the Settings home)
    GROUP("Streaming"),
    NEW_FROM("Developer view", "Practice").lab("dev_tools"),
    NEW_FROM("Developer tools", "Practice").lab("dev_tools"),
    NEW_FROM("OBS overlay", "Practice").lab("obs_overlay"),
    NEW_FROM("OBS overlay port", "Practice").lab("obs_overlay"),
    NEW_FROM("OBS overlay for other devices", "Practice").lab("obs_overlay"),
    NEW_FROM("OBS overlay's address", "Practice").lab("obs_overlay"),
    FROM("Chat drives the audience", "Streaming"),
    NEW_FROM("Chat from", "Streaming").lab("chat_platforms"), // (crowd_control.cpp, crowd_chat.h: Twitch, Kick, Rumble, Pomf.tv, Social Stream Ninja, YouTube or several)
    FROM("Cooldown", "Streaming").lab("chat_controls"),
    FROM("Allow the harmful ones", "Streaming").lab("chat_controls"),
    FROM("Chat", "Streaming").lab("chat_controls"),

    // --- This device (the Settings home's right column) ---
    TAB("Display"),
    GROUP("Screen"),
    ITEM("Display mode"),
    ITEM("Window"),
    ITEM("Orientation"),
    ITEM("Keep clear of the notch"),
    ITEM("Show the system bars"),
    // (the window out of sight: General > More holds Tips now, and 8 rows are a page)
    FROM("Pause in the background", "General"),
    GROUP("Frame rate"),
    ITEM("Frame rate"),
    ITEM("VSync"),
    ITEM("Variable refresh rate (G-Sync, FreeSync)"),
    FROM("Battery saver", "Graphics"),
    FROM("Keep game speed when graphics lag", "Graphics"),
    ITEM("Run at 50 Hz (PAL)"),
    GROUP("Picture shape"),
    ITEM("Widescreen"),
    ITEM("Aspect ratio"),
    ITEM("Widescreen HUD at the edges"),
    ITEM("Widest picture"),
    ITEM("Bars where a scene ends"),
    ITEM("Blurred side bars"),
    ITEM("HDR output"),
    ITEM("Second screen"), // (companion.cpp: Off, Menu, Menu with buttons, settings merge 8)
    GROUP("HUD and pop-ups"),
    FROM("HUD size", "Interface"),
    FROM("Menu speed", "Interface"),
    FROM("Overlay corner", "Interface"),
    FROM("Performance overlay", "Interface"),
    FROM("Input display", "Interface"),
    FROM("Theme", "Cosmetics"),
    FROM("Looks and colour picker", "Cosmetics"),

    TAB("Graphics"),
    GROUP("Quality"),
    ITEM("Internal resolution"),
    ITEM("Anti-aliasing (4x MSAA)"),
    ITEM("Supersampling"),
    ITEM("Texture filtering"),
    ITEM("Anisotropic filtering"), // (here, not under the Remaster Lab's heading: they are no Lab's)
    ITEM("Texture detail"),
    GROUP("Remake look and HD"),
    // (hd_textures.cpp: Texture upscaling, HD textures and the Paper Mario 64 sprites' way in one row, Prepare
    // inside it, settings merge 6; the row is every player's, its Smooth and HD the switch's opt-in)
    NEW("HD textures"),
    NEW("Prepare HD textures").lab("hd_textures"),
    // (the remake look in three; remake_look.cpp): its characters, enemies, items and effects, its menus and 2D
    // art, then its rooms over the game's (Experimental; on, it turns the characters on too). Each row's Custom
    // pieces are drawn inside its panel (portSettingsSetInsideOnly): the characters' and menus' always (the level their
    // preset), the rooms' under Custom; Remake rooms stashed in 0.6.0 (labs.h PORT_REMAKE_ROOMS)
    NEW("Remake characters").lab("remake_models"),
    NEW("Characters").lab("remake_models"),
    NEW("Enemies").lab("remake_models"),
    NEW("Items").lab("remake_models"),
    NEW("Effects").lab("remake_models"),
    NEW("Detail").lab("remake_models"),
    NEW("Remake menus").lab("remake_icons"),
    NEW("Menus and windows").lab("remake_icons"),
    NEW("Icons").lab("remake_icons"),
    NEW("HUD").lab("remake_icons"),
    NEW("Battle icons").lab("remake_icons"),
    NEW("Tattle pictures").lab("remake_icons"),
    NEW("Title screen").lab("remake_icons"),
    NEW("Place names").lab("remake_icons"),
    NEW("Remake rooms").lab("remake_maps"),
    NEW("Maps").lab("remake_maps"),
    NEW("Objects").lab("remake_maps"),
    NEW("Lighting").lab("remake_maps"),
    NEW("Shadows").lab("remake_maps"),
    NEW("Cameras").lab("remake_maps"),
    NEW("Vivian's lines as in the remake").lab("remake_vivian"), // (remake_vivian.cpp; GitHub #99)
    GROUP("Remaster and light"),
    ITEM("Bloom"),
    NEW("Remaster").lab("remaster"),
    NEW("High-resolution shadows").lab("remaster"),
    NEW("Ambient occlusion").lab("remaster"),
    NEW("Depth of field").lab("remaster"),
    NEW("Area colours").lab("remaster"),
    NEW("Rim light").lab("remaster"),
    // (rt_lighting.cpp: screen-space, was "Ray-traced lighting"; Remaster's "with soft light", its row under Custom:
    // settings merge 6)
    NEW("Soft shadows and bounce light"),
    GROUP("Paper and 3D"),
    ITEM("Paper shadows"),
    ITEM("Paper physics"),
    ITEM("Smooth paper edges"),
    FROM("Room transitions", "Display"),
    ITEM("Picture filter"),
    ITEM("Stereoscopic 3D"),
    ITEM("3D depth"),
    ITEM("Screen distance"),
    GROUP("Loading and drivers"),
    ITEM("Wait for graphics to load"),
    ITEM("Sharp text"),
    ITEM("Safe graphics"), // (safe_graphics.cpp)
    ITEM("Graphics API"),  // (Android)
#if PORT_GPU_DRIVERS
    NEW("GPU driver").lab("gpu_driver"), // (Android on arm64: gpu_driver.cpp)
#endif

    TAB("Audio"),
    GROUP("Volume"),
    ITEM("Volume"),
    ITEM("Music"),
    ITEM("Sound effects"),
    ITEM("Ambience"),
    ITEM("Talk blips"),
    GROUP("Output"),
    ITEM("Speakers"),
    FROM("Sound from the DualSense", "Controls"),
    ITEM("Mute in the background"),
    ITEM("Output rate"),
    GROUP("Soundtrack"),
    FROM("Jukebox", "Enhancements"),
    FROM("Tracks", "Enhancements"),
    ITEM("Soundtrack"),
    ITEM("Music folder"),
    NEW("Remake music").lab("remake_music"), // (music.cpp: the remake's soundtrack)
    ITEM("Battle music: Rogueport and its underground"),
    ITEM("Battle music: Petal Meadows and Hooktail Castle"),
    ITEM("Battle music: Boggly Woods and the Great Tree"),
    ITEM("Battle music: Glitzville"),
    ITEM("Battle music: Twilight Town and Creepy Steeple"),
    ITEM("Battle music: Keelhaul Key and Pirate's Grotto"),
    ITEM("Battle music: The Excess Express, Riverside and Poshley Heights"),
    ITEM("Battle music: Fahr Outpost, the moon and the X-Naut Fortress"),
    ITEM("Battle music: The Palace of Shadow"),
    ITEM("Battle music: The Pit of 100 Trials"),

    TAB("Controls"),
    GROUP("Controllers"),
    ITEM("Bindings"),
    ITEM("Controls at a glance"),
    ITEM("Controllers"),
    ITEM("Set up a controller"),
    ITEM("Button prompts"),
    NEW("Stick calibration").lab("stick_cal"), // (stick_cal.cpp)
    GROUP("Rumble and light"),
    ITEM("Rumble"),
    ITEM("Rumble strength"),
    ITEM("Controller haptics"),
    ITEM("Controller light"),
    ITEM("The light's colour"),
    // (Controllers was 9 lines of 8 with it)
    ITEM("Controllers in the background"),
    GROUP("Touch layout"),
    ITEM("Move the on-screen controls"),
    ITEM("On-screen controls' opacity"),
    ITEM("On-screen controls' size"),
    ITEM("On-screen D-pad"), // (the touch build's alone, as are the three below: touch_overlay)
    ITEM("GameCube colours"),
    ITEM("Photo mode button"),
    ITEM("Layout button"),
    GROUP("Touch play"),
    ITEM("Auto-run"),
    ITEM("Fixed stick"),
    ITEM("Tap the picture to press A"),
    ITEM("Haptic tap on button press"),
    ITEM("Vibrate without a controller"),
    GROUP("Mouse and more"),
    FROM("Free camera", "Gameplay"),
    FROM("Mouse camera", "Gameplay"),
    FROM("Mouse camera speed", "Gameplay"),
    FROM("Invert mouse camera", "Gameplay"),
    ITEM("One-handed controls"),
    ITEM("Mouse in menus"),
    ITEM("Touchpad scrolls menus"),
    // (the partner shortcuts beside the item wheel: Helpers > Partners and badges was 10 lines of 8 with them)
    FROM("Partner quick-swap", "Enhancements"),
    ITEM("Partner wheel"),
    NEW("Item wheel").lab("item_wheel"), // (item_wheel.cpp)

    TAB("Accessibility"),
    GROUP("Seeing"),
    ITEM("Colour-blind filter"),
    ITEM("Filter strength"),
    FROM("Less screen shake", "Enhancements"),
    FROM("Less flashing", "Enhancements"),
    NEW("Text size"), // (large_text.cpp: Message size and Large text one choice, settings merge 13)
    NEW("Readable text").lab("readable_text"),
    NEW("Shape cues").lab("shape_cues"),
    GROUP("Hearing and reading"),
    ITEM("Captions for sounds"),
    ITEM("Read text aloud"),
    ITEM("Reading speed"),
    ITEM("Message log"),
    GROUP("Action commands"),
    ITEM("Action Command cue"),
    ITEM("Action commands: attacks"),
    ITEM("Action commands: guards"),
    ITEM("Timing assist by command type"),
    ITEM("Action command timing in every battle"),
    GROUP("Mashing and speed"),
    FROM("Hold instead of mashing", "Controls"),
    NEW("Tap instead of holding").lab("tap_hold"),
    ITEM("Game speed"),
    ITEM("Slower only in battle"),
    GROUP("Ways to play"),
    NEW("Battles that play themselves").lab("story_mode"),
    NEW("Turn order").lab("turn_order"), // (battle_order.cpp)
    NEW("One-switch play").lab("one_switch"),
    NEW("Scan speed").lab("one_switch"),

    TAB("Saves"),
    GROUP("Saving"),
    FROM("Autosave", "Gameplay"),
    ITEM("Keep every save file"),
    ITEM("Save before sleep"),
    ITEM("Save files"),
    ITEM("Co-op copies"), // (save_files.cpp: a guest's copies of the host's adventure)
    ITEM("Settings per save file"),
    ITEM("Open the save folder"),
    ITEM("Portable mode"),
    GROUP("Backups and sync"),
    ITEM("Saves"),
    ITEM("Sync saves through a folder"),
    ITEM("Sync saves with iCloud Drive"),
    ITEM("Backups kept"),
    ITEM("Restore a backup"),
    ITEM("Back up everything"),
    GROUP("Move to another device"),
    ITEM("Send saves to another device"),
    ITEM("Receive saves"),
    ITEM("Copy a save to another release"),
    ITEM("A copy for Dolphin or a GameCube"),
    ITEM("Import saves"),
    ITEM("Export saves"),

    TAB("General"),
    GROUP("Language"),
    FROM("Text language", "Language"),
    FROM("Menu language", "Language"),
    FROM("Language packs", "Language"),
    FROM("Game text packs", "Language"),
    NEW_FROM("Second language under the text", "Language").lab("second_text"), // (dual_text.cpp)
    NEW_FROM("Translation", "Language").lab("translations"), // (translations.cpp: the player's own translation patch)
    GROUP("Starting"),
    FROM("Skip the intro", "Gameplay"),
    ITEM("Skip the launcher"),
    ITEM("Quick resume"),
    ITEM("Title menu"),
    ITEM("Pop-up launcher"),
    ITEM("Launcher look"),
    ITEM("Launcher sounds"),
    NEW("Set up again"), // the launcher's Before you play and presets once more (first_run.cpp)
    GROUP("Updates and help"),
    ITEM("Check for updates at start"),
    ITEM("Install updates automatically"),
    ITEM("New version"),
    ITEM("What's new"),
    NEW("Feature notices"), // a feature ready: one line saying where it is (discover.cpp)
    NEW("Things to try"), // features not tried yet, each with Show me (discover.cpp; port/include/port/discover.h)
    ITEM("Report a problem"),
    GROUP("More"),
    ITEM("Setup codes"),
    // (Updates and help was 9 lines of 8 with it)
    ITEM("Tips"), // Show tips again (launcher_onboard.cpp; port/include/port/tips.h)
    ITEM("Back to the launcher").home(2), // from the game (launcher_back.cpp; port/include/port/launcher_back.h)
    ITEM("Take a screenshot"),
    ITEM("Add to Steam"),
    ITEM("Discord status"),
    ITEM("Crash reports"),
    ITEM("Crash notice at start"),
    ITEM("Crash-safe snapshots"), // (soft_crash.cpp)

    // --- Not Settings categories in the Start menu: its Modes tab, the Journal and the Wardrobe. Their rows
    // keep a place here for the full page, the launcher, search and tests. ---
    TAB("Modes"),
    GROUP("Party"),
    ITEM("Versus battle"),
    NEW("Glitz Pit Showdown").lab("versus_sets"), // (versus.cpp: sets, winner stays on, round robin, the record)
    ITEM("Raid boss"),
    ITEM("Quiz party").lab("quiz_show"),
    ITEM("Bingo"),
    ITEM("Tattle cards"),
    NEW("Classic duels"), // (cards.cpp: inside Tattle cards' panel, settings merge 5)
    ITEM("Pit of 100 Trials in co-op"),
    ITEM("Dungeon master"), // (dungeon_master.cpp: its one place, here and on the Start menu's Modes hub)
    GROUP("Battles"),
    ITEM("Boss rush"),
    ITEM("Boss refights"),
    ITEM("Endless Glitz Pit"),
    NEW("Glitz Pit career").lab("glitz_career"), // (glitz_career.cpp: start, continue or leave, the record, the sponsors; its difficulty after it)
    NEW("Glitz Pit career difficulty").lab("glitz_career"),
    ITEM("Battle puzzles"),
    ITEM("Action-command dojo"),
    NEW("Pit of 1000").lab("pit1000"), // (pit1000.cpp: the run's start or continue, the rules, the history; its seed after it)
    NEW("Pit of 1000 seed").lab("pit1000"),
    ITEM("Exhibition matches"),
    GROUP("Runs"),
    NEW_FROM("Race room", "Multiplayer").lab("ghost_races"), // (race_room.cpp: runners each in their own game, the board of their splits)
    ITEM("Leaderboards"),
    NEW("Ghost races").lab("ghost_races"), // (replay.cpp: race a replay's ghost, a leaderboard run's among them)
    NEW("Time trials").lab("ghost_races"), // (courses.cpp: short courses through the game's rooms against a paper ghost)
    NEW("Roguelike").lab("rogue"), // (rogue.cpp: the run's start, the history; its three settings after it)
    NEW("Roguelike difficulty").lab("rogue"),
    NEW("Roguelike floors").lab("rogue"),
    NEW("Roguelike seed").lab("rogue"),
    NEW("Roguelike unlocks").lab("rogue"), // (rogue_meta.cpp: the medals and what they buy; its two settings after it)
    NEW("Roguelike unlocks in runs").lab("rogue"),
    NEW("Roguelike Paper Mario 64 floors").lab("rogue"),
    NEW("Roguelike encore").lab("rogue"),
    NEW("Roguelike: seeds and online").lab("rogue"), // (rogue_online.cpp: seed codes, today's run, versus and race)
    ITEM("The Paper Tower").lab("paper_tower2"), // (postgame.cpp: the playbill climb, tagged Experimental)
    ITEM("Paper Tower seed").lab("paper_tower_seed"),
    GROUP("Story"),
    ITEM("Chapter select").lab("chapters2"), // (chapters_aurora.c: its stamp card, Stage kit and splits)
    ITEM("Trophy room"),
    ITEM("Gold Medal").lab("trophy_extras"), // (postgame_extra.cpp)
    ITEM("Gallery").lab("trophy_extras"),
    NEW("Curtain call and Wrapped").lab("curtain_call"), // (curtain_call.cpp)
    NEW("Player Troubles").lab("troubles"), // (trouble_editor.cpp)
    NEW("Your Troubles").lab("troubles"),
    GROUP("Daily"),
    NEW("Box Office").lab("playbill"), // (playbill.cpp: tickets, ranks, goals, this week's bill and the counter, port/include/port/playbill.h)
    NEW("This week").lab("this_week"), // (this_week.cpp: the raid boss, the daily seed, the puzzle and the daily run in one place)
    ITEM("Daily seed"),
    ITEM("Daily shop specials").lab("daily_specials"),
    ITEM("Daily shop specials: today's").lab("daily_specials"),
    GROUP("Shown"),
    NEW_FROM("Modes in the world", "Enhancements").lab("world_entrances"), // (world_entrances.cpp: on by default; the hosts, world_entrances_aurora.c)
    NEW("Modes shown"),

    TAB("Journal"),
    GROUP("Notes"),
    FROM("Journal", "Enhancements"),
    FROM("Notes", "Enhancements"),
    FROM("Recipe book", "Enhancements"),
    FROM("Glitz Pit roster", "Enhancements"),
    GROUP("Progress"),
    NEW_FROM("Story recap", "Interface").lab("recap"), // (story_recap.cpp: the "Previously on..." switch and the days, merge 8)
    FROM("Achievements", "Achievements"),
    FROM("This file", "Achievements"), // 0.5.0: grouped by category, with icons and progress bars

    TAB("Wardrobe"),
    GROUP("Mario"),
    FROM("Mario's cap and shirt", "Cosmetics"),
    FROM("Mario's overalls", "Cosmetics"),
    FROM("Luigi's cap and shirt", "Cosmetics"),
    FROM("Luigi's overalls", "Cosmetics"),
    FROM("Peach's dress", "Cosmetics"),
    FROM("Peach's crown", "Cosmetics"),
    FROM("Peach's hair", "Cosmetics"),
    FROM("Peach's gloves", "Cosmetics"),
    FROM("Peach's earrings", "Cosmetics"),
    FROM("Peach's shoes", "Cosmetics"),
    FROM("Bowser's shell", "Cosmetics"),
    FROM("Bowser's hair", "Cosmetics"),
    FROM("Bowser's skin", "Cosmetics"),
    FROM("Bowser's horns and spikes", "Cosmetics"),
    FROM("Bowser's bracelets", "Cosmetics"),
    GROUP("Partners"),
    FROM("Goombella's hair", "Cosmetics"),
    FROM("Goombella's helmet", "Cosmetics"),
    FROM("Koops's shell", "Cosmetics"),
    FROM("Koops's hoodie", "Cosmetics"),
    FROM("Flurrie's hair", "Cosmetics"),
    FROM("Flurrie's dress", "Cosmetics"),
    FROM("Flurrie's jewelry", "Cosmetics"),
    FROM("Bobbery's body", "Cosmetics"),
    FROM("Bobbery's fuse", "Cosmetics"),
    FROM("Ms. Mowz's mask", "Cosmetics"),
    FROM("Ms. Mowz's cape", "Cosmetics"),
    FROM("Vivian's body", "Cosmetics"),
    FROM("Vivian's hat", "Cosmetics"),
    FROM("Vivian's hair", "Cosmetics"),
    GROUP("Status bar"),
    FROM("HP banner", "Cosmetics"),
    FROM("FP banner", "Cosmetics"),
    FROM("Star Power banner", "Cosmetics"),
    FROM("Menus", "Cosmetics"),
};

constexpr int kRows = static_cast<int>(sizeof(kLayout) / sizeof(kLayout[0]));

// the row of the setting (tab, label) names, or -1: tab is the one its feature names (the row's FROM, or the
// tab it is listed under)
int find(const char* tab, const char* label) {
  const char* in = nullptr; // the tab listed last
  for (int i = 0; i < kRows; i++) {
    const Row& r = kLayout[i];
    if (r.kind == kTabRow) {
      in = r.text;
    } else if (r.kind != kGroupRow && std::strcmp(r.text, label) == 0 &&
               std::strcmp(r.from != nullptr ? r.from : in, tab) == 0) {
      return i;
    }
  }
  return -1;
}

// The 22 tabs and Enhancements' pages of before the regroup (tests, docs and other code still name them):
// each one's new tab, the one that took most of its rows, and the page of it to open
struct OldTab {
  const char* old;
  const char* tab;
  const char* page;
};
const OldTab kOldTabs[] = {
    {"Gameplay", "Helpers", "Speed"},
    {"Remake", "Adventure", "Remake rules"},
    {"Enhancements", "Helpers", "Speed"},
    {"Field", "Helpers", "Travel and maps"},
    {"Battle", "Helpers", "Battle"},
    {"Characters", "Helpers", "Partners and badges"},
    {"Items and badges", "Extras", "New badges and dishes"},
    {"Story", "Helpers", "Skip and rewind"},
    {"Lists", "Journal", "Notes"},
    {"Restorations", "Extras", "Restored content"},
    {"Your games", "Games and mods", "Your games"},
    {"Paper Mario 64", "Games and mods", "Paper Mario 64: link and partners"},
    {"Interface", "Display", "HUD and pop-ups"},
    {"Language", "General", "Language"},
    {"Challenges", "Adventure", "Challenges"},
    {"Practice", "Tools", "Practice states"},
    {"Cosmetics", "Wardrobe", "Mario"},
    {"Randomizer", "Adventure", "Randomizer"},
    {"Archipelago", "Adventure", "Randomizer"},
    {"Achievements", "Journal", "Progress"},
    {"Mods", "Games and mods", "Mods"},
    {"Streaming", "Tools", "Streaming"},
    {"Area map", "Helpers", "Travel and maps"},
};

// a tab of today's (its own name in the table), or nullptr
const char* tabNamed(const char* name) {
  for (int i = 0; name != nullptr && i < kRows; i++) {
    if (kLayout[i].kind == kTabRow && std::strcmp(kLayout[i].text, name) == 0) {
      return kLayout[i].text;
    }
  }
  return nullptr;
}

const OldTab* oldTab(const char* name) {
  for (const OldTab& o : kOldTabs) {
    if (name != nullptr && std::strcmp(o.old, name) == 0) {
      return &o;
    }
  }
  return nullptr;
}

// the row labelled label, whatever tab its feature names, or -1. With several (none today: the script's check
// names them), the one whose feature names hint, else the one listed under hint or under hint's new tab, else
// the first.
int findLabel(const char* hint, const char* label) {
  if (label == nullptr) {
    return -1;
  }
  if (hint != nullptr) {
    if (const int at = find(hint, label); at >= 0) {
      return at;
    }
  }
  const OldTab* was = oldTab(hint);
  const char* under = was != nullptr ? was->tab : hint;
  const char* in = nullptr;
  int first = -1;
  for (int i = 0; i < kRows; i++) {
    const Row& r = kLayout[i];
    if (r.kind == kTabRow) {
      in = r.text;
    } else if (r.kind != kGroupRow && std::strcmp(r.text, label) == 0) {
      if (under != nullptr && std::strcmp(in, under) == 0) {
        return i;
      }
      if (first < 0) {
        first = i;
      }
    }
  }
  return first;
}

// --- Experimental (port/include/port/labs.h): every feature not yet played end to end, one line each.
// LAB (or EXPERIMENTAL, the same): tagged "Experimental" wherever its rows, modes and pages show.
// FEATURE: the tag dropped (played end to end, its captures and logs reviewed). Graduating is that one
// word; nothing else about the feature changes.
// Whether it needs a switch of its own (kAppear, kOptIn below): one that changes play (flags kPlay or
// kSaves) gets a switch, lab_<id> (the old Labs switch's key, so a player's saved choice carries on),
// off by default, placed just before its first row (or in kHome's group); one that adds a mode, a page
// or its own off-by-default setting just appears. The note is the switch's explanation. Flags: a
// switch that changes play is a rule change as any other (Console-accurate mode turns it off; online,
// the host's set goes).
struct Lab {
  const char* id;
  const char* name;
  const char* note;
  unsigned flags;
  bool lab;
  bool tagOnly = false; // TAG: the tag alone, never a switch, never hidden ($TTYD_LABS doesn't touch it)
};
constexpr unsigned kPlay = PORT_SETTING_CHANGES_PLAY;
constexpr unsigned kSaves = PORT_SETTING_CHANGES_SAVES;
#define LAB(id, name, note, flags) Lab{id, name, note, flags, true}
#define FEATURE(id, name, note, flags) Lab{id, name, note, flags, false}
#define EXPERIMENTAL(id, name, note, flags) LAB(id, name, note, flags)
// TAG: shipped as a plain feature, tagged Experimental until its tests pass; no switch, nothing hidden.
// Graduates as any other: TAG -> FEATURE.
#define TAG(id, name, note, flags) Lab{id, name, note, flags, true, true}

const Lab kLabs[] = {
    // Rawk Hawk in the locker room after chapter 3 (GitHub #90): its own off-by-default setting, so no switch
    LAB("rawk_hawk_locker", "Rawk Hawk in the locker room",
        "After chapter 3, Rawk Hawk hangs about the Glitz Pit's major-league locker room.", 0),
    // places' names (GitHub #84): their own off-by-default settings, so no switch
    FEATURE("place_names", "Place names", "The area's name on every area entry, and the remake's names for places.", 0),
    // modes
    FEATURE("rogue", "Roguelike mode",
        "Seeded runs of Pit floors and chapter areas, a reward picked after each fight; once on: Modes > Runs.",
        kPlay),
    FEATURE("playbill", "Box Office and tickets",
        "Every mode's goals, ranks and this week's bill pay tickets, spent on titles, gifts for a save file and the "
        "modes' extras; once on: Modes > Daily.",
        kSaves),
    FEATURE("this_week", "This week page",
        "The week's raid boss, daily seed, puzzle and daily run on one page; once on: Modes > Daily.", kPlay),
    LAB("ghost_races", "Ghost races and race rooms",
        "Race a replay's ghost with splits (Modes > Runs), or friends in a race room (below once on).", 0),
    LAB("levels", "Level editor", "Build rooms and challenges and share them as codes; once on: Tools > Editors.",
        kPlay),
    LAB("map_editor", "Map editor",
        "Place pipes, blocks, items, NPCs and doors in the room you're in, and save them as a mod; once on: Tools > Editors.",
        0),
    LAB("troubles", "Your own Troubles",
        "Make Trouble Center requests and share them as codes; once on: Modes > Story.", kPlay),
    FEATURE("curtain_call", "Curtain call after the credits",
        "The cast takes a bow after the credits, and Your TTYD Wrapped sums up your file (also in the Journal).", 0),
    FEATURE("cards_stage", "Tattle cards on the stage",
        "Card duels become a card battle on the battle stage: a hand, Star Power, enemies that walk on and fight; "
        "once on: the Westside's card players and Modes > Party.",
        kPlay),
    FEATURE("title_modes", "Modes on the title screen",
        "A Modes button on the title screen: play a mode without loading a save file.", 0),
    // Chapter select's own stamp card, Stage kit and splits (part of Chapter select, no switch of
    // its own and no name of its own): its tag on Chapter select's row; lab_chapters2 in old saves is left as it was
    TAG("chapters2", "Chapter select",
        "A stamp card and best times for each chapter, the Stage kit for fair runs, splits, and its Star Pieces and "
        "Shine Sprites to find again.",
        kPlay),
    FEATURE("pit1000", "Pit of 1000", "An endless Pit down to floor 1000, with rests and bosses on the way; once on: Modes > Battles.",
        kPlay),
    FEATURE("paper_tower2", "The Paper Tower playbill",
        "The Paper Tower as six acts of scenes: hammer banners, springs, trapdoors, spotlights and curtains, rests, "
        "splits and rewards; once on: Modes > Runs.",
        kPlay),
    FEATURE("glitz_career", "Glitz Pit career",
        "Climb the Glitz Pit from 20th place to champion and defend the belt, with fans and sponsors; once on: Modes > Battles.",
        kPlay),
    FEATURE("remix_v2", "Remix",
        "Master Quest and Remix as one mode with presets: new enemy groups in each area, traits, bosses with new "
        "phases, and a card that says what changed; Adventure > Twists.",
        kPlay),
    FEATURE("raid_v2", "Showdown",
        "The weekly raid in three acts with telegraphed attacks, an applause meter, open lobbies online and a real solo; once on: Modes > Party.",
        kPlay),
    LAB("versus_sets", "Allow Showdown",
        "Versus as best-of sets or a night of bouts for 2 to 4 players, with Grubba's cards, the crowd meter and a record; once on: Modes > Party.",
        kPlay),
    LAB("exhibition_medals", "Champions' medals",
        "Exhibition matches with three medals per team (a win, Grubba's condition, Heat) and a champions' "
        "gauntlet; once on: Modes > Battles.",
        kPlay),
    FEATURE("boss_modes2", "Boss modes",
        "Medals for every boss fight, badge kits, rests and twists in the boss rush, refights as practice, and an "
        "endless Glitz Pit with strikes, title matches and fans; once on: Modes > Battles.",
        kPlay),
    LAB("video_export", "Replays as videos", "Save a replay as a video file to share; once on: Tools > Practice states.", 0),
    FEATURE("tattles_plus", "Tattles of Paper Cut's own",
        "Goombella's Tattles of the foes and rooms Paper Cut adds, and their Tattle Log page; once on: Games and mods.",
        0),
    LAB("stylish_replay", "Instant replay of stylish turns",
        "After a turn of Stylish moves or Superguards, watch it again from another angle; saved ones: Tools > Practice states.", 0),
    // Paper Mario 64 (with your own ROM linked)
    FEATURE("pm64_bosses", "Paper Mario 64 bosses in their chapters",
        "Paper Mario 64's bosses can also wait in the chapters they belong to, not only in Rogueport.", kPlay),
    FEATURE("pm64_paper_look", "TTYD look for Paper Mario 64 partners",
        "The Paper Mario 64 partners drawn as Thousand-Year Door paper models; once on: Games and mods.", 0),
    FEATURE("pm64_npcs", "Partners around the world",
        "Paper Mario 64 partners not in your party wait in places that suit them; once on: Games and mods.",
        kPlay),
    FEATURE("pm64_save", "Star Rod Veteran plaque",
        "A Paper Mario 64 save file of your own earns a plaque in Achievements.", 0),
    FEATURE("quiz_show", "Thwomp's Quiz Show",
        "The quiz party as a quiz show hosted by the Thwomp: rounds of picture, music, Tattle and number questions, "
        "a final, and Thwomp's Trial alone; in Modes > Party.",
        0),
    LAB("special_bowser", "Bowser's places in Special places",
        "Bowser's Castle and his three stages on the Journal's map's Special places list; once on: Helpers > Travel and maps.",
        0),
    LAB("special_more", "More places in Special places",
        "Riverside Station and the rooms only the story's scenes show on the Journal's map's Special places list; once on: Helpers > Travel and maps.",
        0),
    LAB("special_peach", "Peach's rooms in Special places",
        "Peach's rooms in the X-Naut Fortress on the Journal's map's Special places list, played as Peach; once on: Helpers > Travel and maps.",
        0),
    LAB("moon_cannon", "The cannon to the Moon after the ending",
        "After the ending, Fahr Outpost's cannon flies Mario to the Moon again; once on: Helpers > Travel and maps.", 0),
    LAB("mario_bunk", "Rest in Mario's top bunk",
        "On a Special places visit, Mario can rest on his house's top bunk as at an inn; once on: Helpers > Travel and maps.",
        0),
    LAB("trophy_shelf", "Trophy shelf",
        "What you've earned stands on a shelf in Mario's house; visit it from the Journal's map (Special places).",
        0),
    FEATURE("world_entrances", "Modes in the world",
        "The modes have places in the game's rooms too: the Glitz Pit's clerk books its fights, the Pit's "
        "attendant its floors, Merlon's school its puzzles; talk to one to start its mode.",
        0),
    LAB("trophy_gallery", "Trophy room gallery",
        "In the trophy room, talk to a cut-out to see it up close with its Tattle and its poses, and read every "
        "plaque on the pedestal's wall; once on: Modes > Story.",
        0),
    // the player's own other games, on one page (your_games.cpp)
    FEATURE("your_games", "Your games",
        "One page to link your own Paper Mario ROM, Super Paper Mario and the remake's folder, with what each one "
        "unlocks; once on: Games and mods > Your games.",
        0),
    // Super Paper Mario (with your own disc's files linked)
    FEATURE("spm_link", "Link your Super Paper Mario",
        "Your own Super Paper Mario (a folder Dolphin extracted, or an RVZ or WIA file) for its music; once on: Games and mods > Your games, and Audio > Soundtrack.",
        0),
    LAB("spm_heroes", "Super Paper Mario's heroes in Play as",
        "Play as Mario, Luigi, Peach, Bowser or Mr. L as your own linked Super Paper Mario has them; once on: Games and mods > Your games.",
        0),
    FEATURE("spm_pixls", "Super Paper Mario's Pixls",
        "A Pixl of your own linked Super Paper Mario floats beside Mario, and Tippi joins in on Tattles; once on: Games and mods > Your games.",
        0),
    FEATURE("spm_pixl_partners", "Super Paper Mario's Pixls in battle",
        "A Pixl of your own linked Super Paper Mario fights in a partner's place, with that partner's moves; once on: Games and mods > Your games.",
        0),
    FEATURE("spm_pixl_party", "Super Paper Mario's Pixls as your partners",
        "Each partner's place is taken by a Pixl of your own linked Super Paper Mario, in the field and in battle, "
        "with the partner's own abilities and moves; once on: Games and mods > Your games.",
        0),
    // the Switch remake (with your own extracted music)
    FEATURE("remake_music", "The remake's soundtrack",
        "Link the music you extracted from your own copy of the remake; once on: Games and mods > Your games, and Audio > Soundtrack.",
        0),
    FEATURE("pm64_integration", "Paper Mario 64 at home in the story",
        "Its partners in their own Thousand-Year Door models, waiting in Star Haven; its bosses fought there as "
        "memories, and its foes only where they fit.",
        kPlay),
    // the story's rules and looks
    FEATURE("stat_caps", "Higher stat caps", "Level-ups can raise HP, FP and BP past the game's own limits.",
        kPlay | kSaves),
    FEATURE("luigi_partner", "Brothers mode: Luigi as a partner",
        "In Brothers mode, Luigi can take the partner's place.", kPlay),
    FEATURE("coop_badges", "Badges for each co-op player", "In co-op, players 2 to 4 each pick badges of their own.",
        kPlay),
    FEATURE("legend_rank", "Legend partner rank", "A fourth partner rank after Ultra, with a new move for each partner.",
        kPlay | kSaves),
    FEATURE("bros_attacks", "Mario & Luigi Bros. Attacks", "In Brothers mode, combo moves for Mario and Luigi from a Bros. entry in battle.",
        kPlay),
    FEATURE("team_attacks", "Duo moves with a job each",
        "Each partner's duo moves get a role: pierce Defense, crack armour, never miss, ground fliers, fire, flip "
        "shells or win Star Power.",
        kPlay),
    FEATURE("badge_builder", "Combining badges", "Combine two badges into one that does both, and split it back.",
        kPlay | kSaves),
    FEATURE("badge_stall", "The badge folder's stall",
        "Badges are folded two into one at the badge folder's stall in Rogueport's plaza; the Start menu says where "
        "each new badge came from.",
        kPlay),
    LAB("goombella", "Goombella as a Play as pick",
        "Goombella can take Mario's place, as Luigi, Peach and Bowser do; once on: Play as.", 0),
    LAB("yoshi_pick", "Yoshi as a Play as pick",
        "Yoshi can take Mario's place, as Luigi, Peach and Bowser do; once on: Play as.", 0),
    LAB("vivian_pick", "Vivian as a Play as pick",
        "Vivian can take Mario's place, as Luigi, Peach and Bowser do; once on: Play as.", 0),
    FEATURE("char_packs", "Your own Play as looks", "Play as looks made by players, from the mods folder.", 0),
    FEATURE("wardrobe_looks", "Saved looks and badge loadouts",
        "Save Wardrobe looks, switch badge loadouts on the Badges page, and hear when a costume unlocks.", 0),
    FEATURE("mr_l", "Mr. L", "Mr. L as a Wardrobe look for Luigi.", 0),
    LAB("inn_chats", "Partner chats at inns",
        "Now and then, while Mario sleeps at an inn, two partners talk about the chapter before morning.", 0),
    // menus and helpers
    FEATURE("menu_search", "Find in item and badge menus",
        "Y, or a tap on its hint, in the item and badge menus finds one by name.", 0),
    FEATURE("item_wheel", "Quick item wheel", "Hold R in the field to pick an item from a wheel.", 0),
    LAB("quests", "Map pins and quests", "Pin places on the Journal's map, and a Quests page in the Journal.", 0),
    FEATURE("recap", "Previously on...",
        "A save loaded after a few days away opens on a short recap of the story; also in the Journal.", 0),
    LAB("shared_storage", "Storage shared by every file", "One item storage for every save file.", kSaves),
    FEATURE("file_backups", "Backups from the file select", "Bring back a file's backup right from the file select.",
        kSaves),
    LAB("second_text", "Two languages at once", "Each message also in a second language, under its window.", 0),
    FEATURE("translations", "Your own translation",
        "A fan translation's patch you supply, applied on this device to your own disc image.", 0),
    LAB("second_screen_controls", "Controller and touch on the second screen",
        "On a dual-screen handheld, Start takes the controller to the second screen's menu, and a tap there picks "
        "any row.",
        0),
    FEATURE("stick_cal", "Stick calibration",
        "Measure a controller's sticks so a full push runs in every direction, with a GameCube controller preset; "
        "once on, Calibrate sticks... is below.",
        0),
    LAB("scrapbook", "Scrapbook",
        "At the story's big moments a picture goes into the Journal's Scrapbook, to look back on or copy to Pictures.",
        0),
    LAB("adventure_numbers", "Adventure in numbers",
        "A card of each chapter's numbers at its end, one for the whole adventure after the credits; also in the Scrapbook.",
        0),
    FEATURE("progress_hub", "Progress in the Journal",
        "Plaques, the Scrapbook, your numbers and this week's challenges in one book: the Journal's Progress entry.",
        0),
    // accessibility
    FEATURE("story_mode", "Battles that play themselves", "For playing for the story: battles can play themselves.",
        kPlay),
    FEATURE("tap_hold", "Taps for held buttons", "A tap starts what you would hold a button for, and a tap ends it.",
        kPlay),
    FEATURE("shape_cues", "Cues by shape", "Cues told apart by their shape as well as their colour.", 0),
    FEATURE("remaster", "Remaster graphics",
        "Sharper shadows, ambient occlusion, depth of field in scenes, each area's colours and a rim light.", 0),
    FEATURE("hd_textures", "HD textures from your disc",
        "Sharper textures made once on this device from your own disc, by an upscaling network or a classic "
        "scaler; once on, its settings are below.",
        0),
#if PORT_GPU_DRIVERS
    // a GPU driver of the player's own (gpu_driver.cpp, GitHub #107): Android on arm64 only, so no switch elsewhere
    LAB("gpu_driver", "Custom GPU driver",
        "Load a GPU driver package you downloaded yourself (such as Turnip) instead of your device's own, on Adreno "
        "GPUs, as emulators do. At your own risk; once on: Graphics > Loading and drivers.",
        0),
#endif
    FEATURE("texture_packs", "Texture pack list",
        "The textures folder's packs one by one, on or off, with their names and pictures; zips; compressed for the "
        "GPU; reloaded as you edit them; and the scene's textures dumped as PNGs (T) to make one; once on: Games and mods > Mods.",
        0),
    // the remake look in three (remake_look.cpp): Remake characters (remake_models) and Remake menus (remake_icons)
    // stay graduated; Remake rooms
    // (remake_maps: the rooms, battle stages, placed objects, lighting, fog, cameras, decals) is Experimental again.
    // No switch of its own (flags 0: its row, off by default, is it). The soundtrack (remake_music) stays graduated.
    FEATURE("remake_icons", "Remake icons",
        "Item and badge icons as the remake draws them, from the folder you extracted from your own copy; once on: Graphics > Remake look and HD.",
        0),
    FEATURE("remake_models", "Remake models",
        "Mario as the remake's paper model, from the folder you extracted from your own copy; once on: Graphics > Remake look and HD.",
        0),
    LAB("remake_maps", "Remake maps",
        "Rooms drawn as the remake builds them, from your own extracted copy; once on: Graphics > Remake look and HD.",
        0),
    FEATURE("readable_text", "Easy-to-read letters",
        "The game's messages and menus, and Paper Cut's pages, in a typeface made to be easy to read.", 0),
    LAB("turn_order", "Turn order in battle", "A list in battle of who acts next, and what the enemies plan.", 0),
    FEATURE("large_text", "Bigger text", "Text up to twice its size, on Paper Cut's pages and in the game's messages.", 0),
    FEATURE("one_switch", "Play with one button", "Play with a single button that picks from a moving highlight.", kPlay),
    LAB("read_aloud", "More read aloud",
        "With Read text aloud set to Messages and menus, battle targets and the names in menus are read aloud too.",
        0),
    LAB("fewer_flashes", "Calmer fades", "With Less flashing on, flashing fades are softened too.", 0),
    // practice and mods
    LAB("dev_tools", "Room developer view",
        "Draws a room's collision, triggers and hitboxes, with noclip; once on: Tools > Streaming.", kPlay),
    LAB("obs_overlay", "Stream overlay for OBS",
        "A web page of your run's splits and stats for a streaming program; once on: Tools > Streaming.", 0),
    LAB("practice_states", "Named practice states",
        "Save states named by trick, in folders, to keep and share; once on: Tools > Practice states.", 0),
    LAB("practice_lag", "Practice with lag",
        "Practise battles with input lag, as on a slow online link; once on: Tools > Practice states.", kPlay),
    LAB("mod_browser", "Mod browser",
        "Mods > Browse lists this game's mods on GameBanana and opens a mod's page in your web browser, where you "
        "download it yourself; a mod that arrives in your Downloads folder is offered for installing.",
        0),
    LAB("lua_dev", "Lua mod live reload", "For mod makers: a Lua mod reloads as soon as its files change; once on: Games and mods > Mods.",
        0),
    // playing together
    LAB("split_screen", "Split-screen co-op", "When co-op players wander apart, the screen splits in two.", 0),
    FEATURE("lan_find", "Rooms on your network", "Find and join rooms on your own network without a code.", 0),
    FEATURE("echoes", "Paper echoes",
        "Faint paper silhouettes of other players passing through the room you're in; once on: Multiplayer > Notes and echoes.", 0),
    LAB("online_own", "Each in their own game online",
        "In a room, each player plays their own adventure instead of the host's together; once on: the host's pick.",
        kPlay),
    LAB("online_watch", "Watching online games",
        "Join a room to watch its players instead of playing; once on: Watch... on the Online page.", 0),
    LAB("online_party", "Party games online",
        "Versus, the raid boss, a boss rush, the quiz, card duels, bingo and a dungeon master in a room; once on: "
        "Party... on the Online page.",
        kPlay),
    LAB("hub", "Hub lobbies", "Meet other players in a shared Rogueport before playing; once on: the Online page.", 0),
    LAB("friends", "Friends and letters",
        "Players you played with are remembered, to invite again or write letters to; once on: the Online page.", 0),
    LAB("chat_platforms", "Chat from other sites",
        "The Streaming tab's chat can come from Kick, Rumble, Pomf.tv, Social Stream Ninja or YouTube too, or several at once; once on: Tools > Streaming.",
        0),
    FEATURE("streamer", "Streamer mode", "Hides room codes and names on screen while you stream; once on: the Online page.",
        0),
    LAB("spectate", "Choose whom to watch",
        "Watching an online game, switch between the players with L and R, a tap or a click.", 0),
    LAB("handoff", "Pass the room", "The host can hand the room to a guest, who hosts on from the host's save.", 0),
    LAB("succession", "The room goes on without its host",
        "When the host leaves or drops in co-op online, a guest hosts on and the others play on with it.", 0),
    LAB("lua_party", "Party modes from Lua mods", "Play Lua mods' party modes online, such as tag and coin rush.",
        kPlay),
    LAB("archipelago", "Archipelago built in",
        "Join an Archipelago room with just the server, slot and password: no mod needed.", kPlay | kSaves),
    // Toadsworth out of the inn after the ending (GitHub #85, #92): its own off-by-default setting, so no switch
    LAB("hide_toadsworth", "Hide Toadsworth after the ending",
        "After the ending, Toadsworth no longer stands in Rogueport's inn.", 0),
    // dusk rides on the Excess Express after chapter 6 (GitHub #95): its own off-by-default setting, so no switch
    LAB("express_dusk", "Dusk rides on the Excess Express",
        "After chapter 6, a ride on the Excess Express starts at dusk, its cars in the evening light.", 0),
    // the Happy Lottery on the Practice tab (GitHub #93): a page section that just appears (kAppear: its switch and
    // its row read as two rows for one feature, "Lottery editor" over "Happy Lottery"; lab_lottery_practice is kept)
    LAB("lottery_practice", "Lottery editor",
        "The lottery's ticket, today's number, the prize days and the clock-change mark, to see and set; once on: Tools > Edit the file.",
        kPlay),
    // Vivian's lines as in the remake (GitHub #99): its own off-by-default setting, so no switch
    LAB("remake_vivian", "Vivian's lines as in the remake",
        "The lines about Vivian as your own remake has them, in the game's language.", 0),
    // shipped untagged but not yet tested through: a tag of its own each,
    // no switch (nothing hides); graduates on its own. The first two have no row: their own screens can draw the
    // tag (portExperimental)
    TAG("results_screen", "Results screen",
        "The screen at the end of every mode: what you did, your best and what you earned.", 0),
    TAG("text_scale", "Text size for Paper Cut's own text",
        "Paper Cut's own pages, tags and boxes follow the text size.", 0),
    TAG("ftravel_previews", "Fast travel map with pictures",
        "The fast travel map shows a small picture of each place.", 0),
    TAG("directors_cut_after", "Director's Cut after the story",
        "The Director's Cut's new rooms and changes after the credits.", 0),
    TAG("online_core", "Online co-op and versus",
        "Hosting, joining and coming back to a room, kept in step with the host.", 0),
    TAG("badge_presets", "Badge presets",
        "One choice for which badges the game has: the original, the new ones, or new and balanced.", 0),
    TAG("badge_sources", "Where new badges come from",
        "Each new badge's source in the world, listed.", 0),
    TAG("colour_sync", "Other players' colours",
        "Online, the other players' Wardrobe colours on the characters they play.", 0),
    TAG("archipelago_tab", "The Archipelago page",
        "The Archipelago page: connect, track and play a multiworld.", 0),
    TAG("outlines", "Outline colours",
        "The colour of each character's paper outline, in the Wardrobe.", 0),
    TAG("pm64_extras", "Paper Mario 64 extras",
        "With your Paper Mario ROM linked: partners won from their bosses, bosses at your level, its enemies in the modes, its bosses' own music.", 0),
    TAG("pm64_story_bosses", "Paper Mario 64 bosses: in the story",
        "Paper Mario 64's bosses wait in Rogueport as the story reaches them.", 0),
    TAG("play_as_060", "Play as: 0.6.0's picks and moves",
        "Play as Luigi, Peach or Bowser with every move of their own.", 0),
    TAG("modesw_versus", "Versus battle on or off",
        "Versus battle's own on/off.", 0),
    TAG("modesw_raid", "Raid boss on or off",
        "Raid boss's own on/off.", 0),
    TAG("modesw_cards", "Tattle cards on or off",
        "Tattle cards' own on/off.", 0),
    TAG("modesw_boss_rush", "Boss rush on or off",
        "Boss rush's own on/off.", 0),
    TAG("modesw_refights", "Boss refights on or off",
        "Boss refights' own on/off.", 0),
    TAG("modesw_endless_pit", "Endless Glitz Pit on or off",
        "Endless Glitz Pit's own on/off.", 0),
    TAG("modesw_chapters", "Chapter select on or off",
        "Chapter select's own on/off.", 0),
    TAG("modesw_trophy_room", "Trophy room on or off",
        "Trophy room's own on/off.", 0),
    TAG("modesw_exhibitions", "Exhibition matches on or off",
        "Exhibition matches' own on/off.", 0),
    TAG("remix_parts", "Remix's badge draft, seed and Master Quest sets",
        "Remix's parts set from the Modes page.", 0),
    TAG("paper_tower_seed", "Paper Tower seed",
        "The Paper Tower's seed, to climb the same tower again.", 0),
    TAG("trophy_extras", "Gold Medal and Gallery",
        "The trophy room's Gold Medal and Gallery.", 0),
    TAG("daily_specials", "Daily shop specials",
        "Today's specials in the shops, a new set each day.", 0),
    TAG("flip_3d", "Flip to 3D",
        "With Tippi out, hold the partner button to see the room from its side, as in Super Paper Mario.", 0),
    TAG("chat_controls", "Chat's cooldown and harmful effects",
        "How often chat can act, and whether its harmful effects are allowed.", 0),
};
constexpr int kLabCount = static_cast<int>(sizeof(kLabs) / sizeof(kLabs[0]));

int labIndex(const char* id) {
  // (the last few names asked, kept by where they are: the same literals are asked for every remake model and map
  // object drawn; checked by their letters too, so another string at the same place is looked up again)
  thread_local const char* sAt[8];
  thread_local int sIndex[8];
  const unsigned slot = static_cast<unsigned>((reinterpret_cast<uintptr_t>(id) >> 3) & 7u);
  if (id != nullptr && sAt[slot] == id && std::strcmp(kLabs[sIndex[slot]].id, id) == 0) {
    return sIndex[slot];
  }
  for (int i = 0; id != nullptr && i < kLabCount; i++) {
    if (std::strcmp(kLabs[i].id, id) == 0) {
      sAt[slot] = id;
      sIndex[slot] = i;
      return i;
    }
  }
  return -1;
}

// still tagged Experimental: a LAB line, unless $TTYD_GRADUATE (a comma list of ids) previews it graduated
// (tests and the graduation lead's captures before the LAB -> FEATURE commit: the tag and, for kOwnRow's, the
// switch go as they will)
bool tagged(int i) {
  if (!kLabs[i].lab) {
    return false;
  }
  static const char* sEnv = std::getenv("TTYD_GRADUATE");
  if (sEnv == nullptr || sEnv[0] == '\0') {
    return true;
  }
  const size_t n = std::strlen(kLabs[i].id);
  for (const char* p = sEnv; (p = std::strstr(p, kLabs[i].id)) != nullptr; p += n) {
    if ((p == sEnv || p[-1] == ',') && (p[n] == '\0' || p[n] == ',')) {
      return false;
    }
  }
  return true;
}

// a listed feature's row (by its .lab id), or -1
int labOfRow(const Row& r) {
  return labIndex(r.labId);
}

// Flagged kPlay or kSaves, yet no switch of its own: it adds a mode or a page, or its own setting (off by
// default) already turns it on
const char* const kAppear[] = {
    "rogue", "this_week", "levels", "troubles", "pit1000", "glitz_career", // modes
    "raid_v2", "boss_modes2", "playbill", "paper_tower2",
    "archipelago", "online_party", "file_backups",                                     // pages and buttons
    "story_mode", "tap_hold", "badge_builder", "luigi_partner", "legend_rank",          // their own setting, off
    "shared_storage", "dev_tools", "pm64_npcs", "echoes", // (their own setting is their one switch, off)
    "bros_attacks", // (its own row has an Off: a switch beside it read as a second "Bros. Attacks" row, J3
                    // 11-19; a player whose old switch was off gets the row's Off once, portLabsCarryOver)
    // settings merge 5 (11-20), a switch with nothing of its own: Y finds in the item and badge menus; duo
    // moves have their jobs whenever the Duo moves row is on; card duels are on the stage, the old duel Classic
    // duels inside Tattle cards (cards.cpp: a player whose switch was off keeps it, once)
    "menu_search", "team_attacks", "cards_stage",
    // settings merge 12: the badge folder's stall, its on/off a row of Badge presets (badge_presets.cpp)
    "badge_stall",
    // settings merge 8: Story recap's Off is its on/off (story_recap.cpp)
    "recap",
    // the rename pass (11-22): a near-copy of its own row (Turn order, Simulated lag), whose row is the switch
    "practice_lag",
    // the polish pass (11-23): the Lottery editor is a page (Tools > Edit the file); its switch beside it read as a
    // second row for the same feature
    "lottery_practice",
};
// Not flagged, yet a switch of its own: it changes how the game plays or looks while it is on (its own
// setting, if any, is on by default, or it comes on its own)
const char* const kOptIn[] = {
    "curtain_call", "inn_chats",  "item_wheel",     "scrapbook",
    "adventure_numbers", "second_screen_controls", "remaster", "hd_textures", "read_aloud",
    "fewer_flashes", "handoff", "succession", "lan_find", "stylish_replay",
#if PORT_GPU_DRIVERS
    "gpu_driver", // (Android on arm64)
#endif
    // (the Pixls' three, spm_pixls, spm_pixl_partners and spm_pixl_party: one "pixls" switch, portLabOn)
};
// A switch's home when it has no row of its own to stand before (or one in a panel of its own): the tab and
// the page it goes last on (nullptr: the end of the tab). The last five are drawn inside the panel of the
// row they serve (features/mode_panels.cpp's kInside), on that row's page.
struct Home {
  const char* id;
  const char* tab;
  const char* group;
};
const Home kHome[] = {
    {"inn_chats", "Extras", "Just for fun"},
    {"scrapbook", "Journal", "Progress"},
    {"adventure_numbers", "Journal", "Progress"},
    {"read_aloud", "Accessibility", "Hearing and reading"},
    {"fewer_flashes", "Accessibility", "Seeing"},
    {"online_own", "Multiplayer", "Online rooms"},
    {"handoff", "Multiplayer", "Online rooms"},
    {"succession", "Multiplayer", "Online rooms"},
    {"lua_party", "Multiplayer", "Online rooms"},
    {"stylish_replay", "Tools", "Practice states"},     // (in Replays)
    {"exhibition_medals", "Modes", "Battles"},          // (in Exhibition matches)
    {"second_screen_controls", "Display", "Picture shape"}, // (in Second screen)
    {"express_dusk", "Extras", "After the story"},      // (in After-the-story touches)
};

// One switch per feature (Plan 1): a switch with a row of its own after it that does what
// the switch did. Once the feature is a FEATURE, the switch goes and the row is the one switch. Its keys: the
// rows whose default is on, set to off (0) once for a player whose switch was off, so nobody's game changes
// at graduation (portLabsCarryOver); a row off by default needs nothing. Not here, so they keep their switch:
// recap and stylish_replay (the row is a slider or a page, no "off") and second_screen_controls (Start's hand-over has no row); Remix and Curtain call (the
// switch is the mode's own on/off).
struct OwnRow {
  const char* id;
  const char* keys[2];
};
const OwnRow kOwnRow[] = {
    {"item_wheel", {"item_wheel"}},          // Item wheel (on by default)
    {"versus_sets", {}},                     // Glitz Pit Showdown (a mode's page)
    {"pm64_bosses", {"pm64_boss_places"}},   // Paper Mario 64 boss places (Both by default; 0: Rogueport)
    {"stat_caps", {}},                       // Stat caps (Original by default)
    {"coop_badges", {}},                     // Co-op players' own badges (off by default)
    {"bros_attacks", {"bros_attacks"}},      // Bros. Attacks (Through the story by default; 0: Off)
    {"one_switch", {}},                      // One-switch play (off by default)
    {"practice_lag", {}},                    // Simulated lag (none by default)
    {"remaster", {}},                        // Remaster (Off by default)
    {"hd_textures", {}},                     // HD textures (its rows were only hidden: no gate)
    {"turn_order", {}},                      // Turn order (off by default)
    {"lan_find", {}},                        // Show my room on this network (off by default)
    {"pm64_npcs", {}},                       // Partners around the world (no switch already)
    // Paper Mario 64 at home in the story (settings merge 3): its switch goes; Star Haven is a value of Paper Mario
    // 64 bosses and Bowser's places one of Paper Mario 64 enemies. Off before: those two off once
    {"pm64_integration", {"pm64_haven_bosses", "pm64_foes_fit"}},
    {"echoes", {}},                          // Paper echoes (no switch already)
};

const OwnRow* ownRow(const char* id) {
  for (const OwnRow& o : kOwnRow) {
    if (std::strcmp(o.id, id) == 0) {
      return &o;
    }
  }
  return nullptr;
}

bool listed(const char* const* list, size_t n, const char* id) {
  for (size_t k = 0; k < n; k++) {
    if (std::strcmp(list[k], id) == 0) {
      return true;
    }
  }
  return false;
}

// the feature has a switch of its own (lab_<id>)
bool optIn(int i) {
  const char* id = kLabs[i].id;
  if (!tagged(i) && ownRow(id) != nullptr) {
    return false; // (graduated: its own row is its switch)
  }
  if (listed(kOptIn, std::size(kOptIn), id)) {
    return true;
  }
  return (kLabs[i].flags & (kPlay | kSaves)) != 0 && !listed(kAppear, std::size(kAppear), id);
}

// the last row of a tab's page (nullptr: of the tab), or -1 when there is none
int homeEnd(const char* tab, const char* group) {
  int in = -1, last = -1;
  bool inGroup = group == nullptr;
  for (int i = 0; i < kRows; i++) {
    const Row& r = kLayout[i];
    if (r.kind == kTabRow) {
      if (in >= 0) {
        break; // (past its end)
      }
      in = std::strcmp(r.text, tab) == 0 ? i : -1;
    } else if (in < 0) {
      continue;
    } else if (r.kind == kGroupRow) {
      inGroup = group == nullptr || std::strcmp(r.text, group) == 0;
    } else if (inGroup) {
      last = i;
    }
  }
  return last >= 0 || group == nullptr ? last : homeEnd(tab, nullptr);
}

// A switch's place (optIn): just before the feature's first row, or last in its kHome group (General's
// More when neither is listed). Returns that row; *before: the switch goes before it, else after it.
int switchAt(int lab, bool* before) {
  const char* id = kLabs[lab].id;
  *before = false;
  for (const Home& h : kHome) {
    const int end = std::strcmp(h.id, id) == 0 ? homeEnd(h.tab, h.group) : -1;
    if (end >= 0) {
      return end;
    }
  }
  for (int i = 0; i < kRows; i++) {
    if (kLayout[i].labId != nullptr && std::strcmp(kLayout[i].labId, id) == 0) {
      *before = true;
      return i;
    }
  }
  return homeEnd("General", "More");
}

// --- Every mode's own on/off (port/include/port/labs.h's PortModeInfo): its switch's row in Modes > Show or hide
// modes, "Show <label>" (listed above), and the rows elsewhere it hides while off (by label: the Modes tab's, the Race
// room's). inUse: settings that, while not 0, keep the rows shown even off (Remix's parts: the rules a save plays
// by can always be turned back off). lab: the switch is that Lab's own (lab_<lab>), not mode_on_<id>.
struct Mode {
  const char* id;
  const char* label; // the mode's name: its switch's row is "Show <label>" (Modes > Show or hide modes)
  const char* lab;   // its feature's Lab (the Experimental tag), or nullptr
  bool labSwitch;    // the switch is the Lab's (lab_<lab>)
  const char* rows[12];
  const char* inUse[6];
};
const Mode kModes[] = {
    {"versus", "Versus battle", nullptr, false, {"Versus battle", "Glitz Pit Showdown", "Allow Showdown", "Versus"}, {}},
    {"raid", "Raid boss", nullptr, false, {"Raid boss"}, {}},
    {"quiz", "Quiz party", "quiz_show", false, {"Quiz party"}, {}},
    {"bingo", "Bingo", nullptr, false, {"Bingo"}, {}},
    {"cards", "Tattle cards", nullptr, false, {"Tattle cards"}, {}},
    {"pit_coop", "Pit of 100 Trials in co-op", nullptr, false, {"Pit of 100 Trials in co-op"}, {}},
    {"dungeon_master", "Dungeon master", nullptr, false, {"Dungeon master"}, {}},
    {"boss_rush", "Boss rush", nullptr, false, {"Boss rush"}, {}},
    {"refights", "Boss refights", nullptr, false, {"Boss refights"}, {}},
    {"endless_pit", "Endless Glitz Pit", nullptr, false, {"Endless Glitz Pit"}, {}},
    {"career", "Glitz Pit career", "glitz_career", false, {"Glitz Pit career", "Glitz Pit career difficulty"}, {}},
    {"puzzles", "Battle puzzles", nullptr, false, {"Battle puzzles"}, {}},
    {"dojo", "Action-command dojo", nullptr, false, {"Action-command dojo"}, {}},
    {"leaderboards", "Leaderboards", nullptr, false, {"Leaderboards"}, {}},
    {"ghost_races", "Ghost races", "ghost_races", false, {"Ghost races", "Race room"}, {}},
    {"time_trials", "Time trials", "ghost_races", false, {"Time trials"}, {}},
    {"rogue", "Roguelike", "rogue", false,
     {"Roguelike", "Roguelike difficulty", "Roguelike floors", "Roguelike seed", "Roguelike unlocks",
      "Roguelike unlocks in runs", "Roguelike Paper Mario 64 floors", "Roguelike encore", "Roguelike: seeds and online"},
     {}},
    {"pit1000", "Pit of 1000", "pit1000", false, {"Pit of 1000", "Pit of 1000 seed"}, {}},
    {"chapters", "Chapter select", nullptr, false, {"Chapter select"}, {}},
    {"paper_tower", "The Paper Tower", "paper_tower2", false, {"The Paper Tower", "Paper Tower seed"}, {}},
    {"trophy_room", "Trophy room", nullptr, false, {"Trophy room"}, {}},
    {"exhibitions", "Exhibition matches", nullptr, false, {"Exhibition matches"}, {}},
    {"curtain_call", "Curtain call", "curtain_call", true, {"Curtain call and Wrapped"}, {}},
    {"troubles", "Your Troubles", "troubles", false, {"Your Troubles", "Player Troubles"}, {}},
    {"box_office", "Box Office", "playbill", false, {"Box Office"}, {}},
    {"this_week", "This week", "this_week", false, {"This week"}, {}},
    {"daily_seed", "Daily seed", nullptr, false, {"Daily seed"}, {}},
    {"remix", "Remix", "remix_v2", true,
     {"Remix", "Remix: fights", "Remix: area traits", "Remix: bosses", "Remix: tell me what changed",
      "Remix seed", "Master Quest set"},
     {"remix2_fights", "remix2_traits", "remix2_bosses", "master_quest"}}, // (Badge draft: a twist of its own)
    {"map_editor", "Map editor", "map_editor", false, {"Map editor"}, {}},
    {"levels", "Your levels", "levels", false, {"Your levels"}, {}},
};
constexpr int kModeCount = static_cast<int>(sizeof(kModes) / sizeof(kModes[0]));
const char* (*sModeRunning)(void) = nullptr; // (portModeSetRunning)

int modeIndex(const char* id) {
  for (int i = 0; id != nullptr && i < kModeCount; i++) {
    if (std::strcmp(kModes[i].id, id) == 0) {
      return i;
    }
  }
  return -1;
}

// the mode whose rows include label (not its own switch's row), or -1
int modeOfRow(const char* label) {
  for (int i = 0; label != nullptr && i < kModeCount; i++) {
    for (const char* r : kModes[i].rows) {
      if (r != nullptr && std::strcmp(r, label) == 0) {
        return i;
      }
    }
  }
  return -1;
}

// its rows stay though its switch is off: it runs now (one of its rows is the running mode's), or a setting it
// keeps in a save's rules is on
bool modeKept(int m) {
  const char* running = sModeRunning != nullptr ? sModeRunning() : nullptr;
  for (const char* r : kModes[m].rows) {
    if (r != nullptr && running != nullptr && std::strcmp(r, running) == 0) {
      return true;
    }
  }
  if (kModes[m].labSwitch && kModes[m].lab != nullptr && !portLabOn(kModes[m].lab)) {
    return false; // (its Lab off: none of it plays, so none of it shows, a save's old switch on or not: Remix's rows with
                  // master_quest=1, cov_remix_v2_lab_off_keys)
  }
  for (const char* key : kModes[m].inUse) {
    int v = 0;
    if (key != nullptr && portSettingsExtraRaw(key, &v) && v != 0) {
      return true;
    }
  }
  return false;
}

bool modeSwitchOn(int m) {
  const Mode& mo = kModes[m];
  if (mo.labSwitch) {
    return portLabOn(mo.lab) != 0;
  }
  static int* sOn[kModeCount];
  if (sOn[m] == nullptr) {
    sOn[m] = portSettingsDeclare((std::string("mode_on_") + mo.id).c_str(), 1, 0, 1);
  }
  return *sOn[m] != 0;
}

// a row's order on its page: each listed row 4 apart, room for a switch before or after it
int orderOf(int at, int nudge) {
  return at * 4 + 2 + nudge;
}

// the tab and the page (group) the row at is under
void sectionOf(int at, PortSettingsPlaceInfo* out) {
  out->group = nullptr;
  for (int i = at; i >= 0; i--) {
    if (kLayout[i].kind == kTabRow) {
      out->tab = kLayout[i].text;
      break;
    }
    if (kLayout[i].kind == kGroupRow && out->group == nullptr) {
      out->group = kLayout[i].text;
    }
  }
}

// the listed row at: everything portSettingsPlace says of it
void placeAt(int at, PortSettingsPlaceInfo* out) {
  sectionOf(at, out);
  out->order = orderOf(at, 0);
  out->isNew = kLayout[at].kind == kNewRow;
  out->folded = kLayout[at].folded ? 1 : 0;
  out->home = kLayout[at].homeRow;
  const int lab = labOfRow(kLayout[at]);
  if (lab >= 0) {
    out->lab = kLabs[lab].id; // (hidden while its switch, if it has one, is off: portLabOn)
    out->experimental = tagged(lab) ? 1 : 0;
  }
  // a mode's row (not its switch's own, Modes > Shown): hidden while the mode is off (portSettingsPlaceHidden)
  const bool modeSwitchRow = out->group != nullptr && std::strcmp(out->tab, "Modes") == 0 &&
                             std::strcmp(out->group, "Shown") == 0;
  if (const int m = modeSwitchRow ? -1 : modeOfRow(kLayout[at].text); m >= 0) {
    out->mode = kModes[m].id;
  }
}

} // namespace

extern "C" int portSettingsPlace(const char* tab, const char* label, PortSettingsPlaceInfo* out) {
  // (one not listed: last on General > More, whatever tab its feature named: the old tabs are gone, and a
  // feature's own new tab would be a fourteenth)
  out->tab = "General";
  out->group = "More";
  out->order = 1 << 20;
  out->isNew = 0;
  out->lab = nullptr;
  out->experimental = 0;
  out->mode = nullptr;
  out->folded = 0;
  out->home = 0;
  // a feature's own switch (settings_ui.cpp adds it to PORT_EXPERIMENTAL_TAB): with its rows
  if (tab != nullptr && label != nullptr && std::strcmp(tab, PORT_EXPERIMENTAL_TAB) == 0) {
    for (int i = 0; i < kLabCount; i++) {
      if (std::strcmp(kLabs[i].name, label) == 0) {
        if (const int listedAt = find(tab, label); listedAt >= 0) {
          // (listed where it goes)
          sectionOf(listedAt, out);
          out->order = orderOf(listedAt, 0);
          out->isNew = 1;
          out->experimental = tagged(i) ? 1 : 0;
          return 1;
        }
        bool before = false;
        const int at = switchAt(i, &before);
        if (at < 0) {
          return 0;
        }
        sectionOf(at, out);
        out->order = orderOf(at, before ? -1 : 1);
        out->isNew = 1;
        out->experimental = tagged(i) ? 1 : 0;
        return 1;
      }
    }
  }
  const int at = tab != nullptr && label != nullptr ? find(tab, label) : -1;
  if (at < 0) {
    return 0;
  }
  placeAt(at, out);
  return 1;
}

extern "C" int portSettingsPlaceByLabel(const char* fromTab, const char* label, PortSettingsPlaceInfo* out) {
  // a feature's own switch is a row named after the feature, placed with its rows (portSettingsPlace's first half)
  for (int i = 0; label != nullptr && i < kLabCount; i++) {
    if (std::strcmp(kLabs[i].name, label) == 0 && findLabel(fromTab, label) < 0) {
      return portSettingsPlace(PORT_EXPERIMENTAL_TAB, label, out);
    }
  }
  const int at = findLabel(fromTab, label);
  if (at < 0) {
    portSettingsPlace(nullptr, nullptr, out); // (out: General > More, last)
    return 0;
  }
  portSettingsPlace(nullptr, nullptr, out);
  placeAt(at, out);
  return 1;
}

extern "C" const char* portSettingsTabAlias(const char* oldTabOrPage) {
  if (const char* now = tabNamed(oldTabOrPage)) {
    return now; // (a tab of today's: itself)
  }
  const OldTab* was = oldTab(oldTabOrPage);
  return was != nullptr ? was->tab : nullptr;
}

extern "C" const char* portSettingsTabAliasPage(const char* oldTabOrPage) {
  if (tabNamed(oldTabOrPage) != nullptr) {
    return nullptr; // (a tab of today's: its first page)
  }
  const OldTab* was = oldTab(oldTabOrPage);
  return was != nullptr ? was->page : nullptr;
}

extern "C" int portSettingsTabPages(const char* tab, const char** pages, int max) {
  int n = 0;
  bool in = false;
  for (int i = 0; tab != nullptr && i < kRows; i++) {
    const Row& r = kLayout[i];
    if (r.kind == kTabRow) {
      if (in) {
        break;
      }
      in = std::strcmp(r.text, tab) == 0;
    } else if (in && r.kind == kGroupRow) {
      if (n < max) {
        pages[n] = r.text;
      }
      n++;
    }
  }
  return n < max ? n : max;
}

extern "C" int portSettingsTabKind(const char* tab) {
  int at = 0;
  for (int i = 0; tab != nullptr && i < kRows; i++) {
    if (kLayout[i].kind == kTabRow) {
      if (std::strcmp(kLayout[i].text, tab) == 0) {
        return at < kGameTabs ? 1 : at < kSettingsTabs ? 2 : 0;
      }
      at++;
    }
  }
  return 0;
}

extern "C" int portSettingsPlaceHidden(const PortSettingsPlaceInfo* p) {
  if (p->folded) {
    return 1; // (folded into another row: its key an alias)
  }
  const int m = modeIndex(p->mode);
  const bool off = (p->lab != nullptr && !portLabOn(p->lab)) || (m >= 0 && !modeSwitchOn(m));
  // (a mode switched off still shows while it runs or a save plays by its rules: never stranded)
  return off && !(m >= 0 && modeKept(m)) ? 1 : 0;
}

extern "C" int portModeCount(void) {
  return kModeCount;
}

extern "C" const PortModeInfo* portModeAt(int i) {
  struct Info {
    PortModeInfo info;
    std::string key;
  };
  static Info* sInfo = [] {
    Info* v = new Info[kModeCount];
    for (int k = 0; k < kModeCount; k++) {
      const Mode& mo = kModes[k];
      v[k].key = mo.labSwitch ? std::string("lab_") + mo.lab : std::string("mode_on_") + mo.id;
      v[k].info = PortModeInfo{mo.id, mo.label, v[k].key.c_str(), mo.lab, mo.labSwitch ? 0 : 1};
    }
    return v;
  }();
  return i >= 0 && i < kModeCount ? &sInfo[i].info : nullptr;
}

extern "C" int portModeOn(const char* id) {
  const int m = modeIndex(id);
  return m < 0 || modeSwitchOn(m) ? 1 : 0;
}

extern "C" void portModeSetRunning(const char* (*running)(void)) {
  sModeRunning = running;
}

namespace {
// $TTYD_LABS: "all", "none" or a comma list of the ids on (tests, previews); "all,-id,-id": all but those.
// 1 or 0 when it is set (its say for the run), -1 when not.
int envLabs(const char* id) {
  static const char* sEnv = std::getenv("TTYD_LABS");
  if (sEnv == nullptr || sEnv[0] == '\0') {
    return -1;
  }
  const size_t n = std::strlen(id);
  const bool all = std::strncmp(sEnv, "all", 3) == 0 && (sEnv[3] == '\0' || sEnv[3] == ',');
  for (const char* p = sEnv; (p = std::strstr(p, id)) != nullptr; p += n) {
    if (p[n] != '\0' && p[n] != ',') {
      continue;
    }
    if (p > sEnv && p[-1] == '-' && (p - 1 == sEnv || p[-2] == ',')) {
      return 0; // (left out of "all")
    }
    if (p == sEnv || p[-1] == ',') {
      return 1;
    }
  }
  return all ? 1 : 0;
}

// $TTYD_LABS for a graduated feature (no Experimental tag): only what the list says of it by name counts ("id" on,
// "-id" off) and "none" (a Lab's off row: nothing but the game); otherwise -1, its own setting decides, as on a
// player's machine. (A list naming only the Labs under test hid every graduated feature it left out, so a
// TTYD_LABS=luigi_partner row's pages had no Bros. Attacks: not the page a player sees.)
int envLabsGraduated(const char* id) {
  static const char* sEnv = std::getenv("TTYD_LABS");
  if (sEnv == nullptr || sEnv[0] == '\0') {
    return -1;
  }
  if (std::strcmp(sEnv, "none") == 0) {
    return 0;
  }
  const size_t n = std::strlen(id);
  for (const char* p = sEnv; (p = std::strstr(p, id)) != nullptr; p += n) {
    if (p[n] != '\0' && p[n] != ',') {
      continue;
    }
    if (p > sEnv && p[-1] == '-' && (p - 1 == sEnv || p[-2] == ',')) {
      return 0;
    }
    if (p == sEnv || p[-1] == ',') {
      return 1;
    }
  }
  return -1;
}
} // namespace

// The Pixls: one switch, "pixls", for the three that were Labs of their own (spm_pixls in the field,
// spm_pixl_partners in battle, spm_pixl_party as the partners), so a player can't have a part of them on
static const char* const kPixlLabs[] = {"spm_pixls", "spm_pixl_partners", "spm_pixl_party"};
static bool pixlLab(const char* id) {
  for (const char* p : kPixlLabs) {
    if (id != nullptr && std::strcmp(id, p) == 0) {
      return true;
    }
  }
  return false;
}
static int* pixlsSwitch() {
  static int* sOn = portSettingsDeclare("pixls", 1, 0, 1); // (on by default: pixls.cpp)
  return sOn;
}

extern "C" int portLabStashed(const char* id) {
#if !PORT_REMAKE_ROOMS
  if (id != nullptr && std::strcmp(id, "remake_maps") == 0) {
    return 1; // (Remake rooms, out of 0.6.0: labs.h)
  }
#endif
#if PORT_NEW_PLAY_AS_PICKS
  (void)id;
  return 0;
#else
  static const char* const kStashed[] = {"goombella", "yoshi_pick", "vivian_pick", "spm_heroes"};
  for (const char* s : kStashed) {
    if (id != nullptr && std::strcmp(id, s) == 0) {
      return 1;
    }
  }
  return 0;
#endif
}

extern "C" int portLabOn(const char* id) {
  if (portLabStashed(id)) {
    return 0; // (port/include/port/labs.h: off for everyone, $TTYD_LABS and settings.txt too)
  }
  const int i = labIndex(id);
  if (i < 0) {
    return 1; // (not listed at all)
  }
  if (kLabs[i].tagOnly) {
    return 1; // (a tag alone: never hidden)
  }
  // Still each Experimental feature's whole say for the run, a switch or not (the old Labs tests keep working);
  // a graduated one only when the list names it (envLabsGraduated)
  if (const int env = tagged(i) ? envLabs(id) : envLabsGraduated(id); env >= 0) {
    return env;
  }
  if (pixlLab(id)) {
    return *pixlsSwitch() != 0; // (the Pixls' one switch: portLabsCarryOver)
  }
  if (!optIn(i)) {
    // it just appears; $TTYD_SET_lab_<id>=0 (a test of it off, from the Labs days) still hides it
    // (read once per Lab: asked for every remake model and map object drawn, a string made and the environment
    // walked each time)
    static std::atomic<signed char> sShown[kLabCount]; // 0 not read yet, 1 shown, -1 hidden
    signed char shown = sShown[i].load(std::memory_order_relaxed);
    if (shown == 0) {
      const std::string set = std::string("TTYD_SET_") + portLabAt(i)->key;
      const char* v = std::getenv(set.c_str());
      shown = v == nullptr || v[0] == '\0' || std::atoi(v) != 0 ? 1 : -1;
      sShown[i].store(shown, std::memory_order_relaxed);
    }
    return shown > 0 ? 1 : 0;
  }
  // its own switch: lab_<id>, the old Labs switch's key (a player's saved choice, and $TTYD_SET_lab_<id>, carry on)
  static int* sOn[kLabCount];
  if (sOn[i] == nullptr) {
    sOn[i] = portSettingsDeclare(portLabAt(i)->key, 0, 0, 1);
  }
  return *sOn[i] != 0;
}

extern "C" int portLabOnAtStart(const char* id, const char* userPath) {
  if (portLabStashed(id)) {
    return 0;
  }
  const int i = labIndex(id);
  const char* env = std::getenv("TTYD_LABS");
  if (i < 0 || !optIn(i) || (env != nullptr && env[0] != '\0')) {
    return portLabOn(id); // (not listed, no switch of its own, or $TTYD_LABS says)
  }
  const std::string set = std::string("TTYD_SET_") + portLabAt(i)->key;
  if (const char* v = std::getenv(set.c_str()); v != nullptr && v[0] != '\0') {
    return std::atoi(v) != 0;
  }
  return userPath != nullptr && portSettingsPeek(userPath, portLabAt(i)->key, 0) != 0;
}

// Defaults changed by the defaults table: a settings.txt from before (one found at start,
// not looked at for this before) that never set the row keeps the old default, once; a player who chose a value
// keeps it, and a new player (no file) gets the new default. Autosave: Off -> "At a room change, every 5 minutes"
// (port/include/port/resume.h). (Captions for sounds stays off, the first run asks; Settings per save file stays on.)
static void defaultsCarryOver(void) {
  if (portSettingsUpgradeOnce("defaults_060", portSettingsFileFound()) && !portSettingsExtraWasSet("autosave")) {
    portSettingsExtraSet("autosave", "0"); // ($TTYD_SET_autosave still wins for the run: settings_extra.c)
    std::printf("[settings] autosave: Off kept, once, for a settings file from before its default changed\n");
    std::fflush(stdout);
  }
}

// The Pixls' one switch: a settings.txt from before (mark pixls_060) with any of the three old switches on turns it
// on, once; $TTYD_SET_spm_pixls, _spm_pixl_partners and _spm_pixl_party (or their lab_ keys) stand for it this run
static void pixlsCarryOver(void) {
  int* on = pixlsSwitch();
  if (portSettingsUpgradeOnce("pixls_060", portSettingsFileFound()) && !portSettingsExtraWasSet("pixls")) {
    int v = 0;
    for (const char* id : kPixlLabs) {
      const std::string key = std::string("lab_") + id;
      int was = 0;
      v = v || (portSettingsExtraWasSet(key.c_str()) && portSettingsExtraRaw(key.c_str(), &was) && was != 0);
    }
    if (v) {
      portSettingsExtraSet("pixls", "1");
      std::printf("[settings] pixls: on, once, from the three Pixl switches before them\n");
      std::fflush(stdout);
    }
  }
  if (portSettingsRunOverride("pixls") == nullptr && on != nullptr) {
    int found = 0, anyOn = 0;
    for (const char* id : kPixlLabs) {
      for (const std::string& name : {std::string("TTYD_SET_") + id, std::string("TTYD_SET_lab_") + id}) {
        const char* v = std::getenv(name.c_str());
        if (v != nullptr && v[0] != '\0') {
          found = 1;
          anyOn = anyOn || std::atoi(v) != 0;
        }
      }
    }
    if (found) {
      portSettingsExtraHoldRun("pixls", anyOn); // (any of them on: on)
    }
  }
}

extern "C" void portLabsCarryOver(void) {
  defaultsCarryOver();
  pixlsCarryOver();
  // a saved Play as pick that is stashed (labs.h: 4 Goombella, 5 Yoshi, 6 Vivian) is Mario, in the file too
  static const char* const kPickLab[] = {nullptr, nullptr, nullptr, nullptr, "goombella", "yoshi_pick", "vivian_pick"};
  portGameplusDeclare(); // (playable_luigi declared, settings.txt's value taken: headless reads the file before)
  if (int* pick = portSettingsFind("playable_luigi");
      pick != nullptr && *pick >= 4 && *pick <= 6 && portLabStashed(kPickLab[*pick])) {
    std::printf("[labs] Play as: a saved pick of %s is stashed in this build: Mario\n", kPickLab[*pick]);
    std::fflush(stdout);
    *pick = 0;
  }
  // (a new install: no settings.txt, so no old switch was ever off; its rows keep their defaults. Read as a
  // switch left off, every new player got Bros. Attacks Off and the PM64 bosses in Rogueport only)
  const bool fresh = portSettingsFileFound() == 0;
  // (a file with no lab_ line at all is a release without Labs (0.5.1 and older): no switch of its was off, so its
  // features take their 0.6.0 defaults, as for a new player. Only a playtest build's file, which had Labs, carries
  // its switches' answers. A "_one" mark is this carry-over's own, not the playtest's)
  bool hadLabs = false;
  for (int k = 0, v = 0; const char* key = portSettingsExtraAt(k, &v); k++) {
    const size_t n = std::strlen(key);
    if (std::strncmp(key, "lab_", 4) == 0 && !(n > 4 && std::strcmp(key + n - 4, "_one") == 0) &&
        portSettingsExtraWasSet(key)) {
      hadLabs = true;
      break;
    }
  }
  for (const OwnRow& o : kOwnRow) {
    const int i = labIndex(o.id);
    if (i < 0 || optIn(i) || o.keys[0] == nullptr) {
      continue; // (its switch is still there; or no row on by default to carry)
    }
    const std::string key = std::string("lab_") + o.id;
    int* done = portSettingsDeclare((key + "_one").c_str(), 0, 0, 1);
    if (*done != 0) {
      continue;
    }
    *done = 1;
    if (fresh) {
      continue;
    }
    // was the switch on? As portLabOn had it: $TTYD_LABS, then $TTYD_SET_lab_<id>, then settings.txt's line
    int was = envLabs(o.id);
    if (was < 0) {
      const char* over = portSettingsRunOverride(key.c_str());
      if (!hadLabs && (over == nullptr || over[0] == ' ')) {
        continue; // (a file from a release without Labs: its switch was never off)
      }
      int saved = 0;
      was = over != nullptr && over[0] != '\0' ? std::atoi(over) != 0
                                               : portSettingsExtraRaw(key.c_str(), &saved) && saved != 0;
    }
    if (was) {
      continue;
    }
    for (const char* k : o.keys) {
      if (k != nullptr) {
        portSettingsExtraSet(k, "0");
        std::printf("[labs] %s: its switch is gone, and was off: %s off, once\n", o.id, k);
      }
    }
    std::fflush(stdout);
  }
}

extern "C" int portExperimental(const char* id) {
  const int i = labIndex(id);
  return i >= 0 && tagged(i) ? 1 : 0;
}

extern "C" int portLabCount(void) {
  return kLabCount;
}

extern "C" const PortLabInfo* portLabAt(int i) {
  struct Info {
    PortLabInfo info;
    std::string key, keywords;
  };
  static Info* sInfo = [] {
    Info* v = new Info[kLabCount];
    for (int k = 0; k < kLabCount; k++) {
      v[k].key = std::string("lab_") + kLabs[k].id;
      v[k].keywords = std::string("labs experimental ") + kLabs[k].name;
      for (const Row& r : kLayout) {
        if (r.labId != nullptr && std::strcmp(r.labId, kLabs[k].id) == 0) {
          v[k].keywords += std::string(" ") + r.text;
        }
      }
      v[k].info = PortLabInfo{kLabs[k].id, kLabs[k].name, kLabs[k].note, kLabs[k].flags, tagged(k) ? 1 : 0,
                              v[k].key.c_str(), v[k].keywords.c_str(), optIn(k) ? 1 : 0};
    }
    return v;
  }();
  return i >= 0 && i < kLabCount ? &sInfo[i].info : nullptr;
}

extern "C" int portSettingsTabOrder(const char** tabs, int max) {
  int n = 0;
  for (int i = 0; i < kRows; i++) {
    const Row& r = kLayout[i];
    if (r.kind == kTabRow && n < max) {
      tabs[n++] = r.text;
    }
  }
  return n;
}

// (no tab is under another since the regroup: a tab's pages are its GROUPs, portSettingsTabPages)
extern "C" const char* portSettingsTabParent(const char* tab) {
  (void)tab;
  return nullptr;
}
