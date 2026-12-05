/* Crash reports on Nintendo Switch (port/include/port/signal_switch.h): the handlers crash_pc.c installs with
 * sigaction are kept here, and a CPU exception (libnx's __libnx_exception_handler) or abort() calls the one for
 * its signal, as a POSIX system's kernel would. The report (crash.txt beside the settings, and the log) is then
 * written by crash_pc.c as on every other platform; the process ends after it. */
#include <signal.h>
#include <stdio.h>
#include <string.h>

#include <dlfcn.h>
#include <stdint.h>

#include <switch.h>

#include "port/horizon.h"
#include "port/signal_switch.h"

#define PORT_SWITCH_CRASH_FILE PORT_SWITCH_DIR "/crash-early.txt"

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

extern char _start[]; /* (the program's load address: crt0's first instruction, the ELF's 0; libnx's __start__ is an
                        * absolute 0, never relocated) */

/* where an address is: its offset in the program (an address in the ELF, for addr2line) and the symbol the
 * NRO's table names (port/switch/dl_switch.c), or that it is outside the program */
static void describe(FILE* f, const char* what, u64 address) {
    const u64 base = (u64)(uintptr_t)_start;
    Dl_info info;
    fprintf(f, "%-4s 0x%016llx", what, (unsigned long long)address);
    memset(&info, 0, sizeof(info));
    if (address >= base && address - base < (1ull << 32)) {
        fprintf(f, "  program+0x%llx", (unsigned long long)(address - base));
        if (dladdr((const void*)(uintptr_t)address, &info) && info.dli_sname != NULL) {
            fprintf(f, "  %s+0x%llx", info.dli_sname,
                    (unsigned long long)(address - (u64)(uintptr_t)info.dli_saddr));
        }
    }
    fputc('\n', f);
}

/* the report the process leaves before anything else runs: crash-early.txt beside the log (then crash_pc.c's own,
 * crash.txt, when its handlers are installed) */
static void writeEarlyReport(const ThreadExceptionDump* ctx, int sig) {
    FILE* f = fopen(PORT_SWITCH_CRASH_FILE, "w");
    u64 fp;
    int i;
    if (f == NULL) {
        return;
    }
    fprintf(f, "Paper Cut crashed (Switch): exception 0x%x, signal %d, ESR 0x%08x\n", ctx->error_desc, sig, ctx->esr);
    fprintf(f, "program loaded at 0x%llx\n", (unsigned long long)(uintptr_t)_start);
    fflush(f);
    describe(f, "pc", ctx->pc.x);
    describe(f, "lr", ctx->lr.x);
    describe(f, "far", ctx->far.x);
    fprintf(f, "sp   0x%016llx\nfp   0x%016llx\n", (unsigned long long)ctx->sp.x, (unsigned long long)ctx->fp.x);
    fflush(f);
    /* the caller chain, by frame records (clang's code keeps them: -fno-omit-frame-pointer) */
    fprintf(f, "backtrace:\n");
    fp = ctx->fp.x;
    for (i = 0; i < 32 && fp != 0 && (fp & 7) == 0; i++) {
        u64 record[2];
        if (portSwitchReadHost(fp, (unsigned char*)record, sizeof(record)) != sizeof(record)) {
            break;
        }
        describe(f, "  at", record[1]);
        if (record[0] <= fp) {
            break;
        }
        fp = record[0];
    }
    for (i = 0; i < 29; i++) {
        fprintf(f, "x%-2d  0x%016llx%s", i, (unsigned long long)ctx->cpu_gprs[i].x, i % 3 == 2 ? "\n" : "  ");
    }
    fputc('\n', f);
    fclose(f);
}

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
    printf("[crash] exception 0x%x (signal %d) at pc 0x%llx (program+0x%llx), lr 0x%llx, address 0x%llx\n",
           ctx->error_desc, sig, (unsigned long long)ctx->pc.x,
           (unsigned long long)(ctx->pc.x - (u64)(uintptr_t)_start), (unsigned long long)ctx->lr.x,
           (unsigned long long)ctx->far.x);
    fflush(stdout);
    writeEarlyReport(ctx, sig);
    memset(&info, 0, sizeof(info));
    info.si_signo = sig;
    info.si_addr = (void*)(uintptr_t)ctx->far.x;
    if ((sActions[sig].sa_flags & SA_SIGINFO) != 0 && sActions[sig].sa_sigaction != NULL) {
        /* crash_pc.c's report (no ucontext: it takes the faulting pc from the unwinder's first frame) */
        sActions[sig].sa_sigaction(sig, &info, NULL);
    }
    fflush(stdout);
    svcExitProcess();
}
