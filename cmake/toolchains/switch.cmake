# Nintendo Switch (Horizon) homebrew: a .nro for a console running Atmosphère (docs/SWITCH.md).
#
#   tools/switch/build_deps.sh                 # SDL3 and Dawn for Horizon, once (into build-switch-deps)
#   cmake -S . -B build-switch-us -G Ninja --toolchain cmake/toolchains/switch.cmake \
#         -DTTYD_VERSION=G8ME01 -DTTYD_BACKEND=aurora -DCMAKE_BUILD_TYPE=Release
#   ninja -C build-switch-us ttyd_nro
#
# The game and Paper Cut's own code are compiled with clang, as on every other platform: the RELs and the
# save states' sections rely on '#pragma clang section' (CMakeLists.txt, TTYD_RELS_STATIC), and the game's
# scripts on clang's -Werror=excess-initializers. clang targets aarch64-none-elf against devkitA64's own C
# library (newlib), C++ library (libstdc++) and libnx, so its objects link with devkitA64's like any of
# GCC's. The program is linked by devkitA64's g++ with libnx's switch.specs (its crt0, linker script and
# libraries), exactly as a devkitA64 project is.
#
# Two differences from devkitA64's GCC, both handled here:
#  - thread-local storage: libnx keeps the thread pointer behind TPIDRRO_EL0 (GCC's -mtp=soft), which clang
#    can't address, so clang's objects use emulated TLS (-femulated-tls); port/switch/emutls_switch.c is its
#    runtime. GCC-built code (libstdc++, SDL, Dawn) keeps its own native TLS.
#  - atomics: the Cortex-A57 has no LSE, and devkitA64's libgcc has no outline atomics (-mno-outline-atomics).
#
# SDL3 (devkitPro's Switch branch) and Dawn (Aurora's pinned revision, its Horizon support on) are built
# with devkitA64's GCC by tools/switch/build_deps.sh into TTYD_SWITCH_DEPS, and the Vulkan driver is
# Mesa's NVK for Horizon (mesa-switch), a static libvulkan.a in devkitPro's portlibs.
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_CROSSCOMPILING TRUE)
set(TTYD_SWITCH ON CACHE BOOL "Nintendo Switch (Horizon) build" FORCE)

if(DEFINED ENV{DEVKITPRO} AND NOT "$ENV{DEVKITPRO}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{DEVKITPRO}" DEVKITPRO)
else()
    set(DEVKITPRO /opt/devkitpro)
endif()
set(DEVKITPRO "${DEVKITPRO}" CACHE PATH "devkitPro's install")
set(DEVKITA64 "${DEVKITPRO}/devkitA64")
set(LIBNX "${DEVKITPRO}/libnx")
set(SWITCH_PORTLIBS "${DEVKITPRO}/portlibs/switch")
if(NOT EXISTS "${DEVKITA64}/bin/aarch64-none-elf-g++" OR NOT EXISTS "${LIBNX}/switch.specs")
    message(FATAL_ERROR "No devkitA64 and libnx under ${DEVKITPRO}: install devkitPro's switch-dev "
        "(dkp-pacman -S switch-dev), or set DEVKITPRO")
endif()
set(SWITCH_GXX "${DEVKITA64}/bin/aarch64-none-elf-g++")

# devkitA64's GCC version, for its C++ library's headers
execute_process(COMMAND "${SWITCH_GXX}" -dumpfullversion OUTPUT_VARIABLE SWITCH_GCC_VERSION
    OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0 OR SWITCH_GCC_VERSION STREQUAL "")
    message(FATAL_ERROR "${SWITCH_GXX} -dumpfullversion failed")
endif()
set(_sysroot "${DEVKITA64}/aarch64-none-elf")
set(_cxxinc "${_sysroot}/include/c++/${SWITCH_GCC_VERSION}")
if(NOT EXISTS "${_cxxinc}/vector")
    # (some builds name the folder by the major version alone)
    string(REGEX MATCH "^[0-9]+" _major "${SWITCH_GCC_VERSION}")
    set(_cxxinc "${_sysroot}/include/c++/${_major}")
endif()
if(NOT EXISTS "${_cxxinc}/vector")
    message(FATAL_ERROR "No libstdc++ headers for GCC ${SWITCH_GCC_VERSION} under ${_sysroot}/include/c++")
endif()

