/* The Switch remake's soundtrack from the player's own extracted files (port/include/port/remake_music.h,
 * docs/REMAKE_MUSIC.md). The folder they picked is listed (a few folders deep), each music file's first bytes
 * checked (Switch Opus, BFSTM, BWAV, and the BWAVs inside BARS archives), and each matched to the game's tracks:
 * by remake_tracks.txt, by the game's track names, or by the remake's track titles (remake_tracks.h, by area for
 * the battle themes). music_pc.c plays the match in place of the track as it does the player's own files. Nothing
 * is copied, written into the folder, decrypted or fetched: the files are read where they are, on this device,
 * and packed game files (NSP, XCI, NCA) are never opened. */
#include "port/remake_music.h"
#include "port/labs.h"
#include "port/remake_toggle.h"
#include "remake_sound_tables.h"
#include "port/remake_elf.h"
#include "port/remake_names.h"
#include "port/remake_text.h"
#include "port/remake_script_prep.h"
#include "manager/evtmgr.h"
#include "manager/evtmgr_cmd.h"
#include "evt/evt_cmd.h"

#include <dolphin/dvd.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "port/file_write.h"
#include "port/gameplus.h"
#include "port/menu_tap.h"
#include "port/music.h"
#include "port/ui_kit.h"
#include "port/nx_audio.h"
#include "port/nx_opus.h"
#include "port/nx_sound_archive.h"
#include "port/practice.h"
#include "port/remake_tracks.h"
#include "port/settings.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#else
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#endif
#ifdef __ANDROID__
#include <pthread.h>
#include <unistd.h>
#include "port/android_pc.h"
#endif
#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
#include "port/ios_pc.h"
#define REMAKE_IOS 1
#endif
#endif

#define MAX_TRACKS 2048
#define MAX_LOOPS 1024
#define MAX_AREA_LINES 128
#define DEPTH 7               /* (an extracted tree's sound folders sit a few levels down) */
#define HEAD_BYTES 4096       /* read of each file for the check */
#define MAX_BARS (64u << 20)  /* a BARS archive read whole for its list: bigger ones are left out */
#define ID_SEP '|'            /* "<archive>|<sound>": one sound of a BARS archive, as a path */

/* what a file is */
enum { KIND_NONE, KIND_OPUS, KIND_NX, KIND_BARS, KIND_TXTP, KIND_PACKED };

typedef struct Track {
    char name[64];  /* the file's name without its extension, or the BARS sound's name */
    char key[96];   /* name as titles are compared (remake_tracks.h) */
    char path[512]; /* its file; a BARS sound: "<archive>|<name>" */
    int format;     /* KIND_OPUS or KIND_NX */
    unsigned long offset, size; /* a BARS sound's BWAV in its archive (else 0, 0: the whole file) */
    int bgm;        /* the game's track it plays for everywhere (remake_tracks.txt or its name), 0 none */
    int titleBgm;   /* the game's track its title is mapped to (remake_tracks.h; the jukebox's), 0 none */
    int playable;
    int byMap;      /* matched by remake_tracks.txt */
    const char* why; /* not playable: why (English, the log's) */
    unsigned loopStart, loopEnd; /* remake_tracks.txt's or a .txtp's; loopEnd 0 none */
} Track;

typedef struct Loop {
    char name[64]; /* the .txtp's file name without its extension (or the file it names) */
    unsigned start, end;
} Loop;

/* a remake_tracks.txt line for some areas only: "BGM_ZAKO_BATTLE1@hei,tik = <file>" */
typedef struct AreaLine {
    int bgm;
    char areas[64];
    int track;
} AreaLine;

static int* sOn;
static char sFolder[1024];     /* as picked: a path, or a content:// tree */
/* what remake_music_folder.txt holds (iOS: "bookmark:" and a security-scoped bookmark in base64: over a thousand
   characters for a short path, more for each folder deep and for a file provider's own data. The old 1900 could
   leave none made, only the bare path kept, and the folder unreadable from the next launch on) */
#define STORED_MAX 16384
static char sStored[STORED_MAX];
static int sFolderRead;
static int sLost;              /* a folder was picked, but its access is gone (iOS: its bookmark no longer resolves) */
static Track* sTracks;
static int sCount;
static Loop* sLoops;
static int sLoopCount;
static AreaLine sAreaLines[MAX_AREA_LINES];
static int sAreaCount;
static int sPacked;            /* NSP/XCI/NCA files seen (left unopened) */
static PortRemakeCheck sCheck;
static int sScanned;
static int sForced = -1; /* the jukebox's pick, for its carrier track */
static int sForcedBgm;
static int sBattleTrack = -1; /* the remake's file the last fight's music was (for its _Win), -1 none */

static void declare(void) {
    if (sOn == NULL) {
        sOn = portSettingsDeclare("remake_music", 0, 0, 2);
    }
}

/* ---- Files ---- */

static FILE* openUtf8(const char* path, const char* mode) {
#ifdef _WIN32
    wchar_t w[1024], m[8];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024) <= 0 || MultiByteToWideChar(CP_UTF8, 0, mode, -1, m, 8) <= 0) {
        return NULL;
    }
    return _wfopen(w, m);
#else
    return fopen(path, mode);
#endif
}

static FILE* openRead(const char* path) {
#ifdef __ANDROID__
    if (PORT_ANDROID_IS_CONTENT_URI(path)) {
        const int fd = portAndroidOpenFd(path);
        FILE* f = fd >= 0 ? fdopen(fd, "rb") : NULL;
        if (f == NULL && fd >= 0) {
            close(fd);
        }
        return f;
    }
#endif
    return openUtf8(path, "rb");
}

static void userFile(char* out, size_t size, const char* name) {
    snprintf(out, size, "%s/%s", portPracticeUserDir(), name);
}

/* "BGM_X.lopus" -> "BGM_X", and what kind of file the extension says (KIND_*) */
static int splitName(const char* file, char* base, size_t size) {
    static const struct {
        const char* ext;
        int kind;
    } kExt[] = {{".lopus", KIND_OPUS}, {".opus", KIND_OPUS}, {".bfstm", KIND_NX}, {".bwav", KIND_NX},
                {".bars", KIND_BARS},  {".txtp", KIND_TXTP}, {".nsp", KIND_PACKED}, {".xci", KIND_PACKED},
                {".nca", KIND_PACKED}, {".nsz", KIND_PACKED}, {".xcz", KIND_PACKED}};
    const char* dot = strrchr(file, '.');
    size_t len = dot != NULL ? (size_t)(dot - file) : strlen(file);
    int kind = KIND_NONE;
    size_t i;
    if (dot != NULL) {
        for (i = 0; i < sizeof(kExt) / sizeof(kExt[0]); i++) {
            if (strcasecmp(dot, kExt[i].ext) == 0) {
                kind = kExt[i].kind;
                break;
            }
        }
    }
    if (len == 0 || len >= size) {
        return KIND_NONE;
    }
    memcpy(base, file, len);
    base[len] = '\0';
    return kind;
}

/* ---- Loops: numbers in samples, or times (m:ss.s, s.s) at 48 kHz ---- */

static int readCount(const char** at, unsigned* out) {
    const char* p = *at;
    char* end;
    double v = 0.0;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p < '0' || *p > '9') {
        return 0;
    }
    v = strtod(p, &end);
    if (*end == ':') {
        const double sec = strtod(end + 1, &end);
        *out = (unsigned)((v * 60.0 + sec) * 48000.0 + 0.5);
    } else if (memchr(p, '.', (size_t)(end - p)) != NULL) {
        *out = (unsigned)(v * 48000.0 + 0.5);
    } else {
        *out = (unsigned)strtoul(p, NULL, 10);
    }
    *at = end;
    return 1;
}

/* a .txtp (vgmstream's play list text, as rippers share loop points): its "#I start end" */
static void addTxtp(const char* path, const char* base) {
    char text[4096];
    FILE* f;
    size_t n;
    const char* at;
    Loop* l;
    if (sLoopCount >= MAX_LOOPS || (f = openRead(path)) == NULL) {
        return;
    }
    n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = '\0';
    at = strstr(text, "#I");
    if (at == NULL) {
        at = strstr(text, "#i");
    }
    if (at == NULL) {
        return;
    }
    at += 2;
    l = &sLoops[sLoopCount];
    if (!readCount(&at, &l->start) || !readCount(&at, &l->end) || l->end <= l->start) {
        return;
    }
    {
        /* the file it plays, when it names one on its first line ("BGM_X_opus.lopus #I ..."): that name */
        char first[256];
        size_t len = strcspn(text, " \t\r\n#");
        if (len > 0 && len < sizeof(first)) {
            const char* slash;
            memcpy(first, text, len);
            first[len] = '\0';
            slash = strrchr(first, '/');
            if (splitName(slash != NULL ? slash + 1 : first, l->name, sizeof(l->name)) == KIND_NONE) {
                snprintf(l->name, sizeof(l->name), "%s", base);
            }
        } else {
            snprintf(l->name, sizeof(l->name), "%s", base);
        }
    }
    sLoopCount++;
}

/* ---- The folder ---- */

static Track* newTrack(const char* name, const char* path, int format) {
    Track* t;
    if (sCount >= MAX_TRACKS || strlen(path) >= sizeof(sTracks[0].path)) {
        return NULL;
    }
    t = &sTracks[sCount++];
    memset(t, 0, sizeof(*t));
    snprintf(t->name, sizeof(t->name), "%s", name);
    snprintf(t->path, sizeof(t->path), "%s", path);
    portRemakeTitleKey(t->name, t->key, sizeof(t->key));
    t->format = format;
    return t;
}

/* a BFSTM or BWAV file's header (or a BARS sound's, from memory) */
static void checkNx(Track* t, const unsigned char* head, size_t have, size_t total) {
    NxAudioInfo info;
    char why[96];
    if (portNxAudioInspect(head, have, total, &info, why, sizeof(why)) && !info.prefetch) {
        t->playable = 1;
    } else {
        t->why = info.prefetch ? "only the first seconds of a stream kept in its own file"
                               : "not music Paper Cut can read";
    }
}

