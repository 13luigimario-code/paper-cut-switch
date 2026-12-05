/* The POSIX calls Paper Cut's code (and SQLite, through Aurora's caches) makes that Horizon's C library
 * (newlib over libnx) has no answer for. There are no other processes, signals or pipes on the console: each
 * of these says so the way the call's callers already handle (a failure, or "nothing to do"), so the features
 * built on them (a browser opened for a link, the update installer, spd-say) quietly do nothing.
 *
 * fcntl is wrapped (-Wl,--wrap=fcntl, cmake/Switch.cmake): libnx's answers only sockets' F_GETFL and F_SETFL,
 * and SQLite takes its file locks with F_SETLK. There is no other process to share a database with, so a lock
 * is always granted. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <switch.h>

int __real_fcntl(int fd, int cmd, ...);

int __wrap_fcntl(int fd, int cmd, ...) {
    va_list args;
    void* arg;
    va_start(args, cmd);
    arg = va_arg(args, void*);
    va_end(args);
    switch (cmd) {
    case F_SETLK:
    case F_SETLKW:
        return 0;
    case F_GETLK:
        if (arg != NULL) {
            ((struct flock*)arg)->l_type = F_UNLCK;
        }
        return 0;
    default:
        return __real_fcntl(fd, cmd, (int)(intptr_t)arg);
    }
}

pid_t getpid(void) {
    return 1;
}

pid_t getppid(void) {
    return 0;
}

uid_t getuid(void) {
    return 0;
}

uid_t geteuid(void) {
    return 0;
}

int fchown(int fd, uid_t owner, gid_t group) {
    (void)fd, (void)owner, (void)group;
    return 0;
}

int kill(pid_t pid, int sig) {
    (void)pid, (void)sig;
    errno = ENOSYS;
    return -1;
}

int pipe(int fds[2]) {
    (void)fds;
    errno = ENOSYS;
    return -1;
}

pid_t fork(void) {
    errno = ENOSYS;
    return -1;
}

pid_t waitpid(pid_t pid, int* status, int options) {
    (void)pid, (void)status, (void)options;
    errno = ECHILD;
    return -1;
}

int execv(const char* path, char* const argv[]) {
    (void)path, (void)argv;
    errno = ENOSYS;
    return -1;
}

int execvp(const char* file, char* const argv[]) {
    (void)file, (void)argv;
    errno = ENOSYS;
    return -1;
}

int posix_spawn(pid_t* pid, const char* path, const posix_spawn_file_actions_t* actions,
                const posix_spawnattr_t* attr, char* const argv[], char* const envp[]) {
    (void)pid, (void)path, (void)actions, (void)attr, (void)argv, (void)envp;
    return ENOSYS;
}

int posix_spawnp(pid_t* pid, const char* file, const posix_spawn_file_actions_t* actions,
                 const posix_spawnattr_t* attr, char* const argv[], char* const envp[]) {
    (void)pid, (void)file, (void)actions, (void)attr, (void)argv, (void)envp;
    return ENOSYS;
}

FILE* popen(const char* command, const char* mode) {
    (void)command, (void)mode;
    errno = ENOSYS;
    return NULL;
}

int pclose(FILE* stream) {
    (void)stream;
    errno = ECHILD;
    return -1;
}

int getrusage(int who, struct rusage* usage) {
    (void)who;
    if (usage != NULL) {
        memset(usage, 0, sizeof(*usage));
    }
    errno = ENOSYS;
    return -1;
}

int sigaltstack(const stack_t* ss, stack_t* old) {
    (void)ss;
    if (old != NULL) {
        memset(old, 0, sizeof(*old));
        old->ss_flags = SS_DISABLE;
    }
    return 0;
}

unsigned alarm(unsigned seconds) {
    (void)seconds;
    return 0;
}

int sigprocmask(int how, const sigset_t* set, sigset_t* old) {
    (void)how, (void)set;
    if (old != NULL) {
        memset(old, 0, sizeof(*old));
    }
    return 0;
}

/* (newlib has fsync, through libnx's devices; fdatasync is the same there) */
int fdatasync(int fd) {
    return fsync(fd);
}

/* rename() onto a file that exists. POSIX replaces it; Horizon's file system refuses (libnx's fsdev_rename is
 * fsFsRenameFile, which fails with "path already exists"). Every save that writes a copy and renames it over the
 * original (Aurora's memory card, its atomic files, settings) failed after the first: the card read as corrupted.
 * Here, when the plain rename fails and both are files: the old one is moved aside, the new one put in its place, and
 * the old one deleted (or put back if the second rename fails). Not atomic as POSIX's is: a power cut between the two
 * renames leaves the old file under its "replaced" name. */
int __real_rename(const char* from, const char* to);

