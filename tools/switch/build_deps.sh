#!/usr/bin/env bash
# The Switch build's prebuilt dependencies (docs/SWITCH.md), made once with devkitA64's GCC into one prefix
# that cmake/Switch.cmake reads (TTYD_SWITCH_DEPS, by default build-switch-deps):
#
#  - SDL3: devkitPro's Switch branch (switch-sdl-3.4, pinned below), with
#    port/switch/patches/sdl-switch-vulkan-window.patch (a window without OpenGL gets no EGL surface, so
#    Vulkan can present to the NWindow).
#  - abseil 20240722 (Aurora's own pin) with the Horizon changes Dawn carries for its copy
#    (patches/abseil-cpp.patch in Dawn's tree) and tools/switch/absl_horizon.py's, for Aurora's containers.
#  - Dawn: Aurora's pinned revision of encounter/dawn, which supports Horizon (DAWN_PLATFORM_SWITCH: the
#    NWindow surface, VK_NN_vi_surface, Mesa's NVK linked in), Vulkan only, one static library, with
#    port/switch/patches/dawn-switch-no-layer-list.patch.
#
# Needs devkitPro (devkitA64, libnx, switch-cmake, and the portlibs: switch-zlib, switch-zstd) with Mesa for
# Horizon's Vulkan (mesa-switch: libvulkan.a in portlibs; ghcr.io/danfromtico/switch-dev has it all), plus
# git, CMake 3.25+, Ninja, Python 3 and network access (GitHub, and Dawn's dependencies from
# chromium.googlesource.com).
#
#   tools/switch/build_deps.sh [prefix]          # JOBS=<n> to limit the build's jobs
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
PREFIX="${1:-$ROOT/build-switch-deps}"
mkdir -p "$PREFIX"
PREFIX="$(cd "$PREFIX" && pwd)"
SRC="$PREFIX/src"
DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
export DEVKITPRO
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
TOOLCHAIN="$DEVKITPRO/cmake/Switch.cmake"

SDL_REPO=https://github.com/devkitPro/SDL
SDL_REF=c329016c0e338ab4397ad930f83330c9fe058348 # switch-sdl-3.4
ABSL_REPO=https://github.com/abseil/abseil-cpp
ABSL_REF=20240722.0
DAWN_REPO=https://github.com/encounter/dawn
DAWN_REF="$(sed -n 's/.*AURORA_DAWN_REF "\([0-9a-f]*\)".*/\1/p' "$ROOT/extern/aurora/cmake/AuroraDependencyVersions.cmake")"

[ -f "$TOOLCHAIN" ] || { echo "No $TOOLCHAIN: install devkitPro's switch-dev (dkp-pacman -S switch-dev)"; exit 1; }
[ -n "$DAWN_REF" ] || { echo "No AURORA_DAWN_REF in extern/aurora (git submodule update --init)"; exit 1; }
if ! ls "$DEVKITPRO/portlibs/switch/lib/libvulkan"*.a >/dev/null 2>&1; then
    echo "warning: no libvulkan.a in $DEVKITPRO/portlibs/switch/lib: Dawn builds, but the game's link needs Mesa for"
    echo "         Horizon's NVK (github.com/danfromtico/mesa-switch; the switch-dev image has it)"
fi

# fetch <repo> <ref> <dir>: one commit, shallow
fetch() {
    local repo="$1" ref="$2" dir="$3"
    if [ -f "$dir/.fetched-$ref" ]; then
        return
    fi
    rm -rf "$dir"
    git init -q "$dir"
    git -C "$dir" fetch -q --depth 1 "$repo" "$ref"
    git -C "$dir" -c advice.detachedHead=false checkout -q FETCH_HEAD
    touch "$dir/.fetched-$ref"
}

# patch_once <dir> <patch>: applied unless it already is
patch_once() {
    local dir="$1" patch="$2"
    if git -C "$dir" apply --reverse --check "$patch" 2>/dev/null; then
        return
    fi
    git -C "$dir" apply --whitespace=nowarn "$patch"
}

cmake_build() {
    local src="$1" build="$2"
    shift 2
    cmake -S "$src" -B "$build" -G Ninja --toolchain "$TOOLCHAIN" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_PREFIX_PATH="$PREFIX" \
        -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON "$@"
    # (-k 0: every error of a failed build at once, not the first)
    cmake --build "$build" --parallel "$JOBS" -- -k 0
    cmake --install "$build"
}

