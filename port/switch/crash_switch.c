/* Crash reports on Nintendo Switch (port/include/port/signal_switch.h): the handlers crash_pc.c installs with
 * sigaction are kept here, and a CPU exception (libnx's __libnx_exception_handler) or abort() calls the one for
 * its signal, as a POSIX system's kernel would. The report (crash.txt beside the settings, and the log) is then
 * written by crash_pc.c as on every other platform; the process ends after it. */
#include <signal.h>
#include <stdio.h>
#include <string.h>

#include <switch.h>

#include "port/signal_switch.h"

#define MAX_SIGNAL 32

static struct port_sigaction sActions[MAX_SIGNAL];

/* newlib's raise() (abort's SIGABRT, a re-raise after a report) lands here for a signal sigaction was given */
static void fromRaise(int sig) {
    port_siginfo_t info;
    memset(&info, 0, sizeof(info));
    info.si_signo = sig;
    if (sig > 0 && sig < MAX_SIGNAL && (sActions[sig].sa_flags & SA_SIGINFO) != 0 && sActions[sig].sa_sigaction != NULL) {
        sActions[sig].sa_sigaction(sig, &info, NULL);
    } else if (sig > 0 && sig < MAX_SIGNAL && sActions[sig].sa_handler != NULL && sActions[sig].sa_handler != SIG_DFL &&
               sActions[sig].sa_handler != SIG_IGN) {
        sActions[sig].sa_handler(sig);
    }
}

int port_sigaction(int sig, const struct port_sigaction* act, struct port_sigaction* old) {
    if (sig <= 0 || sig >= MAX_SIGNAL) {
        return -1;
    }
    if (old != NULL) {
        *old = sActions[sig];
    }
    if (act != NULL) {
        sActions[sig] = *act;
        /* (SIGABRT and the rest raise() can send: through newlib's own table) */
        if ((act->sa_flags & SA_SIGINFO) != 0 || (act->sa_handler != SIG_DFL && act->sa_handler != SIG_IGN)) {
            signal(sig, fromRaise);
        } else {
            signal(sig, act->sa_handler);
        }
    }
    return 0;
}

/* libnx's exception handler: its own stack, the faulting thread's registers */
alignas(16) u8 __nx_exception_stack[0x10000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

void __libnx_exception_handler(ThreadExceptionDump* ctx) {
    int sig;
    port_siginfo_t info;
    switch (ctx->error_desc) {
    case ThreadExceptionDesc_InstructionAbort:
    case ThreadExceptionDesc_Other: /* (a data abort among them) */
    case ThreadExceptionDesc_SError:
        sig = SIGSEGV;
        break;
    case ThreadExceptionDesc_MisalignedPC:
    case ThreadExceptionDesc_MisalignedSP:
        sig = SIGBUS;
        break;
    case ThreadExceptionDesc_BadSVC:
        sig = SIGILL;
        break;
    case ThreadExceptionDesc_Trap:
        sig = SIGTRAP;
        break;
    default:
        sig = SIGSEGV;
        break;
    }
    memset(&info, 0, sizeof(info));
    info.si_signo = sig;
    info.si_addr = (void*)(uintptr_t)ctx->far.x;
    printf("[crash] exception %u (signal %d) at pc 0x%llx, lr 0x%llx, sp 0x%llx, address 0x%llx\n", ctx->error_desc,
           sig, (unsigned long long)ctx->pc.x, (unsigned long long)ctx->lr.x, (unsigned long long)ctx->sp.x,
           (unsigned long long)ctx->far.x);
    fflush(stdout);
    if ((sActions[sig].sa_flags & SA_SIGINFO) != 0 && sActions[sig].sa_sigaction != NULL) {
        /* (no ucontext: the report takes the faulting pc from the unwinder's first frame) */
        sActions[sig].sa_sigaction(sig, &info, NULL);
    }
    fflush(stdout);
    svcExitProcess();
}
