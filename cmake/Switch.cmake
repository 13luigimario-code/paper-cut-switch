# Nintendo Switch (Horizon) homebrew: the build's choices for the console (docs/SWITCH.md). Included from
# CMakeLists.txt right after project() when cmake/toolchains/switch.cmake is the toolchain.
#
# What differs from the other platforms:
#  - Dawn and SDL3 come prebuilt for Horizon from TTYD_SWITCH_DEPS (tools/switch/build_deps.sh: Aurora's own
#    Dawn revision with its Horizon support, devkitPro's SDL3 Switch branch), Vulkan from Mesa's NVK for
#    Horizon (mesa-switch's static libvulkan.a in devkitPro's portlibs).
#  - the disc reader is port/switch/nod_switch.cpp, nod's C interface in C++ (nod is Rust, and Horizon has no
#    Rust standard library to build it against).
#  - port/switch: start-up and shutdown, the clocks, docked and handheld, threads spread over the cores,
#    emulated thread-locals' runtime, the POSIX calls newlib lacks, dlsym from the NRO's own symbol table,
#    crash reports from libnx's exception handler.
#  - no other processes or libraries: no updater, launcher program, Discord, speech or code-mod libraries.
#  - the program is an NRO: the ELF, its NACP (title, author, version), the icon, and a romfs holding the
#    symbol table (and the pipeline seed when the build has one).
if(NOT TTYD_BACKEND STREQUAL "aurora")
    message(FATAL_ERROR "The Switch build is Aurora's: -DTTYD_BACKEND=aurora")
endif()
# (newlib over libnx answers enough of POSIX for the code's generic paths)
set(UNIX 1)
set(AURORA_PLATFORM_SWITCH ON CACHE BOOL "Aurora on Nintendo Switch (Horizon)" FORCE)

# --- what tools/switch/build_deps.sh made -------------------------------------------------------------------
set(TTYD_SWITCH_DEPS "${CMAKE_SOURCE_DIR}/build-switch-deps" CACHE PATH
    "Dawn and SDL3 built for Horizon (tools/switch/build_deps.sh)")
if(NOT EXISTS "${TTYD_SWITCH_DEPS}/lib/cmake/SDL3/SDL3Config.cmake"
   OR NOT EXISTS "${TTYD_SWITCH_DEPS}/lib/cmake/Dawn/DawnConfig.cmake")
    message(FATAL_ERROR "No SDL3 and Dawn for Horizon in ${TTYD_SWITCH_DEPS}: run tools/switch/build_deps.sh "
        "(or point TTYD_SWITCH_DEPS at its output)")
endif()
list(PREPEND CMAKE_PREFIX_PATH "${TTYD_SWITCH_DEPS}")
list(PREPEND CMAKE_FIND_ROOT_PATH "${TTYD_SWITCH_DEPS}")
set(AURORA_DAWN_PROVIDER system CACHE STRING "" FORCE)
set(AURORA_SDL3_PROVIDER system CACHE STRING "" FORCE)
set(AURORA_SDL3_LINKAGE static CACHE STRING "" FORCE)
set(AURORA_DAWN_LINKAGE static CACHE STRING "" FORCE)
set(AURORA_NOD_PROVIDER vendor CACHE STRING "" FORCE) # (nod::nod below: it is used as it is)
set(AURORA_NOD_LINKAGE static CACHE STRING "" FORCE)
set(AURORA_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)

# --- what the console has no use for, or can't do ------------------------------------------------------------
set(TTYD_DIRECT OFF CACHE BOOL "Online play's direct connections (libjuice): off on Switch" FORCE)
set(TTYD_RAR OFF CACHE BOOL "Mods' .rar archives: off on Switch" FORCE)
set(TTYD_SETTINGS_LAYOUT_CHECK OFF CACHE BOOL "" FORCE)
set(TTYD_TOUCH_OVERLAY OFF CACHE BOOL "On-screen touch controls" FORCE)
set(TTYD_STATIC_CXX_RUNTIME OFF CACHE BOOL "" FORCE)
# (Paper Cut's focused warnings stay warnings on a platform its maintainers don't build)
set(TTYD_PORT_WERROR OFF CACHE BOOL "Paper Cut's own code: its focused warnings are errors" FORCE)

