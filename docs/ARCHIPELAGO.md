# Archipelago, built in

[Archipelago](https://archipelago.gg) is a multiworld randomizer: several games, each with its items shuffled across all of them. Paper Cut joins an Archipelago room as a Paper Mario: The Thousand-Year Door player by itself: no disc patching, no Dolphin, no separate client program and no code mod to build. Type the room's address, your slot and its password, connect, and play.

This page covers how that works and what it shares with the existing TTYD Archipelago setup. Using the TTYD AP mod as a code mod (the older way, still supported) is in [MODDING.md](MODDING.md#archipelago).

## Playing

1. Someone generates a multiworld that includes a TTYD slot, with the [TTYD apworld](https://github.com/jamesbrq/ArchipelagoTTYD) installed in their Archipelago, and hosts it (on archipelago.gg or their own server).
2. In Paper Cut: Settings > Adventure > Randomizer > **Archipelago** (on the settings page, or the same page in the Start menu's Settings tab, also on the second screen), then **Server** (for example `archipelago.gg:38281`), **Slot** (your name in the multiworld) and **Password** if the room has one. On a controller, the Start menu page types them on the game's on-screen keyboard; the mouse, touch and a keyboard work there too.
3. **Connect**, then start or load a file.

No seed file is needed: the client asks the server what every one of your locations holds (`LocationScouts`) and writes those items where the game gives them, as a patched disc would have them. Picking up another player's item sends it to them; items others find for you arrive in the field, one at a time, each with a notice ("Received Super Boots from Luigi."). When the connection drops, the client connects again by itself (after 5, 10, 20, then every 60 seconds) and catches up; a wrong slot or password stops it until you connect again.

**DeathLink** (optional): when one player falls, everyone does. *As the slot says* follows the room's options; *On* and *Off* override them. A Game Over sends a death; a death from someone else ends Mario's run through the game's own Game Over as soon as he's free in the field (not in a battle, a map change, or while Peach or Bowser is played: once those are over). While one of Paper Cut's modes runs (a roguelike run, a challenge), its losses are its own: none is sent, and one that comes in waits until it's over.

**The goal** is reported to the server when it's reached: the Shadow Queen beaten, the Crystal Stars collected (as many as the slot asks), Bonetail beaten, or Zess T.'s recipes cooked (as many as the slot asks, as the Journal's recipe log counts them).

**Another world's item** lies in the field, and stands on a shop's shelf, as an *AP item* (a ring of six coloured coins made from the game's own coin, by a recipe from your disc): its name says whose it is and what ("Luigi's Hammer"), and its help line names that player's game.

**The tracker and the server's commands**: connected, the Archipelago panel also lists each region's checks (found and still to find; A, a tap or a click lists them), the hints about your slot, **Ask for a hint** (type an item's name: `!hint`), **Get an item** (`!getitem`, when the room allows it), **Release** (`!release`, A twice) and the server's messages.

The settings are kept in `archipelago.json` in the user folder (`server`, `slot`, `password`, `deathlink`: -1 as the slot says, 0 off, 1 on), and `archipelago_uuid.txt` keeps the id the server knows this player by.

## What's interoperable

Paper Cut plays the room's TTYD game as the apworld defines it, so a Paper Cut player and a Dolphin player with the AP mod can be in the same multiworld, and a seed generated for one can be played by the other.

| | |
|---|---|
| Game name | `Paper Mario: The Thousand-Year Door` (the apworld's) |
| Item ids | the apworld's (`77772000` and up), each with the game item it stands for (its `rom_id`) |
| Location ids | the apworld's (`78780000` and up), each with where the game gives its item and the flag that marks it found |
| Slot data | read: `goal`, `goal_stars`, `goal_recipes_range`, `remote_items`, `death_link`, `shop_purchase_limit`, `westside`, `palace_skip`, `disable_intermissions`, `enemy_randomizer`, `enemy_formations`, `boss_randomizer`; the rest is kept for the mod |
| Protocol | Archipelago's network protocol: `Connect` with `items_handling` 0b111 (every item, this world's own and the starting inventory included), `slot_data`, a lasting `uuid`, the `AP` and `DeathLink` tags; `LocationScouts`, `LocationChecks`, `StatusUpdate` (goal), `Bounce` (DeathLink), `ConnectUpdate`, `Set` (the room Mario is in, for trackers), `Say` (`!hint`, `!getitem`, `!release`); `PrintJSON` hints and `RoomUpdate` (hint points) read |
| Trackers | the room Mario is in is written to the server's data storage (`ttyd_room_<team>_<slot>`) |

The ids, names and places come from the apworld's published tables (`items.json`, `locations.json`, `Data.py`'s flag table), translated to the PC build by [`tools/port/gen_ttyd_ap.py`](../tools/port/gen_ttyd_ap.py) into `port/archipelago/ttyd_ap_data.h`.

### What the built-in game side does

- **Items received**: each one given through the game's own pouch (`pouchGetItem`), with the apworld's own ids handled as it defines them: the partners (they join the party), 10 coins, the Progressive Boots and Hammer (Super, then Ultra), a Crystal Star with its Star Power and a bar of Star Power. An item there's no room for waits until there is. The save keeps how many have been given, so loading an older save gives what it hadn't had yet.
- **Locations found**: from the game's own flags where it has one for the place (about 340 of the apworld's locations, plus the tattles); the rest, which only the AP mod flags, by the pickup's own source: the field item it was (its saved flag, or the script word that made it), the shop shelf it was bought from, or the script word the event giving it read. Two places in one area that give the same item (Hooktail's Castle's Castle Keys, a Whacka's bumps) are two checks: the one picked up is the one checked. An item whose source isn't known is taken by its kind only when no other unchecked place in the area gives it. This world's own items found that way aren't given twice when the server sends them back.
- **Another world's item** in the game is nothing in the pouch: its finder sees whose it was ("Found Luigi's Hammer for Luigi."), and before that, its name and owner in the field and on a shelf.
- **The game options** (the apworld's own definitions, `Options.py`), played without the mod:
  - *Open West Side*: Zess T. stands aside from the start, as once her lens is delivered;
  - *Palace Skip*: the Thousand-Year Door opens onto the throne room's antechamber (Peach's scene, then Grodus), the first time (through chapter 8's title card) and after;
  - *Disable Intermissions*: Peach's and Bowser's intermissions are skipped every time, with the story and flags they'd have left (the same skip as Helpers > Skip and rewind > **Skip Peach's and Bowser's interludes**);
  - *Starting HP, FP, BP, level and coins*: given once, to a file still at level 1 (a seed file's options; a server's slot data doesn't carry them);
  - *Enemy Randomizer*, *Enemy Formations*, *Boss Randomizer* and their stat scaling: a seed file's own lineups (`enemies.bin`, `bosses.bin`), or, with the server's seed, drawn here with the apworld's own rules from the slot's options, the same every time for that seed and slot. Each fight's new enemies come from wherever the game has them (the Pit's fights first); one that can't be had keeps the fight's own;
  - *Goal: recipes*: counted from the Journal's recipe log.

### Chapters in any order

The apworld's logic opens the chapters in any order: a chapter is reachable once its way in is (the Blimp Ticket for Glitzville, the Old Letter, Yoshi and the Tube Curse for Keelhaul Key...), whichever chapters are done. The game's own story opens them one after another, so the built-in client plays the room's seed as an open world, as Paper Cut's own randomizer does ([RANDOMIZER.md](RANDOMIZER.md#paper-cuts-open-world-chapters-1-to-8-no-mod)): a file started while connected (or connected to before its prologue is over) keeps each chapter's story on its own, and each chapter's way in asks what the apworld asks:

- **Rogueport** stays where the prologue leaves it: its scenes after a chapter (Don Pianta's Blimp Ticket, Podley's Old Letter, the wedding ring and the Train Ticket, the troubles the board posts later) don't play. Their places are checked when Mario is in their rooms and the apworld's own rule for them holds, and the server gives what they hold, as any item.
- **The west side**: the Contact Lens in hand is Zess T.'s, and she stands aside (as with *Open West Side*).
- **Hooktail's Castle**: the Sun and Moon Stones in hand show their sockets in the field before the castle.
- **The Great Tree**: Flurrie's gust opens it whenever she's in the party.
- **Keelhaul Key**: Flavio sails once Mario holds the Old Letter; the sewers' blue pipe lands Mario on the island as the ship would. **Pirate's Grotto**: with Bobbery in the party and the Skull Gem in hand, the island's story is at Skull Rock.
- **Riverside Station**: Zip Toad's catch goes on without a Briefcase Mario doesn't have.
- **The moon**: General White is awake when Mayor Dour asks for him, and the Goldbob Guide in hand is Goldbob's go-ahead for the cannon.
- **The Thousand-Year Door** opens with the slot's palace stars, any of them (with *Palace Skip*, its goal stars), chapter 7 done or not.
- A scene that this skips past (Flurrie joining, Bobbery's rescue, Goldbob's guide) has its place checked the same way, once the story is past it.

None of Paper Cut's own placements, partner items or one-way trip checks apply to such a file: the server's seed is the world. [`tools/port/ap_open_check.py`](../tools/port/ap_open_check.py) checks the two against each other: it runs the apworld's region connections (`Regions.py`, `StateLogic.py`) for every option that changes the world's shape (*Blue Pipe Warp*, *Open West Side*, *Palace Skip*, the goal, the palace's and the goal's stars, *Star Shuffle*), finds every smallest set of items each connection opens with, and fails if the game's ways in (Paper Cut's open world's, `port/archipelago/pc_world.h`, as an Archipelago file changes them) don't lead there with that set. The Pit of 100 Trials' way in is taken from the apworld, not modelled from the game.

A file started before connecting, past its prologue, keeps the game's own story.

### What still needs the TTYD AP mod

The mod also changes the game itself, and those changes aren't all part of the built-in game side:

- the rest of the seed's options (faster travel, the in-game tracker on the map, tattle and cooking rules, badge and partner costs, mirror mode, music);
- inside a chapter, the apworld counts some places by items where the game plays a scene first (Keelhaul Key's Skull Gem asks for Bobbery's rescue, which asks for the Chuckola Cola), and the one-way trips (Flavio's ship, the train's first ride, the cannon) have no way back until their chapter's scene, which the apworld doesn't model;
- the places the apworld puts in the mod's own tables (92 of 721), and any place whose word in the game isn't the game's own item id there (one the mod's code reads otherwise): those are left as the disc has them, and their items come from the server instead, as remote items do.

Items lying in the room Mario is in when the server's seed first arrives are the disc's until he comes back (connect at the title, then load your file).

With the mod installed (a code mod named TTYDAP), the client hands the game side to it, as before.

## How it's built

| Part | Where |
|---|---|
| The protocol client: connect, room info, data package, items, checks, scouts, goal, DeathLink, data storage | `port/archipelago/ap_client.cpp` |
| WebSocket: WinHTTP on Windows; a socket with Mbed TLS for `wss://` everywhere else (`$TTYD_AP_SOCKET=mbedtls` uses it on Windows too) | `port/archipelago/websocket.cpp`, `ap_tls_socket.cpp` |
| The session: the server's seed, placing items, checks, the goal, reconnecting | `port/archipelago/ttyd_ap.cpp` |
| The built-in game side: giving items, notices, DeathLink | `port/archipelago/ap_native.cpp`, `port/src/common/ap_native_game_pc.c` |
| The Start menu page: the settings, the tracker, hints and the server's commands | `port/settings/features/archipelago_page.cpp` |
| Where an item comes from (the pickup's source), another world's item shown, the seed's game rules | `port/src/common/ap_native_game_pc.c` (`port/include/port/ap_native.h`) |
| The enemy and boss randomizers | `port/archipelago/ap_enemies.cpp`, `port/src/common/ap_enemies_pc.c`, the table `port/archipelago/ttyd_ap_enemies.h` ([`tools/port/gen_ttyd_ap_enemies.py`](../tools/port/gen_ttyd_ap_enemies.py)) |
| The AP item's icon | `port/assets/luigi/art/recipes/archipelago.recipe` |

The TLS link stays on TLS 1.2: online play's relay link may be doing TLS on its own thread at the same time, and Mbed TLS's newer key handling isn't built for two threads. Certificates are checked against the same roots online play ships.

A connection with no seed file chosen takes the server's seed. A seed file (`.apttyd`) still works as before: its placements and options are applied at start, and the server is used for items and checks.

## Licences, and how this was written

- The **TTYD apworld** ([jamesbrq/ArchipelagoTTYD](https://github.com/jamesbrq/ArchipelagoTTYD)) is MIT-licensed. Its item and location ids, names and places are facts its tables publish; Paper Cut reads them to interoperate.
- The **TTYD AP mod** ([jamesbrq/TTYDAP](https://github.com/jamesbrq/TTYDAP)) is GPL-3.0. None of its code or data is in Paper Cut; the built-in game side was written from Archipelago's public protocol documentation, the apworld's tables and the decomp.
- **Archipelago** itself is MIT-licensed; only its protocol documentation was used.

## Testing

[`tools/port/ap_standin_server.py`](../tools/port/ap_standin_server.py) is a small stand-in Archipelago server (Python's standard library): one room, one TTYD slot and another player whose finds it receives, with the items, locations and scout answers given on its command line. It logs every command the client sends. The scenario `ap_client_standin` (`tools/port/testpass.py run ap_client_standin`) starts it, connects with no seed file and no mod, and checks the connection, the server's seed, two items received and one location sent. The stand-in also answers `!hint`, `!getitem` and `!release`, and sends a DeathLink on its own (`--deathlink-after`, or `--deathlink-on-tag` as soon as the client turns DeathLink on). More scenarios: `ap_source_castle_key` (two places in one area giving the same item: the one picked up is checked), `ap_remote_item_shown` (another world's item named in the field), `ap_deathlink_in` (a DeathLink through the game's Game Over, not sent back), `ap_commands_standin` (the hint, `!getitem` and `!release`), `ap_enemies_standin` (a fight's lineup from the enemy randomizer) and `ap_page_crawl` (the Start menu page). The group `ap_open` (written by `tools/port/ap_open_check.py --scenarios`) plays chapters in any order: each chapter's way in with exactly the apworld's smallest set of items for it from the stand-in server, other chapters done first and out of order (`ap_open_way_ch1` to `ch8`); a seed whose goal is three Crystal Stars of chapters 5, 2 and 6, reported and opening the Thousand-Year Door (`ap_open_seed_goal`); each option (`ap_open_option_westside`, `_lens`, `_palace_skip`, `_intermissions`); and each way the game is changed for (`ap_open_hooktail_stones`, `ap_open_keelhaul_pipe`, `ap_open_grotto_skull_gem`, `ap_open_moon_goldbob`, `ap_open_scene_place`).

| Variable | Effect |
|---|---|
| `TTYD_AP_SERVER` | the server for this run (with no seed file: the server's seed) |
| `TTYD_AP_SLOT` | the slot for this run, with no seed file |
| `TTYD_AP_SOCKET` | `mbedtls`: the Mbed TLS socket on Windows too |
| `TTYD_AP_SAY` | once connected, these server commands (`;` between them), as the Start menu page's rows send them |
