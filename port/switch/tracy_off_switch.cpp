// Tracy (Aurora's profiler) is built with TRACY_ENABLE off, but its client source still compiles its system code,
// which knows no Horizon. On Switch the library is this empty file instead (cmake/Switch.cmake): every use of it
// in Aurora is under TRACY_ENABLE, and Tracy.hpp's macros are empty without it.