# The Switch layer's headers first: <nod.h> (Aurora's DVD layer), <dlfcn.h> (mods' lookups by name)
include_directories(BEFORE "${CMAKE_SOURCE_DIR}/port/switch/include")
# Every thread through threads_switch.c (spread over cores 1 and 2, 8 MiB stacks), every fcntl through
# posix_switch.c (SQLite's locks)
# (main: port/switch/platform_switch.c runs it on a thread of its own, with a desktop-sized stack)
add_link_options(-Wl,--wrap=pthread_create -Wl,--wrap=pthread_detach -Wl,--wrap=pthread_join
    -Wl,--wrap=pthread_rwlock_init -Wl,--wrap=pthread_rwlock_destroy -Wl,--wrap=pthread_rwlock_rdlock
    -Wl,--wrap=pthread_rwlock_tryrdlock -Wl,--wrap=pthread_rwlock_wrlock -Wl,--wrap=pthread_rwlock_trywrlock
    -Wl,--wrap=pthread_rwlock_unlock -Wl,--wrap=fcntl -Wl,--wrap=rename
    -Wl,--wrap=open -Wl,--wrap=read -Wl,--wrap=lseek -Wl,--wrap=fstat -Wl,--wrap=close -Wl,--wrap=stat -Wl,--wrap=main -Wl,--wrap=__libc_init_array)
# SQLite (Aurora's caches, when devkitPro's switch-sqlite isn't installed and Aurora builds its own): no
# shared-memory WAL, no mmap, no extensions. The unix-none VFS by default: libnx gives every file inode 0, and
# SQLite's own unix VFS keys its open files by inode (lock state, and file descriptors it reuses), so every
# database was taken for the same file, and read back "malformed"; unix-none keeps no such table (and the
# process is the caches' only user)
set(TTYD_SWITCH_SQLITE_DEFINES SQLITE_OS_UNIX=1 SQLITE_OMIT_WAL=1 SQLITE_MAX_MMAP_SIZE=0
    SQLITE_OMIT_LOAD_EXTENSION=1 SQLITE_THREADSAFE=1 HAVE_USLEEP=1 SQLITE_DEFAULT_UNIX_VFS="unix-none")

# --- the disc reader: nod's interface (port/switch/include/nod.h) ---------------------------------------------
find_library(TTYD_SWITCH_ZSTD NAMES zstd REQUIRED)
find_package(ZLIB REQUIRED)
add_library(ttyd_switch_nod STATIC ${CMAKE_SOURCE_DIR}/port/switch/nod_switch.cpp)
target_include_directories(ttyd_switch_nod PUBLIC ${CMAKE_SOURCE_DIR}/port/switch/include)
target_compile_features(ttyd_switch_nod PRIVATE cxx_std_20)
target_link_libraries(ttyd_switch_nod PUBLIC ${TTYD_SWITCH_ZSTD} ZLIB::ZLIB)
add_library(nod::nod ALIAS ttyd_switch_nod)

# --- Vulkan: Mesa's NVK for Horizon, linked in -----------------------------------------------------------------
set(TTYD_SWITCH_VULKAN_LIBS "" CACHE STRING
    "Mesa for Horizon's Vulkan driver and what it needs (empty: libvulkan.a and its usual companions from portlibs)")
if(NOT TTYD_SWITCH_VULKAN_LIBS)
    find_library(TTYD_SWITCH_LIBVULKAN NAMES vulkan vulkan_nouveau REQUIRED)
    set(_vk ${TTYD_SWITCH_LIBVULKAN})
    # (mesa-switch's archive wants these when it was built with them; each is linked only if installed)
    foreach(_dep drm_nouveau expat zstd z)
        find_library(TTYD_SWITCH_VK_${_dep} NAMES ${_dep})
        if(TTYD_SWITCH_VK_${_dep})
            list(APPEND _vk ${TTYD_SWITCH_VK_${_dep}})
        endif()
    endforeach()
    set(TTYD_SWITCH_VULKAN_LIBS ${_vk})
endif()

