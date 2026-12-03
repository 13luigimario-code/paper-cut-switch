#ifndef PORT_SIGNAL_SWITCH_H
#define PORT_SIGNAL_SWITCH_H
/* POSIX signals for the crash handler's code on Nintendo Switch (crash_pc.c, after <signal.h>).
 *
 * Horizon has no signals: a fault ends the thread in libnx's exception handler. newlib's <signal.h> declares
 * sigaction without sa_sigaction or siginfo_t's fault address, so crash_pc.c's handlers are compiled against
 * these instead, and port/switch/crash_switch.c keeps what they install: libnx's exception handler calls the
 * one for the fault's signal (SIGSEGV for a data or instruction abort, SIGBUS for an alignment fault, SIGILL
 * for an undefined instruction or a bad system call, SIGTRAP for a breakpoint), and abort() (raise(SIGABRT))
 * reaches the SIGABRT one through newlib's own signal(). The crash report is then the same as elsewhere. */
#include <signal.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int si_signo;
    int si_code;
    void* si_addr;
} port_siginfo_t;

struct port_sigaction {
    union {
        void (*sa_handler)(int);
        void (*sa_sigaction)(int, port_siginfo_t*, void*);
    };
    sigset_t sa_mask;
    int sa_flags;
};

int port_sigaction(int sig, const struct port_sigaction* act, struct port_sigaction* old);

#ifdef __cplusplus
}
#endif

#define siginfo_t port_siginfo_t
#define sigaction port_sigaction
#ifndef SA_SIGINFO
#define SA_SIGINFO 0x0002
#endif
#ifndef SA_RESTART
#define SA_RESTART 0x0004
#endif
#ifndef SA_ONSTACK
#define SA_ONSTACK 0x0008
#endif
#ifndef SIGUSR2
#define SIGUSR2 31
#endif
#ifndef SIGALRM
#define SIGALRM 14
#endif
#ifndef SIGPIPE
#define SIGPIPE 13
#endif
#ifndef SIGBUS
#define SIGBUS 10
#endif
#ifndef SIGTRAP
#define SIGTRAP 5
#endif

#endif
