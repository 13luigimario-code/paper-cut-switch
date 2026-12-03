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
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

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