int __wrap_rename(const char* from, const char* to) {
    struct stat source, target;
    char aside[1024];
    int err;
    if (__real_rename(from, to) == 0) {
        return 0;
    }
    err = errno;
    if (from == NULL || to == NULL || strcmp(from, to) == 0 || stat(from, &source) != 0 || !S_ISREG(source.st_mode) ||
        stat(to, &target) != 0 || !S_ISREG(target.st_mode)) {
        errno = err;
        return -1;
    }
    if (snprintf(aside, sizeof(aside), "%s.replaced-%llx", to, (unsigned long long)armGetSystemTick()) >=
        (int)sizeof(aside)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (__real_rename(to, aside) != 0) {
        errno = err;
        return -1;
    }
    if (__real_rename(from, to) != 0) {
        err = errno;
        __real_rename(aside, to); /* (the old one back) */
        errno = err;
        return -1;
    }
    unlink(aside);
    return 0;
}

/* File calls' failures, logged (the first 60, with the caller's offset in the program): the GPU caches' SQLite
 * reads and fstat fail with EIO on the console, and this says which, where, on which descriptor. A diagnosis for
 * now; nothing changes but the log line. */
int __real_open(const char* path, int flags, ...);
ssize_t __real_read(int fd, void* buf, size_t n);
off_t __real_lseek(int fd, off_t offset, int whence);
int __real_fstat(int fd, struct stat* st);

extern char _start[];

static void fileCallFailed(const char* call, int fd, long long a, long long b, int err, void* caller) {
    static int sLines;
    if (sLines++ < 60) {
        fprintf(stdout, "[file] %s(fd %d, %lld, %lld) failed: errno %d (%s), from program+0x%llx\n", call, fd, a, b,
                err, strerror(err), (unsigned long long)((uintptr_t)caller - (uintptr_t)_start));
    }
    errno = err;
}

/* stat() of a file this program has open. libnx's stat opens the file to measure it, and Horizon's file system
 * won't open a file again while it is open for writing: the stat fails (EIO). SQLite stats its database's path to
 * give a new journal the same permissions, and its BEGIN failed with SQLITE_IOERR_FSTAT. The paths open() gave
 * descriptors are kept (close forgets them), and a failed stat of one answers with fstat on its descriptor. */
#define OPEN_PATHS 256
static char* sOpenPaths[OPEN_PATHS];
static Mutex sOpenPathsLock;

int __real_close(int fd);
int __real_stat(const char* path, struct stat* st);

static void openPathSet(int fd, const char* path) {
    if (fd >= 0 && fd < OPEN_PATHS) {
        char* copy = path != NULL ? strdup(path) : NULL;
        mutexLock(&sOpenPathsLock);
        free(sOpenPaths[fd]);
        sOpenPaths[fd] = copy;
        mutexUnlock(&sOpenPathsLock);
    }
}

int __wrap_close(int fd) {
    openPathSet(fd, NULL);
    return __real_close(fd);
}

int __wrap_stat(const char* path, struct stat* st) {
    int rc = __real_stat(path, st), fd = -1, i;
    if (rc == 0 || path == NULL || errno == ENOENT || errno == ENOTDIR) {
        return rc;
    }
    mutexLock(&sOpenPathsLock);
    for (i = 0; i < OPEN_PATHS; i++) {
        if (sOpenPaths[i] != NULL && strcmp(sOpenPaths[i], path) == 0) {
            fd = i;
            break;
        }
    }
    mutexUnlock(&sOpenPathsLock);
    return fd >= 0 ? __real_fstat(fd, st) : rc;
}

int __wrap_open(const char* path, int flags, ...) {
    va_list ap;
    int mode, fd;
    va_start(ap, flags);
    mode = va_arg(ap, int);
    va_end(ap);
    fd = __real_open(path, flags, mode);
    if (fd >= 0) {
        openPathSet(fd, path);
    } else {
        const int err = errno;
        static int sLines;
        if (sLines++ < 30) {
            fprintf(stdout, "[file] open(%s, 0x%x) failed: errno %d (%s), from program+0x%llx\n", path, flags, err,
                    strerror(err), (unsigned long long)((uintptr_t)__builtin_return_address(0) - (uintptr_t)_start));
        }
        errno = err;
    }
    return fd;
}

/* read() past a file's end: POSIX returns 0 (the end), Horizon's file system an error (libnx makes it EIO). SQLite
 * reads a new database's header that way, took the error for a damaged file ("database disk image is malformed"),
 * and the GPU caches were never kept. A failed read whose offset is at or past the file's size returns 0 here. */
ssize_t __wrap_read(int fd, void* buf, size_t n) {
    const ssize_t got = __real_read(fd, buf, n);
    if (got < 0) {
        const int err = errno;
        struct stat st;
        const off_t at = err == EIO ? __real_lseek(fd, 0, SEEK_CUR) : (off_t)-1;
        if (at >= 0 && __real_fstat(fd, &st) == 0 && at >= st.st_size) {
            errno = err;
            return 0;
        }
        fileCallFailed("read", fd, (long long)n, (long long)at, err, __builtin_return_address(0));
    }
    return got;
}

off_t __wrap_lseek(int fd, off_t offset, int whence) {
    const off_t at = __real_lseek(fd, offset, whence);
    if (at < 0) {
        fileCallFailed("lseek", fd, (long long)offset, whence, errno, __builtin_return_address(0));
    }
    return at;
}

int __wrap_fstat(int fd, struct stat* st) {
    const int rc = __real_fstat(fd, st);
    if (rc != 0) {
        fileCallFailed("fstat", fd, 0, 0, errno, __builtin_return_address(0));
    }
    return rc;
}
