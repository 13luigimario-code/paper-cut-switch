# Your games

**Experimental.** Settings > Games and mods > Your games brings together every other game you can link to Paper
Cut: your **Paper Mario** ROM, your **Super Paper Mario** and the folder you extracted from your own copy of the
**Switch remake**. Each has a card that shows:

- whether it's linked, and what was found (the release, the number of music tracks, the folders);
- what it unlocks, each with its state now (on, off, or what it still needs), and a button to turn it on or off;
- the buttons to pick it, the same pickers as on each game's own page;
- the places Paper Cut looks by itself, and anything ready to link there;
- help when what you picked can't be used.

Each game is read on this device only. Nothing from it is uploaded or shared, and nothing is ever decrypted (Paper
Mario 64 keeps a cache made from your ROM in your user folder; the others are read where they are). Paper Cut ships
nothing from these games and never downloads anything from them.

The page works with a controller, the keyboard, the mouse and touch. In the game, the Start menu's Settings tab has
the same under Games and mods > Your games, in the game's own windows.

## Paper Mario 64

Pick your own Paper Mario ROM (`.z64`, `.n64` or `.v64`; US, Japan, Europe or iQue). Paper Cut checks it and keeps
what it needs in a cache in your user folder; the ROM itself isn't kept. A ROM in Paper Cut's user folder, its
`pm64` folder or your Downloads folder is listed with a **Link** button, so you don't need the file picker.

It unlocks the Paper Mario partners, its music, its enemies and bosses in the story, Rowf's badges, Tayce T.'s
recipes, its sounds, the Star Spirits and Paper Mario's own Spin Dash spin. **Turn them all on** turns on the whole set at once.

More: [ROM_LINK.md](ROM_LINK.md).

## Super Paper Mario

Pick either:

- **a folder** Dolphin extracted from your own disc (it has `files` and `sys` in it), or
- **an RVZ or WIA file** of your own disc.

An RVZ or WIA file in Paper Cut's user folder or your Downloads folder, or a folder there named `spm_disc`, is
listed with a **Link** button.

It unlocks its music, its heroes in Play as, a Pixl that follows Mario, a Pixl in battle, and the Pixls in the
partners' places (each Pixl then uses that partner's field abilities and moves).

### "That's a plain disc image"

A plain `.iso` or `.wbfs` can't be used: its game data is encrypted, and Paper Cut never decrypts. Convert it once
with Dolphin, which keeps the data in a form Paper Cut can read:

1. In Dolphin's game list, right-click Super Paper Mario and choose **Convert File...**
2. Set **Format** to **RVZ** and press **Convert**.
3. In Your games, press **Choose an RVZ or WIA file...** and pick the `.rvz` file.

If Paper Cut finds a plain Super Paper Mario image where it looks, the card says so and shows these steps.

## The Switch remake

Pick the folder you extracted from **your own copy** of the 2024 Switch remake, extracted by you. The right folder
has `sound`, `ui`, `character` and `map` in it. This page gives no steps for dumping or extracting a game.

It unlocks:

| Feature | What it reads from the folder |
| --- | --- |
| Remake music | the music files under `sound` |
| Remake models | `character/pera` |
| Remake icons | `ui/icon` (made by itself) |
| Remake menus and windows | `ui/cmn` (made by itself) |

Settings > Graphics has the remake look in two rows, each on once the folder is linked:

- **Remake characters**: the remake's characters, enemies, items and effects in the game's own rooms. Off, Auto,
  On, On, lighter (smaller textures, less bloom) or Custom. A switch for each of the four, and the detail, is
  always shown under it: the level sets them all, and changing one yourself makes it Custom.
- **Remake menus**: the remake's menus, windows, icons, status bar, battle icons, Tattle pictures, title screen and
  place names. Off, On or Custom, with a switch for each piece shown the same way.

**Auto** picks On or On, lighter for your device from its graphics card, memory and processor, then measures the first
room: if it runs clearly under 60 frames a second it steps down once and says so once. The row shows what Auto chose, for example "Auto (lighter)". Pick a level yourself to keep it.

The 2D art is made by itself on your device, from the folder and your own GameCube disc, as soon as the folder is
linked: in the launcher, or in the background while you play. The game shows its own art until it is ready, then
switches in place; a small line in the corner says how far it is. Nothing needs pressing.

When the folder isn't the right one, the card says what it found:

- **This is the game's program folder (exefs)**: pick the `romfs` folder beside it.
- **This looks like the game's update folder**: it has only some of the game's files; pick the folder extracted from
  the full game.
- **This is a folder inside the remake's files**: pick the folder above it.
- **No sound folder found**: there's no music in it.
- **Not found here: ...**: the folders it lacks.
- **Packed game files**: Paper Cut never opens NSP, XCI or NCA files; pick the folder already extracted.

With no folder picked, a folder named `remake_music` in Paper Cut's user folder is used when it's there.

More: [REMAKE_MUSIC.md](REMAKE_MUSIC.md), [REMAKE_ICONS.md](REMAKE_ICONS.md).

## Phones and tablets

- **Android:** the folder pickers are Android's own; Paper Cut keeps read access to the folder you pick, and only
  that folder. In a picked folder only the files are checked, so the card's folder help is shorter there, and the
  remake's models and maps need a folder Paper Cut can read directly.
- **iPhone and iPad:** the document picker; Paper Cut keeps access to the folder you pick for the next launch.

## The old pages

Each game's own row still works (Games and mods > Your games > **Link Paper Mario 64**, **Link Super Paper Mario**
and **Link the remake**), with a button that opens Your games.