# --- the platform layer -----------------------------------------------------------------------------------------
set(TTYD_SWITCH_SOURCES
    ${CMAKE_SOURCE_DIR}/port/switch/platform_switch.c
    ${CMAKE_SOURCE_DIR}/port/switch/threads_switch.c
    ${CMAKE_SOURCE_DIR}/port/switch/emutls_switch.c
    ${CMAKE_SOURCE_DIR}/port/switch/posix_switch.c
    ${CMAKE_SOURCE_DIR}/port/switch/dl_switch.c
    ${CMAKE_SOURCE_DIR}/port/switch/crash_switch.c)

# After Aurora's subdirectory: what its own fetched libraries need on Horizon
macro(ttyd_switch_after_aurora)
    # devkitPro's SDL3 asks for libdrm_nouveau (its OpenGL ES path, through devkitPro's own Mesa 20); Mesa for
    # Horizon replaces both and has none: left out when it isn't installed
    find_library(TTYD_SWITCH_DRM_NOUVEAU NAMES drm_nouveau)
    if(NOT TTYD_SWITCH_DRM_NOUVEAU)
        foreach(_sdl SDL3::SDL3-static SDL3::SDL3 SDL3-static)
            if(TARGET ${_sdl})
                get_target_property(_aliased ${_sdl} ALIASED_TARGET)
                if(_aliased)
                    continue()
                endif()
                get_target_property(_libs ${_sdl} INTERFACE_LINK_LIBRARIES)
                if(_libs)
                    list(FILTER _libs EXCLUDE REGEX "drm_nouveau")
                    set_property(TARGET ${_sdl} PROPERTY INTERFACE_LINK_LIBRARIES "${_libs}")
                endif()
            endif()
        endforeach()
    endif()
    # devkitPro's FreeType (switch-freetype) is built with HarfBuzz and bzip2, which its CMake target doesn't
    # name: they follow it (and FreeType again after HarfBuzz, which calls back into it)
    foreach(_ft Freetype::Freetype freetype)
        if(TARGET ${_ft})
            get_target_property(_ft_imported ${_ft} IMPORTED)
            if(_ft_imported)
                find_library(TTYD_SWITCH_HARFBUZZ NAMES harfbuzz)
                find_library(TTYD_SWITCH_BZ2 NAMES bz2)
                find_library(TTYD_SWITCH_FREETYPE NAMES freetype)
                find_library(TTYD_SWITCH_PNG NAMES png16 png)
                set(_ft_deps)
                foreach(_lib TTYD_SWITCH_HARFBUZZ TTYD_SWITCH_FREETYPE TTYD_SWITCH_BZ2 TTYD_SWITCH_PNG)
                    if(${_lib})
                        list(APPEND _ft_deps "${${_lib}}")
                    endif()
                endforeach()
                set_property(TARGET ${_ft} APPEND PROPERTY INTERFACE_LINK_LIBRARIES ${_ft_deps} z)
            endif()
        endif()
    endforeach()
    # Tracy, off (TRACY_ENABLE unset): its client's system code has no Horizon branch, and nothing calls it;
    # its library is an empty file instead
    if(TARGET TracyClient)
        get_target_property(_tracy_sources TracyClient SOURCES)
        get_target_property(_tracy_dir TracyClient SOURCE_DIR)
        foreach(_src IN LISTS _tracy_sources)
            if(NOT IS_ABSOLUTE "${_src}")
                set(_src "${_tracy_dir}/${_src}")
            endif()
            if(_src MATCHES "\\.(c|cc|cpp)$")
                set_source_files_properties("${_src}" TARGET_DIRECTORY TracyClient PROPERTIES HEADER_FILE_ONLY ON)
            endif()
        endforeach()
        target_sources(TracyClient PRIVATE ${CMAKE_SOURCE_DIR}/port/switch/tracy_off_switch.cpp)
    endif()
    if(TARGET sqlite3)
        get_target_property(_sqlite_imported sqlite3 IMPORTED)
        get_target_property(_sqlite_alias sqlite3 ALIASED_TARGET)
        if(NOT _sqlite_imported AND NOT _sqlite_alias)
            target_compile_definitions(sqlite3 PRIVATE ${TTYD_SWITCH_SQLITE_DEFINES})
        endif()
    endif()
endmacro()

