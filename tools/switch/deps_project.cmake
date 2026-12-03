# Included into the dependencies' projects by tools/switch/build_deps.sh (CMAKE_PROJECT_INCLUDE), after
# devkitPro's toolchain has set its flags: newlib's POSIX and GNU declarations (setenv, strerror_r...) even
# where a project compiles strict C++ (-std=c++20, which hides them).
add_compile_definitions(_GNU_SOURCE)
