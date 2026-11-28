/* The process's CPU time so far (every thread, user and kernel), in milliseconds: remake_perf.cpp's once-a-second
 * line says how much of it a frame took, which a busy machine's waits don't change as they change the frame's wall
 * time (a test PC running a dozen games and builds). 0 where it isn't known. */
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/resource.h>
#endif

double portProcessCpuMs(void) {
#if defined(_WIN32)
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        return 0.0;
    }
    {
        const unsigned long long k = ((unsigned long long)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime;
        const unsigned long long u = ((unsigned long long)user.dwHighDateTime << 32) | user.dwLowDateTime;
        return (double)(k + u) / 10000.0; /* (100 ns units) */
    }
#else
    struct rusage r;
    if (getrusage(RUSAGE_SELF, &r) != 0) {
        return 0.0;
    }
    return (double)(r.ru_utime.tv_sec + r.ru_stime.tv_sec) * 1000.0 +
           (double)(r.ru_utime.tv_usec + r.ru_stime.tv_usec) / 1000.0;
#endif
}
