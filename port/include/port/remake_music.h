#ifndef PORT_REMAKE_MUSIC_H
#define PORT_REMAKE_MUSIC_H

/* The remake's soundtrack (docs/REMAKE_MUSIC.md): Settings > Audio > Soundtrack "The remake's"
 * ("remake_music" 1; 2: the remake's in about half the areas, the game's in the rest) plays music the player
 * already extracted from their own copy of the remake, read from the folder they picked (Link the Switch remake;
 * port/src/common/remake_music_pc.c). Nothing is decrypted, downloaded or shipped: the files are only read where
 * they are, and only Switch Opus (port/include/port/nx_opus.h), BFSTM, BWAV and BARS (port/include/port/nx_audio.h)
 * files are. Packed game files (NSP, XCI, NCA) are never opened: the check only says they aren't what it reads.
 *
 * Each file is matched to the game's tracks (BGM_STG1_NOK1, ...): by remake_tracks.txt in the user folder (a line
 * "BGM_STG1_NOK1 = <file name> [loop start] [loop end]", in samples at 48 kHz; "BGM_X@hei,tik = ..." for some
 * areas only; written there the first time with every track's name and what was found), else by the remake's
 * track titles (port/include/port/remake_tracks.h: the chapter battle themes by area), else by its name. A track
 * loops at the file's own loop, else remake_tracks.txt's, else a .txtp file of the same name beside it
 * ("#I start end"), else whole. Your music (the music folder) still wins over it, as with Paper Mario 64's. Only
 * the player hears it. */

#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What the folder check found (portRemakeMusicCheck) */
enum {
    PORT_REMAKE_NO_FOLDER,  /* none picked */
    PORT_REMAKE_UNREADABLE, /* the folder isn't there, or can't be read (its access lost) */
    PORT_REMAKE_NO_MUSIC,   /* no music files in it (.lopus, .opus, .bfstm, .bwav, .bars) */
    PORT_REMAKE_NOT_MUSIC,  /* files with those names, none of them music this reads */
    PORT_REMAKE_NO_MATCH,   /* music, but none matched to one of the game's tracks */
    PORT_REMAKE_OK,
    PORT_REMAKE_PACKED,     /* no music, only packed game files (NSP, XCI, NCA: never opened) */
    PORT_REMAKE_UNSUPPORTED /* the remake's game files of a release this doesn't read yet (port/remake_elf.h's
                               rtRemakeVersion): none of the folder is read */
};
typedef struct PortRemakeCheck {
    int state;
    int files;    /* music files found (each sound of a BARS archive one) */
    int playable; /* of them, ones this plays */
    int matched;  /* the game's tracks that have one (somewhere) */
    int tracks;   /* the game's tracks, all told (matched is out of these, not out of the files) */
    int packed;   /* packed game files seen and left unopened */
} PortRemakeCheck;

/* The folder picked ("" none): its path (a content:// tree on Android), as it is shown */
const char* portRemakeMusicFolder(void);
/* 1: a path kept from before (a 2D set's ready.txt: the folder it was made from) is the folder picked now, `now`:
 * the same, or the same place under this launch's app container (iOS moves /var/mobile/Containers/Data/
 * Application/<id>/ on each app update, /private/var/... and /var/... alike), so an update doesn't make the sets
 * again */
int portRemakeSameFolder(const char* before, const char* now);
/* A folder picked (the settings page's picker; NULL or "" forgets it): kept in remake_music_folder.txt in the
 * user folder, then looked at again. */
void portRemakeMusicSetFolder(const char* path);
/* The folder looked at again (files added since); the check's state */
int portRemakeMusicRescan(void);
void portRemakeMusicCheck(PortRemakeCheck* out);
/* The same folder for the remake's other files (remake icons, port/settings/features/remake_icons.cpp): rel, a
 * path inside the remake's RomFS ("ui/icon/icon.bntx.zst"), found in the folder, its romfs folder, or a folder up
 * to three above the one picked (on Android: by its name in the picked tree); 1 with its path (or document URI) in
 * out. portRemakeOpenRead opens such a path for reading (a content:// URI too); NULL if it can't. */
int portRemakeFolderFile(const char* rel, char* out, size_t size);
FILE* portRemakeOpenRead(const char* path);
/* Every file of the remake's RomFS, by its path inside it ("data/<file>.elf.zst"): under root when given (a plain
 * folder, the RomFS root), else in the linked folder (found as portRemakeFolderFile finds a file; a picked tree on
 * Android through its listing). fn is called once a file; returns how many, 0 when it can't be listed. */
int portRemakeFolderEach(const char* root, void (*fn)(const char* rel, void* user), void* user);
/* The settings page (music.cpp): the folder and its Pick / Forget buttons, the same link as the music's, for
 * another page's section (remake icons); id keeps the buttons' ids apart. */
void portRemakeFolderPicker(const char* id);

/* "remake_music" on, with a folder that has music */
int portRemakeMusicOn(void);
/* once a game frame (trace_pc.c): the remake's soundtrack chosen but none of it to play (no folder, its access
 * lost, no music there, another release), said at the top of the screen when a track starts, once for each
 * reason a run, in the Remake music page's own words; logs "[remake] soundtrack: the remake's chosen, none of it
 * to play (<why>)" */