# The program: its platform layer and libraries, then the NRO (ttyd_nro: papercut-us.nro and so on)
function(ttyd_switch_program target)
    # Mbed TLS (online play's relay, Archipelago): Horizon is POSIX enough for its sockets, and its entropy is the
    # kernel's (mbedtls_hardware_poll, port/switch/platform_switch.c), there being no /dev/urandom
    foreach(_t mbedtls mbedx509 mbedcrypto)
        if(TARGET ${_t})
            target_compile_definitions(${_t} PRIVATE __unix__=1)
        endif()
    endforeach()
    if(TARGET mbedcrypto)
        # (and its millisecond clock: mbedtls_ms_time, the system tick's)
        target_compile_definitions(mbedcrypto PUBLIC MBEDTLS_NO_PLATFORM_ENTROPY MBEDTLS_ENTROPY_HARDWARE_ALT
            MBEDTLS_PLATFORM_MS_TIME_ALT)
    endif()
    target_sources(${target} PRIVATE ${TTYD_SWITCH_SOURCES})
    # (C++, apart: the game's target gives every file its C flags, -fgnu89-inline among them)
    add_library(ttyd_switch_cxx OBJECT ${CMAKE_SOURCE_DIR}/port/switch/terminate_switch.cpp)
    target_sources(${target} PRIVATE $<TARGET_OBJECTS:ttyd_switch_cxx>)
    target_include_directories(${target} PRIVATE ${CMAKE_SOURCE_DIR}/port/include)
    # (libnx last: everything above calls into it; Vulkan's driver needs libstdc++ and libnx too)
    target_link_libraries(${target} PRIVATE ${TTYD_SWITCH_VULKAN_LIBS} stdc++ nx m)

    find_program(TTYD_ELF2NRO elf2nro HINTS "${DEVKITPRO}/tools/bin" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    find_program(TTYD_NACPTOOL nacptool HINTS "${DEVKITPRO}/tools/bin" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    string(REPLACE "ttyd-" "" _region "${TTYD_EXE_NAME}")
    string(TOUPPER "${_region}" _region_up)
    set(_romfs ${CMAKE_BINARY_DIR}/romfs)
    set(_nacp ${CMAKE_BINARY_DIR}/papercut-${_region}.nacp)
    set(_nro ${CMAKE_BINARY_DIR}/papercut-${_region}.nro)
    set(_version "${TTYD_PORT_VERSION}")
    if(NOT _version)
        set(_version "dev")
    endif()
    set(_romfs_extra)
    if(EXISTS "${TTYD_PIPELINE_SEED}")
        set(_romfs_extra COMMAND ${CMAKE_COMMAND} -E copy_if_different "${TTYD_PIPELINE_SEED}" ${_romfs}/)
    endif()
    add_custom_command(OUTPUT ${_nro}
        # (libnx relocates the program itself, and only knows relative relocations: anything else aborts it
        #  before main, silently)
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/switch/check_elf.py
            --readelf ${DEVKITA64}/bin/aarch64-none-elf-readelf $<TARGET_FILE:${target}>
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_romfs}
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/switch/symtab.py --nm ${TTYD_LLVM_NM}
            $<TARGET_FILE:${target}> ${_romfs}/symbols.txt
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/switch/ctors.py
            --readelf ${DEVKITA64}/bin/aarch64-none-elf-readelf --nm ${TTYD_LLVM_NM}
            $<TARGET_FILE:${target}> ${_romfs}/ctors.txt
        ${_romfs_extra}
        COMMAND ${TTYD_NACPTOOL} --create "Paper Cut (${_region_up})" "Paper Cut contributors" "${_version}" ${_nacp}
        COMMAND ${TTYD_ELF2NRO} $<TARGET_FILE:${target}> ${_nro} --icon=${CMAKE_SOURCE_DIR}/port/switch/icon.jpg
            --nacp=${_nacp} --romfsdir=${_romfs}
        DEPENDS ${target} ${CMAKE_SOURCE_DIR}/tools/switch/symtab.py ${CMAKE_SOURCE_DIR}/tools/switch/check_elf.py
            ${CMAKE_SOURCE_DIR}/tools/switch/ctors.py
            ${CMAKE_SOURCE_DIR}/port/switch/icon.jpg
        COMMENT "Packing papercut-${_region}.nro"
        VERBATIM)
    add_custom_target(ttyd_nro ALL DEPENDS ${_nro})
endfunction()