/* each sound of a BARS archive, one track each */
static void addBars(const char* name, const char* path) {
    FILE* f = openRead(path);
    unsigned char* data = NULL;
    long size;
    NxBarsEntry* list;
    int n, k;
    if (f == NULL) {
        return;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0x10 || (unsigned long)size > MAX_BARS ||
        fseek(f, 0, SEEK_SET) != 0 || (data = malloc((size_t)size)) == NULL ||
        fread(data, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        free(data);
        {
            Track* t = newTrack(name, path, KIND_NX);
            if (t != NULL) {
                t->why = "an archive too large or unreadable";
            }
        }
        return;
    }
    fclose(f);
    n = portNxBarsList(data, (size_t)size, NULL, 0);
    list = n > 0 ? calloc((size_t)n, sizeof(NxBarsEntry)) : NULL;
    if (n <= 0 || list == NULL) {
        Track* t = newTrack(name, path, KIND_NX);
        if (t != NULL) {
            t->why = n == 0 ? "an archive with no music in it" : "not an archive Paper Cut can read";
        }
        free(data);
        free(list);
        return;
    }
    portNxBarsList(data, (size_t)size, list, n);
    for (k = 0; k < n; k++) {
        char id[600];
        Track* t;
        snprintf(id, sizeof(id), "%s%c%s", path, ID_SEP, list[k].name);
        t = newTrack(list[k].name, id, KIND_NX);
        if (t == NULL) {
            break;
        }
        t->offset = list[k].offset;
        t->size = list[k].size;
        checkNx(t, data + list[k].offset, list[k].size, list[k].size);
    }
    free(list);
    free(data);
}

static void addFile(const char* name, const char* path) {
    char base[64];
    const int kind = splitName(name, base, sizeof(base));
    Track* t;
    switch (kind) {
    case KIND_TXTP:
        addTxtp(path, base);
        return;
    case KIND_PACKED:
        sPacked++; /* (never opened: Paper Cut reads only music already extracted) */
        return;
    case KIND_BARS:
        addBars(base, path);
        return;
    case KIND_OPUS:
        if (strncasecmp(base, "BGM_O_", 6) == 0 || strncasecmp(base, "SE_", 3) == 0) {
            return; /* (the remake's copies of the GameCube's own tracks, and its sound effects: not its music) */
        }
        break;
    case KIND_NX:
        break;
    default:
        return;
    }
    t = newTrack(base, path, kind);
    if (t != NULL) {
        FILE* f = openRead(path);
        if (f == NULL) {
            t->why = "it can't be opened";
            return;
        }
        if (kind == KIND_OPUS) {
            t->playable = portNxOpusCheck(f);
            if (!t->playable) {
                t->why = "not the remake's Opus format";
            }
        } else {
            unsigned char head[HEAD_BYTES];
            long total;
            size_t have;
            fseek(f, 0, SEEK_END);
            total = ftell(f);
            fseek(f, 0, SEEK_SET);
            have = fread(head, 1, sizeof(head), f);
            checkNx(t, head, have, total > 0 ? (size_t)total : have);
        }
        fclose(f);
    }
}

/* the folder's files, DEPTH folders deep; 0 if the folder itself can't be read */
static int walk(const char* dir, int depth) {
#ifdef _WIN32
    wchar_t w[1100];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    char pattern[1100];
    snprintf(pattern, sizeof(pattern), "%s/*", dir);
    if (MultiByteToWideChar(CP_UTF8, 0, pattern, -1, w, 1100) <= 0) {
        return 0;
    }
    h = FindFirstFileW(w, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    do {
        char name[260], path[1400];
        if (fd.cFileName[0] == L'.' ||
            WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof(name), NULL, NULL) <= 0) {
            continue;
        }
        snprintf(path, sizeof(path), "%s/%s", dir, name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < DEPTH && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                walk(path, depth + 1);
            }
        } else {
            addFile(name, path);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return 1;
#else
    DIR* d = opendir(dir);
    struct dirent* e;
    if (d == NULL) {
        return 0;
    }
    while ((e = readdir(d)) != NULL) {
        char path[1400];
        struct stat st;
        if (e->d_name[0] == '.') {
            continue;
        }
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (lstat(path, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (depth < DEPTH) {
                walk(path, depth + 1);
            }
        } else if (S_ISREG(st.st_mode)) {
            addFile(e->d_name, path);
        }
    }
    closedir(d);
    return 1;
#endif
}

#ifdef __ANDROID__
/* A picked tree's listing ("name\tdocument URI\tpath under the tree" a line: port/android_pc.h), kept: listing a
   whole romfs through the content resolver takes seconds, and every file the remake's readers look for
   (portRemakeFolderFile) asked for it again. Listed again by a rescan or another folder. Any thread. */
static pthread_mutex_t sTreeLock = PTHREAD_MUTEX_INITIALIZER;
static char* sTreeList;
static char sTreeFor[1024];

static void treeForget(void) {
    pthread_mutex_lock(&sTreeLock);
    free(sTreeList);
    sTreeList = NULL;
    sTreeFor[0] = '\0';
    pthread_mutex_unlock(&sTreeLock);
}

/* a copy of tree's listing (free it), or NULL when it can't be listed */
static char* treeCopy(const char* tree) {
    char* copy = NULL;
    pthread_mutex_lock(&sTreeLock);
    if (sTreeList == NULL || strcmp(sTreeFor, tree) != 0) {
        free(sTreeList);
        sTreeList = portAndroidListTree(tree);
        snprintf(sTreeFor, sizeof(sTreeFor), "%s", tree);
    }
    if (sTreeList != NULL) {
        copy = strdup(sTreeList);
    }
    pthread_mutex_unlock(&sTreeLock);
    return copy;
}

/* one line of a listing split in place: its name, document URI and path under the tree (the name when the line
   has no third column) */
static int treeLine(char* line, const char** name, const char** uri, const char** rel) {
    char* tab = strchr(line, '\t');
    char* tab2;
    if (tab == NULL) {
        return 0;
    }
    *tab = '\0';
    tab2 = strchr(tab + 1, '\t');
    if (tab2 != NULL) {
        *tab2 = '\0';
    }
    *name = line;
    *uri = tab + 1;
    *rel = tab2 != NULL ? tab2 + 1 : line;
    return 1;
}

static int walkTree(const char* tree) {
    char* list;
    char* line;
    treeForget(); /* (a rescan: files added since are listed) */
    list = treeCopy(tree);
    if (list == NULL) {
        return 0;
    }
    for (line = list; *line != '\0';) {
        char* nl = strchr(line, '\n');
        const char *name, *uri, *rel;
        if (nl != NULL) {
            *nl = '\0';
        }
        if (treeLine(line, &name, &uri, &rel)) {
            addFile(name, uri);
        }
        if (nl == NULL) {
            break;
        }
        line = nl + 1;
    }
    free(list);
    return 1;
}
#endif

static void readFolder(void) {
    char file[1100];
    FILE* f;
    if (sFolderRead) {
        return;
    }
    sFolderRead = 1;
    sLost = 0;
    sFolder[0] = sStored[0] = '\0';
    userFile(file, sizeof(file), "remake_music_folder.txt");
    f = openUtf8(file, "rb");
    if (f != NULL) {
        const size_t n = fread(sStored, 1, sizeof(sStored) - 1, f);
        fclose(f);
        sStored[n] = '\0';
        sStored[strcspn(sStored, "\r\n")] = '\0';
    }
    if (getenv("TTYD_REMAKE_MUSIC_DIR") != NULL && getenv("TTYD_REMAKE_MUSIC_DIR")[0] != '\0') {
        /* tests (a review clip of the tester's own remake music, testpass.py's {remakedir}): this folder, as if
           picked, for this run only (nothing stored) */
        snprintf(sStored, sizeof(sStored), "%s", getenv("TTYD_REMAKE_MUSIC_DIR"));
    }
#ifdef REMAKE_IOS
    if (strncmp(sStored, "bookmark:", 9) == 0) {
        const int got = portIosFolderResolve(sStored + 9, sFolder, sizeof(sFolder));
        if (!got) {
            sFolder[0] = '\0';
            sLost = 1; /* (the check says so: "That folder can't be read. Pick it again.") */
            printf("[remake] the music folder's access was lost: pick it again\n");
        } else if (got == 2) {
            /* iOS says the bookmark is stale (the folder moved, or the app was updated): made again now, while
               its access is on, so the next launch still finds it */
            static char mark[STORED_MAX];
            if (portIosFolderBookmark(sFolder, mark, sizeof(mark) - 10)) {
                snprintf(sStored, sizeof(sStored), "bookmark:%s", mark);
                portFileWriteAll(file, sStored, strlen(sStored));
                printf("[remake] the music folder's bookmark was made again\n");
            }
        }
        fflush(stdout);
        return;
    }
#endif
    snprintf(sFolder, sizeof(sFolder), "%s", sStored);
#ifdef REMAKE_IOS
    {
        /* a bare path kept (no bookmark made) to a folder in the app's own container (Files: On My iPhone, Paper
           Cut): iOS may move the container on an update, /var/mobile/Containers/Data/Application/<id>/..., so the
           same place under this launch's container */
        struct stat st;
        const char* at = strstr(sFolder, "/Data/Application/");
        const char* docs = portIosDocumentsDir();
        const char* mine = docs != NULL ? strstr(docs, "/Data/Application/") : NULL;
        if (at != NULL && mine != NULL && stat(sFolder, &st) != 0) {
            const char* rest = strchr(at + 18, '/');      /* (after the container's id) */
            const char* home = strchr(mine + 18, '/');
            if (rest != NULL && home != NULL) {
                char moved[1024];
                snprintf(moved, sizeof(moved), "%.*s%s", (int)(home - docs), docs, rest);
                if (stat(moved, &st) == 0 && S_ISDIR(st.st_mode)) {
                    printf("[remake] the music folder moved with the app's container: %s\n", moved);
                    snprintf(sFolder, sizeof(sFolder), "%s", moved);
                }
            }
        }
    }
#endif
    if (sFolder[0] == '\0') {
        /* none picked: <user>/remake_music when it is there (a folder of the player's own making) */
        char dflt[1100];
        userFile(dflt, sizeof(dflt), "remake_music");
#ifdef _WIN32
        {
            wchar_t w[1100];
            const DWORD a = MultiByteToWideChar(CP_UTF8, 0, dflt, -1, w, 1100) > 0 ? GetFileAttributesW(w)
                                                                                 : INVALID_FILE_ATTRIBUTES;
            if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
                snprintf(sFolder, sizeof(sFolder), "%s", dflt);
            }
        }
#else
        {
            struct stat st;
            if (stat(dflt, &st) == 0 && S_ISDIR(st.st_mode)) {
                snprintf(sFolder, sizeof(sFolder), "%s", dflt);
            }
        }
#endif
    }
}

/* (a path without /private in front, and its part after the app container's id: NULL when it has none) */
static const char* afterContainer(const char* p) {
    const char* at = strstr(p, "/Data/Application/");
    return at != NULL ? strchr(at + 18, '/') : NULL;
}

int portRemakeSameFolder(const char* before, const char* now) {
    const char* a;
    const char* b;
    if (before == NULL || now == NULL || now[0] == ' ') {
        return 0;
    }
    if (strcmp(before, now) == 0) {
        return 1;
    }
    a = strncmp(before, "/private/", 9) == 0 ? before + 8 : before;
    b = strncmp(now, "/private/", 9) == 0 ? now + 8 : now;
    if (strcmp(a, b) == 0) {
        return 1;
    }
    {
        const char* ra = afterContainer(a);
        const char* rb = afterContainer(b);
        const char* ca = strstr(a, "/Data/Application/");
        const char* cb = strstr(b, "/Data/Application/");
        return ra != NULL && rb != NULL && ca - a == cb - b && strncmp(a, b, (size_t)(ca - a)) == 0 &&
               strcmp(ra, rb) == 0;
    }
}

const char* portRemakeMusicFolder(void) {
    readFolder();
    return sFolder;
}

/* ---- Matching to the game's tracks ---- */

static int bgmNamed(const char* name) {
    int i;
    for (i = 1; i < portBgmCount(); i++) {
        const char* n = portBgmName(i);
        if (n[0] != '\0' && strcasecmp(n, name) == 0) {
            return i;
        }
    }
    return 0;
}

/* a name as both games' could be compared: upper case, without "BGM_" in front or "_OPUS" behind, "BTL" as
   "BATTLE" */
static void normalize(const char* in, char* out, size_t size) {
    char tmp[96];
    size_t n = 0, i;
    const char* p = in;
    if (strncasecmp(p, "BGM_", 4) == 0) {
        p += 4;
    }
    for (; *p != '\0' && n + 1 < sizeof(tmp); p++) {
        tmp[n++] = (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p == '-' ? '_' : *p);
    }
    tmp[n] = '\0';
    if (n > 5 && strcmp(tmp + n - 5, "_OPUS") == 0) {
        tmp[n - 5] = '\0';
    }
    out[0] = '\0';
    for (i = 0; tmp[i] != '\0';) {
        const size_t used = strlen(out);
        if (strncmp(tmp + i, "BTL", 3) == 0 && (tmp[i + 3] == '_' || tmp[i + 3] == '\0') &&
            (i == 0 || tmp[i - 1] == '_')) {
            snprintf(out + used, size - used, "BATTLE");
            i += 3;
        } else {
            if (used + 1 < size) {
                out[used] = tmp[i];
                out[used + 1] = '\0';
            }
            i++;
        }
    }
}

static int matchByName(const char* file) {
    char want[96], have[96];
    int i;
    normalize(file, want, sizeof(want));
    for (i = 1; i < portBgmCount(); i++) {
        const char* n = portBgmName(i);
        if (n[0] == '\0') {
            continue;
        }
        normalize(n, have, sizeof(have));
        if (strcmp(want, have) == 0) {
            return i;
        }
    }
    return 0;
}

static int trackIndexNamed(const char* name) {
    int i;
    for (i = 0; i < sCount; i++) {
        if (strcasecmp(sTracks[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

/* the playable track named as map entry e says (the remake's file name, or its title: remake_tracks.h), or NULL */
static const Track* trackForEntry(const PortRemakeTrack* e) {
    int i;
    if (e == NULL) {
        return NULL;
    }
    for (i = 0; i < sCount; i++) {
        if (sTracks[i].playable && portRemakeNameIs(e, sTracks[i].name)) {
            return &sTracks[i];
        }
    }
    return NULL;
}

/* remake_tracks.txt: "BGM_STG1_NOK1 = <file name> [loop start] [loop end]" ("#" comments); "BGM_X@hei,tik = ..."
   for those areas only */
static int readMap(void) {
    char file[1100], line[512];
    FILE* f;
    userFile(file, sizeof(file), "remake_tracks.txt");
    f = openUtf8(file, "r");
    if (f == NULL) {
        return 0;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        char gc[64], name[128], areas[64] = "";
        const char* at;
        char* eq;
        char* amp;
        int bgm, k;
        Track* t;
        line[strcspn(line, "#\r\n")] = '\0';
        eq = strchr(line, '=');
        if (eq == NULL || sscanf(line, " %63[^= \t]", gc) != 1 || sscanf(eq + 1, " %127s", name) != 1) {
            continue;
        }
        amp = strchr(gc, '@');
        if (amp != NULL) {
            *amp = '\0';
            snprintf(areas, sizeof(areas), "%s", amp + 1);
        }
        bgm = bgmNamed(gc);
        {
            char base[128];
            if (splitName(name, base, sizeof(base)) == KIND_NONE || base[0] == '\0') {
                snprintf(base, sizeof(base), "%s", name);
            }
            k = trackIndexNamed(base);
        }
        if (bgm <= 0 || k < 0) {
            continue;
        }
        t = &sTracks[k];
        t->byMap = 1;
        if (areas[0] != '\0') {
            if (sAreaCount < MAX_AREA_LINES) {
                AreaLine* a = &sAreaLines[sAreaCount++];
                a->bgm = bgm;
                a->track = k;
                snprintf(a->areas, sizeof(a->areas), "%s", areas);
            }
        } else {
            t->bgm = bgm;
        }
        at = strstr(eq + 1, name) + strlen(name);
        if (readCount(&at, &t->loopStart) && readCount(&at, &t->loopEnd) && t->loopEnd > t->loopStart) {
            /* (both) */
        } else {
            t->loopStart = t->loopEnd = 0;
        }
    }
    fclose(f);
    return 1;
}

/* remake_tracks.txt written the first time music is found: every track with what matched it, to change */
static void writeMap(void) {
    char file[1100];
    FILE* f;
    int i, k;
    userFile(file, sizeof(file), "remake_tracks.txt");
    f = portFileWriteOpen(file, "w");
    if (f == NULL) {
        return;
    }
    fprintf(f, "# Paper Cut: which of the remake's music files plays for each of the game's tracks\n"
               "# (Settings > Audio > Soundtrack: The remake's; docs/REMAKE_MUSIC.md).\n"
               "# A line: BGM_STG1_NOK1 = <the file's name> [loop start] [loop end]\n"
               "# Only in some areas (a room name's first three letters) or rooms (its whole name):\n"
               "# BGM_ZAKO_BATTLE1@hei,tik,las_09 = <file>\n"
               "# (loop points in samples at 48 kHz, or as m:ss.s; without them the file's own loop, else\n"
               "# a .txtp of the same name beside it, else the whole file). Lines starting # are left out:\n"
               "# remove the # to use one. Files named as the remake names them (its sound/stream files) or\n"
               "# after its track titles (as the remake's files give them) play where Paper Cut's own map puts them\n"
               "# without a line here. Delete this file to have it written again.\n\n");
    for (i = 1; i < portBgmCount(); i++) {
        const char* n = portBgmName(i);
        const char* found = NULL;
        if (n[0] == '\0') {
            continue;
        }
        for (k = 0; k < sCount; k++) {
            if (sTracks[k].bgm == i && sTracks[k].playable) {
                found = sTracks[k].name;
                break;
            }
        }
        if (found != NULL) {
            fprintf(f, "%s = %s\n", n, found);
        } else {
            fprintf(f, "# %s = \n", n);
        }
    }
    fprintf(f, "\n# Matched by Paper Cut's map (a line above wins over these):\n");
    for (k = 0; k < portRemakeTrackCount(); k++) {
        const PortRemakeTrack* r = portRemakeTrackAt(k);
        const Track* t = r->bgm != NULL ? trackForEntry(r) : NULL;
        if (t != NULL) {
            fprintf(f, "#   %s%s%s = %s\n", r->bgm, r->areas != NULL ? "@" : "", r->areas != NULL ? r->areas : "",
                    t->name);
        }
    }
    fprintf(f, "\n# The remake's files no track has yet:\n");
    for (k = 0; k < sCount; k++) {
        if (sTracks[k].bgm == 0 && sTracks[k].titleBgm == 0 && sTracks[k].playable) {
            fprintf(f, "#   %s\n", sTracks[k].name);
        }
    }
    portFileWriteClose(f, file);
}

static void applyLoops(void) {
    int i, k;
    for (i = 0; i < sLoopCount; i++) {
        for (k = 0; k < sCount; k++) {
            if (sTracks[k].loopEnd == 0 && strcasecmp(sTracks[k].name, sLoops[i].name) == 0) {
                sTracks[k].loopStart = sLoops[i].start;
                sTracks[k].loopEnd = sLoops[i].end;
            }
        }
    }
}

/* a BARS sound kept whole in its own file too: the file's plays, the archive's is left out */
static void dropDuplicates(void) {
    int i, k;
    for (i = 0; i < sCount; i++) {
        if (sTracks[i].offset == 0 || !sTracks[i].playable) {
            continue;
        }
        for (k = 0; k < sCount; k++) {
            if (k != i && sTracks[k].offset == 0 && sTracks[k].playable &&
                strcasecmp(sTracks[k].name, sTracks[i].name) == 0) {
                sTracks[i].playable = 0;
                sTracks[i].why = "also in its own file, which plays";
                break;
            }
        }
    }
}

static const Track* trackFor(int id) {
    int k;
    for (k = 0; k < sCount; k++) {
        if (sTracks[k].bgm == id && sTracks[k].playable) {
            return &sTracks[k];
        }
    }
    return NULL;
}

/* ---- The game's tracks that are one stream (port/include/port/gameplus.h portBgmStream) ---- */

/* 1 if game track i's stream is on the disc. A few of the table's names have no stream on any release's disc: they
   play nothing (the game names most of them nowhere, either), so they are no music the remake's could stand for and
   aren't counted. If no stream at all can be found (no disc read yet), every track with a stream counts. */
static signed char sOnDisc[0x200];
static int sOnDiscRead;

static void readOnDisc(void) {
    int i, any = 0;
    const int n = portBgmCount() < (int)sizeof(sOnDisc) ? portBgmCount() : (int)sizeof(sOnDisc);
    if (sOnDiscRead) {
        return;
    }
    sOnDiscRead = 1;
    for (i = 0; i < n; i++) {
        const char* s = portBgmStream(i);
        char path[160];
        DVDFileInfo info;
        sOnDisc[i] = 0;
        if (s[0] == '\0') {
            continue;
        }
        snprintf(path, sizeof(path), "/%s.stm", s);
        if (DVDConvertPathToEntrynum(path) != -1 && DVDOpen(path, &info)) {
            DVDClose(&info);
            sOnDisc[i] = 1;
            any = 1;
        }
    }
    for (i = 0; !any && i < n; i++) {
        sOnDisc[i] = portBgmStream(i)[0] != '\0';
    }
    if (!any) {
        sOnDiscRead = 0; /* (asked again on the next scan: the disc may be read by then) */
    }
}

static int bgmIsMusic(int i) {
    readOnDisc();
    return i > 0 && i < (int)sizeof(sOnDisc) && sOnDisc[i] && portBgmName(i)[0] != '\0';
}

static const Track* pick(int id, const char* map);

/* game track id has no remake track of its own: another name of the game's for the same stream that has one (a
   place's BGM_M_ copy plays the place's, a jingle two moments share...), the plain names first; NULL none */
static const Track* pickTwin(int id, const char* map) {
    const char* s = portBgmStream(id);
    int pass, k;
    if (s[0] == '\0') {
        return NULL;
    }
    for (pass = 0; pass < 2; pass++) {
        for (k = 1; k < portBgmCount(); k++) {
            const Track* t;
            if (k == id || (strncmp(portBgmName(k), "BGM_M_", 6) == 0) != pass || strcmp(portBgmStream(k), s) != 0) {
                continue;
            }
            if ((t = pick(k, map)) != NULL) {
                return t;
            }
        }
    }
    return NULL;
}

/* 1 if game track i has a remake track of its own somewhere (any area) */
static int bgmHasOwn(int i) {
    const char* n = portBgmName(i);
    int k;
    if (trackFor(i) != NULL) {
        return 1;
    }
    for (k = 0; k < sAreaCount; k++) {
        if (sAreaLines[k].bgm == i && sTracks[sAreaLines[k].track].playable) {
            return 1;
        }
    }
    for (k = 0; k < portRemakeTrackCount(); k++) {
        const PortRemakeTrack* r = portRemakeTrackAt(k);
        if (r->bgm != NULL && strcmp(r->bgm, n) == 0 && trackForEntry(r) != NULL) {
            return 1;
        }
    }
    return 0;
}

/* 1 if game track i plays a remake track somewhere: its own, or its stream's other name's (pickTwin) */
static int bgmHasAny(int i) {
    const char* s = portBgmStream(i);
    int k;
    if (bgmHasOwn(i)) {
        return 1;
    }
    for (k = 1; s[0] != '\0' && k < portBgmCount(); k++) {
        if (k != i && strcmp(portBgmStream(k), s) == 0 && bgmHasOwn(k)) {
            return 1;
        }
    }
    return 0;
}

/* the track map's titles (port/remake_tracks.h's source), from the player's own remake files: the Sound Gallery's
 * table (the UI data file: s_UIGallerySoundData, 0x38 a record: +8 the title's label in gallery.msbt, +0x20 "SG_" and
 * the track's file name) and the label's English text. Read on the first ask after each (re)scan */
static RtElf* sGallery;
static const RtSym* sGallerySym;
static int sGalleryTried;

static const char* galleryTitle(const char* file) {
    static char out[256];
    uint64_t n, i;
    if (file == NULL || file[0] == '\0') {
        return NULL;
    }
    if (!sGalleryTried) {
        sGalleryTried = 1;
        sGallery = rtElfLoad("data/data_ui.elf.zst");
        sGallerySym = sGallery != NULL ? rtElfSymSuffix(sGallery, "20s_UIGallerySoundDataE") : NULL;
        if (sGallerySym != NULL && !rtElfCheckTable("data/data_ui.elf.zst", sGallerySym, 0x38, -1)) {
            sGallerySym = NULL;
        }
    }
    if (sGallerySym == NULL) {
        return NULL;
    }
    n = sGallerySym->size / 0x38;
    for (i = 0; i < n; i++) {
        const char* snd = rtElfStr(sGallery, sGallerySym, i * 0x38 + 0x20);
        const char* label = rtElfStr(sGallery, sGallerySym, i * 0x38 + 8);
        if (snd == NULL || label == NULL || strncmp(snd, "SG_", 3) != 0 || !rtNameEq(file, snd + 3)) {
            continue;
        }
        if (portRemakeTextGet(PORT_REMAKE_LANG_EN, "gallery", label, PORT_REMAKE_TAGS_DROP, out, sizeof(out)) > 0) {
            return out;
        }
    }
    return NULL;
}

static void galleryForget(void) {
    if (sGallery != NULL) {
        rtElfFree(sGallery);
    }
    sGallery = NULL;
    sGallerySym = NULL;
    sGalleryTried = 0;
    portRemakeTrackSetNameOf(rtNameOf);          /* (the map's keys: port/remake_names.h) */
    portRemakeTrackSetTitleSource(galleryTitle); /* (the titles are read again, from this folder) */
}

static const char* shownName(const char* name, char out[20]); /* (below: a file's name as the logs give it) */

int portRemakeMusicRescan(void) {
    int readable = 0, i, haveMap;
    declare();
    readFolder();
    galleryForget();
    sScanned = 1;
    sCount = sLoopCount = sAreaCount = sPacked = 0;
    sForced = -1;
    sBattleTrack = -1;
    memset(&sCheck, 0, sizeof(sCheck));
    if (sTracks == NULL) {
        sTracks = calloc(MAX_TRACKS, sizeof(Track));
        sLoops = calloc(MAX_LOOPS, sizeof(Loop));
        if (sTracks == NULL || sLoops == NULL) {
            free(sTracks);
            free(sLoops);
            sTracks = NULL;
            sLoops = NULL;
            sCheck.state = PORT_REMAKE_UNREADABLE;
            return sCheck.state;
        }
    }
    if (sFolder[0] == '\0') {
        sCheck.state = sLost ? PORT_REMAKE_UNREADABLE : PORT_REMAKE_NO_FOLDER;
        return sCheck.state;
    }
    if (rtRemakeVersion() == RT_REMAKE_UNSUPPORTED) {
        /* (another release's files: none of them read; the game's music plays) */
        sCheck.state = PORT_REMAKE_UNSUPPORTED;
        printf("[remake] folder: %s\n", rtRemakeVersionMessage());
        fflush(stdout);
        return sCheck.state;
    }
#ifdef __ANDROID__
    readable = PORT_ANDROID_IS_CONTENT_URI(sFolder) ? walkTree(sFolder) : walk(sFolder, 1);
#else
    readable = walk(sFolder, 1);
#endif
    if (!readable) {
        sCheck.state = PORT_REMAKE_UNREADABLE;
        printf("[remake] folder: %s can't be read\n", sFolder);
        fflush(stdout);
        return sCheck.state;
    }
    dropDuplicates();
    haveMap = readMap();
    for (i = 0; i < sCount; i++) {
        Track* t = &sTracks[i];
        sCheck.files++;
        sCheck.playable += t->playable;
        if (t->playable && t->bgm == 0 && !t->byMap) {
            t->bgm = matchByName(t->name);
        }
        if (t->playable) {
            const PortRemakeTrack* r = portRemakeTrackTitled(t->name);
            t->titleBgm = r != NULL && r->bgm != NULL ? bgmNamed(r->bgm) : 0;
        }
    }
    applyLoops();
    sOnDiscRead = 0; /* (the disc's streams looked up again with each scan) */
    for (i = 1; i < portBgmCount(); i++) {
        if (bgmIsMusic(i)) {
            sCheck.matched += bgmHasAny(i);
            sCheck.tracks++;
        }
    }
    sCheck.packed = sPacked;
    sCheck.state = sCheck.files == 0      ? (sPacked > 0 ? PORT_REMAKE_PACKED : PORT_REMAKE_NO_MUSIC)
                   : sCheck.playable == 0 ? PORT_REMAKE_NOT_MUSIC
                   : sCheck.matched == 0  ? PORT_REMAKE_NO_MATCH
                                          : PORT_REMAKE_OK;
    if (!haveMap && sCheck.playable > 0) {
        writeMap();
    }
    printf("[remake] folder: %d music files, %d playable, %d of the game's tracks matched, %d .txtp loops%s\n",
           sCheck.files, sCheck.playable, sCheck.matched, sLoopCount,
           sPacked > 0 ? ", packed game files left unopened" : "");
    printf("[remake] tracks matched: %d / %d (the game's tracks, not the folder's files)\n", sCheck.matched,
           sCheck.tracks);
    for (i = 1; i < portBgmCount(); i++) {
        /* the game's tracks with none of the remake's to play (the game's own plays), and those not counted */
        if (portBgmName(i)[0] == '\0') {
            continue;
        }
        if (!bgmIsMusic(i)) {
            printf("[remake]   not counted, no stream on the disc: %s\n", portBgmName(i));
        } else if (!bgmHasAny(i)) {
            printf("[remake]   no remake music for: %s (%s)\n", portBgmName(i), portBgmStream(i));
        }
    }
    for (i = 0; i < sCount; i++) {
        const Track* t = &sTracks[i];
        const char* what = !t->playable    ? (t->why != NULL ? t->why : "not music Paper Cut can read")
                           : t->bgm > 0    ? portBgmName(t->bgm)
                           : t->titleBgm > 0 ? "by the map"
                                             : "no track";
        char shown[20];
        printf("[remake]   %s: %s%s\n", shownName(t->name, shown), what, t->byMap ? " (remake_tracks.txt)" : "");
    }
    fflush(stdout);
    return sCheck.state;
}

void portRemakeMusicCheck(PortRemakeCheck* out) {
    if (!sScanned) {
        portRemakeMusicRescan();
    }
    *out = sCheck;
}

/* ---- Other files of the same folder (remake icons: port/settings/features/remake_icons.cpp) ---- */

FILE* portRemakeOpenRead(const char* path) {
    return path != NULL && path[0] != '\0' ? openRead(path) : NULL;
}

/* dir's entry named as the len letters at name, in any case: its real name in out; 0 if none */
static int entryNoCase(const char* dir, const char* name, size_t len, char* out, size_t size) {
    int found = 0;
#ifdef _WIN32
    wchar_t w[1100];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    char pattern[1100];
    snprintf(pattern, sizeof(pattern), "%s/*", dir);
    if (MultiByteToWideChar(CP_UTF8, 0, pattern, -1, w, 1100) <= 0) {
        return 0;
    }
    h = FindFirstFileW(w, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    do {
        char n[260];
        if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, n, sizeof(n), NULL, NULL) > 0 && strlen(n) == len &&
            strncasecmp(n, name, len) == 0) {
            snprintf(out, size, "%s", n);
            found = 1;
        }
    } while (!found && FindNextFileW(h, &fd));
    FindClose(h);
#else
    DIR* d = opendir(dir);
    struct dirent* e;
    if (d == NULL) {
        return 0;
    }
    while (!found && (e = readdir(d)) != NULL) {
        if (strlen(e->d_name) == len && strncasecmp(e->d_name, name, len) == 0) {
            snprintf(out, size, "%s", e->d_name);
            found = 1;
        }
    }
    closedir(d);
#endif
    return found;
}

/* base/rel with each part of rel found in any case (a tree extracted with its names' case changed, read where case
   counts: Linux, a case-sensitive folder); 1 with the path in out */
static int pathNoCase(const char* base, const char* rel, char* out, size_t size) {
    char at[1200], real[260];
    const char* p = rel;
    snprintf(at, sizeof(at), "%s", base);
    while (*p != '\0') {
        const size_t len = strcspn(p, "/");
        if (len > 0) {
            const size_t used = strlen(at);
            if (!entryNoCase(at, p, len, real, sizeof(real)) || used + 1 + strlen(real) >= sizeof(at)) {
                return 0;
            }
            snprintf(at + used, sizeof(at) - used, "/%s", real);
        }
        p += len;
        if (*p == '/') {
            p++;
        }
    }
    snprintf(out, size, "%s", at);
    return 1;
}

static int folderFileIn(const char* rel, char* out, size_t size, int anyCase);

int portRemakeFolderFile(const char* rel, char* out, size_t size) {
    const char* name;
    readFolder();
    if (sFolder[0] == '\0' || rel == NULL || rel[0] == '\0') {
        return 0;
    }
#ifdef __ANDROID__
    if (PORT_ANDROID_IS_CONTENT_URI(sFolder)) {
        /* a picked tree: its listing, by the file's path under it (rel itself, the picked folder being the RomFS
           root, or ".../rel", a folder above it picked: romfs/rel), the shortest such; by its name alone only when
           the listing has no paths. (By the name alone, one language's hint.msbt was whichever language's
           hint.msbt was listed first: the release check read another size and turned the whole remake off.) */
        char* list = treeCopy(sFolder);
        char* line;
        size_t relLen = strlen(rel), best = (size_t)-1;
        int found = 0;
        name = strrchr(rel, '/');
        name = name != NULL ? name + 1 : rel;
        if (list == NULL) {
            return 0;
        }
        for (line = list; *line != '\0';) {
            char* nl = strchr(line, '\n');
            const char *file, *uri, *path;
            if (nl != NULL) {
                *nl = '\0';
            }
            if (treeLine(line, &file, &uri, &path)) {
                const size_t len = strlen(path);
                int hit;
                if (path == file) {
                    hit = strcasecmp(file, name) == 0; /* (no paths listed) */
                } else {
                    hit = len >= relLen && strcasecmp(path + len - relLen, rel) == 0 &&
                          (len == relLen || path[len - relLen - 1] == '/');
                }
                if (hit && len < best) {
                    snprintf(out, size, "%s", uri);
                    best = len;
                    found = 1;
                }
            }
            if (nl == NULL) {
                break;
            }
            line = nl + 1;
        }
        free(list);
        return found;
    }
#else
    (void)name;
#endif
    /* the folder itself (the RomFS root), its romfs folder, or a folder up to three above it (a subfolder such as
       sound picked for the music); then all that again with the names in any case (pathNoCase) */
    return folderFileIn(rel, out, size, 0) || folderFileIn(rel, out, size, 1);
}

static int folderFileIn(const char* rel, char* out, size_t size, int anyCase) {
    char base[1024];
    int up;
    snprintf(base, sizeof(base), "%s", sFolder);
    for (up = 0; up <= 3; up++) {
        static const char* const kInner[] = {"", "romfs/"};
        size_t k;
        char* cut;
        for (k = 0; k < sizeof(kInner) / sizeof(kInner[0]); k++) {
            FILE* f;
            if (!anyCase) {
                snprintf(out, size, "%s/%s%s", base, kInner[k], rel);
            } else {
                char inner[1100];
                snprintf(inner, sizeof(inner), "%s%s", kInner[k], rel);
                if (!pathNoCase(base, inner, out, size)) {
                    continue;
                }
            }
            f = openRead(out);
            if (f != NULL) {
                fclose(f);
                return 1;
            }
        }
        cut = strrchr(base, '/');
        {
            char* back = strrchr(base, '\\');
            if (back != NULL && (cut == NULL || back > cut)) {
                cut = back;
            }
        }
        if (cut == NULL || cut == base) {
            break;
        }
        *cut = '\0';
    }
    out[0] = '\0';
    return 0;
}

/* portRemakeFolderEach: a plain folder's files, each by its path under the RomFS root (rel0: its first byte) */
static int eachIn(char* path, size_t rel0, int depth, void (*fn)(const char*, void*), void* user) {
    int n = 0;
    const size_t len = strlen(path);
#ifdef _WIN32
    wchar_t w[1100];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    snprintf(path + len, 1200 - len, "/*");
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1100) <= 0) {
        path[len] = '\0';
        return 0;
    }
    path[len] = '\0';
    h = FindFirstFileW(w, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    do {
        char name[260];
        if (fd.cFileName[0] == L'.' ||
            WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof(name), NULL, NULL) <= 0) {
            continue;
        }
        snprintf(path + len, 1200 - len, "/%s", name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < DEPTH && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                n += eachIn(path, rel0, depth + 1, fn, user);
            }
        } else {
            fn(path + rel0, user);
            n++;
        }
        path[len] = '\0';
    } while (FindNextFileW(h, &fd));
    FindClose(h);
#else
    DIR* d = opendir(path);
    struct dirent* e;
    if (d == NULL) {
        return 0;
    }
    while ((e = readdir(d)) != NULL) {
        struct stat st;
        if (e->d_name[0] == '.') {
            continue;
        }
        snprintf(path + len, 1200 - len, "/%s", e->d_name);
        if (lstat(path, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                if (depth < DEPTH) {
                    n += eachIn(path, rel0, depth + 1, fn, user);
                }
            } else if (S_ISREG(st.st_mode)) {
                fn(path + rel0, user);
                n++;
            }
        }
        path[len] = '\0';
    }
    closedir(d);
#endif
    return n;
}

int portRemakeFolderEach(const char* root, void (*fn)(const char* rel, void* user), void* user) {
    static const char kKnown[] = "data/data_ui.elf.zst"; /* (a file every remake copy has: where the root is) */
    char path[1200];
    if (fn == NULL) {
        return 0;
    }
    if (root == NULL || root[0] == '\0') {
        size_t len;
        readFolder();
        if (sFolder[0] == '\0') {
            return 0;
        }
#ifdef __ANDROID__
        if (PORT_ANDROID_IS_CONTENT_URI(sFolder)) { /* the tree's listing: the known file's path says the root */
            char* list = treeCopy(sFolder);
            char* line;
            char prefix[1024] = "";
            int found = 0, n = 0, pass;
            if (list == NULL) {
                return 0;
            }
            for (pass = 0; pass < 2; pass++) {
                char* copy = pass == 0 ? strdup(list) : list;
                for (line = copy; line != NULL && *line != '\0';) {
                    char* nl = strchr(line, '\n');
                    const char *file, *uri, *rel;
                    if (nl != NULL) {
                        *nl = '\0';
                    }
                    if (treeLine(line, &file, &uri, &rel) && rel != file) {
                        const size_t l = strlen(rel), k = sizeof(kKnown) - 1;
                        if (pass == 0 && l >= k && strcmp(rel + l - k, kKnown) == 0 &&
                            (l == k || rel[l - k - 1] == '/') && (!found || l - k < strlen(prefix))) {
                            snprintf(prefix, sizeof(prefix), "%.*s", (int)(l - k), rel);
                            found = 1;
                        } else if (pass == 1 && found && strncmp(rel, prefix, strlen(prefix)) == 0) {
                            fn(rel + strlen(prefix), user);
                            n++;
                        }
                    }
                    line = nl != NULL ? nl + 1 : NULL;
                }
                if (pass == 0) {
                    free(copy);
                }
                if (!found) {
                    break;
                }
            }
            free(list);
            return n;
        }
#endif
        if (!portRemakeFolderFile(kKnown, path, sizeof(path))) {
            return 0;
        }
        len = strlen(path);
        if (len <= sizeof(kKnown)) {
            return 0;
        }
        path[len - (sizeof(kKnown) - 1) - 1] = '\0'; /* (and its '/') */
    } else {
        snprintf(path, sizeof(path), "%s", root);
    }
    return eachIn(path, strlen(path) + 1, 0, fn, user);
}

void portRemakeMusicSetFolder(const char* path) {
    char file[1100];
    readFolder();
    snprintf(sFolder, sizeof(sFolder), "%s", path != NULL ? path : "");
    snprintf(sStored, sizeof(sStored), "%s", sFolder);
    sLost = 0;
#ifdef REMAKE_IOS
    if (sFolder[0] != '\0') {
        static char mark[STORED_MAX];
        if (portIosFolderBookmark(sFolder, mark, sizeof(mark) - 10)) {
            snprintf(sStored, sizeof(sStored), "bookmark:%s", mark);
        } else {
            printf("[remake] no bookmark for the folder: it reads now, but must be picked again after a restart\n");
        }
    }
#endif
    userFile(file, sizeof(file), "remake_music_folder.txt");
    portFileWriteAll(file, sStored, strlen(sStored));
    printf("[remake] folder picked: %s\n", sFolder[0] != '\0' ? sFolder : "(none)");
    fflush(stdout);
    if (sFolder[0] == '\0') {
        sFolderRead = 0; /* (the default folder, if there is one) */
        readFolder();
    }
    portRemakeMusicRescan();
    /* the room scripts' reader lets go of the old folder's rows and reads again on the next ask (one picked after
     * boot: the new folder's) */
    portRemakeScriptRestart();
}

/* Soundtrack "The remake's and the game's, by area" (remake_music 2): the remake's in these areas (and their
   battles), the game's elsewhere: about half each, the same every time */
static int areaTakesRemake(const char* map) {
    static const char* const kRemake[] = {"hei", "nok", "gon", "tou", "muj", "dou", "bom", "moo", "aji", "jon"};
    size_t i;
    if (map == NULL || map[0] == '\0') {
        return 0;
    }
    for (i = 0; i < sizeof(kRemake) / sizeof(kRemake[0]); i++) {
        if (strncmp(map, kRemake[i], 3) == 0) {
            return 1;
        }
    }
    return 0;
}

int portRemakeMusicOn(void) {
    declare();
    if (!*sOn || !portLabOn("remake_music")) {
        return 0;
    }
    if (!sScanned) {
        portRemakeMusicRescan();
    }
    return sCheck.playable > 0;
}

/* ---- Why it isn't playing, said in the game ----
   The Soundtrack set to the remake's with nothing of it to play (no folder, its access lost, no music in it,
   another release's files) played the game's own music without a word: the player only heard that it wasn't the
   remake's. The first track after that says why, at the top of the screen, once for each reason a run. The words
   are the Remake music page's own (music.cpp remakeStatus: the same keys, the same translations). */
#define WHY_FRAMES 300
static int sWhyFrames;
static int sWhyState = -1;
static int sWhyTold[8]; /* (by PORT_REMAKE_* state: told this run) */

static const char* whyText(int state) {
    switch (state) {
    case PORT_REMAKE_NO_FOLDER:
        return "No folder picked.";
    case PORT_REMAKE_UNREADABLE:
        return "That folder can't be read. Pick it again.";
    case PORT_REMAKE_NO_MUSIC:
        return "No remake music in that folder. Pick the folder with the extracted music.";
    case PORT_REMAKE_PACKED:
        return "That folder has packed game files, which Paper Cut never opens. Pick the folder with the music "
               "already extracted from your copy.";
    case PORT_REMAKE_NOT_MUSIC:
        return "The files in that folder aren't music Paper Cut can read. Pick the folder with the extracted music.";
    case PORT_REMAKE_UNSUPPORTED:
        return rtRemakeVersionMessage();
    default:
        return NULL;
    }
}

/* the remake's soundtrack chosen, a track starting, and none of the remake's music to play: why, posted */
static void tellWhy(void) {
    const int state = sCheck.state;
    const char* why = whyText(state);
    if (why == NULL || state < 0 || state >= (int)(sizeof(sWhyTold) / sizeof(sWhyTold[0])) || sWhyTold[state]) {
        return;
    }
    sWhyTold[state] = 1;
    sWhyState = state;
    sWhyFrames = WHY_FRAMES;
    printf("[remake] soundtrack: the remake's chosen, none of it to play (%s): the game's own music plays; "
           "said on screen\n", why);
    fflush(stdout);
}

void portRemakeMusicFrame(void) {
    const char* why;
    if (sWhyFrames <= 0 || portMenuOpen()) {
        return; /* (not over a menu: it waits until the menu is closed) */
    }
    sWhyFrames--;
    why = whyText(sWhyState);
    if (why == NULL) {
        sWhyFrames = 0;
        return;
    }
    portUiPostNotice("remake_music_why", PORT_UI_AT_TOP, PORT_UI_ENGLISH | PORT_UI_SOUND,
                     "The remake's music isn't playing, so the game's own plays.");
    portUiPostNotice("remake_music_why2", PORT_UI_AT_TOP, PORT_UI_ENGLISH, why);
}

/* ---- The jukebox ---- */

int portRemakeMusicTrackCount(void) {
    if (!sScanned) {
        portRemakeMusicRescan();
    }
    return sCount;
}

const char* portRemakeMusicTrackName(int i) {
    if (i >= 0 && i < sCount) {
        const PortRemakeTrack* r = portRemakeTrackTitled(sTracks[i].name);
        return r != NULL && r->title != NULL ? r->title : sTracks[i].name; /* (a title as the remake writes it) */
    }
    return "";
}

int portRemakeMusicTrackBgm(int i) {
    return i >= 0 && i < sCount ? (sTracks[i].bgm > 0 ? sTracks[i].bgm : sTracks[i].titleBgm) : 0;
}

void portRemakeMusicJukeboxPlay(int i) {
    int carrier, k;
    if (i < 0 || i >= sCount || !sTracks[i].playable) {
        return;
    }
    carrier = portRemakeMusicTrackBgm(i);
    for (k = 1; carrier <= 0 && k < portBgmCount(); k++) {
        if (strncmp(portBgmName(k), "BGM_STG", 7) == 0) {
            carrier = k; /* (a file with no track of its own: on a field track's stream, which loops) */
        }
    }
    if (carrier <= 0) {
        return;
    }
    sForced = i;
    sForcedBgm = carrier;
    printf("[remake] jukebox: %s\n", sTracks[i].name);
    portJukeboxPlay(carrier);
}

/* ---- Playing (music_pc.c) ---- */

/* the playable track named as t's file with "_<part>" after it ("BGM_X_opus" and "Win": BGM_X_Win_opus; any
   case), or NULL. A file named by its key (the key of its whole name) finds its part's file by the key the map's
   row gives the part's name (exact case) */
static const Track* partOf(const Track* t, const char* part) {
    char want[160], have[96];
    size_t n;
    int k;
    if (t == NULL || part == NULL) {
        return NULL;
    }
    if (strlen(t->name) == 18 && rtNameHasKey(t->name)) {
        char tail[64];
        int r;
        snprintf(tail, sizeof(tail), "_%s_opus", part);
        for (r = 0; r < portRemakeTrackCount(); r++) {
            const PortRemakeTrack* e = portRemakeTrackAt(r);
            char key[20];
            if (e->file == NULL || !portRemakeNameIs(e, t->name)) {
                continue;
            }
            portRemakeFileKeyTail(e->file, tail, key);
            for (k = 0; k < sCount; k++) {
                if (sTracks[k].playable && &sTracks[k] != t && strcmp(sTracks[k].name, key) == 0) {
                    return &sTracks[k];
                }
            }
        }
        return NULL;
    }
    portRemakeFileKey(t->name, want, sizeof(want));
    n = strlen(want);
    portRemakeTitleKey(part, want + n, sizeof(want) - n);
    for (k = 0; k < sCount; k++) {
        if (!sTracks[k].playable || &sTracks[k] == t) {
            continue;
        }
        portRemakeFileKey(sTracks[k].name, have, sizeof(have));
        if (strcmp(have, want) == 0) {
            return &sTracks[k];
        }
    }
    return NULL;
}

/* the game's battle music (a fight's own, which ends in BGM_BATTLE_WIN1/2) */
static int isBattleMusic(const char* n) {
    return strncmp(n, "BGM_ZAKO_BATTLE", 15) == 0 || strncmp(n, "BGM_BOSS_", 9) == 0 ||
           strncmp(n, "BGM_CHUBOSS_", 12) == 0 || strncmp(n, "BGM_KOBOSS_", 11) == 0;
}

/* the player's own word for game track id in room map (remake_tracks.txt), or NULL */
static const Track* playerPick(int id, const char* map) {
    int k;
    for (k = 0; k < sAreaCount; k++) {
        if (sAreaLines[k].bgm == id && sTracks[sAreaLines[k].track].playable &&
            portRemakeAreaHas(sAreaLines[k].areas, map)) {
            return &sTracks[sAreaLines[k].track];
        }
    }
    for (k = 0; k < sCount; k++) {
        if (sTracks[k].bgm == id && sTracks[k].byMap && sTracks[k].playable) {
            return &sTracks[k];
        }
    }
    return NULL;
}

/* the remake's track for game track id in room map, in the order the player's word, then the area's, wins */
static const Track* pick(int id, const char* map) {
    const char* name = portBgmName(id);
    const Track* t;
    if ((t = playerPick(id, map)) != NULL) {
        return t;
    }
    if ((t = trackForEntry(portRemakeEntryFor(name, map, 1))) != NULL) {
        return t;
    }
    if ((t = trackFor(id)) != NULL) {
        return t;
    }
    return trackForEntry(portRemakeEntryFor(name, map, 0));
}

/* a file's name as the logs and the playing track's name give it: a remake file the map names, as the key of its
   whole name (rows match the keys: port/remake_names.h); any other file (the player's own, a key already) as it is */
static const char* shownName(const char* name, char out[20]) {
    char k[20], have[20];
    int r;
    if (name == NULL || rtNameHasKey(name)) {
        return name;
    }
    rtNameKey(name, k);
    for (r = 0; r < portRemakeTrackCount(); r++) {
        const PortRemakeTrack* e = portRemakeTrackAt(r);
        if (e->file == NULL) {
            continue;
        }
        portRemakeFileKeyTail(e->file, "_opus", have);
        if (strcmp(have, k) == 0 || strcmp(e->file, k) == 0) {
            memcpy(out, k, sizeof(k));
            return out;
        }
    }
    return name;
}

int portRemakeMusicFor(int id, const char* map, char* path, size_t pathSize, char* name, size_t nameSize) {
    const Track* t = NULL;
    const int forced = sForced;
    char key[20];
    const char* bgm;
    int battle, win, jukebox = 0;
    sForced = -1;
    if (!portRemakeMusicOn() || id <= 0 || id >= portBgmCount()) {
        if (*sOn != 0 && portLabOn("remake_music") && id > 0 && id < portBgmCount() && !portRemakeLookHeld()) {
            tellWhy(); /* (chosen, but nothing of it to play: said once, not silently the game's own) */
        }
        return 0;
    }
    bgm = portBgmName(id);
    battle = isBattleMusic(bgm);
    win = strcmp(bgm, "BGM_BATTLE_WIN1") == 0 || strcmp(bgm, "BGM_BATTLE_WIN2") == 0;
    if (battle || strncmp(bgm, "BGM_STG", 7) == 0 || strncmp(bgm, "BGM_EVT_", 8) == 0 ||
        strncmp(bgm, "BGM_M_", 6) == 0) {
        sBattleTrack = -1; /* (a fight's music, or the field's: what a win after it follows is new) */
    }
    if (forced >= 0 && forced < sCount && id == sForcedBgm) {
        t = &sTracks[forced];
        jukebox = 1;
    }
    if (t == NULL && *sOn == 2 && !areaTakesRemake(map)) {
        return 0; /* (by area: the game's own here) */
    }
    if (t == NULL && portRemakeLookHeld()) {
        /* the live remake toggle's GameCube look (port/remake_toggle.h): the game's own from this track on; a
           jukebox pick above still plays */
        printf("[remake look] music: the game's %s\n", portBgmName(id));
        fflush(stdout);
        return 0;
    }
    if (t == NULL && win && sBattleTrack >= 0 && sBattleTrack < sCount && playerPick(id, map) == NULL) {
        /* the fight's own win jingle, as the remake's battle table gives each fight's music one: the boss's
           after a boss (the area's battle theme's after a usual fight is the area's line's too) */
        t = partOf(&sTracks[sBattleTrack], "Win");
    }
    if (t == NULL) {
        t = pick(id, map);
    }
    if (battle && t != NULL && !jukebox) {
        sBattleTrack = (int)(t - sTracks);
    }
    if (t == NULL) {
        /* the same stream under another of the game's names (a place's BGM_M_ copy: the place's track whose stream
           it is; not by its name, which for a few points at another place's) */
        t = pickTwin(id, map);
    }
    if (t == NULL) {
        return 0;
    }
    snprintf(path, pathSize, "%s", t->path);
    snprintf(name, nameSize, "Remake: %s", shownName(t->name, key));
    return 1;
}

static const Track* trackAt(const char* path) {
    int i;
    for (i = 0; i < sCount; i++) {
        if (strcmp(sTracks[i].path, path) == 0) {
            return &sTracks[i];
        }
    }
    return NULL;
}

int portRemakeMusicPart(const char* path, const char* part, char* out, size_t size) {
    const Track* p;
    if (path == NULL || path[0] == '\0' || !sScanned) {
        return 0;
    }
    p = partOf(trackAt(path), part);
    if (p == NULL || size == 0) {
        return 0;
    }
    snprintf(out, size, "%s", p->path);
    return 1;
}

int portRemakeMusicThinkTimes(int partner, float* delayMs, float* fadeMs) {
    float d, f;
    if (!rvDataLoad()) {
        return 0;
    }
    d = rsDefine(rtNameOf(partner ? "#h9c39c3aa899afbce" : "#he1700617f139338a"), -1.f);
    f = rsDefine(rtNameOf("#h8073edfb4c468fd3"), -1.f);
    if (d < 0.f || f < 0.f) {
        return 0;
    }
    *delayMs = d;
    *fadeMs = f;
    return 1;
}

int portRemakeMusicIsFile(const char* path) {
    char base[64];
    const char* slash;
    const char* sep;
    int kind;
    if (path == NULL || path[0] == '\0') {
        return 0;
    }
    if (!sScanned && strncmp(path, "content://", 10) == 0) {
        portRemakeMusicRescan(); /* (a save state's file, before anything looked at the folder) */
    }
    if (trackAt(path) != NULL) {
        return 1;
    }
    sep = strrchr(path, ID_SEP);
    slash = strrchr(path, '/');
    if (sep != NULL) {
        /* "<archive>.bars|<sound>" */
        char file[600];
        const size_t len = (size_t)(sep - path);
        if (len >= sizeof(file)) {
            return 0;
        }
        memcpy(file, path, len);
        file[len] = '\0';
        slash = strrchr(file, '/');
        return splitName(slash != NULL ? slash + 1 : file, base, sizeof(base)) == KIND_BARS;
    }
    kind = splitName(slash != NULL ? slash + 1 : path, base, sizeof(base));
    return kind == KIND_OPUS || kind == KIND_NX;
}

/* ---- The stream: Switch Opus, or a BFSTM / BWAV (a BARS sound's too) ---- */

/* The remake's sound archive (sound/sound.bfsar beside the music, port/include/port/nx_sound_archive.h), for its
   streams' loops: the remake's Opus files carry none of their own. Opened once per folder (game thread). */
static NxSar* sSar;
static char sSarFolder[1024];
static int sSarTried;

static FILE* sarOpen(const char* rel, void* user) {
    char path[1200];
    (void)user;
    return portRemakeFolderFile(rel, path, sizeof(path)) ? openRead(path) : NULL;
}

static NxSar* soundArchive(void) {
    char why[160];
    readFolder();
    if (sSarTried && strcmp(sFolder, sSarFolder) == 0) {
        return sSar;
    }
    portNxSarClose(sSar);
    sSar = NULL;
    sSarTried = 1;
    snprintf(sSarFolder, sizeof(sSarFolder), "%s", sFolder);
    if (sFolder[0] != '\0') {
        sSar = portNxSarOpen(sarOpen, NULL, why, sizeof(why));
        printf("[remake] music loops: %s%s\n", sSar != NULL ? "the sound archive's" : "none from a sound archive: ",
               sSar != NULL ? "" : why);
        fflush(stdout);
    }
    return sSar;
}

/* the archive's loop for the file at path ("<dir>/X_opus.opus", "<dir>/X_opus_f.opus": its stream sound X) into
   info: set when it loops, info->once when it plays once */
static void archiveLoop(const char* path, PortRemakeStreamInfo* info) {
    static const char* const kTail[] = {"_opus_f", "_opus"};
    char base[96];
    const char* slash = strrchr(path, '/');
    const char* back = strrchr(path, '\\');
    NxSar* sar;
    unsigned start = 0, end = 0;
    size_t n, k;
    int index, r;
    if (back != NULL && (slash == NULL || back > slash)) {
        slash = back;
    }
    if (strchr(path, ID_SEP) != NULL || splitName(slash != NULL ? slash + 1 : path, base, sizeof(base)) != KIND_OPUS ||
        (sar = soundArchive()) == NULL) {
        return;
    }
    n = strlen(base);
    for (k = 0; k < sizeof(kTail) / sizeof(kTail[0]); k++) {
        const size_t t = strlen(kTail[k]);
        if (n > t && strcasecmp(base + n - t, kTail[k]) == 0) {
            base[n - t] = '\0';
            break;
        }
    }
    index = portNxSarFind(sar, base);
    r = index >= 0 ? portNxSarStreamLoop(sar, index, &start, &end) : -1;
    if (r == 0) {
        info->once = 1;
    } else if (r == 1 && start < info->length) {
        info->loopStart = start;
        info->loopEnd = end < info->length ? end : info->length;
    }
}

/* The remake's music in stem groups: some of its music is several Opus files started together, in step (its sound
   data's stem groups). A piece's stems, one per group of instruments: Rogueport's lead line alone, silent for bars
   at a time, plays with the stem that carries the band; a fanfare over its music's start. Each row
   (remake_sound_tables_pc.c, read from the player's files): a file, a member that plays with it, and that member's
   volume over the file's. A member that plays once (its sound archive says so) is laid over the start and then
   stops; the rest loop with the file. A battle's intro is laid over its music's start the same way
   (portRemakeMusicStreamOverlay): the music begins with 1.7 s of silence under the intro's last notes. */
#define STEMS_MAX 6
/* (the stems, the pieces' own volumes and the ducking come from remake_sound_tables_pc.c, read from the player's
   files: rsStem, rsFileVolume, rsDuckMusic, rsDuckKindsFor) */

/* the remake's name for the Switch Opus music file at path ("<dir>/BGM_X_opus.opus" -> "BGM_X") into base; 0: not
   one */
static int musicName(const char* path, char* base, size_t size) {
    const char* slash = strrchr(path, '/');
    const char* back = strrchr(path, '\\');
    size_t n;
    static const char kTail[] = "_opus";
    if (back != NULL && (slash == NULL || back > slash)) {
        slash = back;
    }
    if (splitName(slash != NULL ? slash + 1 : path, base, size) != KIND_OPUS) {
        return 0;
    }
    n = strlen(base);
    if (n > sizeof(kTail) - 1 && strcasecmp(base + n - (sizeof(kTail) - 1), kTail) == 0) {
        base[n - (sizeof(kTail) - 1)] = '\0';
    }
    return 1;
}

/* the remake's volume for the music file at path, 1 when it has none */
static float fileVolume(const char* path) {
    char base[96];
    size_t i;
    if (!musicName(path, base, sizeof(base))) {
        return 1.f;
    }
    return rvDataLoad() ? rsFileVolume(base) : 1.f;
}


static volatile unsigned sDuckNow; /* (the kinds the remake's sounds fire now; set by the game thread) */

unsigned portRemakeDuckKindsFor(const char* sound) {
    size_t i;
    if (sound == NULL) {
        return 0;
    }
    return rvDataLoad() ? rsDuckKindsFor(sound) : 0;
}

void portRemakeMusicDuck(unsigned kinds) {
    sDuckNow = kinds;
}

/* ---- Rogueport's town stems ----
   The town's five stems (A, B, C, D and the harbour's) start together and each one's volume follows where Mario is,
   over a fade. The street: A and B. Podley's (the inn's doors): C alone. The shops: D alone; out to the street A and
   B again, out of Westside Goods' back door to the back alley B alone. gor_00 after Fair Winds: the harbour stem
   alone. Door changes fade over TOWN_FADE_MS, a room's entry takes its state at once. C, D and the harbour stem play
   at their stem groups' volume, A and B at theirs. The back alley (A out, B on, over TOWN_FADE_MS; off: A and B on):
   in gor_01 and gor_02 it follows the game's own camera roads, front and back (gor_01 C_mae / C_oku, gor_02
   C_ground_ma / C_ground_ok: mae front, oku back: kTownCurves). gor_03: rolling out of the Toads' house into the
   alley (the game's door_data_04_roll) turns it on, rolling into the Koopas' house (door_data_03_roll) off. The
   lottery board's dips (A and B to a volume, C and D out) and the bar quest's (stem C to 0.5 and back) come from the
   room scripts (portEvtRemakeTown). Not here yet: gor_03's alley camera (which of the game's curves is the alley
   needs a look in the game). The stems' file names are keys (port/remake_names.h). */
enum { TOWN_A, TOWN_B, TOWN_C, TOWN_D, TOWN_HARBOR, TOWN_STEMS };
#define TOWN_FADE_MS 1650.f
#define KEEP -1.f
static const char* const kTownFile[TOWN_STEMS] = {"#he03a73a4ee66f031", "#he03a70a4ee66eb18", "#he03a71a4ee66eccb",
                                                  "#he03a76a4ee66f54a", "#h92eed9279d0e9362"};
static const float kTownField[TOWN_STEMS] = {1.f, 1.f, 0.f, 0.f, 0.f};
static const float kTownHarbor[TOWN_STEMS] = {0.f, 0.f, 0.f, 0.f, 1.f};
/* the game's house doors (their map objects) and the stems' states in and out: gor_01's item shop (house 02
   downstairs) and badge shop (upstairs), Podley's (house 03, both floors), gor_03's Westside Goods (the street and
   the back alley) */
static const struct {
    const char* map;
    const char* door;
    float in[TOWN_STEMS], out[TOWN_STEMS];
} kTownDoors[] = {
    {"gor_01", "S_ie_02_f1_doa", {0.f, 0.f, KEEP, 1.f, KEEP}, {1.f, 1.f, KEEP, 0.f, KEEP}},
    {"gor_01", "S_ie_02_f2_doaD", {0.f, 0.f, KEEP, 1.f, KEEP}, {1.f, 1.f, KEEP, 0.f, KEEP}},
    {"gor_01", "S_ie_03_f1_doa", {0.f, 0.f, 1.f, KEEP, KEEP}, {1.f, 1.f, 0.f, KEEP, KEEP}},
    {"gor_01", "S_ie_03_f21_doa", {0.f, 0.f, 1.f, KEEP, KEEP}, {1.f, 1.f, 0.f, KEEP, KEEP}},
    {"gor_03", "S_i01_doa_m", {0.f, 0.f, KEEP, 1.f, KEEP}, {1.f, 1.f, KEEP, 0.f, KEEP}},
    {"gor_03", "S_i01_doa_o", {0.f, 0.f, KEEP, 1.f, KEEP}, {0.f, 1.f, KEEP, 0.f, KEEP}},
    /* (the roll doors, by their hit: they share their houses' map objects) out of the Toads' house into the alley:
       the back alley on; in from it to the Koopas': off) */
    {"gor_03", "A_ie_04_rol", {KEEP, KEEP, KEEP, KEEP, KEEP}, {0.f, 1.f, KEEP, KEEP, KEEP}},
    {"gor_03", "A_ie_03_rol", {1.f, 1.f, KEEP, KEEP, KEEP}, {KEEP, KEEP, KEEP, KEEP, KEEP}},
};
/* the back alley by the camera's road curve (1 on, 0 off; the others keep it) */
static const struct {
    const char* map;
    const char* curve;
    int ura;
} kTownCurves[] = {
    {"gor_01", "C_oku", 1},       {"gor_01", "C_mae", 0},       {"gor_01", "C_mae_02", 0},
    {"gor_02", "C_ground_ok", 1}, {"gor_02", "C_ground_ma", 0}, {"gor_02", "C_ground_mi", 0},
};
static const float kTownUraOn[TOWN_STEMS] = {0.f, 1.f, KEEP, KEEP, KEEP};
static const float kTownUraOff[TOWN_STEMS] = {1.f, 1.f, KEEP, KEEP, KEEP};
static volatile float sTownWant[TOWN_STEMS] = {1.f, 1.f, 0.f, 0.f, 0.f};
static volatile float sTownFadeMs;
static volatile unsigned sTownSerial = 1; /* (bumped after each change; a stream catches up when it differs) */
static char sTownDoor[32], sTownHit[32];

static void townSet(const float* v, float fadeMs) {
    int i;
    for (i = 0; i < TOWN_STEMS; i++) {
        if (v[i] >= 0.f) {
            sTownWant[i] = v[i];
        }
    }
    sTownFadeMs = fadeMs;
    __atomic_add_fetch(&sTownSerial, 1u, __ATOMIC_RELEASE);
}

void portRemakeMusicDoor(const char* mapobj, const char* hit) {
    snprintf(sTownDoor, sizeof(sTownDoor), "%s", mapobj != NULL ? mapobj : "");
    snprintf(sTownHit, sizeof(sTownHit), "%s", hit != NULL ? hit : "");
}

static int sTownHarborNow; /* (the room plays the harbour stem alone) */

void portRemakeMusicTownFrame(const char* room, int in, int fairWinds, const char* curve) {
    static char map[16], road[32];
    static int inside, ura;
    const char* now = room != NULL ? room : "";
    const char* bar;
    size_t i;
    /* (the curve's own name: the file's are "|MarioSt_CameraRoad|C_oku") */
    curve = curve != NULL ? curve : "";
    bar = strrchr(curve, '|');
    curve = bar != NULL ? bar + 1 : curve;
    if (strncmp(now, map, sizeof(map)) != 0) {
        snprintf(map, sizeof(map), "%s", now);
        snprintf(road, sizeof(road), "%s", curve);
        inside = in;
        ura = 0;
        sTownHarborNow = strcmp(map, "gor_00") == 0 && fairWinds;
        townSet(sTownHarborNow ? kTownHarbor : kTownField, 0.f);
        return;
    }
    if (strncmp(curve, road, sizeof(road)) != 0) {
        static int log = -1;
        if (log < 0) {
            log = getenv("TTYD_MUSIC_LOG") != NULL && getenv("TTYD_MUSIC_LOG")[0] != '\0';
        }
        snprintf(road, sizeof(road), "%s", curve);
        if (log && strncmp(map, "gor_", 4) == 0) { /* (tests: which of the room's camera roads the camera is on) */
            printf("[remake] town: %s camera road %s%s\n", map, curve, in ? " (inside)" : "");
            fflush(stdout);
        }
        for (i = 0; !in && i < sizeof(kTownCurves) / sizeof(kTownCurves[0]); i++) {
            if (strcmp(map, kTownCurves[i].map) == 0 && strcmp(curve, kTownCurves[i].curve) == 0) {
                if (kTownCurves[i].ura != ura) { /* (PlayerControlMaeOku_Core: only a change) */
                    ura = kTownCurves[i].ura;
                    townSet(ura ? kTownUraOn : kTownUraOff, TOWN_FADE_MS);
                    if (log) {
                        printf("[remake] town: back alley %s (%s)\n", ura ? "on" : "off", curve);
                        fflush(stdout);
                    }
                }
                break;
            }
        }
    }
    if (in == inside) {
        return;
    }
    inside = in;
    for (i = 0; i < sizeof(kTownDoors) / sizeof(kTownDoors[0]); i++) {
        if (strcmp(map, kTownDoors[i].map) == 0 &&
            (strcmp(sTownDoor, kTownDoors[i].door) == 0 || strcmp(sTownHit, kTownDoors[i].door) == 0)) {
            const float* v = in ? kTownDoors[i].in : kTownDoors[i].out;
            townSet(v, TOWN_FADE_MS);
            if (v[TOWN_A] >= 0.f || v[TOWN_B] >= 0.f) {
                ura = v[TOWN_A] == 0.f && v[TOWN_B] > 0.f; /* (the street or the alley, as the doors leave it) */
            }
            return;
        }
    }
}

/* CALL(portEvtRemakeTown, PORT_TOWN_*, FLOAT(volume), fade ms) from the town's room scripts:
   PORT_TOWN_FIELD_VOLUME sets A and B, or the harbour stem at gor_00 after Fair Winds, to the volume, the others
   out; PORT_TOWN_STEM_C sets stem C's volume over the fade */
int portEvtRemakeTown(EventEntry* event, int isFirstCall) {
    EvtWord* args = event->args;
    const int kind = evtGetValue(event, args[0]);
    const float vol = evtGetFloat(event, args[1]);
    const float fade = (float)evtGetValue(event, args[2]);
    float v[TOWN_STEMS];
    int k;
    (void)isFirstCall;
    for (k = 0; k < TOWN_STEMS; k++) {
        v[k] = KEEP;
    }
    if (kind == PORT_TOWN_FIELD_VOLUME) {
        for (k = 0; k < TOWN_STEMS; k++) {
            v[k] = 0.f;
        }
        if (sTownHarborNow) {
            v[TOWN_HARBOR] = vol;
        } else {
            v[TOWN_A] = v[TOWN_B] = vol;
        }
    } else if (kind == PORT_TOWN_STEM_C) {
        v[TOWN_C] = vol;
    }
    townSet(v, fade);
    return EVT_RETURN_DONE;
}

typedef struct Stream {
    NxOpus* opus;
    NxAudio* nx;
    NxOpus* stem[STEMS_MAX]; /* (the others, mixed in at the same frame) */
    float stemVol[STEMS_MAX]; /* (each one's gain in the mix: its own volume) */
    unsigned char stemOnce[STEMS_MAX]; /* (laid over the start: stops at its end, or at a seek back) */
    int stems;
    unsigned pos; /* the file's frame */
    int rate;
    short* stemBuf;
    int* stemAcc;
    int stemBufFrames;
    float ownVol; /* (the file's own volume) */
    int duck;     /* (the remake's duck kind for this file, -1 none: rsDuckMusic) */
    float duckVol, duckFadeMs, duckBackMs; /* (its volume, fade and the way back's fade) */
    float duckGain; /* (where its duck is now: 1 none) */
    int town;     /* (Rogueport's town music: the file is its stem A and the stems its other four) */
    signed char townOf[STEMS_MAX]; /* (each stem's TOWN_*, -1 none) */
    float townGain[TOWN_STEMS], townFrom[TOWN_STEMS], townTo[TOWN_STEMS];
    unsigned townPos, townLen, townSerial; /* (the fade's frame and length; sTownSerial it follows) */
} Stream;

/* the town's stem gains now (at the fade's frame pos), into g */
static void townAt(const Stream* s, unsigned pos, float* g) {
    int k;
    for (k = 0; k < TOWN_STEMS; k++) {
        g[k] = pos >= s->townLen ? s->townTo[k]
                                 : s->townFrom[k] + (s->townTo[k] - s->townFrom[k]) * (float)pos / (float)s->townLen;
    }
}

/* (mixer) a change of sTownWant: from where the gains are, toward it over its fade */
static void townFollow(Stream* s) {
    const unsigned serial = __atomic_load_n(&sTownSerial, __ATOMIC_ACQUIRE);
    int k;
    if (!s->town || serial == s->townSerial) {
        return;
    }
    s->townSerial = serial;
    townAt(s, s->townPos, s->townGain);
    for (k = 0; k < TOWN_STEMS; k++) {
        s->townFrom[k] = s->townGain[k];
        s->townTo[k] = sTownWant[k];
    }
    s->townPos = 0;
    s->townLen = (unsigned)(sTownFadeMs * (float)(s->rate > 0 ? s->rate : 48000) / 1000.f);
}

/* the file's duck (rsDuckMusic), if its sounds fire it: its gain eased toward the rule's volume over the rule's fade,
   and back to 1 over the way back's */
static void duckApply(Stream* s, short* out, int frames) {
    int i;
    float target, step;
    if (s->duck < 0 || frames <= 0) {
        return;
    }
    if (sDuckNow & (1u << s->duck)) {
        target = s->duckVol;
        step = s->duckFadeMs;
    } else {
        target = 1.f;
        step = s->duckBackMs;
    }
    if (s->duckGain == 1.f && target == 1.f) {
        return;
    }
    /* (per frame: the whole distance, 1 - volume, over the fade) */
    step = step > 0.f ? (1.f - s->duckVol) * 1000.f / (step * (float)(s->rate > 0 ? s->rate : 48000))
                      : 1.f;
    for (i = 0; i < frames; i++) {
        if (s->duckGain < target) {
            s->duckGain = s->duckGain + step > target ? target : s->duckGain + step;
        } else if (s->duckGain > target) {
            s->duckGain = s->duckGain - step < target ? target : s->duckGain - step;
        }
        out[i * 2] = (short)((float)out[i * 2] * s->duckGain);
        out[i * 2 + 1] = (short)((float)out[i * 2 + 1] * s->duckGain);
    }
}

/* the remake's duck for the music file at path into s (s->duck its kind, -1 none) */
static void duckFor(Stream* s, const char* path) {
    char base[96];
    int kind;
    s->duck = -1;
    if (musicName(path, base, sizeof(base)) && rvDataLoad() &&
        rsDuckMusic(base, &kind, &s->duckVol, &s->duckFadeMs, &s->duckBackMs) && kind >= 0 && kind < 32) {
        s->duck = kind;
    }
}

/* member's file opened beside file (its folder's <member>_opus.opus) into s at gain vol;
   once: laid over the start (else the remake's sound archive says whether it plays once). 1: added */
static int stemAdd(Stream* s, const char* path, int once, float vol, const NxOpusInfo* own) {
    char why[160];
    NxOpusInfo oi;
    NxOpus* o;
    if (s->stems >= STEMS_MAX) {
        return 0;
    }
    o = portNxOpusOpen(openRead(path), &oi, why, sizeof(why));
    if (o == NULL) {
        return 0;
    }
    if (oi.rate != own->rate) {
        portNxOpusClose(o);
        return 0;
    }
    if (!once && !oi.hasLoop) {
        PortRemakeStreamInfo mi;
        memset(&mi, 0, sizeof(mi));
        mi.length = oi.length;
        archiveLoop(path, &mi);
        once = mi.once;
    }
    s->stemVol[s->stems] = vol;
    s->stemOnce[s->stems] = (unsigned char)(once != 0);
    s->townOf[s->stems] = -1;
    s->stem[s->stems++] = o;
    return 1;
}

/* name[0..n)'s TOWN_*, -1 not one of the town's stems */
static int townIndex(const char* name, size_t n) {
    char one[96];
    int k;
    snprintf(one, sizeof(one), "%.*s", (int)(n < sizeof(one) ? n : sizeof(one) - 1), name);
    for (k = 0; k < TOWN_STEMS; k++) {
        const char* f = rtNameOf(kTownFile[k]);
        if (rtNameHasKey(f) ? rtNameEq(kTownFile[k], one) : strlen(f) == n && strncasecmp(name, f, n) == 0) {
            return k;
        }
    }
    return -1;
}

/* name[0..n) as the log gives a remake file's name: its key (port/remake_names.h; rows match the keys) */
static const char* stemKey(const char* name, size_t n, char out[20]) {
    char one[96];
    snprintf(one, sizeof(one), "%.*s", (int)(n < sizeof(one) ? n : sizeof(one) - 1), name);
    if (strlen(one) == 18 && rtNameHasKey(one)) {
        memcpy(out, one, 19);
        return out;
    }
    return rtNameKey(one, out);
}

static void stemsOpen(Stream* s, const char* file, const NxOpusInfo* own) {
    char base[96], path[700], names[200];
    const char* slash = strrchr(file, '/');
    const char* back = strrchr(file, '\\');
    const char* name;
    size_t n, dir;
    int k;
    static const char kTail[] = "_opus";
    s->ownVol = fileVolume(file);
    if (back != NULL && (slash == NULL || back > slash)) {
        slash = back;
    }
    name = slash != NULL ? slash + 1 : file;
    dir = (size_t)(name - file);
    if (splitName(name, base, sizeof(base)) != KIND_OPUS) {
        return;
    }
    n = strlen(base);
    if (n <= sizeof(kTail) - 1 || strcasecmp(base + n - (sizeof(kTail) - 1), kTail) != 0) {
        return;
    }
    n -= sizeof(kTail) - 1; /* base[0..n): the name without its "_opus" */
    names[0] = '\0';
    for (k = 0; rvDataLoad() && k < rsStemCount(); k++) {
        const char* member;
        float volume;
        const char* stemFile = rsStem(k, &member, &volume);
        if (stemFile == NULL || strlen(stemFile) != n || strncasecmp(base, stemFile, n) != 0 || dir >= sizeof(path) ||
            snprintf(path, sizeof(path), "%.*s%s_opus.opus", (int)dir, file, member) >= (int)sizeof(path)) {
            continue;
        }
        if (stemAdd(s, path, 0, volume * s->ownVol, own)) {
            char key[20];
            snprintf(names + strlen(names), sizeof(names) - strlen(names), "%s%s%s", names[0] ? ", " : "",
                     stemKey(member, strlen(member), key), s->stemOnce[s->stems - 1] ? " (over its start)" : "");
            s->townOf[s->stems - 1] = (signed char)townIndex(member, strlen(member));
        }
    }
    if (townIndex(base, n) == TOWN_A) {
        int k;
        s->town = 1;
        for (k = TOWN_C; k < TOWN_STEMS; k++) { /* (the stems that start with the street's two) */
            if (dir < sizeof(path) &&
                snprintf(path, sizeof(path), "%.*s%s_opus.opus", (int)dir, file, rtNameOf(kTownFile[k])) <
                    (int)sizeof(path) &&
                stemAdd(s, path, 0, 1.f, own)) {
                s->townOf[s->stems - 1] = (signed char)k;
                snprintf(names + strlen(names), sizeof(names) - strlen(names), "%s%s", names[0] ? ", " : "",
                         kTownFile[k]); /* (its key) */
            }
        }
        /* (its state now, at once: a room's entry has no fade) */
        s->townSerial = __atomic_load_n(&sTownSerial, __ATOMIC_ACQUIRE);
        for (k = 0; k < TOWN_STEMS; k++) {
            s->townGain[k] = s->townFrom[k] = s->townTo[k] = sTownWant[k];
        }
        s->townPos = s->townLen = 0;
    }
    if (s->stems > 0) {
        char key[20];
        printf("[remake] music: %s (volume %.3f) with %s\n", stemKey(base, n, key), s->ownVol, names);
        fflush(stdout);
    }
}

int portRemakeMusicStreamOverlay(void* stream, const char* path) {
    Stream* s = (Stream*)stream;
    NxOpusInfo own;
    if (s == NULL || s->opus == NULL || s->pos != 0) {
        return 0;
    }
    memset(&own, 0, sizeof(own));
    own.rate = s->rate;
    return stemAdd(s, path, 1, fileVolume(path), &own);
}

/* The remake mixes in floating point with headroom; summed stems or a loud piece (a boss theme at 1.46) can pass
   a 16-bit sample's range, so the top 3 dB bends smoothly to full scale instead of clipping. */
static short softLimit(float v) {
    const float knee = 23197.f; /* (-3 dBFS) */
    const float room = 32767.f - knee;
    float a = v < 0.f ? -v : v;
    if (a > knee) {
        a = knee + room * tanhf((a - knee) / room);
    }
    return (short)(v < 0.f ? -a : a);
}

/* the members' frames mixed with out's (the file's own), each at its volume */
static void stemsMix(Stream* s, short* out, int frames) {
    int j, i;
    if (frames <= 0 || (s->stems == 0 && s->ownVol == 1.f)) {
        return;
    }
    if (s->stemBufFrames < frames) {
        short* b = realloc(s->stemBuf, sizeof(short) * 2u * (size_t)frames);
        int* acc = realloc(s->stemAcc, sizeof(int) * 2u * (size_t)frames);
        if (b != NULL) {
            s->stemBuf = b;
        }
        if (acc != NULL) {
            s->stemAcc = acc;
        }
        if (b == NULL || acc == NULL) {
            return;
        }
        s->stemBufFrames = frames;
    }
    /* (the town's: each stem's gain from where its fade is at this block's start to its end; the others 1) */
    float g0[TOWN_STEMS], g1[TOWN_STEMS];
    if (s->town) {
        townFollow(s);
        townAt(s, s->townPos, g0);
        s->townPos = s->townPos + (unsigned)frames < s->townLen ? s->townPos + (unsigned)frames : s->townLen;
        townAt(s, s->townPos, g1);
    }
    {
        const float a = s->town ? g0[TOWN_A] : 1.f, d = (s->town ? g1[TOWN_A] : 1.f) - a;
        for (i = 0; i < frames * 2; i++) {
            s->stemAcc[i] = (int)((float)out[i] * s->ownVol * (a + d * (float)(i >> 1) / (float)frames));
        }
    }
    for (j = 0; j < s->stems; j++) {
        int got;
        float a = 1.f, d = 0.f;
        if (s->stem[j] == NULL) {
            continue;
        }
        if (s->town && s->townOf[j] >= 0) {
            a = g0[s->townOf[j]];
            d = g1[s->townOf[j]] - a;
        }
        got = portNxOpusRead(s->stem[j], s->stemBuf, frames); /* (a silent stem too: it keeps its place) */
        for (i = 0; i < got * 2; i++) {
            s->stemAcc[i] += (int)((float)s->stemBuf[i] * s->stemVol[j] * (a + d * (float)(i >> 1) / (float)frames));
        }
        if (got < frames && s->stemOnce[j]) {
            portNxOpusClose(s->stem[j]); /* (laid over the start: done) */
            s->stem[j] = NULL;
        }
    }
    for (i = 0; i < frames * 2; i++) {
        out[i] = softLimit((float)s->stemAcc[i]);
    }
}

void* portRemakeMusicStreamOpen(const char* path, PortRemakeStreamInfo* info, char* why, size_t whySize) {
    const Track* t;
    Stream* s;
    char file[600];
    unsigned long offset = 0, size = 0;
    int format;
    memset(info, 0, sizeof(*info));
    if (!sScanned) {
        portRemakeMusicRescan(); /* (a save state's track, before anything looked at the folder) */
    }
    t = trackAt(path);
    snprintf(file, sizeof(file), "%s", path);
    if (t != NULL) {
        format = t->format;
        offset = t->offset;
        size = t->size;
        info->loopStart = t->loopStart;
        info->loopEnd = t->loopEnd;
        if (t->offset != 0) {
            char* sep = strrchr(file, ID_SEP);
            if (sep != NULL) {
                *sep = '\0';
            }
        }
    } else {
        char base[64];
        const char* slash = strrchr(path, '/');
        format = splitName(slash != NULL ? slash + 1 : path, base, sizeof(base));
        if (strrchr(path, ID_SEP) != NULL) {
            snprintf(why, whySize, "%s", "its archive's sound isn't in the folder now");
            return NULL;
        }
    }
    s = calloc(1, sizeof(Stream));
    if (s == NULL) {
        snprintf(why, whySize, "%s", "out of memory");
        return NULL;
    }
    s->duck = -1;
    s->duckGain = 1.f;
    if (format == KIND_OPUS) {
        NxOpusInfo oi;
        s->opus = portNxOpusOpen(openRead(file), &oi, why, whySize);
        if (s->opus != NULL) {
            info->rate = oi.rate;
            info->length = oi.length;
            s->rate = oi.rate;
            if (oi.hasLoop) {
                info->loopStart = oi.loopStart;
                info->loopEnd = oi.loopEnd;
            } else if (info->loopEnd == 0) {
                /* (none of its own, the player's or a .txtp's: the remake's sound archive's, as the remake plays it) */
                archiveLoop(file, info);
            }
            stemsOpen(s, file, &oi);
            duckFor(s, file);
            s->duckGain = 1.f;
        }
    } else {
        NxAudioInfo ni;
        s->nx = portNxAudioOpen(openRead(file), offset, size, &ni, why, whySize);
        if (s->nx != NULL) {
            info->rate = ni.rate;
            info->length = ni.length;
            if (ni.hasLoop) {
                info->loopStart = ni.loopStart;
                info->loopEnd = ni.loopEnd;
            }
        }
    }
    if (s->opus == NULL && s->nx == NULL) {
        free(s);
        return NULL;
    }
    /* (no loop of its own: remake_tracks.txt's or a .txtp's, set above, stays) */
    return s;
}

int portRemakeMusicStreamRead(void* stream, short* out, int frames) {
    Stream* s = (Stream*)stream;
    int n;
    if (s->opus == NULL) {
        return portNxAudioRead(s->nx, out, frames);
    }
    n = portNxOpusRead(s->opus, out, frames);
    stemsMix(s, out, n);
    duckApply(s, out, n);
    if (n > 0) {
        s->pos += (unsigned)n;
    }
    return n;
}

int portRemakeMusicStreamSeek(void* stream, unsigned frame) {
    Stream* s = (Stream*)stream;
    int j;
    if (s->opus == NULL) {
        return portNxAudioSeek(s->nx, frame);
    }
    for (j = 0; j < s->stems; j++) {
        if (s->stem[j] == NULL) {
            continue;
        }
        if (s->stemOnce[j] && frame < s->pos) {
            /* (laid over the start: a loop back, never heard again; a Think layer's swap goes forward) */
            portNxOpusClose(s->stem[j]);
            s->stem[j] = NULL;
            continue;
        }
        if (!portNxOpusSeek(s->stem[j], frame) && s->stemOnce[j]) {
            /* past its end: done, as if it had played there. Left where it was, it started over (a first strike's
               battle intro heard again when the Think layer first came in, after the intro had ended) */
            if (portMusicLogOn()) {
                printf("[music log] a part laid over the music's start is over at its frame %u (a seek past it)\n",
                       frame);
                fflush(stdout);
            }
            portNxOpusClose(s->stem[j]);
            s->stem[j] = NULL;
        }
    }
    s->pos = frame;
    return portNxOpusSeek(s->opus, frame);
}

void portRemakeMusicStreamClose(void* stream) {
    Stream* s = (Stream*)stream;
    if (s == NULL) {
        return;
    }
    if (s->opus != NULL) {
        portNxOpusClose(s->opus);
    }
    if (s->nx != NULL) {
        portNxAudioClose(s->nx);
    }
    while (s->stems > 0) {
        if (s->stem[--s->stems] != NULL) {
            portNxOpusClose(s->stem[s->stems]);
        }
    }
    free(s->stemBuf);
    free(s->stemAcc);
    free(s);
}