void portRemakeMusicFrame(void);

/* The remake's tracks found (the jukebox's list): each one's name (its file's, without the extension) and the
 * game's track it plays for (0 none). */
int portRemakeMusicTrackCount(void);
const char* portRemakeMusicTrackName(int i);
int portRemakeMusicTrackBgm(int i);
/* The jukebox: remake track i next on the field channel, through the game's own call (gameplus2_pc.c) */
void portRemakeMusicJukeboxPlay(int i);

/* music_pc.c: the remake's file for BGM id in room map ("gor_01", for the by-area themes) when the remake's
 * soundtrack is on, else 0. Its path into path (what portRemakeMusicStreamOpen takes, and what a save state keeps;
 * a BARS archive's sound is "<archive>|<sound>") and its name into name. */
int portRemakeMusicFor(int id, const char* map, char* path, size_t pathSize, char* name, size_t nameSize);
/* music_pc.c: the folder's part of the remake track at path, as the remake names its parts after the file's own
 * name ("Intro", "Intro_Mario", "Think": BGM_X has BGM_X_Think), its path into out: 1, or
 * 0 when the folder has no such file. A battle's music plays its intro first and its Think layer while a battle
 * menu is up; after a fight, its own Win file plays for BGM_BATTLE_WIN1/2 (portRemakeMusicFor). */
int portRemakeMusicPart(const char* path, const char* part, char* out, size_t size);
/* music_pc.c: when a battle's Think layer comes in, from the player's remake files (the sound's own values,
 * remake_sound_tables.h): how long (ms) the command menu is up first, Mario's (partner 0) or the partner's, and the
 * crossfade's length (ms) both ways. 1 read from the files; 0 none there (the values are left as they were) */
int portRemakeMusicThinkTimes(int partner, float* delayMs, float* fadeMs);
/* 1 if path is one of the folder's tracks (or looks like a remake music file's) */
int portRemakeMusicIsFile(const char* path);

/* Its stream: interleaved stereo s16 at info->rate; the loop the file, the map, a .txtp or the remake's sound archive
 * (sound/sound.bfsar: its stream sound named as the file, "BGM_X_opus.opus" -> BGM_X) gives it, or nothing */
typedef struct PortRemakeStreamInfo {
    int rate;
    unsigned length;    /* frames */
    unsigned loopStart; /* frames */
    unsigned loopEnd;   /* frames, 0 none */
    int once;           /* the remake's own word: it plays once (a jingle, an intro, a win), never loops */
} PortRemakeStreamInfo;
void* portRemakeMusicStreamOpen(const char* path, PortRemakeStreamInfo* info, char* why, size_t whySize);
int portRemakeMusicStreamRead(void* stream, short* out, int frames);
int portRemakeMusicStreamSeek(void* stream, unsigned frame);
/* the Switch Opus file at path laid over stream's start (a battle's intro over its music, which the remake starts
   together: the music opens with 1.7 s of silence under the intro's last notes), until its end or a seek back;
   only before stream's first read. 1: laid over */
int portRemakeMusicStreamOverlay(void* stream, const char* path);
void portRemakeMusicStreamClose(void* stream);

/* The remake's ducking (its sound data's rules, remake_ducking.inc): some of its sounds duck some of its music while
   they play (a boss theme dips to 0.7 under a spell's start). The kinds of duck the remake sound named sound
   (its sound archive's name) fires, a bit each, 0 none; and, once a frame from the remake's sound effects
   (port/include/port/remake_sfx.h), the kinds its playing sounds fire now: the music that answers to one ducks,
   fading as the remake's rule says, and comes back when none does. */
unsigned portRemakeDuckKindsFor(const char* sound);
void portRemakeMusicDuck(unsigned kinds);

/* Rogueport's town music: all five stems (A, B, C, D and the harbour's) run together and their volumes crossfade by where Mario is: A and B on the
   streets, C in Podley's, D in the shops, the harbour stem alone at gor_00 after Fair Winds. The door a house
   script opens or closes (src/event/evt_door.c: its map object, and its hit, hitIn or else hitOut) */
void portRemakeMusicDoor(const char* mapobj, const char* hit);
/* once a frame (game thread): the room, whether Mario is inside a house (evt_door.c's snd_door_in / _out),
   whether the story is past Fair Winds (STORY_STG5_58_FAIR_WINDS) and the camera road curve the camera is on or
   heading to (cam_road.c's, NULL none: the back alley's music follows it) */
void portRemakeMusicTownFrame(const char* room, int inside, int fairWinds, const char* curve);
/* Event command for the town's scripted dips: CALL(portEvtRemakeTown, PORT_TOWN_*, FLOAT(volume), fade ms) */
enum { PORT_TOWN_FIELD_VOLUME = 0, PORT_TOWN_STEM_C = 1 };
struct EventEntry;
int portEvtRemakeTown(struct EventEntry* event, int isFirstCall);

#ifdef __cplusplus
}
#endif

#endif