echo "== SDL3 ($SDL_REF)"
fetch "$SDL_REPO" "$SDL_REF" "$SRC/sdl"
patch_once "$SRC/sdl" "$ROOT/port/switch/patches/sdl-switch-vulkan-window.patch"
cmake_build "$SRC/sdl" "$PREFIX/build/sdl" -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF \
    -DSDL_TEST_LIBRARY=OFF

echo "== Dawn ($DAWN_REF)"
fetch "$DAWN_REPO" "$DAWN_REF" "$SRC/dawn"
if [ ! -f "$SRC/dawn/.deps-fetched" ]; then
    (cd "$SRC/dawn" && python3 tools/fetch_dawn_dependencies.py)
    touch "$SRC/dawn/.deps-fetched"
fi
patch_once "$SRC/dawn" "$ROOT/port/switch/patches/dawn-switch-no-layer-list.patch"
# Dawn's own abseil gets Dawn's Horizon patch at its configure; the rest of what Horizon needs (absl_horizon.py's
# changes, where its copy has the same text; elf_mem_image.h is the patch's)
# (poison.cc: Dawn's newer copy declares its pointer before the branches already)
python3 "$ROOT/tools/switch/absl_horizon.py" --optional --skip absl/debugging/internal/elf_mem_image.h \
    --skip absl/base/internal/poison.cc "$SRC/dawn/third_party/abseil-cpp"

echo "== abseil ($ABSL_REF, Horizon changes from Dawn's copy)"
fetch "$ABSL_REPO" "$ABSL_REF" "$SRC/abseil"
if [ ! -f "$SRC/abseil/.horizon-patched" ]; then
    # (made for Dawn's newer copy: each hunk that finds its place applies; the rest are reported)
    (cd "$SRC/abseil" && patch -p1 --forward --fuzz=3 --no-backup-if-mismatch < "$SRC/dawn/patches/abseil-cpp.patch") ||
        echo "warning: some of Dawn's abseil changes didn't apply to $ABSL_REF; see above"
    find "$SRC/abseil" -name "*.rej" -delete
    touch "$SRC/abseil/.horizon-patched"
fi
# (and what this older abseil needs beyond Dawn's: no mmap, strerror_r or vDSO on Horizon)
python3 "$ROOT/tools/switch/absl_horizon.py" "$SRC/abseil"
cmake_build "$SRC/abseil" "$PREFIX/build/abseil" -DABSL_PROPAGATE_CXX_STD=ON -DCMAKE_CXX_STANDARD=20 \
    -DABSL_BUILD_TESTING=OFF -DABSL_ENABLE_INSTALL=ON

cmake_build "$SRC/dawn" "$PREFIX/build/dawn" \
    -DDAWN_PLATFORM_SWITCH=ON -DDAWN_FETCH_DEPENDENCIES=OFF -DDAWN_ENABLE_INSTALL=ON \
    -DDAWN_BUILD_MONOLITHIC_LIBRARY=STATIC \
    -DDAWN_ENABLE_VULKAN=ON -DDAWN_ENABLE_NULL=ON -DDAWN_ENABLE_D3D11=OFF -DDAWN_ENABLE_D3D12=OFF \
    -DDAWN_ENABLE_METAL=OFF -DDAWN_ENABLE_DESKTOP_GL=OFF -DDAWN_ENABLE_OPENGLES=OFF \
    -DDAWN_USE_X11=OFF -DDAWN_USE_WAYLAND=OFF -DDAWN_USE_GLFW=OFF -DDAWN_SUPPORTS_GLFW_FOR_WINDOWING=OFF \
    -DDAWN_BUILD_SAMPLES=OFF -DDAWN_BUILD_TESTS=OFF -DDAWN_BUILD_BENCHMARKS=OFF -DDAWN_BUILD_PROTOBUF=OFF \
    -DTINT_BUILD_TESTS=OFF -DTINT_BUILD_CMD_TOOLS=OFF -DTINT_BUILD_IR_BINARY=OFF \
    -DCMAKE_PROJECT_INCLUDE="$ROOT/tools/switch/deps_project.cmake"
# (no CMAKE_C_FLAGS/CMAKE_CXX_FLAGS here: given on the command line they replace devkitPro's own, -D__SWITCH__
#  and -mtp=soft among them. VK_USE_PLATFORM_VI_NN is Dawn's own on Switch, src/dawn/common/vulkan_platform.h)

echo "== done: $PREFIX"
echo "   cmake -S . -B build-switch-us -G Ninja --toolchain cmake/toolchains/switch.cmake \\"
echo "         -DTTYD_VERSION=G8ME01 -DTTYD_BACKEND=aurora -DCMAKE_BUILD_TYPE=Release -DTTYD_SWITCH_DEPS=$PREFIX"