# clang: $TTYD_SWITCH_CLANG, else the newest clang-NN on PATH, else clang. 18 or newer (it must read GCC 15's
# libstdc++ headers).
set(_clang "$ENV{TTYD_SWITCH_CLANG}")
if(_clang STREQUAL "")
    find_program(_clang NAMES clang-22 clang-21 clang-20 clang-19 clang-18 clang NO_CMAKE_FIND_ROOT_PATH REQUIRED)
endif()
get_filename_component(_clang_dir "${_clang}" DIRECTORY)
get_filename_component(_clang_name "${_clang}" NAME)
string(REPLACE "clang" "clang++" _clangxx_name "${_clang_name}")
set(CMAKE_C_COMPILER "${_clang}")
set(CMAKE_CXX_COMPILER "${_clang_dir}/${_clangxx_name}")
set(CMAKE_ASM_COMPILER "${_clang}")
set(CMAKE_C_COMPILER_TARGET aarch64-none-elf)
set(CMAKE_CXX_COMPILER_TARGET aarch64-none-elf)
set(CMAKE_ASM_COMPILER_TARGET aarch64-none-elf)
string(REPLACE "clang" "llvm-ar" _ar_name "${_clang_name}")
string(REPLACE "clang" "llvm-ranlib" _ranlib_name "${_clang_name}")
find_program(CMAKE_AR NAMES ${_ar_name} llvm-ar HINTS "${_clang_dir}" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
find_program(CMAKE_RANLIB NAMES ${_ranlib_name} llvm-ranlib HINTS "${_clang_dir}" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
set(CMAKE_STRIP "${DEVKITA64}/bin/aarch64-none-elf-strip")

set(CMAKE_SYSROOT "${_sysroot}")
set(CMAKE_FIND_ROOT_PATH "${SWITCH_PORTLIBS}" "${LIBNX}" "${_sysroot}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
# (no try-compile links: a test program would need the whole libnx runtime)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# The Cortex-A57 (Tegra X1), position-independent as every NRO is
set(_arch "-march=armv8-a+crc+crypto -mtune=cortex-a57 -fPIE")
set(_common "${_arch} -D__SWITCH__ -DTTYD_SWITCH=1 -femulated-tls -mno-outline-atomics -fno-addrsig")
# (frame records kept: crash-early.txt walks them for its backtrace, port/switch/crash_switch.c)
string(APPEND _common " -fno-omit-frame-pointer")
# (the GCC-flavoured flags devkitA64's headers and portlibs expect; -ffunction-sections only: the save states'
#  and RELs' '#pragma clang section' data sections must stay whole)
string(APPEND _common " -ffunction-sections")
set(_cinc "-isystem ${LIBNX}/include -isystem ${SWITCH_PORTLIBS}/include")
set(_cxxinc_flags "-nostdinc++ -cxx-isystem ${_cxxinc} -cxx-isystem ${_cxxinc}/aarch64-none-elf -cxx-isystem ${_cxxinc}/backward")
set(CMAKE_C_FLAGS_INIT "${_common} ${_cinc}")
set(CMAKE_CXX_FLAGS_INIT "${_common} ${_cxxinc_flags} ${_cinc}")
set(CMAKE_ASM_FLAGS_INIT "${_arch} -D__SWITCH__")

# Linked by devkitA64's g++ with libnx's specs: its crt0, switch.ld and libraries (libnx, newlib, libstdc++).
# None of the compile flags go to it (clang's -femulated-tls & co. aren't GCC's).
set(SWITCH_LINK_FLAGS "-specs=${LIBNX}/switch.specs -march=armv8-a+crc+crypto -mtune=cortex-a57 -fPIE"
    CACHE INTERNAL "")
set(CMAKE_C_LINK_EXECUTABLE
    "\"${SWITCH_GXX}\" ${SWITCH_LINK_FLAGS} <CMAKE_C_LINK_FLAGS> <LINK_FLAGS> <OBJECTS> -o <TARGET> -L${LIBNX}/lib -L${SWITCH_PORTLIBS}/lib <LINK_LIBRARIES>")
set(CMAKE_CXX_LINK_EXECUTABLE
    "\"${SWITCH_GXX}\" ${SWITCH_LINK_FLAGS} <CMAKE_CXX_LINK_FLAGS> <LINK_FLAGS> <OBJECTS> -o <TARGET> -L${LIBNX}/lib -L${SWITCH_PORTLIBS}/lib <LINK_LIBRARIES>")
set(CMAKE_EXECUTABLE_SUFFIX .elf)
# no shared libraries or modules on Horizon
set_property(GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS FALSE)
set(CMAKE_DL_LIBS "")
